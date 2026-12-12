#pragma once

// The game's own village layout: a jigsaw structure assembled out of the vanilla structure templates under
// data/minecraft/structure/**, joined through their jigsaw blocks the way the game's JigsawPlacement does. A piece is a
// template rotated into place; its free jigsaw connectors are filled from the template pool each connector names, until the
// structure's depth runs out or nothing fits any more. The pieces are the game's files, so a village built here is the
// village the game builds (the same pool draws, the same rotations, the same processors), not an imitation of it.
//
// What is ported: template pools (weighted single and list elements), processor lists (rule -> random block match, and
// block_rot integrity), connector matching by name/target, rotation (positions and the block states that depend on it),
// the bounding-box and max-distance checks, and the removal of the jigsaw blocks themselves (a template's jigsaw blocks
// are not placed; their final state is, as the game does with its jigsaw_replacement processor).
// What is not: terrain_matching projection (such a piece is placed rigidly for now, so streets may sit a step off on a
// slope), the beardifier / terrain_adaptation of villages, and the processors the other structures use (block_age,
// gravity, protected_blocks, ...): those are skipped with a note in the log rather than silently ignored.

#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/structure_template.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace falcon::worldgen {

struct JigsawSpec {
    std::string startPool;             // "minecraft:village/plains/town_centers"
    int size = 6;                      // the structure's depth
    int maxDistanceFromCenter = 80;    // blocks
    bool expansionHack = false;        // (villages: pieces one level down hang a block lower)
    std::string projectStartToHeightmap;  // "WORLD_SURFACE_WG" or empty
};

struct PlacedStructureBlock {
    int x = 0, y = 0, z = 0;  // world coordinates
    Block state = Block::Air;
};

struct JigsawResult {
    std::vector<PlacedStructureBlock> blocks;
    int pieces = 0;
    int connectorsLeft = 0;  // connectors no piece could be fitted into
    bool started = false;
};

// Assembles one structure with its start piece's origin at (ox, oy, oz) — oy is the block the start piece stands on, as
// the game's heightmap projection puts it. Deterministic for a given seed and origin. `dataRoot` is the folder that holds
// `data/` (the same one StructureTemplate::readFile takes).
[[nodiscard]] JigsawResult assembleJigsaw(const JigsawSpec& spec, const std::string& dataRoot, const BlockRegistry& registry, std::uint64_t seed, int ox, int oy, int oz);

// The same for a structure read from the game's own `worldgen/structure/<name>.json` (a jigsaw type), so a caller does not
// repeat the fields by hand. Nullopt when the file is missing or is not a jigsaw structure.
[[nodiscard]] std::optional<JigsawSpec> readJigsawSpec(const std::string& dataRoot, const std::string& structureName);

// ---- turning a template --------------------------------------------------------------------------------------------------------
// The rules the jigsaw port turns every piece by, for the structures that are not jigsaw-built but are still made of the game's own
// templates (the end city): a position inside a template turned clockwise `rotation` quarter turns, the size that template takes
// once turned, and a block state turned with its piece (a stair's or a door's `facing`, a pillar's `axis`, a sign's `rotation`).
[[nodiscard]] std::array<int, 3> rotatedTemplateSize(const std::array<int, 3>& size, int rotation);
void rotateTemplatePosition(int& x, int& z, const std::array<int, 3>& size, int rotation);
[[nodiscard]] Block rotateBlockState(const BlockRegistry& registry, Block state, int rotation);

}  // namespace falcon::worldgen
