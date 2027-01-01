#include "falcon/game/social_screen.hpp"

#include "falcon/game/game_session.hpp"

#include <algorithm>
#include <cctype>

namespace falcon {
namespace {
constexpr int kRowWidth = 220;  // ObjectSelectionList.getRowWidth
constexpr int kRowHeight = 36;
constexpr int kListTop = 88;
}  // namespace

SocialScreen::SocialScreen(ScreenNavigator& navigator, ScreenServices& services) : Screen(navigator), services_(services) {}

int SocialScreen::windowHeight() const { return std::max(52, height_ - 128 - 16); }
int SocialScreen::listEnd() const { return 80 + windowHeight() - 8; }

void SocialScreen::init() {
    const int left = (width_ - kRowWidth) / 2, third = kRowWidth / 3, margin = (width_ - 238) / 2;
    const auto tab = [this](Page page, const char* key, const Rect& rect) {
        addButton(text(key), rect, [this, page] {
            page_ = page;
            scroll_ = 0;
        });
    };
    tab(Page::All, "gui.socialInteractions.tab_all", {left, 45, third, 20});
    tab(Page::Hidden, "gui.socialInteractions.tab_hidden", {(left + left + kRowWidth - third) / 2 + 1, 45, third, 20});
    tab(Page::Blocked, "gui.socialInteractions.tab_blocked", {left + kRowWidth - third + 1, 45, third, 20});
    EditBox& box = addEditBox({margin + 28, 74, 200, 15}, text("gui.socialInteractions.search_hint"), 16);
    box.setText(search_);
    box.onChange = [this](const std::string& value) {
        search_ = value;
        scroll_ = 0;
    };
    setFocus(&box);
    addButton(text("gui.done"), {width_ / 2 - 100, height_ - 27, 200, 20}, [this] { onClose(); });
}

void SocialScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    const int margin = (width_ - 238) / 2, left = (width_ - kRowWidth) / 2;
    g.blitSprite("social_interactions/background", margin + 3, 64, 236, windowHeight() + 16);
    g.blitSprite("icon/search", margin + 13, 76, 12, 12);
    const std::string title = text("gui.socialInteractions.title");
    g.text(title, static_cast<float>((width_ - font().width(title)) / 2), 12.0f, kWhite);

    std::string wanted = search_;
    for (char& c : wanted) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    rows_ = 0;
    std::string tooltip;
    g.enableScissor(0, kListTop, width_, listEnd());
    if (services_.session != nullptr && page_ != Page::Blocked) {
        for (const auto& player : services_.session->onlinePlayers()) {
            std::string name = player.name;
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const bool hidden = services_.session->chatHidden(player.id);
            if ((page_ == Page::Hidden && !hidden) || name.find(wanted) == std::string::npos) continue;
            const int y = kListTop + 4 + rows_++ * kRowHeight - scroll_;
            const int x = left + 2, w = kRowWidth - 4, h = kRowHeight - 4;
            g.fill(x, y, x + w, y + h, hidden ? 0xFF303030u : 0xFF4A4A4Au);
            services_.session->drawFace(g, player, x + 4, y + (h - 24) / 2, 24);
            g.text(player.name, static_cast<float>(x + 32), static_cast<float>(y + (h - (hidden ? 18 : 9)) / 2), kWhite);
            if (hidden) g.text(text("gui.socialInteractions.status_hidden"), static_cast<float>(x + 32), static_cast<float>(y + (h - 18) / 2 + 12), 0xFF9F9F9Fu);
            if (services_.session->isSelf(player.id)) continue;
            const int bx = x + w - 48, by = y + (h - 20) / 2;
            const bool over = mouseX >= bx && mouseX < bx + 20 && mouseY >= std::max(by, kListTop) && mouseY < std::min(by + 20, listEnd());
            g.blitSprite(std::string("social_interactions/") + (hidden ? "unmute_button" : "mute_button") + (over ? "_highlighted" : ""), bx, by, 20, 20);
            if (over) tooltip = text(hidden ? "gui.socialInteractions.tooltip.show" : "gui.socialInteractions.tooltip.hide");
        }
    }
    g.disableScissor();
    if (rows_ == 0) {
        const char* key = !search_.empty() ? "gui.socialInteractions.search_empty"
                          : page_ == Page::Hidden ? "gui.socialInteractions.empty_hidden"
                          : page_ == Page::Blocked ? "gui.socialInteractions.empty_blocked"
                                                   : nullptr;
        if (key != nullptr) {
            const std::string empty = text(key);
            g.text(empty, static_cast<float>((width_ - font().width(empty)) / 2), static_cast<float>((72 + listEnd()) / 2), 0xFFAAAAAAu);
        }
    }
    if (!tooltip.empty()) g.setTooltip(tooltip, mouseX, mouseY, mouseX, mouseY, 1, 1);
    Screen::render(g, mouseX, mouseY, time);
}

bool SocialScreen::mouseClicked(double x, double y, int button) {
    if (button == 0 && services_.session != nullptr && page_ != Page::Blocked && y >= kListTop && y < listEnd()) {
        const int bx = (width_ - kRowWidth) / 2 + 2 + kRowWidth - 4 - 48;
        std::string wanted = search_;
        for (char& c : wanted) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        int row = 0;
        for (const auto& player : services_.session->onlinePlayers()) {
            std::string name = player.name;
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const bool hidden = services_.session->chatHidden(player.id);
            if ((page_ == Page::Hidden && !hidden) || name.find(wanted) == std::string::npos) continue;
            const int by = kListTop + 4 + row++ * kRowHeight - scroll_ + (kRowHeight - 4 - 20) / 2;
            if (x >= bx && x < bx + 20 && y >= by && y < by + 20 && !services_.session->isSelf(player.id)) {
                services_.session->setChatHidden(player.id, !hidden);
                navigator_.playButtonClick();
                return true;
            }
        }
    }
    return Screen::mouseClicked(x, y, button);
}

bool SocialScreen::mouseScrolled(double, double, double dy) {
    const int most = std::max(0, rows_ * kRowHeight + 8 - (listEnd() - kListTop));
    scroll_ = std::clamp(scroll_ - static_cast<int>(dy * kRowHeight / 2), 0, most);
    return true;
}

}  // namespace falcon
