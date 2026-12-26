#include "paint.hpp"

#include "../util.hpp"
#include "baked_data.hpp"

#include <cstdlib>
#include <cstring>
#include <map>
#include <tuple>
#include <fstream>
#include <set>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <unordered_map>

namespace launcher::ui {

namespace sk {

bool load(const std::filesystem::path& skia, const std::filesystem::path& harfbuzz) {
    static bool loaded = false;
    if (loaded) return true;
    const HMODULE s = LoadLibraryW(skia.c_str());
    const HMODULE h = LoadLibraryW(harfbuzz.c_str());
    if (s == nullptr || h == nullptr) {
        logLine("the drawing libraries could not be loaded");
        return false;
    }
    bool all = true;
#define FALCON_LOAD(module, name)                                                             \
    name = reinterpret_cast<decltype(name)>(reinterpret_cast<void*>(GetProcAddress(module, #name))); \
    if (name == nullptr) {                                                                    \
        logLine("missing from the drawing libraries: " #name);                                 \
        all = false;                                                                          \
    }
#define FALCON_SK(result, name, args) FALCON_LOAD(s, name)
#define FALCON_HB(result, name, args) FALCON_LOAD(h, name)
    FALCON_SKIA(FALCON_SK)
    FALCON_HARFBUZZ(FALCON_HB)
#undef FALCON_SK
#undef FALCON_HB
#undef FALCON_LOAD
    loaded = all;
    return all;
}

}  // namespace sk

namespace {

using FaceMap = std::map<std::tuple<int, int, int>, Face>;
using ShapeMap = std::unordered_map<std::string, Glyphs>;

// CSS's choice of a weight among the faces Segoe UI has (CSS Fonts 4, "font weight matching").
int segoeWeight(int wanted) {
    constexpr int have[] = {300, 350, 400, 600, 700, 900};
    if (wanted > 500) {
        int best = have[0];  // the nearest face, the heavier one of two as near (760 is Bold, 800 Black)
        for (const int w : have) {
            if (std::abs(w - wanted) <= std::abs(best - wanted)) best = w;
        }
        return best;
    }
    return wanted == 500 ? 600 : wanted;  // (Segoe UI has no Medium: Semibold is taken)
}

sk::HbBlob* tableOf(sk::HbFace*, std::uint32_t tag, void* typeface) {
    sk::Data* data = sk::sk_typeface_copy_table_data(static_cast<sk::Typeface*>(typeface), tag);
    if (data == nullptr) return nullptr;
    // (the blob keeps the Skia data alive for as long as HarfBuzz reads it: these live as long as the program)
    return sk::hb_blob_create(static_cast<const char*>(sk::sk_data_get_data(data)), static_cast<unsigned>(sk::sk_data_get_size(data)), 1 /* read only */, nullptr, nullptr);
}

constexpr float kShapeScale = 65536.0f;  // HarfBuzz positions are whole numbers: this many to a pixel

}  // namespace

const Face& Fonts::face(const TextStyle& style) {
    if (manager_ == nullptr) {
        manager_ = sk::sk_fontmgr_create_default();
        faces_ = new FaceMap();
        shaped_ = new ShapeMap();
    }
    auto& faces = *static_cast<FaceMap*>(faces_);
    const auto key = std::make_tuple(static_cast<int>(style.size * 100), style.weight, static_cast<int>(style.mono) + 2 * static_cast<int>(style.arial));
    if (const auto found = faces.find(key); found != faces.end()) return found->second;
    Face face;
    sk::FontStyle* fontStyle = sk::sk_fontstyle_new(style.mono ? style.weight : segoeWeight(style.weight), 5, 0);
    if (style.arial) face.typeface = sk::sk_fontmgr_match_family_style(manager_, "Arial", fontStyle);
    if (style.mono) {
        face.typeface = sk::sk_fontmgr_match_family_style(manager_, "Cascadia Mono", fontStyle);
        if (face.typeface == nullptr) face.typeface = sk::sk_fontmgr_match_family_style(manager_, "Consolas", fontStyle);
    }
    if (face.typeface == nullptr) face.typeface = sk::sk_fontmgr_match_family_style(manager_, "Segoe UI", fontStyle);
    sk::sk_fontstyle_delete(fontStyle);
    face.font = sk::sk_font_new_with_values(face.typeface, style.size, 1.0f, 0.0f);
    sk::sk_font_set_subpixel(face.font, subpixelPositions);
    sk::sk_font_set_edging(face.font, 2 /* subpixel antialiasing: ClearType */);
    sk::sk_font_set_hinting(face.font, 2);
    sk::sk_font_set_embedded_bitmaps(face.font, false);
    sk::FontMetrics metrics{};
    sk::sk_font_get_metrics(face.font, &metrics);
    face.ascent = std::round(-metrics.ascent);
    face.descent = std::round(metrics.descent);
    sk::HbFace* hbFace = sk::hb_face_create_for_tables(tableOf, face.typeface, nullptr);
    sk::hb_face_set_upem(hbFace, static_cast<unsigned>(sk::sk_typeface_get_units_per_em(face.typeface)));
    face.shaper = sk::hb_font_create(hbFace);
    sk::hb_ot_font_set_funcs(face.shaper);
    const int scale = static_cast<int>(style.size * kShapeScale);
    sk::hb_font_set_scale(face.shaper, scale, scale);
    return faces.emplace(key, face).first->second;
}

const Glyphs& Fonts::shape(const TextStyle& style, std::string_view text) {
    const Face& f = face(style);
    auto& shaped = *static_cast<ShapeMap*>(shaped_);
    std::string key = std::to_string(static_cast<int>(style.size * 100)) + ',' + std::to_string(style.weight) + (style.mono ? 'm' : style.arial ? 'a' : 'p') + std::to_string(static_cast<int>(style.spacing * 1000)) + ':';
    key += text;
    if (const auto found = shaped.find(key); found != shaped.end()) return found->second;
    if (shaped.size() > 6000) shaped.clear();
    Glyphs out;
    float pen = 0;
    // The browser shapes a sentence put together from several pieces (JSX's "a {b} c") piece by piece, and rounds each piece's width
    // up to a 64th of a pixel; kPiece marks where one ends.
    for (std::size_t from = 0; from <= text.size();) {
    const std::size_t to = std::min(text.find(kPiece, from), text.size());
    const std::string_view piece = text.substr(from, to - from);
    if (from > 0) pen = std::ceil(pen * 64.0f) / 64.0f;
    from = to + 1;
    sk::HbBuffer* buffer = sk::hb_buffer_create();
    sk::hb_buffer_add_utf8(buffer, piece.data(), static_cast<int>(piece.size()), 0, static_cast<int>(piece.size()));
    sk::hb_buffer_guess_segment_properties(buffer);
    // (Letter spacing switches ligatures off in a browser; none of the UI's text has any that would form.)
    sk::hb_shape(f.shaper, buffer, nullptr, 0);
    unsigned count = 0;
    const sk::GlyphInfo* infos = sk::hb_buffer_get_glyph_infos(buffer, &count);
    const sk::GlyphPosition* positions = sk::hb_buffer_get_glyph_positions(buffer, &count);
    for (unsigned i = 0; i < count; ++i) {
        out.ids.push_back(static_cast<std::uint16_t>(infos[i].codepoint));
        out.x.push_back(pen + static_cast<float>(positions[i].xOffset) / kShapeScale);
        out.y.push_back(-static_cast<float>(positions[i].yOffset) / kShapeScale);
        pen += static_cast<float>(positions[i].xAdvance) / kShapeScale + style.spacing;
    }
    sk::hb_buffer_destroy(buffer);
    }
    out.width = pen;
    return shaped.emplace(std::move(key), std::move(out)).first->second;
}

sk::SurfaceProps* textProps(bool grey) {
    sk::SurfaceProps* props = sk::sk_surfaceprops_new(0, grey ? 0 /* stripes unknown */ : 1 /* RGB stripes: ClearType */);
    // The text contrast and gamma Chromium gives Skia here. Skia's C interface has no setter: they are the two floats that follow the
    // flags and the pixel geometry in SkSurfaceProps (the library's version is pinned by hash, so its layout is too).
    auto* tuning = reinterpret_cast<float*>(props);
    tuning[2] = 0.5f;
    tuning[3] = 2.2f;
    return props;
}

Painter::Painter(sk::Canvas* target, Fonts& fontSet) : canvas(target), fonts(fontSet), paint_(sk::sk_paint_new()), rrect_(sk::sk_rrect_new()), inner_(sk::sk_rrect_new()) {
    sk::sk_paint_set_antialias(paint_, true);
}

Painter::~Painter() {
    sk::sk_paint_delete(paint_);
    sk::sk_rrect_delete(rrect_);
    sk::sk_rrect_delete(inner_);
}

namespace {
sk::Rect toRect(const Box& b) { return {b.x, b.y, b.x + b.w, b.y + b.h}; }
}  // namespace

namespace {
// Skia's quick 8-bit blitters round translucent colours a level away from what the graphics card does, and lose a bit of the green in
// ClearType text. A blend shader has no quick blitter, and the
// Luminosity mode has no 8-bit pipeline either, so Skia does the whole draw in floats.
class Precise {
public:
    Precise(sk::Paint* paint, Color color, bool text = false) : paint_(paint) {
        if (!text && (color >> 24) == 255) {  // (opaque colours come out the same from the quick 8-bit pipeline)
            sk::sk_paint_set_color(paint_, color);
            return;
        }
        one_ = flat(color);
        none_ = flat(0);
        both_ = sk::sk_shader_new_blend(text ? 1 /* Src */ : 28 /* Luminosity: over nothing it is the colour itself */, text ? one_ : none_, one_);
        sk::sk_paint_set_color(paint_, text ? color | 0xff000000u : 0xff000000);  // (text: its gamma follows the paint's colour)
        sk::sk_paint_set_shader(paint_, both_);
    }
    ~Precise() {
        if (both_ == nullptr) return;
        sk::sk_paint_set_shader(paint_, nullptr);
        sk::sk_shader_unref(both_);
        sk::sk_shader_unref(none_);
        sk::sk_shader_unref(one_);
    }
    Precise(const Precise&) = delete;
    Precise& operator=(const Precise&) = delete;

private:
    static void* flat(Color color) {
        const float parts[4] = {static_cast<float>((color >> 16) & 255) / 255.0f, static_cast<float>((color >> 8) & 255) / 255.0f, static_cast<float>(color & 255) / 255.0f, static_cast<float>(color >> 24) / 255.0f};
        return sk::sk_shader_new_color4f(parts, nullptr);
    }
    sk::Paint* paint_;
    void* one_ = nullptr;
    void* none_ = nullptr;
    void* both_ = nullptr;
};
}  // namespace

void Painter::rect(const Box& box, Color color, float radius) {
    if ((color >> 24) == 0 || box.w <= 0 || box.h <= 0) return;
    if (radius > 0 && bakedRound(box, color, radius, 0)) return;
    const Precise precise(paint_, color);
    const sk::Rect r = toRect(box);
    if (radius <= 0) {
        sk::sk_canvas_draw_rect(canvas, &r, paint_);
        return;
    }
    const float limited = std::min({radius, box.w / 2, box.h / 2});
    sk::sk_rrect_set_rect_xy(rrect_, &r, limited, limited);
    sk::sk_canvas_draw_rrect(canvas, rrect_, paint_);
}

void Painter::border(const Box& box, Color color, float width, float radius, bool dashed) {
    if ((color >> 24) == 0 || width <= 0) return;
    if (!dashed && radius > 0 && bakedRound(box, color, radius, width)) return;
    if (dashed && pixels_ != nullptr && box.x == std::floor(box.x) && box.y == std::floor(box.y)) {  // the whole outline, as the browser dashed it
        char key[64];
        std::snprintf(key, sizeof key, "dash|%g|%g|%g|%g", static_cast<double>(box.w), static_cast<double>(box.h), static_cast<double>(radius), static_cast<double>(width));
        if (const Baked* outline = baked(key)) {
            composite(*outline, static_cast<int>(box.x), static_cast<int>(box.y), color);
            return;
        }
    }
    const Precise precise(paint_, color);
    if (dashed) {  // as Chromium dashes a thin border: the middle line of it stroked, 3 on and 2 off, round the corners too
        const sk::Rect middle = toRect({box.x + width / 2, box.y + width / 2, box.w - width, box.h - width});
        // (the gap is stretched or closed so that a whole number of dashes goes round)
        const float bend = std::max(0.0f, radius - width / 2);
        const float length = 2 * (box.w - width + box.h - width) - (8 - 2 * 3.14159265f) * bend;
        const float fewer = std::floor(length / (5 * width)), less = length / fewer - 3 * width, more = length / (fewer + 1) - 3 * width;
        const float intervals[] = {3 * width, std::abs(less - 2 * width) < std::abs(more - 2 * width) ? less : more};
        void* dashes = sk::sk_path_effect_create_dash(intervals, 2, 0);
        sk::sk_rrect_set_rect_xy(rrect_, &middle, std::max(0.0f, radius - width / 2), std::max(0.0f, radius - width / 2));
        sk::sk_paint_set_style(paint_, 1 /* stroke */);
        sk::sk_paint_set_stroke_width(paint_, width);
        sk::sk_paint_set_stroke_cap(paint_, 0);
        sk::sk_paint_set_path_effect(paint_, dashes);
        sk::PathBuilder* builder = sk::sk_pathbuilder_new();  // (the dashes start where the outline does)
        sk::sk_pathbuilder_add_rrect_start(builder, rrect_, 0 /* clockwise */, 4);
        sk::Path* around = sk::sk_pathbuilder_detach_path(builder);
        sk::sk_pathbuilder_delete(builder);
        sk::sk_canvas_draw_path(canvas, around, paint_);
        sk::sk_path_delete(around);
        sk::sk_paint_set_path_effect(paint_, nullptr);
        sk::sk_paint_set_style(paint_, 0);
        sk::sk_path_effect_unref(dashes);
        return;
    }
    const float outerRadius = std::min({radius, box.w / 2, box.h / 2});
    const sk::Rect outer = toRect(box);
    const sk::Rect inner = toRect({box.x + width, box.y + width, box.w - 2 * width, box.h - 2 * width});
    sk::sk_rrect_set_rect_xy(rrect_, &outer, outerRadius, outerRadius);
    sk::sk_rrect_set_rect_xy(inner_, &inner, std::max(0.0f, outerRadius - width), std::max(0.0f, outerRadius - width));
    sk::sk_canvas_draw_drrect(canvas, rrect_, inner_, paint_);
}

// A CSS box-shadow: how much of a Gaussian around each pixel lies in the box moved down by `offsetY`. Worked out here in floats, as the
// graphics card does (Skia's own blur goes through an 8-bit mask, a level out here and there).
void Painter::shadow(const Box& box, float radius, float offsetY, float blur, Color color) {
    if (pixels_ == nullptr) {
        sk::MaskFilter* filter = sk::sk_maskfilter_new_blur(0, blur * 0.288675f + 0.5f);  // (Skia's sigma for a CSS blur radius)
        save();
        const sk::Rect r = toRect(box);
        sk::sk_rrect_set_rect_xy(rrect_, &r, radius, radius);
        sk::sk_canvas_clip_rrect_with_operation(canvas, rrect_, 0 /* everywhere but the box */, true);
        sk::sk_paint_set_maskfilter(paint_, filter);
        rect({box.x, box.y + offsetY, box.w, box.h}, color, radius);
        sk::sk_paint_set_maskfilter(paint_, nullptr);
        restore();
        sk::sk_maskfilter_unref(filter);
        return;
    }
    const float sigma = blur / 2;
    const float top = box.y + offsetY, reach = 3 * sigma;
    static std::unordered_map<std::string, std::vector<float>> made;  // one mask for each size of card
    char key[96];
    std::snprintf(key, sizeof key, "%g|%g|%g|%g|%g|%g|%d|%d", static_cast<double>(box.x), static_cast<double>(box.y), static_cast<double>(box.w), static_cast<double>(box.h), static_cast<double>(offsetY),
                  static_cast<double>(blur), width_, height_);
    const int left = std::max(0, static_cast<int>(box.x - reach)), right = std::min(width_, static_cast<int>(std::ceil(box.x + box.w + reach)));
    const int first = std::max(0, static_cast<int>(top - reach)), last = std::min(height_, static_cast<int>(std::ceil(top + box.h + reach)));
    if (right <= left || last <= first) return;
    const int w = right - left;
    std::vector<float>& mask = made[key];
    if (mask.empty()) {
        mask.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(last - first), 0.0f);
        const float scale = 1 / (sigma * 1.41421356f);
        std::vector<float> table(4097);  // erf from -4 to 4
        for (int i = 0; i <= 4096; ++i) table[static_cast<std::size_t>(i)] = std::erf(static_cast<float>(i - 2048) / 512.0f);
        const auto cumulative = [&](float d) {
            const float at = std::clamp(d * scale * 512.0f + 2048.0f, 0.0f, 4095.0f);
            const int i = static_cast<int>(at);
            return 0.5f * (table[static_cast<std::size_t>(i)] + (table[static_cast<std::size_t>(i) + 1] - table[static_cast<std::size_t>(i)]) * (at - static_cast<float>(i)));
        };
        for (int row = first; row < last; ++row) {
            const float py = static_cast<float>(row) + 0.5f;
            float* out = mask.data() + static_cast<std::size_t>(row - first) * static_cast<std::size_t>(w);
            // The columns the box itself covers on this row need nothing.
            const bool covered = py > box.y + radius && py < box.y + box.h - radius;
            const bool between = py > box.y && py < box.y + box.h;
            const int hiddenFrom = between ? std::max(0, static_cast<int>(std::ceil(box.x + (covered ? 0 : radius))) - left) : w;
            const int hiddenTo = between ? std::max(hiddenFrom, static_cast<int>(std::floor(box.x + box.w - (covered ? 0 : radius))) - left) : w;
            // Strips of the moved box, one pixel tall (half that in the round corners).
            for (float y = top; y < top + box.h;) {
                const float into = std::min(y - top, top + box.h - y);
                const float step = std::min(into < radius + 0.5f ? 0.5f : 1.0f, top + box.h - y);
                const float mid = y + step / 2;
                y += step;
                const float weight = cumulative(mid + step / 2 - py) - cumulative(mid - step / 2 - py);
                if (weight < 0.0002f) continue;
                const float depth = radius - std::min(mid - top, top + box.h - mid);
                const float inset = depth > 0 ? radius - std::sqrt(std::max(0.0f, radius * radius - depth * depth)) : 0.0f;
                for (int column = 0; column < w; ++column) {
                    if (column == hiddenFrom) column = hiddenTo;
                    if (column >= w) break;
                    const float px = static_cast<float>(left + column) + 0.5f;
                    out[column] += weight * (cumulative(box.x + box.w - inset - px) - cumulative(box.x + inset - px));
                }
            }
        }
    }
    const float alpha = static_cast<float>(color >> 24) / 255.0f;
    for (int row = std::max(first, static_cast<int>(clip_.y)); row < std::min(last, static_cast<int>(clip_.y + clip_.h)); ++row) {
        const float py = static_cast<float>(row) + 0.5f;
        for (int column = left; column < right; ++column) {
            const float px = static_cast<float>(column) + 0.5f;
            // Outside the box itself only: its rounded outline, softened over a pixel.
            const float dx = std::max({box.x + radius - px, px - (box.x + box.w - radius), 0.0f}), dy = std::max({box.y + radius - py, py - (box.y + box.h - radius), 0.0f});
            const bool within = px > box.x && px < box.x + box.w && py > box.y && py < box.y + box.h;
            const float outside = dx > 0 && dy > 0 ? std::clamp(std::sqrt(dx * dx + dy * dy) - radius + 0.5f, 0.0f, 1.0f) : within ? 0.0f : 1.0f;
            if (outside <= 0) continue;
            const float keep = 1 - alpha * mask[static_cast<std::size_t>(row - first) * static_cast<std::size_t>(w) + static_cast<std::size_t>(column - left)] * outside;
            std::uint8_t* out = pixels_ + (static_cast<std::size_t>(row) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(column)) * 4;
            for (int c = 0; c < 3; ++c) out[c] = static_cast<std::uint8_t>(static_cast<float>(out[c]) * keep + static_cast<float>((color >> (8 * c)) & 255) * (1 - keep) + 0.5f);
        }
    }
}

void Painter::outline(const Box& box, Color color, float width, float radius) { border(box, color, width, radius); }

void Painter::icon(const char* path, float x, float y, float size, Color color, bool filled, float degrees, float viewBox) {
    if (pixels_ != nullptr && degrees == 0) {
        char key[32];
        std::snprintf(key, sizeof key, "icon|%g|%d|", static_cast<double>(size), filled ? 1 : 0);
        if (const Baked* mask = baked(key + std::string(path))) {
            composite(*mask, static_cast<int>(std::round(x)), static_cast<int>(std::round(y)), color);
            return;
        }
    }
    static std::unordered_map<std::string, sk::Path*> paths;
    sk::Path*& parsed = paths[path];
    if (parsed == nullptr) {
        parsed = sk::sk_path_new();
        sk::sk_path_parse_svg_string(parsed, path);
    }
    save();
    sk::sk_canvas_translate(canvas, std::round(x), std::round(y));
    sk::sk_canvas_scale(canvas, size / viewBox, size / viewBox);
    if (degrees != 0) {
        sk::sk_canvas_translate(canvas, 12, 12);
        sk::sk_canvas_rotate_degrees(canvas, degrees);
        sk::sk_canvas_translate(canvas, -12, -12);
    }
    const Precise precise(paint_, color);
    if (!filled) {
        sk::sk_paint_set_style(paint_, 1 /* stroke */);
        sk::sk_paint_set_stroke_width(paint_, 2);
        sk::sk_paint_set_stroke_cap(paint_, 1 /* round */);
        sk::sk_paint_set_stroke_join(paint_, 1 /* round */);
    }
    sk::sk_canvas_draw_path(canvas, parsed, paint_);
    sk::sk_paint_set_style(paint_, 0);
    restore();
}

void Painter::image(const sk::Image* picture, const Box& box, float radius, bool pixelated, bool cover, bool grayscale, float alpha) {
    if (picture == nullptr) return;
    const float w = static_cast<float>(sk::sk_image_get_width(picture));
    const float h = static_cast<float>(sk::sk_image_get_height(picture));
    Box to = box;
    sk::Rect from{0, 0, w, h};
    const float scale = cover ? std::max(box.w / w, box.h / h) : std::min(box.w / w, box.h / h);
    if (cover) {  // the middle of the picture, as much of it as the box's shape takes
        const float cw = box.w / scale, ch = box.h / scale;
        from = {(w - cw) / 2, (h - ch) / 2, (w + cw) / 2, (h + ch) / 2};
    } else {
        to = {box.x + (box.w - w * scale) / 2, box.y + (box.h - h * scale) / 2, w * scale, h * scale};
    }
    // Rounded corners as the browser cuts them: the picture drawn square, then what was under each corner brought back by the recorded mask.
    const Baked* corner = nullptr;
    std::vector<std::uint8_t> under[4];
    int n = 0, cornerX[4]{}, cornerY[4]{};
    if (radius > 0 && pixels_ != nullptr && alpha == 1 && box.x == std::floor(box.x) && box.y == std::floor(box.y)) {
        char key[48];
        std::snprintf(key, sizeof key, "corner|%g|%g", static_cast<double>(radius), 0.0);
        corner = baked(key);
    }
    if (corner != nullptr) {
        n = corner->width;
        const int x = static_cast<int>(box.x), y = static_cast<int>(box.y), endX = static_cast<int>(box.x + box.w) - n, endY = static_cast<int>(box.y + box.h) - n;
        if (x < 0 || y < 0 || endX + n > width_ || endY + n > height_) {
            corner = nullptr;
        } else {
            for (int i = 0; i < 4; ++i) {
                cornerX[i] = (i & 1) != 0 ? endX : x, cornerY[i] = (i & 2) != 0 ? endY : y;
                for (int row = 0; row < n; ++row) {
                    const std::uint8_t* start = pixels_ + (static_cast<std::size_t>(cornerY[i] + row) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(cornerX[i])) * 4;
                    under[i].insert(under[i].end(), start, start + n * 4);
                }
            }
        }
    }
    save();
    if (radius > 0 && corner == nullptr) clip(box, radius);
    sk::Sampling sampling{0, false, 0, 0, pixelated ? 0 : 1, pixelated ? 0 : 1};
    sk::ColorFilter* gray = nullptr;
    if (grayscale) {
        const float m[20] = {0.2126f, 0.7152f, 0.0722f, 0, 0, 0.2126f, 0.7152f, 0.0722f, 0, 0, 0.2126f, 0.7152f, 0.0722f, 0, 0, 0, 0, 0, 1, 0};
        gray = sk::sk_colorfilter_new_color_matrix(m);
        sk::sk_paint_set_colorfilter(paint_, gray);
    }
    sk::sk_paint_set_color(paint_, static_cast<Color>(alpha * 255.0f + 0.5f) << 24);
    const sk::Rect destination = toRect(to);
    sk::sk_canvas_draw_image_rect(canvas, picture, &from, &destination, &sampling, paint_);
    if (gray != nullptr) {
        sk::sk_paint_set_colorfilter(paint_, nullptr);
        sk::sk_colorfilter_unref(gray);
    }
    restore();
    for (int i = 0; corner != nullptr && i < 4; ++i) {
        for (int row = 0; row < n; ++row) {
            for (int column = 0; column < n; ++column) {
                const int cx = cornerX[i] + column, cy = cornerY[i] + row;
                if (cx < clip_.x || cy < clip_.y || cx >= clip_.x + clip_.w || cy >= clip_.y + clip_.h) continue;
                const unsigned part = corner->pixels[((i & 2) != 0 ? n - 1 - row : row) * n + ((i & 1) != 0 ? n - 1 - column : column)];
                std::uint8_t* out = pixels_ + (static_cast<std::size_t>(cy) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(cx)) * 4;
                const std::uint8_t* was = under[i].data() + (static_cast<std::size_t>(row) * static_cast<std::size_t>(n) + static_cast<std::size_t>(column)) * 4;
                for (int c = 0; c < 3; ++c) out[c] = static_cast<std::uint8_t>((was[c] * (255 - part) + out[c] * part + 127) / 255);
            }
        }
    }
}

void Painter::text(const TextStyle& style, std::string_view content, float x, float baseline) {
    const Glyphs& glyphs = fonts.shape(style, content);
    if (glyphs.ids.empty()) return;
    const Face& f = fonts.face(style);
    sk::BlobBuilder* builder = sk::sk_textblob_builder_new();
    sk::RunBuffer run{};
    sk::sk_textblob_builder_alloc_run_pos(builder, f.font, static_cast<int>(glyphs.ids.size()), nullptr, &run);
    auto* ids = static_cast<std::uint16_t*>(run.glyphs);
    auto* positions = static_cast<sk::Point*>(run.pos);
    for (std::size_t i = 0; i < glyphs.ids.size(); ++i) {
        ids[i] = glyphs.ids[i];
        positions[i] = {glyphs.x[i], glyphs.y[i]};
    }
    sk::TextBlob* blob = sk::sk_textblob_builder_make(builder);
    if (!blendText(style, glyphs, x, std::round(baseline))) {
        const Precise precise(paint_, style.color, true);
        sk::sk_canvas_draw_text_blob(canvas, blob, x, std::round(baseline), paint_);
    }
    sk::sk_textblob_unref(blob);
    sk::sk_textblob_builder_delete(builder);
}

void Painter::target(void* pixels, int width, int height) {
    pixels_ = static_cast<std::uint8_t*>(pixels);
    width_ = width, height_ = height;
    clip_ = {0, 0, static_cast<float>(width), static_cast<float>(height)};
}

namespace {
// How much of each subpixel one letter covers, as Skia rasterises it for the graphics card.
struct GlyphMask {
    int left = 0, top = 0, width = 0, height = 0;  // from the letter's origin
    std::vector<std::uint8_t> coverage;            // blue, green, red for each pixel
};

// Skia keeps 5, 6 and 5 bits of coverage for red, green and blue; the browser's shader widens them to 8 and blends once. They are read back
// by drawing the letter on black or on white (whichever shows the colour better) and undoing Skia's own blend.
GlyphMask rasterise(sk::Paint* paint, sk::Font* font, std::uint16_t glyph, float size, float phase, Color color, bool grey) {
    GlyphMask mask;
    const int pad = static_cast<int>(std::ceil(size)) / 2 + 3;
    mask.width = static_cast<int>(std::ceil(size * 2)) + 2 * pad, mask.height = static_cast<int>(std::ceil(size * 2)) + 6;
    mask.left = -pad, mask.top = -static_cast<int>(std::ceil(size * 1.4f)) - 2;
    sk::BlobBuilder* builder = sk::sk_textblob_builder_new();
    sk::RunBuffer run{};
    sk::sk_textblob_builder_alloc_run_pos(builder, font, 1, nullptr, &run);
    *static_cast<std::uint16_t*>(run.glyphs) = glyph;
    *static_cast<sk::Point*>(run.pos) = {0, 0};
    sk::TextBlob* blob = sk::sk_textblob_builder_make(builder);
    sk::sk_textblob_builder_delete(builder);
    const std::size_t count = static_cast<std::size_t>(mask.width) * static_cast<std::size_t>(mask.height);
    mask.coverage.assign(count * 3, 0);
    const sk::ImageInfo info{nullptr, mask.width, mask.height, 6 /* BGRA */, 1 /* opaque */};
    std::vector<std::uint8_t> drawn(count * 4);
    for (const int ground : {0, 255}) {
        bool wanted = false;
        for (int c = 0; c < 3; ++c) wanted |= (static_cast<int>((color >> (8 * c)) & 255) >= 128) == (ground == 0);
        if (!wanted) continue;
        std::fill(drawn.begin(), drawn.end(), static_cast<std::uint8_t>(ground));
        sk::SurfaceProps* props = textProps(grey);
        sk::Surface* surface = sk::sk_surface_new_raster_direct(&info, drawn.data(), static_cast<std::size_t>(mask.width) * 4, nullptr, nullptr, props);
        sk::sk_surfaceprops_delete(props);
        if (surface == nullptr) break;
        {
            const Precise precise(paint, color, true);
            sk::sk_canvas_draw_text_blob(sk::sk_surface_get_canvas(surface), blob, static_cast<float>(-mask.left) + phase, static_cast<float>(-mask.top), paint);
        }
        sk::sk_surface_unref(surface);
        for (int c = 0; c < 3; ++c) {
            const int ink = static_cast<int>((color >> (8 * c)) & 255);
            if ((ink >= 128) != (ground == 0)) continue;
            // What Skia writes for each coverage it has; a value in between gets the nearest.
            std::uint8_t of[256];
            for (int v = 0; v < 256; ++v) of[v] = static_cast<std::uint8_t>(std::clamp(((v - ground) * 255 + (ink - ground) / 2) / (ink - ground), 0, 255));
            const int levels = grey ? 256 : c == 1 ? 64 : 32;
            for (int k = 0; k < levels; ++k) {
                const int m = grey ? k : c == 1 ? (k << 2 | k >> 4) : (k << 3 | k >> 2);
                of[(ground * (255 - m) + ink * m + 255) / 256] = static_cast<std::uint8_t>(m);
            }
            of[ground] = 0;
            for (std::size_t i = 0; i < count; ++i) mask.coverage[i * 3 + static_cast<std::size_t>(c)] = of[drawn[i * 4 + static_cast<std::size_t>(c)]];
        }
    }
    return mask;
}
}  // namespace

// ClearType as the graphics card blends it: each letter by itself, from its own coverage (Skia's blitters round twice, or drop a bit of
// the green).
bool Painter::blendText(const TextStyle& style, const Glyphs& glyphs, float x, float baseline) {
    if (pixels_ == nullptr) return false;
    // In a see-through group the browser smooths text in shades of grey: it cannot know what will show through.
    const bool grey = std::any_of(saved_.begin(), saved_.end(), [](const Saved& s) { return !s.under.empty(); });
    sk::Font* font = fonts.face(style).font;
    static std::map<std::tuple<sk::Font*, std::uint16_t, int, Color, bool>, GlyphMask> cache;
    if (cache.size() > 8000) cache.clear();
    for (std::size_t i = 0; i < glyphs.ids.size(); ++i) {
        const int quarters = static_cast<int>(std::floor((x + glyphs.x[i] + 0.125f) * 4));
        const int phase = quarters & 3, origin = (quarters - phase) / 4;
        const auto key = std::make_tuple(font, glyphs.ids[i], phase, style.color, grey);
        auto found = cache.find(key);
        if (found == cache.end()) found = cache.emplace(key, rasterise(paint_, font, glyphs.ids[i], style.size, static_cast<float>(phase) / 4, style.color, grey)).first;
        const GlyphMask& mask = found->second;
        const int left = origin + mask.left, top = static_cast<int>(std::round(baseline + glyphs.y[i])) + mask.top;
        const int fromX = std::max({left, static_cast<int>(std::ceil(clip_.x)), 0}), toX = std::min({left + mask.width, static_cast<int>(std::floor(clip_.x + clip_.w)), width_});
        const int fromY = std::max({top, static_cast<int>(std::ceil(clip_.y)), 0}), toY = std::min({top + mask.height, static_cast<int>(std::floor(clip_.y + clip_.h)), height_});
        for (int row = fromY; row < toY; ++row) {
            const std::uint8_t* m = mask.coverage.data() + (static_cast<std::size_t>(row - top) * static_cast<std::size_t>(mask.width) + static_cast<std::size_t>(fromX - left)) * 3;
            std::uint8_t* out = pixels_ + (static_cast<std::size_t>(row) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(fromX)) * 4;
            for (int column = fromX; column < toX; ++column, m += 3, out += 4) {
                for (int c = 0; c < 3; ++c) {
                    if (m[c] != 0) out[c] = static_cast<std::uint8_t>((out[c] * (255 - m[c]) + static_cast<int>((style.color >> (8 * c)) & 255) * m[c] + 127) / 255);
                }
            }
        }
    }
    return true;
}

void Painter::clip(const Box& box, float radius) {
    const sk::Rect r = toRect(box);
    const float right = std::min(clip_.x + clip_.w, box.x + box.w), bottom = std::min(clip_.y + clip_.h, box.y + box.h);
    clip_.x = std::max(clip_.x, box.x), clip_.y = std::max(clip_.y, box.y);
    clip_.w = std::max(0.0f, right - clip_.x), clip_.h = std::max(0.0f, bottom - clip_.y);
    if (radius <= 0) {
        sk::sk_canvas_clip_rect_with_operation(canvas, &r, 1 /* intersect */, true);
        return;
    }
    sk::sk_rrect_set_rect_xy(rrect_, &r, radius, radius);
    sk::sk_canvas_clip_rrect_with_operation(canvas, rrect_, 1, true);
}

const Baked* Painter::baked(const std::string& key) const {
    for (const Baked& b : kBaked) {
        if (key == b.key) return &b;
    }
    static std::set<std::string> noted;
    if (const char* list = std::getenv("FALCON_BAKE_LOG"); list != nullptr && noted.insert(key).second) std::ofstream(list, std::ios::app) << key << '\n';
    return nullptr;
}

// Lays stored pixels on the window: a mask in `color`, or a picture of its own.
void Painter::composite(const Baked& mask, int x, int y, Color color, bool flipX, bool flipY) {
    const int left = std::max({x, static_cast<int>(clip_.x), 0}), top = std::max({y, static_cast<int>(clip_.y), 0});
    const int right = std::min({x + mask.width, static_cast<int>(clip_.x + clip_.w), width_});
    const int bottom = std::min({y + mask.height, static_cast<int>(clip_.y + clip_.h), height_});
    const unsigned ink[3] = {color & 255, (color >> 8) & 255, (color >> 16) & 255}, alpha = color >> 24;
    for (int row = top; row < bottom; ++row) {
        const int from = flipY ? mask.height - 1 - (row - y) : row - y;
        std::uint8_t* out = pixels_ + (static_cast<std::size_t>(row) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(left)) * 4;
        for (int column = left; column < right; ++column, out += 4) {
            const int at = flipX ? mask.width - 1 - (column - x) : column - x;
            const std::uint8_t* p = mask.pixels + (static_cast<std::size_t>(from) * static_cast<std::size_t>(mask.width) + static_cast<std::size_t>(at)) * static_cast<std::size_t>(mask.channels);
            if (mask.channels == 4) {
                for (int c = 0; c < 3; ++c) out[c] = static_cast<std::uint8_t>(std::min(255u, p[c] + (out[c] * (255u - p[3]) + 127u) / 255u));
            } else if (p[0] != 0) {
                const unsigned cover = p[0] * alpha;
                for (int c = 0; c < 3; ++c) out[c] = static_cast<std::uint8_t>((out[c] * (65025u - cover) + ink[c] * cover + 32512u) / 65025u);
            }
        }
    }
}

// A rounded box (filled, or its border when `border` > 0): straight parts as rectangles, corners as the browser drew them.
bool Painter::bakedRound(const Box& box, Color color, float radius, float border) {
    if (pixels_ == nullptr || box.x != std::floor(box.x) || box.y != std::floor(box.y) || box.w != std::floor(box.w) || box.h != std::floor(box.h)) return false;
    const float r = std::min({radius, box.w / 2, box.h / 2});
    char key[48];
    std::snprintf(key, sizeof key, "corner|%g|%g", static_cast<double>(r), static_cast<double>(border));
    const Baked* corner = baked(key);
    if (corner == nullptr) return false;
    const float n = static_cast<float>(corner->width);
    if (box.w < 2 * n || box.h < 2 * n) return false;
    if (border > 0) {
        rect({box.x + n, box.y, box.w - 2 * n, border}, color);
        rect({box.x + n, box.y + box.h - border, box.w - 2 * n, border}, color);
        rect({box.x, box.y + n, border, box.h - 2 * n}, color);
        rect({box.x + box.w - border, box.y + n, border, box.h - 2 * n}, color);
    } else {
        rect({box.x + n, box.y, box.w - 2 * n, box.h}, color);
        rect({box.x, box.y + n, n, box.h - 2 * n}, color);
        rect({box.x + box.w - n, box.y + n, n, box.h - 2 * n}, color);
    }
    const int x = static_cast<int>(box.x), y = static_cast<int>(box.y), endX = static_cast<int>(box.x + box.w - n), endY = static_cast<int>(box.y + box.h - n);
    composite(*corner, x, y, color);
    composite(*corner, endX, y, color, true, false);
    composite(*corner, x, endY, color, false, true);
    composite(*corner, endX, endY, color, true, true);
    return true;
}

bool Painter::recorded(const char* what, const Box& box, float radius) {
    // All of what it sits on is one colour, read from its top left pixel.
    const int x = static_cast<int>(std::round(box.x)), y = static_cast<int>(std::round(box.y));
    if (pixels_ == nullptr || x < 0 || y < 0 || x >= width_ || y >= height_) return false;
    const std::uint8_t* under = pixels_ + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x)) * 4;
    char key[48];
    std::snprintf(key, sizeof key, "%s|%g|%g|%02x%02x%02x", what, static_cast<double>(box.w), static_cast<double>(radius), under[2], under[1], under[0]);
    const Baked* stored = baked(key);
    if (stored != nullptr) composite(*stored, x, y, 0xffffffff);
    return stored != nullptr;
}

void Painter::logo(const sk::Image* picture, const Box& box, float radius) {
    if (!recorded("logo", box, radius)) image(picture, box, radius, false, false);
}

void Painter::save() {
    saved_.push_back({clip_, 1, {}});
    sk::sk_canvas_save(canvas);
}

void Painter::layer(float alpha) {
    if (pixels_ != nullptr) {  // drawn straight on the window, and faded back towards what was under it when the group ends
        sk::sk_canvas_save(canvas);
        saved_.push_back({clip_, alpha, std::vector<std::uint8_t>(pixels_, pixels_ + static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4)});
        return;
    }
    sk::Paint* layerPaint = sk::sk_paint_new();
    sk::sk_paint_set_color(layerPaint, static_cast<Color>(alpha * 255.0f + 0.5f) << 24);
    sk::sk_canvas_save_layer(canvas, nullptr, layerPaint);
    sk::sk_paint_delete(layerPaint);
    saved_.push_back({clip_, 1, {}});
}

void Painter::restore() {
    if (!saved_.empty()) {
        clip_ = saved_.back().clip;
        if (const auto& under = saved_.back().under; !under.empty()) {
            const unsigned a = static_cast<unsigned>(saved_.back().alpha * 255.0f + 0.5f);
            const std::size_t line = static_cast<std::size_t>(width_) * 4;
            for (std::size_t i = 0; i < under.size(); ++i) {
                if (i % line == 0 && std::memcmp(pixels_ + i, under.data() + i, line) == 0) {  // (nothing was drawn on this row)
                    i += line - 1;
                    continue;
                }
                if (pixels_[i] != under[i]) pixels_[i] = static_cast<std::uint8_t>((under[i] * (255u - a) + pixels_[i] * a + 126u) / 255u);
            }
        }
        saved_.pop_back();
    }
    sk::sk_canvas_restore(canvas);
}

sk::Image* decodeImage(const std::string& bytes) {
    if (bytes.empty()) return nullptr;
    sk::Data* data = sk::sk_data_new_with_copy(bytes.data(), bytes.size());
    sk::Image* image = sk::sk_image_new_from_encoded(data);
    sk::sk_data_unref(data);
    return image;
}

std::string dataUriBytes(std::string_view uri) {
    const std::size_t comma = uri.find(',');
    if (uri.rfind("data:", 0) != 0 || comma == std::string_view::npos || uri.substr(0, comma).find(";base64") == std::string_view::npos) return {};
    std::string out;
    std::uint32_t bits = 0;
    int have = 0;
    for (const char c : uri.substr(comma + 1)) {
        int value = -1;
        if (c >= 'A' && c <= 'Z') value = c - 'A';
        else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
        else if (c >= '0' && c <= '9') value = c - '0' + 52;
        else if (c == '+') value = 62;
        else if (c == '/') value = 63;
        else continue;
        bits = (bits << 6) | static_cast<std::uint32_t>(value);
        have += 6;
        if (have >= 8) {
            have -= 8;
            out += static_cast<char>((bits >> have) & 0xff);
        }
    }
    return out;
}

}  // namespace launcher::ui
