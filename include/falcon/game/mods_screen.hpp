#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/jvm/mod_runtime.hpp"
#include "falcon/mods/mod_info.hpp"
#include "falcon/mods/optimization_mods.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/ui/scroll_list.hpp"
#include "falcon/ui/screen.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// Where everything on the Mods screen sits for a GUI-scaled window size: Mod Menu's own layout (its ModsScreen.init, read from the 26.3 build): two panes, the left a little under half the
// width, with the title and the search box above a list of mods, the right with the selected mod's icon, name, version and authors, the Website and Issues buttons, and its description below;
// Open Mods Folder and Done along the bottom.
struct ModsLayout {
    int paneWidth = 0;   // width / 2 - 8
    int rightPaneX = 0;  // width - paneWidth
    int titleX = 0, titleY = 8;
    Rect search;         // the search box (20 high, 22 from the top, centred over the list)
    Rect sections;       // the row of the two sections (Falcon's own mods, and the VM's behind a dropdown)
    Rect list;           // the mods: from 48 down to 36 above the bottom
    int headerX = 0;     // the icon's left edge on the right pane; its text starts 36 further
    int headerY = 48;
    Rect website, issues;  // the two buttons under the header (84 from the top)
    Rect descriptions;     // from 108 down to the bottom of the list
    Rect folder, done;     // 150 x 20, 28 above the bottom, either side of the middle
};

[[nodiscard]] ModsLayout computeModsLayout(int width, int height);

// "Mods": the mods in Falcon's mods folder (the one the launcher's Mods tab installs into). Two sections, chosen in a row above the list:
//   * "WASM Mods (Falcon Mods)": the .wasm mods. These really run - inside an interpreter that can reach nothing but the host functions of Falcon's own mod API
//     (mods/wasm/, docs/mods/) - and each can be switched on or off and reloaded from here. What they add and what they are allowed to do is on the right.
//   * "Java Mods (JVM Mods)", behind a dropdown: the Fabric/Quilt/Forge jars, which Falcon reads and runs only its start-up code of (see mods/mod_info.hpp); they are
//     listed with what they say about themselves, and an optimization mod is marked as not compatible (mods/optimization_mods.hpp).
class ModsScreen : public Screen {
public:
    ModsScreen(ScreenNavigator& navigator, ScreenServices& services);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

    struct Listed {
        ModInfo info;
        OptimizationVerdict verdict;  // not compatible, and why
    };
    [[nodiscard]] const std::vector<Listed>& mods() const { return mods_; }
    // The mod's icon as a texture (made on first use); the "unknown pack" picture when it has none.
    [[nodiscard]] const Texture2D& iconTexture(std::size_t index, GuiGraphics& graphics);
    [[nodiscard]] const Texture2D& wasmIconTexture(std::size_t index, GuiGraphics& graphics);
    [[nodiscard]] ScreenServices& services() { return services_; }

    // The small boxes after a mod's name ("Client", "Not compatible" ...): the text and its two colours.
    struct Badge {
        std::string text;
        std::uint32_t outline, fill;
    };
    [[nodiscard]] static std::vector<Badge> badgesOf(const Listed& mod);
    // The lines under "Details" on the right: what is not shown elsewhere (empty values left out). Public for the tests.
    [[nodiscard]] static std::vector<std::pair<std::string, std::string>> details(const ModInfo& info);
    // Whether a mod matches the search text (already lower case): its name, id, description, authors and loader.
    [[nodiscard]] static bool matches(const ModInfo& info, const std::string& lowerCaseText);

protected:
    void init() override;

private:
    // The two kinds of mods the screen holds: Falcon's own .wasm mods (the ones that really run, sandboxed) and the JVM mods the launcher installs, which are only
    // listed and read. The second kind is behind a dropdown, since it is not what the screen is for any more.
    enum class Section { Wasm, Java };
    void setSection(Section section);
    void updateSectionButtons();
    void populate();
    void populateWasm();
    void showDetails();
    void showWasmDetails();
    void renderWasm(GuiGraphics& graphics);
    void refreshWasm();  // (reads the host's list again after enable/disable/reload)
    void reloadModResources();  // (a mod's own resource pack comes and goes with it: the store is read again and the packs reloaded)
    [[nodiscard]] const jvm::ModReport* reportOf(std::size_t index);

    ScreenServices& services_;
    std::vector<Listed> mods_;
    std::vector<std::unique_ptr<Texture2D>> icons_;  // by mod; made when first drawn
    std::vector<std::unique_ptr<Texture2D>> wasmIcons_;  // the same for Falcon's own mods
    std::vector<std::optional<jvm::ModReport>> reports_;  // by mod: what the VM found in its start-up code (made when the mod is first selected)
    std::vector<wasm::ModEntry> wasmMods_;  // Falcon's own mods, as the host last reported them
    ModsLayout layout_;
    ScrollList* list_ = nullptr;
    ScrollList* descriptions_ = nullptr;
    Button* website_ = nullptr;
    Button* issues_ = nullptr;
    Button* enable_ = nullptr;   // (a Falcon mod: switch it on or off now)
    Button* reload_ = nullptr;   // (a Falcon mod: load it again, after a new build of it)
    Button* sectionWasm_ = nullptr;
    Button* sectionJava_ = nullptr;
    Button* sectionMore_ = nullptr;  // the dropdown itself: "Java Mods (JVM Mods) ▾"
    Section section_ = Section::Wasm;
    bool javaOpen_ = false;  // whether the JVM section has been opened from the dropdown
    std::vector<std::size_t> shown_;       // the mods that match the search, in the list's order
    std::vector<std::size_t> wasmShown_;   // the same for Falcon's own mods
    std::string filter_;                   // the search text, lower case
    int selected_ = -1;                    // a mod (an index into mods_), or -1
    int wasmSelected_ = -1;                // an index into wasmMods_, or -1
};

}  // namespace falcon
