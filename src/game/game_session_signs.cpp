#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cmath>

// GameSession: signs - what a click on one does, the editor's two ends, and their text in the world.
//
// The text is built once per change into quads that are relative to the block (SignMesh). A frame only picks the signs worth drawing - near enough, in view and
// turned toward the camera - and moves their quads by the camera. All signs share one batch per font page.

namespace falcon {

using namespace session;

namespace {

constexpr double kTextDistance = 48.0;     // past this the letters are under a pixel or two tall, and are not drawn
constexpr double kOutlineDistance = 16.0;  // a glowing text's rim (SignRenderer draws it within 16 blocks)
constexpr double kEditDistance = 8.0;      // the editor closes past this

std::array<float, 3> rgbFloats(std::uint32_t rgb) {
    return {static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f, static_cast<float>(rgb & 0xFF) / 255.0f};
}

}  // namespace

bool GameSession::useSign(ItemStack& stack, const BlockHit& hit) {
    const Signs::Pos pos{hit.x, hit.y, hit.z};
    const auto frame = signFrame(*registry_, renderer_.level().block(hit.x, hit.y, hit.z));
    if (!frame) return false;
    const bool front = facesSignFront(*frame, hit.x, hit.z, player_.x, player_.z);
    const Signs::Entry* entry = signs_.find(pos);
    Sign sign = entry != nullptr ? entry->sign : Sign{};
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const SignApply applied = stack.isEmpty() ? SignApply::None : applyToSign(sign, front, stack.type().name);
    if (applied != SignApply::None) {
        const char* sound = applied == SignApply::Dyed     ? "item.dye.use"
                            : applied == SignApply::Glow   ? "item.glow_ink_sac.use"
                            : applied == SignApply::Unglow ? "item.ink_sac.use"
                                                           : "item.honeycomb.wax_on";
        playWorldSound(sound, SoundSource::Blocks, 1.0f, 1.0f, &where);
        if (applied == SignApply::Waxed) sparkleFaces("wax_on", hit.x, hit.y, hit.z);
        signs_.set(pos, std::move(sign));
        if (!creative()) {
            stack.shrink(1);
            if (stack.isEmpty()) stack = ItemStack();
        }
        return true;
    }
    if (sign.waxed) {
        // SignBlockEntity.getSignInteractionFailedSoundEvent, and HangingSignBlockEntity's own: a hanging sign has its own event.
        const bool hanging = registry_->type(renderer_.level().block(hit.x, hit.y, hit.z)).name.ends_with("_hanging_sign");
        playWorldSound(hanging ? "block.hanging_sign.waxed_interact_fail" : "block.sign.waxed_interact_fail", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return true;
    }
    openSignEditor(pos, front);
    return true;
}

void GameSession::openSignEditor(const std::array<int, 3>& pos, bool front) {
    if (!signFrame(*registry_, renderer_.level().block(pos[0], pos[1], pos[2]))) return;
    signEdit_ = SignEditTarget{pos, front};
    signEditRequested_ = true;
}

bool GameSession::signEditValid() const {
    if (!signEdit_ || dead_) return false;
    const auto& p = signEdit_->pos;
    const double dx = p[0] + 0.5 - player_.x, dy = p[1] + 0.5 - player_.y, dz = p[2] + 0.5 - player_.z;
    return dx * dx + dy * dy + dz * dz <= kEditDistance * kEditDistance && isSignBlockName(registry_->type(renderer_.level().block(p[0], p[1], p[2])).name);
}

std::array<std::string, 4> GameSession::signEditLines() const {
    std::array<std::string, 4> lines;
    if (!signEdit_) return lines;
    if (const Signs::Entry* entry = signs_.find(signEdit_->pos)) {
        for (std::size_t i = 0; i < lines.size(); ++i) lines[i] = plainText(entry->sign.side(signEdit_->front).lines[i]);
    }
    return lines;
}

int GameSession::signEditMaxWidth() const {
    if (!signEdit_) return 90;
    const auto& p = signEdit_->pos;
    const auto frame = signFrame(*registry_, renderer_.level().block(p[0], p[1], p[2]));
    return frame ? frame->maxWidth : 90;
}

int GameSession::signEditLineHeight() const {
    if (!signEdit_) return 10;
    const auto& p = signEdit_->pos;
    const auto frame = signFrame(*registry_, renderer_.level().block(p[0], p[1], p[2]));
    return frame ? frame->lineHeight : 10;
}

void GameSession::finishSignEdit(const std::array<std::string, 4>& lines) {
    if (!signEdit_) return;
    const SignEditTarget target = *signEdit_;
    signEdit_.reset();
    if (remote_) {  // the server writes it and says so
        remote_->sendSignUpdate(target.pos[0], target.pos[1], target.pos[2], target.front, lines);
        return;
    }
    if (!isSignBlockName(registry_->type(renderer_.level().block(target.pos[0], target.pos[1], target.pos[2])).name)) return;
    const Signs::Entry* entry = signs_.find(target.pos);
    Sign sign = entry != nullptr ? entry->sign : Sign{};
    if (sign.waxed) return;
    bool changed = false;
    SignText& text = sign.side(target.front);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (plainText(text.lines[i]) == lines[i]) continue;  // (an untouched line keeps the styles it came with)
        TextSpan span;
        span.text = lines[i];
        text.lines[i] = lines[i].empty() ? StyledText{} : StyledText{span};
        changed = true;
    }
    if (changed) signs_.set(target.pos, std::move(sign));
}

// The quads of one face, relative to the block's corner.
void GameSession::buildSignFace(const SignFrame& frame, const SignText& text, bool front, const Font& font, std::vector<SignQuad>& letters, std::vector<SignQuad>& outline) const {
    if (text.empty()) return;
    const float side = front ? 1.0f : -1.0f;
    const float nx = frame.normalX * side, nz = frame.normalZ * side;
    const float rx = nz, rz = -nx;  // the reader's right
    const SignColors colors = signColors(text.color, text.glowing);
    const auto corner = [&](float px, float py, float lift) {
        const float out = frame.halfThickness + lift;
        return std::array<float, 3>{frame.center[0] + nx * out + rx * px * frame.scale, frame.center[1] - py * frame.scale, frame.center[2] + nz * out + rz * px * frame.scale};
    };
    const auto width = [&](const StyledText& line) {
        int w = 0;
        for (const TextSpan& span : line) w += font.width(span.text, span.bold);
        return w;
    };
    for (std::size_t i = 0; i < text.lines.size(); ++i) {
        // (a line that came too long from a server or a command is cut where the board ends)
        const auto wrapped = wrapStyledText(font, text.lines[i], frame.maxWidth, 1);
        if (wrapped.empty()) continue;
        const float lineY = static_cast<float>(static_cast<int>(i) * frame.lineHeight - 2 * frame.lineHeight);
        float pen = -static_cast<float>(width(wrapped[0])) / 2.0f;
        for (const TextSpan& span : wrapped[0]) {
            const auto tint = rgbFloats(span.hasColor ? span.rgb : colors.text);
            for (const char32_t cp : decodeUtf8(span.text)) {
                const Glyph& glyph = font.glyph(cp);
                if (glyph.texture != nullptr) {
                    const auto add = [&](std::vector<SignQuad>& into, float dx, float dy, float lift, const std::array<float, 3>& color) {
                        const float x0 = pen + dx + glyph.x0, x1 = pen + dx + glyph.x1, y0 = lineY + dy + glyph.y0, y1 = lineY + dy + glyph.y1;
                        into.push_back({glyph.texture, {corner(x0, y0, lift), corner(x1, y0, lift), corner(x1, y1, lift), corner(x0, y1, lift)},
                                        {glyph.u0, glyph.v0, glyph.u1, glyph.v1}, color});
                    };
                    for (int bold = 0; bold <= (span.bold ? 1 : 0); ++bold) {
                        add(letters, static_cast<float>(bold), 0.0f, 0.006f, tint);
                        if (!text.glowing) continue;
                        const auto rim = rgbFloats(colors.outline);
                        for (int dy = -1; dy <= 1; ++dy) {
                            for (int dx = -1; dx <= 1; ++dx) {
                                if (dx != 0 || dy != 0) add(outline, static_cast<float>(bold + dx), static_cast<float>(dy), 0.003f, rim);
                            }
                        }
                    }
                }
                pen += static_cast<float>(glyph.advance) + (span.bold ? 1.0f : 0.0f);
            }
        }
    }
}

void GameSession::renderSigns(const std::array<double, 3>& camPos) {
    if (signs_.all().empty() || chatFont_ == nullptr) return;
    const Font& font = *chatFont_;
    struct Visible {
        Signs::Pos pos;
        const SignMesh* mesh;
        bool front;
        bool rim;
        std::array<float, 3> light;  // for a face that does not glow
        bool frontGlows;
    };
    std::vector<Visible> visible;
    for (const auto& [pos, entry] : signs_.all()) {
        const double ox = pos[0] - camPos[0], oy = pos[1] - camPos[1], oz = pos[2] - camPos[2];
        const double dx = ox + 0.5, dy = oy + 0.5, dz = oz + 0.5;
        const double distance = dx * dx + dy * dy + dz * dz;
        if (distance > kTextDistance * kTextDistance) continue;
        const auto fx = static_cast<float>(ox), fy = static_cast<float>(oy), fz = static_cast<float>(oz);
        if (!renderer_.isBoxInView({fx, fy, fz}, {fx + 1.0f, fy + 1.0f, fz + 1.0f})) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        SignMesh& mesh = signMeshes_[pos];
        if (mesh.revision != entry.revision || mesh.block != block || mesh.font != &font) {
            mesh = SignMesh{};
            mesh.revision = entry.revision;
            mesh.block = block;
            mesh.font = &font;
            if (const auto frame = signFrame(*registry_, block)) {
                mesh.frame = *frame;
                buildSignFace(*frame, entry.sign.front, true, font, mesh.letters[0], mesh.outline[0]);
                buildSignFace(*frame, entry.sign.back, false, font, mesh.letters[1], mesh.outline[1]);
                mesh.glows = {entry.sign.front.glowing, entry.sign.back.glowing};
            }
        }
        // Only one face of a board can be seen: the one the camera is in front of.
        const float cx = fx + mesh.frame.center[0], cz = fz + mesh.frame.center[2];
        const float toward = -(cx * mesh.frame.normalX + cz * mesh.frame.normalZ);
        const bool front = toward >= 0.0f;
        const std::size_t face = front ? 0 : 1;
        if (std::abs(toward) < mesh.frame.halfThickness || mesh.letters[face].empty()) continue;
        int sky = 15, blockLight = 0;
        renderer_.lightAt(pos[0], pos[1], pos[2], sky, blockLight);
        const std::array<float, 3> light = mesh.glows[face] ? std::array<float, 3>{1.0f, 1.0f, 1.0f} : renderer_.lightmapColor(blockLight, sky);
        visible.push_back({pos, &mesh, front, distance <= kOutlineDistance * kOutlineDistance, light, mesh.glows[face]});
    }
    if (visible.empty()) return;

    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    gl::Enable(gl::DEPTH_TEST);
    // Rims first, then letters: the pass does not write depth, so what is drawn later lies on top.
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<const Texture2D*> pages;
        const auto quadsOf = [pass](const Visible& v) -> const std::vector<SignQuad>& {
            const std::size_t face = v.front ? 0 : 1;
            static const std::vector<SignQuad> none;
            if (pass == 0) return v.rim ? v.mesh->outline[face] : none;
            return v.mesh->letters[face];
        };
        for (const Visible& v : visible) {
            for (const SignQuad& q : quadsOf(v)) {
                if (std::find(pages.begin(), pages.end(), q.page) == pages.end()) pages.push_back(q.page);
            }
        }
        for (const Texture2D* page : pages) {
            renderer_.sprites().begin(viewProj, fogColor, fogRange, *page, nullptr, renderer_.lightmapTexture(), true);
            for (const Visible& v : visible) {
                const float ox = static_cast<float>(v.pos[0] - camPos[0]), oy = static_cast<float>(v.pos[1] - camPos[1]), oz = static_cast<float>(v.pos[2] - camPos[2]);
                for (const SignQuad& q : quadsOf(v)) {
                    if (q.page != page) continue;
                    std::array<std::array<float, 3>, 4> p = q.corners;
                    for (auto& c : p) c = {c[0] + ox, c[1] + oy, c[2] + oz};
                    renderer_.sprites().quad(p[0], p[1], p[2], p[3], q.uv[0], q.uv[1], q.uv[2], q.uv[3], {q.tint[0] * v.light[0], q.tint[1] * v.light[1], q.tint[2] * v.light[2]}, 1.0f);
                }
            }
            renderer_.sprites().end();
        }
    }
    gl::Enable(gl::CULL_FACE);
}

}  // namespace falcon
