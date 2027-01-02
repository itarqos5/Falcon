#include "falcon/game/dialog_screen.hpp"

#include "falcon/game/chat_screen.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/ui/context.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace falcon {

namespace {

constexpr int kHeader = 33, kFooter = 33, kGap = 10, kButtonGap = 2;

// A number as the game writes it into a command: whole when it is whole.
std::string numberText(float value) {
    char text[32];
    if (value == std::floor(value) && std::fabs(value) < 1e9f) std::snprintf(text, sizeof text, "%d", static_cast<int>(value));
    else std::snprintf(text, sizeof text, "%.7g", static_cast<double>(value));
    return text;
}

std::string formatted(std::string format, const std::string& first, const std::string& second) {
    for (const std::string* value : {&first, &second}) {
        const std::size_t at = format.find("%s");
        if (at == std::string::npos) break;
        format.replace(at, 2, *value);
    }
    return format;
}

}  // namespace

DialogScreen::DialogScreen(ScreenNavigator& navigator, ScreenServices& services, std::shared_ptr<const Dialog> dialog, std::uint32_t generation)
    : Screen(navigator), services_(services), dialog_(std::move(dialog)), inputs_(dialog_->inputs), generation_(generation) {}

void DialogScreen::init() {
    lines_.clear();
    icons_.clear();
    column_.clear();
    int y = 0;
    const auto text = [&](const std::string& words, int width, int centre) {
        for (const std::string& line : wrapText(font(), words, width)) {
            lines_.push_back({line, centre - font().width(line) / 2, y});
            y += 9;
        }
    };
    const int middle = width_ / 2;
    for (const DialogBodyElement& element : dialog_->body) {
        if (!element.item.empty()) {
            const int textWidth = element.text.empty() ? 0 : std::min(font().width(element.text), 200) + 2;
            icons_.push_back({element.item, element.count, middle - (16 + textWidth) / 2, y});
            if (!element.text.empty()) lines_.push_back({element.text, middle - (16 + textWidth) / 2 + 18, y + 4});
            y += 16 + kGap;
        } else {
            text(element.text, element.width, middle);
            y += kGap;
        }
    }
    for (std::size_t i = 0; i < inputs_.size(); ++i) {
        DialogInput& input = inputs_[i];
        const int width = std::min(input.width, width_ - 8), left = middle - width / 2;
        Widget* widget = nullptr;
        switch (input.kind) {
            case DialogInput::Kind::Text: {
                if (input.labelVisible && !input.label.empty()) {
                    text(input.label, width, middle);
                    y += 4;
                }
                EditBox& box = addEditBox({left, 0, width, 20}, "", static_cast<std::size_t>(input.maxLength));
                box.setText(input.initial);
                box.onChange = [this, i](const std::string& now) { inputs_[i].initial = now; };
                widget = &box;
                break;
            }
            case DialogInput::Kind::Boolean: {
                const int labelWidth = font().width(input.label);
                widget = &addCheckbox(input.label, middle - (CheckboxWidget::kBoxSize + CheckboxWidget::kLabelGap + labelWidth) / 2, 0, input.on,
                                      [this, i](bool on) { inputs_[i].on = on; });
                break;
            }
            case DialogInput::Kind::Option: {
                auto& cycle = addWidget<CycleButton>(
                    left, 0, width, 20, static_cast<int>(input.options.size()), input.chosen,
                    [this, i](int index) {
                        const DialogInput& in = inputs_[i];
                        const std::string& shown = in.options[static_cast<std::size_t>(index)].second;
                        return in.labelVisible && !in.label.empty() ? in.label + ": " + shown : shown;
                    },
                    [this] { return navigator_.isShiftDown(); });
                cycle.onChange = [this, i](int index) { inputs_[i].chosen = index; };
                widget = &cycle;
                break;
            }
            case DialogInput::Kind::Number: {
                const float span = input.end - input.start;
                const auto at = [this, i](double position) {
                    const DialogInput& in = inputs_[i];
                    float value = in.start + static_cast<float>(position) * (in.end - in.start);
                    if (in.step > 0.0f) value = in.start + std::round((value - in.start) / in.step) * in.step;
                    return std::clamp(value, std::min(in.start, in.end), std::max(in.start, in.end));
                };
                widget = &addSlider({left, 0, width, 20}, span == 0.0f ? 0.0 : static_cast<double>((input.value - input.start) / span),
                                    [this, i, at](double position) { return formatted(inputs_[i].format, inputs_[i].label, numberText(at(position))); },
                                    [this, i, at](double position) { inputs_[i].value = at(position); });
                break;
            }
        }
        column_.emplace_back(widget, y);
        y += widget->height + kGap;
    }
    // The buttons, `columns` to a row, each row centred.
    for (std::size_t i = 0; i < dialog_->buttons.size();) {
        const std::size_t count = std::min<std::size_t>(static_cast<std::size_t>(dialog_->columns), dialog_->buttons.size() - i);
        int row = static_cast<int>(count - 1) * kButtonGap;
        for (std::size_t k = 0; k < count; ++k) row += dialog_->buttons[i + k].width;
        int x = middle - row / 2;
        for (std::size_t k = 0; k < count; ++k, ++i) {
            const DialogButton& button = dialog_->buttons[i];
            Button& widget = addButton(button.label, {x, 0, button.width, 20}, [this, &button] { press(button); });
            widget.tooltip = button.tooltip;
            column_.emplace_back(&widget, y);
            x += button.width + kButtonGap;
        }
        y += 20 + kButtonGap;
    }
    contentHeight_ = y;
    top_ = kHeader;
    bottom_ = height_ - (dialog_->footer.empty() ? 5 : kFooter);

    int total = static_cast<int>(dialog_->footer.size() > 0 ? dialog_->footer.size() - 1 : 0) * 8;
    for (const DialogButton& button : dialog_->footer) total += button.width;
    int x = middle - total / 2;
    for (const DialogButton& button : dialog_->footer) {
        Button& widget = addButton(button.label, {x, height_ - 27, button.width, 20}, [this, &button] { press(button); });
        widget.tooltip = button.tooltip;
        x += button.width + 8;
    }
    place();
}

