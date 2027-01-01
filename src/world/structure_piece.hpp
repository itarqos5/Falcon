#pragma once

// The parts of the game's StructurePiece that the hand-written pieces are built with: a box with a facing, local
// coordinates turned and mirrored as StructurePiece.setOrientation does it, and the box, column and chest helpers.
// Only the blocks of the chunk being drawn are written; a read outside it answers air.

#include "falcon/world/structures.hpp"

#include <string_view>
#include <unordered_map>

namespace falcon {

// Direction.Plane.HORIZONTAL's order, which is what a piece's random facing is drawn from.
enum class Facing : int { North = 0, East = 1, South = 2, West = 3 };

// Mirror.LEFT_RIGHT and Rotation of a state, as StructurePiece.placeBlock applies them for a facing.
[[nodiscard]] Block orientedState(const BlockRegistry& registry, Block state, Facing facing);

struct Structures::GamePiece {
    Placer& at;
    const BlockRegistry& registry;
    int minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;
    Facing facing = Facing::North;
    std::unordered_map<std::uint64_t, Block> written{};  // what this piece has put down, so a later read sees it

    // StructurePiece.makeBoundingBox.
    void stand(int west, int floor, int north, Facing direction, int width, int height, int depth);

    [[nodiscard]] Block named(std::string_view name) const;
    [[nodiscard]] int worldX(int x, int z) const;
    [[nodiscard]] int worldY(int y) const { return minY + y; }
    [[nodiscard]] int worldZ(int x, int z) const;
    [[nodiscard]] bool inChunk(int x, int y, int z) const;  // world coordinates
    [[nodiscard]] Block getWorld(int x, int y, int z) const;
    void setWorld(int x, int y, int z, Block state);
    [[nodiscard]] Block get(int x, int y, int z) const { return getWorld(worldX(x, z), worldY(y), worldZ(x, z)); }
    // placeBlock: the state turned to the piece's facing.
    void place(Block state, int x, int y, int z);
    void box(int x0, int y0, int z0, int x1, int y1, int z1, Block edge, Block fill, bool skipAir = false);
    void box(int x0, int y0, int z0, int x1, int y1, int z1, Block block, bool skipAir = false) { box(x0, y0, z0, x1, y1, z1, block, block, skipAir); }
    // fillColumnDown: from (x, y, z) down through air and fluid.
    void columnDown(Block state, int x, int y, int z);
    // createChest, with reorient's turning of the chest away from the one solid wall.
    void chest(int x, int y, int z, const char* lootTable);
    void chestAtWorld(int x, int y, int z, const char* lootTable);
    // ScatteredFeaturePiece: the lowest MOTION_BLOCKING_NO_LEAVES height under the box, and the box moved onto it.
    void sitOnLowestGround(int offset);
    void sitOnAverageGround(int offset);
};

}  // namespace falcon
