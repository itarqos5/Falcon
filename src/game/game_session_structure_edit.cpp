#include "falcon/game/game_session.hpp"

#include "falcon/game/structure_block_edit_screen.hpp"

#include <algorithm>

// GameSession: the structure block's settings screen. The screen asks for the block's settings (openStructureBlockEditor) and hands back what was
// typed and chosen (finishStructureBlockEdit), which is the ServerboundSetStructureBlockPacket the game's server applies.

namespace falcon {

void GameSession::openStructureBlockEditor(const std::array<int, 3>& pos) {
    structureEditPos_ = pos;
    structureEditRequested_ = true;
}

StructureBlockData GameSession::structureEditData() const {
    if (const StructureBlockData* found = structureBlocks_.find(structureEditPos_)) return *found;
    // StructureBlockEntity's constructor: the mode comes from the block state's MODE, everything else is at the default.
    StructureBlockData data;
    const Block block = renderer_.level().block(structureEditPos_[0], structureEditPos_[1], structureEditPos_[2]);
    data.mode = structureModeByName(registry_->get(block, "mode"));
    return data;
}

void GameSession::finishStructureBlockEdit(const std::array<int, 3>& pos, const StructureBlockData& data, StructureBlockAction action) {
    if (remote_) return;
    StructureBlockData next = data;
    // What the block saw of redstone is not the screen's to change.
    if (const StructureBlockData* current = structureBlocks_.find(pos)) next.powered = current->powered;
    // StructureBlockEntity.setStructurePos and setStructureSize keep the offset and size within the game's limits.
    for (int& axis : next.offset) axis = std::clamp(axis, -StructureBlockData::kMaxOffset, StructureBlockData::kMaxOffset);
    for (int& axis : next.size) axis = std::clamp(axis, 0, StructureBlockData::kMaxSize);
    structureBlocks_.set(pos, next);

    switch (action) {
        case StructureBlockAction::UpdateData:
            break;
        case StructureBlockAction::SaveArea:  // StructureBlockEntity.saveStructure(true): the box goes into the file
            saveStructureBlock(pos[0], pos[1], pos[2], true);
            break;
        case StructureBlockAction::LoadArea:  // StructureBlockEntity.placeStructure
            placeStructureBlock(pos[0], pos[1], pos[2]);
            break;
        case StructureBlockAction::ScanArea:  // StructureBlockEntity.detectSize is not ported: the settings are kept, the size is not scanned
            break;
    }
}

}  // namespace falcon
