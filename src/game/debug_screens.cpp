#include "falcon/game/debug_screens.hpp"

#include "falcon/ui/gui_graphics.hpp"

#include <memory>

namespace falcon {
namespace {

class EntryRow : public ScrollList::Entry {
public:
    EntryRow(std::string name, std::string state, std::uint32_t color) : Entry(18), name_(std::move(name)), state_(std::move(state)), color_(color) {}
    void render(GuiGraphics& graphics, const Rect& r, int, int, const ScrollList::RowState&) override {
        const float y = static_cast<float>(r.y + (r.height - 8) / 2);
        graphics.text(name_, static_cast<float>(r.x + 4), y, 0xFFFFFFFFu);
        graphics.text(state_, static_cast<float>(r.x + r.width - 4 - graphics.textWidth(state_)), y, color_);
    }

private:
    std::string name_, state_;
    std::uint32_t color_;
};

}  // namespace

void DebugOptionsScreen::init() {
    const Language& lang = services_.language;
    list_ = &addWidget<ScrollList>(0, 45, width_, height_ - 45 - 33, 18, 300, ScrollList::ScrollbarPlacement::RightOfRow, false, true);
    list_->onSelectionChanged = [this](int index) {
        if (index < 0 || index >= static_cast<int>(DebugEntries::ids().size())) return;
        const std::string& id = DebugEntries::ids()[static_cast<std::size_t>(index)];
        const DebugStatus status = entries_.status(id);
        entries_.set(id, status == DebugStatus::Never ? DebugStatus::InOverlay : status == DebugStatus::InOverlay ? DebugStatus::Always : DebugStatus::Never);
        entries_.save();
        list_->setSelectedIndex(-1);
        fill();
    };
    const int left = width_ / 2 - 154, top = height_ - 27;
    const auto profile = [this](bool performance) {
        entries_.applyProfile(performance);
        entries_.save();
        fill();
    };
    addButton(lang.get("debug.options.profile.default"), {left, top, 100, 20}, [profile] { profile(false); });
    addButton(lang.get("debug.options.profile.performance"), {left + 104, top, 100, 20}, [profile] { profile(true); });
    addButton(lang.get("gui.done"), {left + 208, top, 100, 20}, [this] { onClose(); });
    fill();
}

void DebugOptionsScreen::fill() {
    const Language& lang = services_.language;
    const double scroll = list_->scrollAmount();
    list_->clearEntries();
    list_->setSelectedIndex(-1);
    for (const std::string& id : DebugEntries::ids()) {
        const DebugStatus status = entries_.status(id);
        if (status == DebugStatus::Never) {
            list_->addEntry<EntryRow>(id, "OFF", 0xFFA0A0A0u);
        } else {
            list_->addEntry<EntryRow>(id, lang.get(status == DebugStatus::Always ? "debug.entry.always" : "debug.entry.overlay"),
                                      status == DebugStatus::Always ? 0xFF55FF55u : 0xFFFFFF55u);
        }
    }
    list_->setScrollAmount(scroll);
}

void DebugOptionsScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    const std::string title = services_.language.get("debug.options.title");
    graphics.text(title, static_cast<float>((width_ - graphics.textWidth(title)) / 2), 8.0f, 0xFFFFFFFFu);
    const std::string warning = services_.language.get("debug.options.warning");
    graphics.text(warning, static_cast<float>((width_ - graphics.textWidth(warning)) / 2), 24.0f, 0xFFFF5555u);
    Screen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
