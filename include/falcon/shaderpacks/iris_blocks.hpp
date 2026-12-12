#pragma once

#include "falcon/shaderpacks/shader_packs.hpp"
#include "falcon/world/block_registry.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// The mc_Entity id a pack gives each block in its shaders/block.properties
// ("block.10009=minecraft:oak_leaves minecraft:birch_leaves"): the number packs test to wave
// leaves, to know which blocks are water, glass or a material of their own. One id per block;
// 0 for a block the pack names no id for.
struct IrisBlockIds {
    std::string packName;  // (the pack the entries came from, for the log)
    // The pack's entries by name, as it wrote them, before the game's blocks are known.
    std::vector<std::pair<std::string, std::uint16_t>> named;
    // Index: a block index of the registry. The id of the block in that slot, 0 for none.
    std::vector<std::uint16_t> byBlock;
    bool resolved = false;  // (byBlock is filled: the names have been looked up in the registry)
    // The pack's `entity.<id>=minecraft:zombie` lines: the number an entity program reads as
    // entityId. Entities are named, not indexed, so this needs no lookup in the game's registry.
    std::vector<std::pair<std::string, int>> entities;

    [[nodiscard]] std::uint16_t of(Block block) const;
    // The pack's id for an entity type ("zombie"), or -1 when it names none (which is what a
    // program is given then: Iris's own -1 for "no id").
    [[nodiscard]] int entityOf(const std::string& type) const;
};

// Reads the pack's shaders/block.properties (a pack without one gives an empty table, so every
// block is 0). Names may be written with or without "minecraft:", a state may carry properties
// ("[axis=y]"), which are ignored (the id is the block's, not the state's), and an entry may be
// wrapped onto the next line with a trailing '\', as BSL writes its longer ones.
[[nodiscard]] std::shared_ptr<const IrisBlockIds> readIrisBlockIds(const ShaderPacks& packs, const ShaderPackInfo& pack);

// The table the mesher reads while it builds chunks (null: no pack, every block is 0). Installed
// when a pack is loaded and with null when it is turned off.
void installIrisBlockIds(std::shared_ptr<const IrisBlockIds> ids);
[[nodiscard]] std::shared_ptr<const IrisBlockIds> currentIrisBlockIds();

// Looks the pack's names up in the registry that is installed now, once (the pack is read before the
// game's blocks are: call this when they are there, on the thread that then builds chunks).
void resolveInstalledIrisBlockIds();

}  // namespace falcon
