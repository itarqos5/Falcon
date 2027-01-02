#include "falcon/game/game_session.hpp"

#include "falcon/world/structure_block_files.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_place.hpp"
#include "falcon/worldgen/structure_template.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

// GameSession: structure blocks - the redstone that runs them and the SAVE that writes the box they mark.
//
// A structure block's settings live in StructureBlocks (structure_block.hpp), keyed by position. A block with no entry yet is the one its block state
// gives, as StructureBlockEntity's constructor reads its mode from the block state (a block just placed is LOAD).

namespace falcon {

namespace {

// StructureBlockEntity's constructor and its defaults: the mode comes from the block state's MODE, everything else is at the default.
StructureBlockData defaultStructureBlock(const BlockRegistry& registry, Block block) {
    StructureBlockData data;
    const std::string_view mode = registry.get(block, "mode");
    data.mode = mode.empty() ? StructureMode::Load : structureModeByName(mode);
    return data;
}

// The NBT a container keeps in a template (its block entity's saveWithoutMetadata): the Items with their Slot, and the loot table it has not rolled yet. Only
// the containers that hold plain items are written; a furnace or a brewing stand keeps more than a template can hold here.
std::optional<NbtTag> containerEntity(const BlockStorage& storage) {
    const StorageKind kind = storage.kind;
    if (kind != StorageKind::Chest && kind != StorageKind::Barrel && kind != StorageKind::Shulker && kind != StorageKind::Hopper && kind != StorageKind::Dispenser) {
        return std::nullopt;
    }
    NbtTag entity = NbtTag::compound();
    std::vector<NbtTag> items;
    for (int slot = 0; slot < storage.items.size(); ++slot) {
        const ItemStack& stack = storage.items.item(slot);
        if (stack.isEmpty()) continue;
        NbtTag item = stackToNbt(stack);
        item.put("Slot", NbtTag::ofInteger(NbtTag::Type::Byte, slot));
        items.push_back(std::move(item));
    }
    if (!items.empty()) entity.put("Items", NbtTag::ofList(std::move(items)));
    if (!storage.lootTable.empty() && !storage.lootRolled) {  // (ChestBlockEntity.saveAdditional: a chest that has not been opened keeps its table and seed)
        entity.put("LootTable", NbtTag::ofString(storage.lootTable.find(':') == std::string::npos ? "minecraft:" + storage.lootTable : storage.lootTable));
        entity.put("LootTableSeed", NbtTag::ofInteger(NbtTag::Type::Long, storage.lootSeed));
    }
    if (entity.fields.empty()) return std::nullopt;
    return entity;
}

// The entry at a position, made from the block's state the first time it is wanted.
StructureBlockData& entryAt(StructureBlocks& blocks, const BlockRegistry& registry, Block block, const StructureBlocks::Pos& pos) {
    if (StructureBlockData* found = blocks.find(pos)) return *found;
    blocks.set(pos, defaultStructureBlock(registry, block));
    return *blocks.find(pos);
}

}  // namespace

// StructureBlock.neighborChanged: a signal that arrives while the block is not powered is a rising edge, and runs its mode; one that goes clears
// the block's `powered` (StructureBlockEntity.setPowered), so the next rising edge runs it again.
void GameSession::structureBlockSignal(int x, int y, int z, bool signal) {
    if (remote_) return;
    const Block block = renderer_.level().block(x, y, z);
    if (!isBlockNamed(block, "structure_block")) return;
    StructureBlockData& data = entryAt(structureBlocks_, *registry_, block, {x, y, z});
    if (signal && !data.powered) {
        data.powered = true;
        runStructureBlock(x, y, z);
    } else if (!signal && data.powered) {
        data.powered = false;
    }
}

// StructureBlock.trigger: what the block does on a rising edge, by its mode. SAVE writes the box without a file (saveStructure(false)), CORNER forgets
// the template of its name (unloadStructure), and DATA does nothing.
void GameSession::runStructureBlock(int x, int y, int z) {
    const StructureBlockData* data = structureBlocks_.find({x, y, z});
    if (data == nullptr) return;
    switch (data->mode) {
        case StructureMode::Save: (void)saveStructureBlock(x, y, z, false); break;
        case StructureMode::Corner:
            if (!data->name.empty()) structureTemplates_.erase(data->name);
            break;
        case StructureMode::Load: (void)placeStructureBlock(x, y, z); break;
        case StructureMode::Data: break;
    }
}

// StructureBlockEntity.saveStructure: the box the block marks (its offset from the block, its size) is written into the template of its name, and with
// `toDisk` into its file too (StructureTemplateManager.save). Structure voids are never kept. False when there is no name, or the name has no file.
bool GameSession::saveStructureBlock(int x, int y, int z, bool toDisk) {
    const StructureBlockData* data = structureBlocks_.find({x, y, z});
    if (data == nullptr || data->name.empty()) return false;
    const std::optional<std::filesystem::path> file = structureFilePath(savePath_.parent_path(), data->name);
    if (!file) return false;
    const std::array<int, 3> origin = {x + data->offset[0], y + data->offset[1], z + data->offset[2]};
    Level& level = renderer_.level();
    // (a container in the box keeps its items and loot table in the template: StructureTemplate.fillFromWorld's block entities)
    const auto entityAt = [this](int bx, int by, int bz) -> std::optional<NbtTag> {
        const BlockStorage* storage = storages_.find({bx, by, bz});
        return storage == nullptr ? std::nullopt : containerEntity(*storage);
    };
    NbtTag tag = structureTemplateNbt(*registry_, [&level](int bx, int by, int bz) { return level.block(bx, by, bz); }, origin, data->size, data->author,
                                      {"structure_void"}, entityAt);
    if (toDisk && !writeStructureFile(*file, tag)) return false;
    structureTemplates_[data->name] = std::move(tag);
    return true;
}

// StructureBlockEntity.placeStructure: the template of the block's name is placed at its offset from the block, turned and mirrored as the block says. The
// template comes from memory first (a SAVE made this session), then the world's file for the name, then the game's own templates (StructureTemplateManager.get).
// The block takes the template's size (loadStructureInfo). As the game's placement does, a structure block inside a template is not placed, and nothing
// is written next to the blocks placed (no neighbour updates). False when there is no template, or it holds no blocks.
bool GameSession::placeStructureBlock(int x, int y, int z) {
    StructureBlockData* data = structureBlocks_.find({x, y, z});
    if (data == nullptr || data->name.empty()) return false;
    std::shared_ptr<const worldgen::StructureTemplate> templ;
    if (const auto memo = structureTemplates_.find(data->name); memo != structureTemplates_.end()) {
        if (auto parsed = worldgen::StructureTemplate::read(serializeNbt(memo->second))) templ = std::make_shared<const worldgen::StructureTemplate>(std::move(*parsed));
    }
    if (!templ) {
        if (const auto file = structureFilePath(savePath_.parent_path(), data->name); file) {
            std::ifstream in(*file, std::ios::binary);
            if (in) {
                const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (auto parsed = worldgen::StructureTemplate::read(bytes)) templ = std::make_shared<const worldgen::StructureTemplate>(std::move(*parsed));
            }
        }
    }
    if (!templ) templ = worldgen::templateLibrary(dataRoot_.string()).get(data->name);
    if (!templ) return false;
    data->size = templ->size;  // (loadStructureInfo: the block shows the template's size from now on)
    if (templ->blocks.empty()) return false;

    const std::array<int, 3> origin = {x + data->offset[0], y + data->offset[1], z + data->offset[2]};
    worldgen::TemplateProcessors processors;
    worldgen::PlacementTarget target;
    // StructurePlaceSettings: an integrity below one keeps a share of the blocks, drawn from the block's seed (0 means a random one, as createRandom).
    std::random_device device;
    worldgen::JavaRandom dice(data->seed != 0 ? data->seed : static_cast<std::int64_t>(device()));
    if (data->integrity < 1.0f) {
        worldgen::TemplateProcessors::Step rot;
        rot.kind = worldgen::TemplateProcessors::Step::Kind::BlockRot;
        rot.integrity = std::clamp(data->integrity, 0.0f, 1.0f);
        processors.steps.push_back(rot);
        target.nextFloat = [&dice] { return dice.nextFloat(); };
    }
    target.set = [this](int bx, int by, int bz, Block block) {
        if (isBlockNamed(block, "structure_block")) return;  // (BlockIgnoreProcessor.STRUCTURE_BLOCK is on by default)
        (void)writePlaced(bx, by, bz, block);
    };
    // A container's items and loot table come back with it (the block was just placed, so its kind is the one its name gives).
    target.setBlockEntity = [this](int bx, int by, int bz, const NbtTag& tag) {
        const StorageKind kind = storageKindOf(registry_->type(renderer_.level().block(bx, by, bz)).name);
        if (kind == StorageKind::None || kind == StorageKind::EnderChest) return;
        BlockStorage& storage = storages_.ensure({bx, by, bz}, kind);
        if (const NbtTag* items = tag.get("Items"); items != nullptr && items->type == NbtTag::Type::List) {
            for (const NbtTag& entry : items->items) {
                const auto slot = static_cast<int>(entry.getInt("Slot", -1));
                if (slot >= 0 && slot < storage.items.size()) storage.items.item(slot) = stackFromNbt(entry);
            }
        }
        const std::string table = tag.getString("LootTable");
        if (!table.empty() && !storage.lootRolled) {
            storage.lootTable = table.substr(table.find(':') == std::string::npos ? 0 : table.find(':') + 1);
            storage.lootSeed = tag.getInt("LootTableSeed", 0);
        }
    };
    renderer_.beginBatch();
    (void)worldgen::placeTemplate(*templ, processors, *registry_, nullptr, origin[0], origin[1], origin[2], data->rotation & 3, target, data->mirror);
    renderer_.endBatch();
    return true;
}

}  // namespace falcon
