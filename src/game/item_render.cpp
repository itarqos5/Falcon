#include "falcon/game/item_render.hpp"

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/texture_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace falcon {

namespace {

// ItemStack.hasFoil: enchanted, a glint override (enchanted books, golden apples), or a compass bound to a lodestone.
bool hasFoil(const ItemStack& stack) {
    return !stack.enchantments.empty() || stack.type().glint || stack.components.find("lodestone_tracker") != std::string::npos;
}

// RenderTypes.GLINT with setupGlintTexturing(8): the glint picture slid across the item's own pixels. An item shows about an eighth of the picture each way
// (its sprite's share of the item atlas, times 8), turned 10 degrees and moved along by two cycles of 110 and 30 seconds.
void drawGlint(GuiGraphics& g, ItemIcons& icons, const ItemIcons::Slot& icon, int x, int y) {
    const Texture2D& glint = g.textures().get("misc/enchanted_glint_item.png");
    static const auto start = std::chrono::steady_clock::now();
    const long long elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    const long long millis = static_cast<long long>(static_cast<double>(elapsed) * icons.glintSpeed() * 8.0);
    const float offsetU = static_cast<float>(millis % 110000LL) / 110000.0f, offsetV = static_cast<float>(millis % 30000LL) / 30000.0f;
    const float cosine = std::cos(0.17453292f), sine = std::sin(0.17453292f);
    const auto level = static_cast<std::uint32_t>(std::clamp(icons.glintStrength(), 0.0, 1.0) * 255.0);
    const std::uint32_t argb = 0xFF000000u | (level << 16) | (level << 8) | level;  // GlintAlpha, on the colour
    const float size = static_cast<float>(icons.iconPixels());
    g.setGlintBlend(true);
    glint.bind(0);  // (it slides round, so it has to repeat)
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
    for (const ItemIcons::Span& span : icons.opaqueSpans(icon.cell)) {
        const float left = static_cast<float>(span.x0) / size, right = static_cast<float>(span.x1) / size;
        const float top = static_cast<float>(span.y) / size, bottom = static_cast<float>(span.y + 1) / size;
        const float corners[4][2] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
        float uv[4][2];
        for (int i = 0; i < 4; ++i) {
            const float a = corners[i][0] * 0.125f, b = corners[i][1] * 0.125f;
            uv[i][0] = cosine * a - sine * b - offsetU;
            uv[i][1] = sine * a + cosine * b + offsetV;
        }
        g.quadCorners(glint, static_cast<float>(x) + left * 16.0f, static_cast<float>(y) + top * 16.0f, static_cast<float>(x) + right * 16.0f,
                      static_cast<float>(y) + bottom * 16.0f, uv, argb);
    }
    g.setGlintBlend(false);
}

}  // namespace

void drawItem(GuiGraphics& g, ItemIcons& icons, const ItemStack& stack, int x, int y) {
    if (stack.isEmpty()) return;
    icons.setScale(g.guiScale());  // keep the atlas at 1:1 with the screen before taking an icon from it
    const ItemIcons::Slot icon = icons.slot(stack);
    const int px = icons.iconPixels();
    g.blit(icons.texture(), x, y, icon.u, icon.v, 16, 16, px, px, icons.texture().width(), icons.texture().height());
    if (hasFoil(stack)) drawGlint(g, icons, icon, x, y);
}

void drawItemDecorations(GuiGraphics& g, const ItemStack& stack, int x, int y, const std::string* countText, std::uint32_t countArgb, bool countShadow) {
    if (stack.isEmpty()) return;
    if (stack.isDamaged()) {
        const int left = x + 2;
        const int top = y + 13;
        g.fill(left, top, left + 13, top + 2, 0xFF000000u);
        g.fill(left, top, left + stack.barWidth(), top + 1, 0xFF000000u | stack.barColor());
    }
    if (stack.count != 1 || countText != nullptr) {
        const std::string text = countText != nullptr ? *countText : std::to_string(stack.count);
        g.text(text, static_cast<float>(x + 19 - 2 - g.textWidth(text)), static_cast<float>(y + 6 + 3), countArgb, countShadow);
    }
}

void drawItemStack(GuiGraphics& g, ItemIcons& icons, const ItemStack& stack, int x, int y, const std::string* countText, std::uint32_t countArgb,
                   bool countShadow) {
    drawItem(g, icons, stack, x, y);
    drawItemDecorations(g, stack, x, y, countText, countArgb, countShadow);
}

}  // namespace falcon
