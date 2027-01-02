#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/raycast.hpp"

#include <array>
#include <functional>

namespace falcon {

// What a block item is about to place, and where: everything the game's BlockItem.getPlacementState looks at.
struct PlacementContext {
    const BlockRegistry& registry;
    int blockIndex;       // the block of the item (an index into BlockRegistry::blocks())
    const BlockHit& hit;  // the block and face aimed at (hit.placePosition() is where it goes)
    float yaw = 0.0f;     // the player's look, degrees (facing of stairs, logs' axis, ...)
    float pitch = 0.0f;
    bool sneaking = false;
    std::array<double, 3> cursor{0.5, 0.5, 0.5};  // where in the block the aim hit it, 0..1 on each axis (slabs and trapdoors go top or bottom by it)
    Block above = Block::Air;  // the block over the cell it goes into (a grass, podzol or mycelium block put under snow is snowy at once)
    bool replacingClicked = false;  // BlockPlaceContext.replacingClickedOnBlock: the block aimed at is itself replaced (tall grass, a flower), not built against
    // BlockItem.canPlace's canSurvive at the cell the item goes into, asked of a candidate state. Empty: every candidate stays.
    std::function<bool(Block)> stays;
};

// The one place that decides which STATE of a block is placed (BlockItem.getPlacementState): stairs facing the player and upside down from the upper
// half, logs along the face that was clicked, slabs top or bottom, doors and trapdoors, levers and buttons on the face they were put on, repeaters,
// pistons, observers, furnaces and the like facing the way the game turns them.
[[nodiscard]] Block blockStateForPlacement(const PlacementContext& context);

// BlockPlaceContext.getNearestLookingDirections: the six faces in the order the player's look runs along them (Direction.orderedByNearest, up and
// down included). A click on a side moves the face it came from to the front, unless the block aimed at is itself replaced.
[[nodiscard]] std::array<int, 6> nearestLookingDirections(float yaw, float pitch, int clickedFace, bool replacingClicked);

// DoorBlock.getHinge: what stands beside a door decides its hinge first (another door makes a pair, walls pull the hinge to them);
// `door` comes back as it was, hinged by the cursor, when nothing beside it says otherwise. (x, y, z) is the lower half.
[[nodiscard]] Block doorHingedByNeighbours(const BlockRegistry& registry, Block door, int x, int y, int z, const std::function<Block(int, int, int)>& at);

}  // namespace falcon
