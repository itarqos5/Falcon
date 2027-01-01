#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"

#include <string>

namespace falcon {

// SocialInteractionsScreen (P on a server): who is on it, and whose chat messages are hidden from this player. Falcon sends no chat
// reports and has no account block list, so there is no report button and the Blocked tab is empty.
class SocialScreen : public Screen {
public:
    SocialScreen(ScreenNavigator& navigator, ScreenServices& services);
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool mouseScrolled(double x, double y, double dy) override;
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }

protected:
    void init() override;

private:
    enum class Page { All, Hidden, Blocked };
    [[nodiscard]] int windowHeight() const;
    [[nodiscard]] int listEnd() const;

    ScreenServices& services_;
    Page page_ = Page::All;
    std::string search_;
    int scroll_ = 0;
    int rows_ = 0;  // how many were listed in the last frame
};

}  // namespace falcon
