#pragma once

#include "falcon/game/debug_entries.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/ui/scroll_list.hpp"

namespace falcon {

// F3 + F6, DebugOptionsScreen: every F3 entry and when it shows (a click on a row steps it), and the two profiles.
class DebugOptionsScreen : public Screen {
public:
    DebugOptionsScreen(ScreenNavigator& navigator, ScreenServices& services, DebugEntries& entries)
        : Screen(navigator), services_(services), entries_(entries) {}
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

private:
    void init() override;
    void fill();
    ScreenServices& services_;
    DebugEntries& entries_;
    ScrollList* list_ = nullptr;
};

// F3 + Esc: the world stops and nothing covers it (PauseScreen with no menu).
class DebugPauseScreen : public Screen {
public:
    explicit DebugPauseScreen(ScreenNavigator& navigator) : Screen(navigator) {}
    void render(GuiGraphics&, int, int, const FrameTime&) override {}

private:
    void init() override {}
};

}  // namespace falcon
