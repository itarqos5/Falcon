#pragma once

#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>
#include <vector>

namespace falcon {

// A modal question: a title, a wrapped message and a Yes / No pair of 150x20 buttons, all centred
// on the application's backdrop. Escape counts as No. The screen closes itself (pop) before
// `callback` runs, so the callback may open another screen.
//
//     navigator_.push(std::make_unique<ConfirmScreen>(
//         navigator_, text("question.title"), text("question.message"), text("gui.yes"), text("gui.no"),
//         [this](bool yes) { if (yes) doIt(); }));
class ConfirmScreen : public Screen {
public:
    ConfirmScreen(ScreenNavigator& navigator, std::string title, std::string message, std::string yesLabel,
                  std::string noLabel, std::function<void(bool yes)> callback);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    void onClose() override { answer(false); }
    // A third button between the two (ConfirmLinkScreen's Copy to Clipboard): it does its work and then answers no.
    void setMiddle(std::string label, std::function<void()> action) {
        middleLabel_ = std::move(label);
        middle_ = std::move(action);
    }

protected:
    void init() override;

private:
    void answer(bool yes);

    std::string title_;
    std::string message_;
    std::string yesLabel_;
    std::string noLabel_;
    std::function<void(bool)> callback_;
    std::vector<std::string> lines_;
    std::string middleLabel_;
    std::function<void()> middle_;
    int messageX_ = 0;
    int messageY_ = 0;
    int titleX_ = 0;
    int titleY_ = 0;
};

// ConfirmLinkScreen.confirmLinkNow for an address the game itself names: open it in the browser, copy it, or neither.
[[nodiscard]] std::unique_ptr<Screen> confirmLinkScreen(ScreenNavigator& navigator, const std::string& url);

// ConfirmLinkScreen with its warning (showWarning): the question a link in chat or a dialog asks before it opens, when the Prompt on Links option is on.
[[nodiscard]] std::unique_ptr<Screen> chatLinkScreen(ScreenNavigator& navigator, const std::string& url);

}  // namespace falcon