void DialogScreen::place() {
    scroll_ = std::clamp(scroll_, 0.0, static_cast<double>(std::max(0, contentHeight_ - (bottom_ - top_))));
    for (const auto& [widget, at] : column_) {
        widget->y = top_ + at - static_cast<int>(scroll_);
        widget->visible = widget->y + widget->height > top_ && widget->y < bottom_;
    }
}

void DialogScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    // /dialog clear, or another dialog taking this one's place
    if (services_.session == nullptr || services_.session->dialogGeneration() != generation_) {
        navigator_.pop();
        return;
    }
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    graphics.text(dialog_->title, static_cast<float>(width_ / 2 - font().width(dialog_->title) / 2), 12.0f, 0xFFFFFFFFu);
    graphics.enableScissor(0, top_, width_, bottom_);
    const int shift = top_ - static_cast<int>(scroll_);
    for (const Line& line : lines_) graphics.text(line.text, static_cast<float>(line.x), static_cast<float>(line.y + shift), 0xFFFFFFFFu);
    for (const Icon& icon : icons_) {
        if (const std::optional<Item> item = itemRegistry().find(icon.item)) {
            drawItemStack(graphics, services_.session->itemIcons(), ItemStack(*item, icon.count), icon.x, icon.y + shift);
        }
    }
    for (const auto& [widget, at] : column_) widget->render(graphics, mouseX, mouseY);
    graphics.disableScissor();
    for (const auto& widget : widgets_) {
        if (std::none_of(column_.begin(), column_.end(), [&](const auto& entry) { return entry.first == widget.get(); })) widget->render(graphics, mouseX, mouseY);
    }
    if (const int view = bottom_ - top_; contentHeight_ > view) {  // the scroller, beside the widest of the column
        const int x = std::min(width_ / 2 + 160, width_ - 8), size = std::clamp(view * view / contentHeight_, 32, view);
        graphics.blitSprite("widget/scroller_background", x, top_, 6, view);
        graphics.blitSprite("widget/scroller", x, top_ + static_cast<int>(scroll_) * (view - size) / (contentHeight_ - view), 6, size);
    }
    graphics.renderTooltip();
}

bool DialogScreen::mouseScrolled(double x, double y, double dy) {
    if (Screen::mouseScrolled(x, y, dy)) return true;
    scroll_ -= dy * 16.0;
    place();
    return true;
}

// What is scrolled out of the column cannot be clicked.
bool DialogScreen::mouseClicked(double x, double y, int button) {
    const bool outside = y < top_ || y >= bottom_;
    for (const auto& [widget, at] : column_) widget->visible = widget->visible && !outside;
    const bool clicked = Screen::mouseClicked(x, y, button);
    place();
    return clicked;
}

// $(key) takes what the input of that key holds, escaped as it would be inside a quoted string (CommandTemplate).
std::string DialogScreen::filled(const std::string& command) const {
    std::string out;
    for (std::size_t i = 0; i < command.size();) {
        const std::size_t close = command.compare(i, 2, "$(") == 0 ? command.find(')', i) : std::string::npos;
        if (close == std::string::npos) {
            out += command[i++];
            continue;
        }
        const std::string key = command.substr(i + 2, close - i - 2);
        for (const DialogInput& input : inputs_) {
            if (input.key != key) continue;
            std::string value;
            if (input.kind == DialogInput::Kind::Text) value = input.initial;
            else if (input.kind == DialogInput::Kind::Boolean) value = input.on ? input.onTrue : input.onFalse;
            else if (input.kind == DialogInput::Kind::Option) value = input.options[static_cast<std::size_t>(input.chosen)].first;
            else value = numberText(input.value);
            for (const char c : value) {
                if (c == '\\' || c == '"' || c == '\'') out += '\\';
                out += c;
            }
        }
        i = close + 1;
    }
    return out;
}

void DialogScreen::press(const DialogButton& button) {
    const DialogAction action = button.action;
    std::string value = action.isTemplate ? filled(action.value) : action.value;
    if (dialog_->after != Dialog::After::None) navigator_.pop();  // (there is no server to wait for)
    if (services_.session == nullptr) return;
    switch (action.kind) {
        case DialogAction::Kind::RunCommand:
            if (!value.empty() && value[0] == '/') value.erase(0, 1);
            services_.session->runDialogCommand(value);
            break;
        case DialogAction::Kind::SuggestCommand:
            navigator_.push(std::make_unique<ChatScreen>(navigator_, services_, value));
            break;
        case DialogAction::Kind::Copy: setClipboardText(value); break;
        case DialogAction::Kind::OpenUrl:
            // The same link rules as a link in chat (Screen.clickUrlAction): Chat Links, then Prompt on Links.
            if (!services_.options.chatLinks) break;
            if (services_.options.chatLinksPrompt) navigator_.push(chatLinkScreen(navigator_, value));
            else openWebAddress(value);
            break;
        case DialogAction::Kind::ShowDialog: services_.session->showDialog(value); break;
        case DialogAction::Kind::None: break;
    }
}

void DialogScreen::onClose() {
    const DialogButton escape = dialog_->escape;
    if (dialog_->after == Dialog::After::None) navigator_.pop();  // (press leaves it open)
    press(escape);
}

}  // namespace falcon
