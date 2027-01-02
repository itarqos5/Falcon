// The spectator's hotbar menu, as the session drives it: the number keys, the middle button, the wheel, and the hotbar and action line
// drawn in the item hotbar's place (Hud.extractHotbarAndDecorations: a spectator gets SpectatorGui.extractHotbar and extractAction).
#include "falcon/game/game_session.hpp"

#include "falcon/game/key_mappings.hpp"
#include "falcon/text/font.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <string>

namespace falcon {
namespace {

std::int64_t nowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ChatFormatting's colours 0..15 (black to white): TeamInfo.color is one of these indexes.
constexpr std::array<std::uint32_t, 16> kChatColours = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                                        0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};

// ARGB.colorFromFloat(alpha, r, g, b) for a grey level: each channel at `brightness`, the whole at `alpha`.
std::uint32_t greyArgb(float alpha, float brightness) {
    const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(v * 255.0f)), 0, 255)); };
    const std::uint32_t b = byte(brightness);
    return (byte(alpha) << 24) | (b << 16) | (b << 8) | b;
}

// ARGB.scaleRGB(rgb, factor): each channel times the factor, opaque.
std::uint32_t scaleRgb(std::uint32_t rgb, float factor) {
    const auto channel = [factor, rgb](std::uint32_t shift) {
        return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(static_cast<float>((rgb >> shift) & 0xFFu) * factor)), 0, 255));
    };
    return 0xFF000000u | (channel(16) << 16) | (channel(8) << 8) | channel(0);
}

}  // namespace

void GameSession::spectatorHotbarSlot(int slot) {
    SpectatorGui::Choice choice;
    spectatorGui_.onHotbarSelected(remote_.get(), slot, nowMillis(), choice);
    if (choice.teleportTo && remote_) remote_->sendTeleportToEntity(*choice.teleportTo);
}

void GameSession::spectatorHotbarAction() {
    SpectatorGui::Choice choice;
    spectatorGui_.onHotbarActionKeyPressed(remote_.get(), nowMillis(), choice);
    if (choice.teleportTo && remote_) remote_->sendTeleportToEntity(*choice.teleportTo);
}

// `step` is the hotbar's direction (+1 up, -1 down): the menu's selection moves the opposite way to the wheel's sign, as the hotbar's does.
void GameSession::spectatorScroll(int step) { spectatorGui_.onMouseScrolled(-step, nowMillis()); }

void GameSession::drawSpectatorHotbar(GuiGraphics& g, int guiWidth, int guiHeight) {
    const std::int64_t now = nowMillis();
    spectatorGui_.update(now);  // SpectatorGui.extractHotbar: the menu closes here once it has faded out
    if (!spectatorGui_.isMenuActive()) return;
    const float alpha = spectatorGui_.alpha(now);
    if (alpha <= 0.0f) return;

    const int center = guiWidth / 2;
    const int y = static_cast<int>(std::floor(static_cast<float>(guiHeight) - 22.0f * alpha));
    const std::uint32_t white = greyArgb(alpha, 1.0f);
    g.blitSprite("hud/hotbar", center - 91, y, 182, 22, white);
    const int selected = spectatorGui_.selectedSlot();
    if (selected >= 0) g.blitSprite("hud/hotbar_selection", center - 91 - 1 + selected * 20, y - 1, 24, 23, white);

    for (int slot = 0; slot < 9; ++slot) {
        const SpectatorGui::Item item = spectatorGui_.item(slot);
        if (item.kind == SpectatorGui::ItemKind::Empty) continue;
        const int x = center - 90 + slot * 20 + 2;
        const int iconY = y + 3;
        const float brightness = item.enabled ? 1.0f : 0.25f;  // SpectatorGui.extractSlot
        if (item.kind == SpectatorGui::ItemKind::Team && item.teamColor >= 0 && item.teamColor < 16) {
            // TeamSelectionItem.extractIcon: the team's colour behind the face, at the icon's brightness
            g.fill(x + 1, iconY + 1, x + 15, iconY + 15, scaleRgb(kChatColours[static_cast<std::size_t>(item.teamColor)], brightness));
        }
        if (!item.sprite.empty()) g.blitSprite(item.sprite, x, iconY, 16, 16, greyArgb(alpha, brightness));
        if (item.kind == SpectatorGui::ItemKind::Player || item.kind == SpectatorGui::ItemKind::Team) {
            // The face of the player (or of a team's member); the game draws it with the alpha only, not the brightness
            if (remote_) {
                if (const net::TabEntry* face = remote_->tabEntry(item.id); face != nullptr) drawFace(g, *face, x + 2, iconY + 2, 12);
            }
        }
        if (alpha > 0.0f && item.enabled) {  // the key that picks it, at the slot's right
            const std::string key = keyDisplayName(services_.options.keyBindings.key(keyMappingIndex("key.hotbar." + std::to_string(slot + 1))), services_.language);
            g.text(key, static_cast<float>(x + 19 - 2 - g.textWidth(key)), static_cast<float>(iconY + 6 + 3), white);
        }
    }

    // SpectatorGui.extractAction: the selected item's name, or the category's prompt when none is selected, above the bar.
    const SpectatorGui::Item chosen = spectatorGui_.selectedItem();
    const std::string action = chosen.kind == SpectatorGui::ItemKind::Empty ? services_.language.get(spectatorGui_.prompt())
                               : chosen.literal                               ? chosen.name
                                                                              : services_.language.get(chosen.name);
    const int width = g.textWidth(action);
    const int x = (guiWidth - width) / 2;
    const int textY = guiHeight - 35;
    const int background = static_cast<int>(static_cast<float>(services_.options.textBackgroundOpacity) * 255.0f);
    if (background > 0) {
        const auto boxAlpha = static_cast<std::uint32_t>(std::lround(static_cast<float>(background) * std::clamp(alpha, 0.0f, 1.0f)));
        g.fill(x - 2, textY - 2, x + width + 2, textY + Font::kLineHeight + 2, boxAlpha << 24);
    }
    g.text(action, static_cast<float>(x), static_cast<float>(textY), white);
}

}  // namespace falcon
