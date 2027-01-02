#include "falcon/game/sign_edit_screen.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/util/text_util.hpp"

#include <cmath>

namespace falcon {
namespace {

constexpr int kKeyEnter = 257;
constexpr int kKeyDown = 264;
constexpr int kKeyUp = 265;
constexpr int kKeypadEnter = 335;
constexpr std::size_t kMaxChars = 384;  // ServerboundSignUpdatePacket's limit on a line
constexpr int kScale = 2;               // the typed text is shown at twice the menu's size

}  // namespace

SignEditScreen::SignEditScreen(ScreenNavigator& navigator, ScreenServices& services) : Screen(navigator), services_(services) {
    const auto lines = services_.session->signEditLines();
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        for (const char32_t c : decodeUtf8(lines[i])) lines_[i].push_back(c);
    }
    maxWidth_ = services_.session->signEditMaxWidth();
    lineHeight_ = services_.session->signEditLineHeight();
    selection_.collapseTo(lines_[0].size());
}

void SignEditScreen::init() {
    addButton(text("gui.done"), {width_ / 2 - 100, height_ / 4 + 144, 200, 20}, [this] { onClose(); });
}

bool SignEditScreen::fits(const std::u32string& line) const { return font().width(encodeUtf8(line)) <= maxWidth_; }

void SignEditScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    if (services_.session == nullptr || !services_.session->signEditValid()) {  // the sign is gone, or the player is
        onClose();
        return;
    }
    seconds_ += time.deltaTicks * 0.05;
    graphics.fill(0, 0, width_, height_, 0x80000000u);
    const std::string title = text("sign.edit");
    graphics.text(title, static_cast<float>(width_ / 2 - graphics.textWidth(title) / 2), 40.0f, kWhite);

    const float top = static_cast<float>(height_ / 4 + 40);
    const int half = maxWidth_ * kScale / 2 + 8;
    graphics.fill(width_ / 2 - half, static_cast<int>(top) - 8, width_ / 2 + half, static_cast<int>(top) + 4 * lineHeight_ * kScale + 6, 0xC0000000u);
    graphics.pushPose();
    graphics.pose().translate(static_cast<float>(width_) / 2.0f, top);
    graphics.pose().scale(static_cast<float>(kScale), static_cast<float>(kScale));
    for (int i = 0; i < 4; ++i) {
        const std::string line = encodeUtf8(lines_[static_cast<std::size_t>(i)]);
        const float x = -static_cast<float>(graphics.textWidth(line)) / 2.0f;
        const float y = static_cast<float>(i * lineHeight_);  // the pitch is SignBlockEntity.getTextLineHeight (9 on a hanging sign)
        graphics.text(line, x, y, kWhite);
        if (i != line_) continue;
        if (selection_.any()) {
            const int from = graphics.textWidth(encodeUtf8(lines_[static_cast<std::size_t>(i)].substr(0, selection_.begin())));
            const int to = graphics.textWidth(encodeUtf8(lines_[static_cast<std::size_t>(i)].substr(0, selection_.end())));
            graphics.fill(static_cast<int>(x) + from, static_cast<int>(y) - 1, static_cast<int>(x) + to, static_cast<int>(y) + 9, 0x803060FFu);
        }
        if (static_cast<int>(seconds_ / 0.3) % 2 == 0) {
            const int at = graphics.textWidth(encodeUtf8(lines_[static_cast<std::size_t>(i)].substr(0, selection_.cursor)));
            graphics.fill(static_cast<int>(x) + at, static_cast<int>(y) - 1, static_cast<int>(x) + at + 1, static_cast<int>(y) + 9, kWhite);
        }
    }
    graphics.popPose();
    Screen::render(graphics, mouseX, mouseY, time);
}

bool SignEditScreen::keyPressed(int key, int mods) {
    if (key == kKeyUp || key == kKeyDown || key == kKeyEnter || key == kKeypadEnter) {
        line_ = (line_ + (key == kKeyUp ? 3 : 1)) % 4;
        selection_.collapseTo(lines_[static_cast<std::size_t>(line_)].size());
        return true;
    }
    std::u32string& current = lines_[static_cast<std::size_t>(line_)];
    std::u32string edited = current;
    TextSelection selection = selection_;
    bool changed = false;
    if (editKey(edited, selection, kMaxChars, key, mods, changed)) {
        if (!changed || fits(edited)) {
            current = edited;
            selection_ = selection;
        }
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void SignEditScreen::charTyped(unsigned int codePoint) {
    std::u32string& current = lines_[static_cast<std::size_t>(line_)];
    std::u32string edited = current;
    TextSelection selection = selection_;
    insertText(edited, selection, kMaxChars, std::u32string(1, static_cast<char32_t>(codePoint)));
    if (!fits(edited)) return;
    current = edited;
    selection_ = selection;
}

void SignEditScreen::onClose() {
    if (services_.session != nullptr) {
        std::array<std::string, 4> lines;
        for (std::size_t i = 0; i < lines.size(); ++i) lines[i] = encodeUtf8(lines_[i]);
        services_.session->finishSignEdit(lines);  // (does nothing a second time)
    }
    navigator_.pop();
}

}  // namespace falcon
