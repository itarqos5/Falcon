#include "falcon/ui/confirm_screen.hpp"

#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/text/text_layout.hpp"

#include <algorithm>

namespace falcon {
namespace {

constexpr int kMaxRows = 15;

}  // namespace

ConfirmScreen::ConfirmScreen(ScreenNavigator& navigator, std::string title, std::string message, std::string yesLabel,
                             std::string noLabel, std::function<void(bool)> callback)
    : Screen(navigator),
      title_(std::move(title)),
      message_(std::move(message)),
      yesLabel_(std::move(yesLabel)),
      noLabel_(std::move(noLabel)),
      callback_(std::move(callback)) {}

void ConfirmScreen::answer(bool yes) {
    navigator_.pop();
    if (callback_) callback_(yes);
}

void ConfirmScreen::init() {
    using namespace metrics;
    lines_ = wrapText(font(), message_, std::max(1, width_ - 50));
    if (lines_.size() > kMaxRows) lines_.resize(kMaxRows);

    int messageWidth = 0;
    for (const std::string& line : lines_) messageWidth = std::max(messageWidth, font().width(line));
    const int titleWidth = font().width(title_);
    const int rowWidth = 2 * kButtonWidth + kButtonGap;  // 304
    const int lines = static_cast<int>(lines_.size());

    // One centred column: title, message, then the buttons row with 16 px of padding on top.
    const int layoutWidth = std::max({rowWidth, titleWidth, messageWidth});
    const int layoutHeight = 9 + 8 + 9 * lines + 8 + (16 + kButtonHeight);
    const int lx = layout::centeredX(width_, layoutWidth);
    const int ly = layout::centeredY(height_, layoutHeight);
    titleX_ = lx + (layoutWidth - titleWidth) / 2;
    titleY_ = ly;
    messageX_ = lx + (layoutWidth - messageWidth) / 2;
    messageY_ = ly + 17;

    const int rowY = ly + 17 + 9 * lines + 8 + 16;
    if (middle_) {
        const auto row = layout::centeredRow(layoutWidth, rowY, {100, 100, 100}, kButtonGap);
        addButton(yesLabel_, {lx + row[0].x, row[0].y, row[0].width, row[0].height}, [this] { answer(true); });
        addButton(middleLabel_, {lx + row[1].x, row[1].y, row[1].width, row[1].height}, [this] {
            middle_();
            answer(false);
        });
        addButton(noLabel_, {lx + row[2].x, row[2].y, row[2].width, row[2].height}, [this] { answer(false); });
    } else {
        const auto row = layout::centeredRow(layoutWidth, rowY, {kButtonWidth, kButtonWidth}, kButtonGap);
        addButton(yesLabel_, {lx + row[0].x, row[0].y, row[0].width, row[0].height}, [this] { answer(true); });
        addButton(noLabel_, {lx + row[1].x, row[1].y, row[1].width, row[1].height}, [this] { answer(false); });
    }
}

std::unique_ptr<Screen> confirmLinkScreen(ScreenNavigator& navigator, const std::string& url) {
    UiContext& ui = navigator.ui();
    auto screen = std::make_unique<ConfirmScreen>(navigator, ui.text("chat.link.confirmTrusted"), url, ui.text("chat.link.open"), ui.text("gui.cancel"),
                                                  [url](bool open) {
                                                      if (open) openWebAddress(url);
                                                  });
    screen->setMiddle(ui.text("chat.copy"), [url] { setClipboardText(url); });
    return screen;
}

// ConfirmLinkScreen.confirmMessage(showWarning): "Are you sure you want to open the following website?", the address, then the warning
// (the game draws the warning in red; this screen has one colour).
std::unique_ptr<Screen> chatLinkScreen(ScreenNavigator& navigator, const std::string& url) {
    UiContext& ui = navigator.ui();
    auto screen = std::make_unique<ConfirmScreen>(navigator, ui.text("chat.link.confirm"), url + " " + ui.text("chat.link.warning"),
                                                  ui.text("chat.link.open"), ui.text("gui.cancel"), [url](bool open) {
                                                      if (open) openWebAddress(url);
                                                  });
    screen->setMiddle(ui.text("chat.copy"), [url] { setClipboardText(url); });
    return screen;
}

void ConfirmScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    graphics.text(title_, static_cast<float>(titleX_), static_cast<float>(titleY_), kWhite);
    // The message lines are centred on the block, like the game's MultiLineTextWidget.
    int blockWidth = 0;
    for (const std::string& line : lines_) blockWidth = std::max(blockWidth, font().width(line));
    int y = messageY_;
    for (const std::string& line : lines_) {
        const int x = messageX_ + (blockWidth - font().width(line)) / 2;
        graphics.text(line, static_cast<float>(x), static_cast<float>(y), kWhite);
        y += 9;
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
