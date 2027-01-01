#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"

#include <cstdint>

namespace falcon {

// A screen a Falcon mod asked for (screen_open): its title, its buttons and inventory slots, and whatever it draws. It always says whose it
// is, so that a mod's screen is not taken for one of Falcon's own.
class WasmModScreen : public Screen {
public:
    WasmModScreen(ScreenNavigator& navigator, ScreenServices& services) : Screen(navigator), services_(services) {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    void onClose() override;
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }

protected:
    void init() override;

private:
    ScreenServices& services_;
    std::uint32_t built_ = 0;  // the revision the widgets were made for
};

}  // namespace falcon
