#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/ui/text_edit.hpp"

#include <array>
#include <string>

namespace falcon {

// AbstractSignEditScreen: four lines typed on one face of a sign over the running world. Up and Down (and Enter) move between the lines; Done, or leaving
// by any other way, writes what is there.
class SignEditScreen : public Screen {
public:
    SignEditScreen(ScreenNavigator& navigator, ScreenServices& services);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    void onClose() override;
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }
    [[nodiscard]] bool wantsAllKeys() const override { return true; }
    [[nodiscard]] bool wantsKeyboard() const override { return true; }

protected:
    void init() override;

private:
    [[nodiscard]] bool fits(const std::u32string& line) const;

    ScreenServices& services_;
    std::array<std::u32string, 4> lines_;
    TextSelection selection_;
    int line_ = 0;
    int maxWidth_ = 90;
    int lineHeight_ = 10;  // SignBlockEntity.getTextLineHeight: 10 for a standing or wall sign, 9 for a hanging one
    double seconds_ = 0.0;
};

}  // namespace falcon
