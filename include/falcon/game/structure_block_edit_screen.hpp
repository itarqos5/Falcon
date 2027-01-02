#pragma once

#include "falcon/ui/screen.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/world/structure_block.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace falcon {

// What Done (or a SAVE / LOAD / DETECT button) asks for when the screen closes: the ServerboundSetStructureBlockPacket's UpdateType.
enum class StructureBlockAction : std::uint8_t { UpdateData, SaveArea, LoadArea, ScanArea };

// StructureBlockEditScreen: the settings of a structure block, opened by an operator's right click in creative (StructureBlockEntity.usedBy ->
// Player.openStructureBlock). The fields shown depend on the mode: SAVE has the name, the position, the size and the save / detect buttons; LOAD has
// the name, the position, the integrity and seed, and the rotation and mirror buttons; CORNER has only the name; DATA has only the custom data tag.
// Done (or Enter) hands the settings to `done` with UpdateData; the SAVE and LOAD buttons hand them with their action and close, as the game's screen does.
class StructureBlockEditScreen : public Screen {
public:
    using Done = std::function<void(const StructureBlockData& data, StructureBlockAction action)>;

    StructureBlockEditScreen(ScreenNavigator& navigator, const StructureBlockData& data, Done done);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;

protected:
    void init() override;

private:
    void finish(StructureBlockAction action);     // sends the settings and closes the screen
    void updateMode(StructureMode mode);          // StructureBlockEditScreen.updateMode: which fields and buttons this mode shows
    void updateDirectionButtons();                // the rotation button for the current rotation is the one that cannot be pressed
    [[nodiscard]] StructureBlockData collect() const;  // the fields as the packet takes them (sendToServer)

    StructureBlockData data_;  // the block's settings as the buttons change them (the game edits the block entity live)
    Done done_;

    // The text of every box, kept here so a resize (which rebuilds the widgets) does not lose what was typed.
    std::string name_, posX_, posY_, posZ_, sizeX_, sizeY_, sizeZ_, integrity_, seed_, metaData_;

    EditBox* nameEdit_ = nullptr;
    EditBox* posXEdit_ = nullptr;
    EditBox* posYEdit_ = nullptr;
    EditBox* posZEdit_ = nullptr;
    EditBox* sizeXEdit_ = nullptr;
    EditBox* sizeYEdit_ = nullptr;
    EditBox* sizeZEdit_ = nullptr;
    EditBox* integrityEdit_ = nullptr;
    EditBox* seedEdit_ = nullptr;
    EditBox* dataEdit_ = nullptr;
    Button* saveButton_ = nullptr;
    Button* loadButton_ = nullptr;
    Button* rot0Button_ = nullptr;
    Button* rot90Button_ = nullptr;
    Button* rot180Button_ = nullptr;
    Button* rot270Button_ = nullptr;
    Button* detectButton_ = nullptr;
    CycleButton* modeButton_ = nullptr;
    CycleButton* includeEntitiesButton_ = nullptr;
    CycleButton* strictButton_ = nullptr;
    CycleButton* mirrorButton_ = nullptr;
    CycleButton* toggleAirButton_ = nullptr;
    CycleButton* toggleBoundingBox_ = nullptr;
};

}  // namespace falcon
