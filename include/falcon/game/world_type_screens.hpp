#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/ui/scroll_list.hpp"

#include <functional>
#include <string>
#include <vector>

namespace falcon {

// Create New World > World > Customize for a Superflat world (CreateFlatWorldScreen): the layers, the top one first, Remove
// Layer and Presets. `settings` is the preset text (FlatSettings); Done writes it, Cancel leaves it.
class FlatWorldScreen : public Screen {
public:
    FlatWorldScreen(ScreenNavigator& navigator, ScreenServices& services, std::string& settings);
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    void fill();

    ScreenServices& services_;
    std::string& result_;
    std::string settings_;  // as it is being edited (the Presets screen writes here)
    ScrollList* list_ = nullptr;
    Button* remove_ = nullptr;
};

// CreateFlatWorldScreen > Presets (PresetFlatWorldScreen): the preset text, which can be edited, and the game's own presets.
class FlatPresetsScreen : public Screen {
public:
    FlatPresetsScreen(ScreenNavigator& navigator, ScreenServices& services, std::string& settings);
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    ScreenServices& services_;
    std::string& result_;
    std::string text_;
    EditBox* edit_ = nullptr;
};

// Create New World > World > Customize for a Single Biome world (CreateBuffetWorldScreen): the biomes, with a search box.
class BuffetWorldScreen : public Screen {
public:
    BuffetWorldScreen(ScreenNavigator& navigator, ScreenServices& services, std::string& biome);
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    void fill();

    ScreenServices& services_;
    std::string& result_;
    std::string selected_;
    std::string filter_;
    std::vector<std::string> shown_;  // the biome ids of the list's rows
    ScrollList* list_ = nullptr;
};

}  // namespace falcon
