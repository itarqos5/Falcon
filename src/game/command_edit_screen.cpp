#include "falcon/game/command_edit_screen.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/util/text_util.hpp"

#include <cstddef>
#include <cstdint>

namespace falcon {
namespace {

constexpr std::size_t kMaxChars = 32500;  // the command block's limit on its command (BaseCommandBlock, 32500 characters)
constexpr int kFieldWidth = 300;  // AbstractCommandBlockEditScreen's command box: 300 wide, 20 high, at (width / 2 - 150, 50)
constexpr int kFieldTop = 50;
constexpr std::uint32_t kLabelGray = 0xFFA0A0A0u;  // the label's colour (-6250336)

}  // namespace

CommandEditScreen::CommandEditScreen(ScreenNavigator& navigator, ScreenServices& services) : Screen(navigator), services_(services) {
    if (services_.session != nullptr) {
        for (const char32_t c : decodeUtf8(services_.session->commandEditText())) command_.push_back(c);
    }
    selection_.collapseTo(command_.size());
}

void CommandEditScreen::init() {
    // AbstractCommandBlockEditScreen.init: Done and Cancel sit at height / 4 + 132 (height / 4 + 120 + 12).
    addButton(text("gui.done"), {width_ / 2 - 154, height_ / 4 + 132, 150, 20}, [this] { done(); });
    addButton(text("gui.cancel"), {width_ / 2 + 4, height_ / 4 + 132, 150, 20}, [this] { onClose(); });
}

void CommandEditScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    if (services_.session == nullptr || !services_.session->commandEditValid()) {  // the cart is gone, or the player walked off
        onClose();
        return;
    }
    seconds_ += time.deltaTicks * 0.05;
    graphics.fill(0, 0, width_, height_, 0x80000000u);
    const std::string title = text("advMode.setCommand");
    graphics.text(title, static_cast<float>(width_ / 2 - graphics.textWidth(title) / 2), 20.0f, kWhite);
    // AbstractCommandBlockEditScreen.extractRenderState: the "Console Command" label in gray, 1 to the right of the box's left edge.
    const std::string label = text("advMode.command");
    graphics.text(label, static_cast<float>(width_ / 2 - 149), 40.0f, kLabelGray);

    // The box is 20 high with its text 6 pixels down (EditBox), on a dark backing.
    const int left = width_ / 2 - kFieldWidth / 2, top = kFieldTop, textY = top + 6;
    graphics.fill(left - 4, top - 4, left + kFieldWidth + 4, top + 24, 0xC0000000u);
    const std::string line = encodeUtf8(command_);
    graphics.text(line, static_cast<float>(left), static_cast<float>(textY), kWhite);
    if (selection_.any()) {
        const int from = graphics.textWidth(encodeUtf8(command_.substr(0, selection_.begin())));
        const int to = graphics.textWidth(encodeUtf8(command_.substr(0, selection_.end())));
        graphics.fill(left + from, textY - 1, left + to, textY + 9, 0x803060FFu);
    }
    if (static_cast<int>(seconds_ / 0.3) % 2 == 0) {
        const int at = graphics.textWidth(encodeUtf8(command_.substr(0, selection_.cursor)));
        graphics.fill(left + at, textY - 1, left + at + 1, textY + 9, kWhite);
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

bool CommandEditScreen::keyPressed(int key, int mods) {
    std::u32string edited = command_;
    TextSelection selection = selection_;
    bool changed = false;
    if (editKey(edited, selection, kMaxChars, key, mods, changed)) {
        if (!changed || edited.size() <= kMaxChars) {
            command_ = edited;
            selection_ = selection;
        }
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void CommandEditScreen::charTyped(unsigned int codePoint) {
    std::u32string edited = command_;
    TextSelection selection = selection_;
    insertText(edited, selection, kMaxChars, std::u32string(1, static_cast<char32_t>(codePoint)));
    command_ = edited;
    selection_ = selection;
}

// Done: the cart takes what is typed when the screen closes.
void CommandEditScreen::done() {
    save_ = true;
    onClose();
}

void CommandEditScreen::onClose() {
    if (save_ && services_.session != nullptr) services_.session->finishCommandEdit(encodeUtf8(command_));
    save_ = false;  // (does nothing a second time)
    navigator_.pop();
}

}  // namespace falcon
