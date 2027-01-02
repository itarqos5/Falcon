#include "falcon/game/block_placement.hpp"

#include "falcon/world/block_render.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>

namespace falcon {

namespace {

constexpr const char* kFaceName[6] = {"east", "west", "up", "down", "south", "north"};  // by Face: the side of a block

bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

bool hasProperty(const BlockType& type, const char* name) {
    return std::any_of(type.properties.begin(), type.properties.end(), [&](const BlockProperty& p) { return p.name == name; });
}

bool hasValue(const BlockType& type, const char* property, const char* value) {
    for (const BlockProperty& p : type.properties) {
        if (p.name == property) return std::find(p.values.begin(), p.values.end(), value) != p.values.end();
    }
    return false;
}

// Direction.fromYRot: 0 degrees looks south (+Z), 90 west, 180 north, 270 east.
int horizontalFace(float yaw) {
    const int quadrant = static_cast<int>(std::floor(yaw / 90.0f + 0.5f)) & 3;
    static constexpr int kByQuadrant[4] = {kSouth, kWest, kNorth, kEast};
    return kByQuadrant[quadrant];
}

int opposite(int face) { return face ^ 1; }  // east/west, up/down, south/north are pairs

// BlockPlaceContext.getNearestLookingDirection: the first of the six directions the look runs along, up and down included (the largest
// component of the look, not a 60 degree cut). Pistons, dispensers, barrels and observers are turned by it.
int lookingFace(float yaw, float pitch) { return nearestLookingDirections(yaw, pitch, kUp, true)[0]; }

int clockwise(int face) {  // Direction.getClockWise (about Y)
    switch (face) {
        case kNorth: return kEast;
        case kEast: return kSouth;
        case kSouth: return kWest;
        default: return kNorth;
    }
}

}  // namespace

std::array<int, 6> nearestLookingDirections(float yaw, float pitch, int clickedFace, bool replacingClicked) {
    // Direction.orderedByNearest(entity): the look as a vector split into its three axes, the largest first (viewXRot is the pitch, and
    // the yaw is negated as the game does).
    constexpr float kRadians = 3.14159265f / 180.0f;
    const float p = pitch * kRadians, y = -yaw * kRadians;
    const float pitchSin = std::sin(p), pitchCos = std::cos(p), yawSin = std::sin(y), yawCos = std::cos(y);
    const bool xPos = yawSin > 0.0f, yPos = pitchSin < 0.0f, zPos = yawCos > 0.0f;
    const float xYaw = xPos ? yawSin : -yawSin;
    const float yMag = yPos ? -pitchSin : pitchSin;
    const float zYaw = zPos ? yawCos : -yawCos;
    const float xMag = xYaw * pitchCos, zMag = zYaw * pitchCos;
    const int axisX = xPos ? kEast : kWest, axisY = yPos ? kUp : kDown, axisZ = zPos ? kSouth : kNorth;
    const auto ordered = [](int a, int b, int c) { return std::array<int, 6>{a, b, c, opposite(c), opposite(b), opposite(a)}; };
    std::array<int, 6> directions{};
    if (xYaw > zYaw) {
        if (yMag > xMag) directions = ordered(axisY, axisX, axisZ);
        else directions = zMag > yMag ? ordered(axisX, axisZ, axisY) : ordered(axisX, axisY, axisZ);
    } else if (yMag > zMag) {
        directions = ordered(axisY, axisZ, axisX);
    } else {
        directions = xMag > yMag ? ordered(axisZ, axisX, axisY) : ordered(axisZ, axisY, axisX);
    }
    if (!replacingClicked) {  // BlockPlaceContext.getNearestLookingDirections: the face the click came from goes to the front
        const int from = opposite(clickedFace);
        std::size_t index = 0;
        while (index < directions.size() && directions[index] != from) ++index;
        if (index > 0 && index < directions.size()) {
            for (std::size_t i = index; i > 0; --i) directions[i] = directions[i - 1];
            directions[0] = from;
        }
    }
    return directions;
}

Block doorHingedByNeighbours(const BlockRegistry& registry, Block door, int x, int y, int z, const std::function<Block(int, int, int)>& at) {
    const std::string_view facing = registry.get(door, "facing");
    const int way = facing == "east" ? kEast : facing == "west" ? kWest : facing == "south" ? kSouth : kNorth;
    const int right = clockwise(way), left = opposite(right);
    static constexpr int kStep[6][2] = {{1, 0}, {-1, 0}, {0, 0}, {0, 0}, {0, 1}, {0, -1}};  // by Face: x and z
    const auto full = [&](int side, int up) { return registry.state(at(x + kStep[side][0], y + up, z + kStep[side][1])).has(kStateFullCollision); };
    const auto lowerDoor = [&](int side) {
        const Block b = at(x + kStep[side][0], y, z + kStep[side][1]);
        return endsWith(registry.type(static_cast<int>(registry.state(b).block)).name, "_door") && registry.get(b, "half") == "lower";
    };
    const int balance = (full(left, 0) ? -1 : 0) + (full(left, 1) ? -1 : 0) + (full(right, 0) ? 1 : 0) + (full(right, 1) ? 1 : 0);
    const bool doorLeft = lowerDoor(left), doorRight = lowerDoor(right);
    if ((!doorLeft || doorRight) && balance <= 0) {
        if ((!doorRight || doorLeft) && balance >= 0) return door;
        return registry.with(door, "hinge", "left");
    }
    return registry.with(door, "hinge", "right");
}

Block blockStateForPlacement(const PlacementContext& context) {
    const BlockRegistry& registry = context.registry;
    const BlockType& type = registry.type(context.blockIndex);
    const std::string& name = type.name;
    Block state = registry.defaultState(context.blockIndex);
    const int clicked = context.hit.face;
    const bool sideClicked = clicked != kUp && clicked != kDown;
    const double cursorY = context.cursor[1];
    const int player = horizontalFace(context.yaw);
    const auto set = [&](const char* property, const char* value) { state = registry.with(state, property, value); };

    // SnowyBlock.getStateForPlacement: grass, podzol and mycelium are snowy at once when snow is over them (isSnowySetting).
    if (hasProperty(type, "snowy")) {
        const std::string& over = registry.type(static_cast<int>(registry.state(context.above).block)).name;
        set("snowy", over == "snow" || over == "snow_block" || over == "powder_snow" ? "true" : "false");
    }

    // LeavesBlock.getStateForPlacement: leaves a player put down are persistent, so they never rot away.
    if (hasProperty(type, "persistent")) {
        set("persistent", "true");
        return state;
    }

    // StandingAndWallBlockItem.getPlacementState: the directions the look runs along are tried in turn. The wall torch is the first horizontal one
    // that can stay (WallTorchBlock.getStateForPlacement, facing away from it); then, in the same order, up is the standing torch and the wall torch
    // is used at the first horizontal one. Down is never tried. Nothing that stays gives air, which the caller reads as no placement.
    const bool torch = endsWith(name, "torch") && name.find("wall_") == std::string::npos;
    if (torch) {
        const auto stays = [&](Block candidate) { return !context.stays || context.stays(candidate); };
        // torch -> wall_torch, soul_torch -> soul_wall_torch, redstone_torch -> redstone_wall_torch
        const auto wallBlock = registry.findBlock(name.substr(0, name.size() - 5) + "wall_torch");
        const std::array<int, 6> directions = nearestLookingDirections(context.yaw, context.pitch, clicked, context.replacingClicked);
        Block hung = Block::Air;
        bool hangs = false;
        for (const int direction : directions) {
            if (direction == kDown || direction == kUp || !wallBlock) continue;
            const Block candidate = registry.with(registry.defaultState(static_cast<int>(*wallBlock)), "facing", kFaceName[opposite(direction)]);
            if (stays(candidate)) {
                hung = candidate;
                hangs = true;
                break;
            }
        }
        for (const int direction : directions) {
            if (direction == kDown) continue;
            if (direction == kUp) {
                if (stays(registry.defaultState(context.blockIndex))) return registry.defaultState(context.blockIndex);
            } else if (hangs) {
                return hung;
            }
        }
        return Block::Air;
    }

    // ... and a sign or a banner the same way (a hanging sign is its own thing).
    if (sideClicked && !endsWith(name, "_hanging_sign") && name.find("_wall_") == std::string::npos && (endsWith(name, "_sign") || endsWith(name, "_banner"))) {
        const std::size_t at = name.rfind('_');
        if (const auto block = registry.findBlock(name.substr(0, at) + "_wall" + name.substr(at))) return registry.with(registry.defaultState(static_cast<int>(*block)), "facing", kFaceName[clicked]);
    }

    // ... and so do mob heads (WallSkullBlock) and coral fans (CoralWallFanBlock), whose wall blocks have names of their own.
    if (sideClicked && name.find("_wall_") == std::string::npos && (endsWith(name, "_skull") || endsWith(name, "_head") || endsWith(name, "_coral_fan"))) {
        const std::size_t at = name.rfind(endsWith(name, "_coral_fan") ? "_fan" : "_");
        if (const auto block = registry.findBlock(name.substr(0, at) + "_wall" + name.substr(at))) {
            Block hung = registry.with(registry.defaultState(static_cast<int>(*block)), "facing", kFaceName[clicked]);
            if (!registry.get(hung, "waterlogged").empty()) hung = registry.with(hung, "waterlogged", "false");
            return hung;
        }
    }

    // CeilingHangingSignBlock.getStateForPlacement: under a full block the sign hangs free, turned to the player's quarter (RotationSegment of
    // the opposite of Direction.fromYRot); under anything else, or when sneaking, it hangs from its middle (attached) and turns as the player
    // does. A hanging sign above turned along the same axis holds it attached.
    // HangingSignItem (a StandingAndWallBlockItem over the ceiling and the wall): the directions the look runs along are tried in turn. Up is the
    // ceiling sign; a horizontal one is the wall hanging sign facing away from it, where the first horizontal direction that is not along the face
    // clicked can hold it (WallHangingSignBlock.getStateForPlacement). Down is never tried.
    if (endsWith(name, "_hanging_sign") && !endsWith(name, "_wall_hanging_sign") && hasProperty(type, "attached")) {
        const auto stays = [&](Block candidate) { return !context.stays || context.stays(candidate); };
        const std::array<int, 6> directions = nearestLookingDirections(context.yaw, context.pitch, clicked, context.replacingClicked);
        const auto axisOf = [](int face) { return face == kEast || face == kWest ? 0 : face == kUp || face == kDown ? 1 : 2; };
        // oak_hanging_sign -> oak_wall_hanging_sign
        const auto wallBlock = registry.findBlock(name.substr(0, name.size() - 13) + "_wall_hanging_sign");
        Block hung = Block::Air;
        bool hangs = false;
        for (const int direction : directions) {
            if (!wallBlock || direction == kUp || direction == kDown || axisOf(direction) == axisOf(clicked)) continue;
            const Block candidate = registry.with(registry.defaultState(static_cast<int>(*wallBlock)), "facing", kFaceName[opposite(direction)]);
            if (stays(candidate)) {
                hung = candidate;
                hangs = true;
                break;
            }
        }
        const bool playerNorthSouth = player == kNorth || player == kSouth;
        bool attached = !registry.state(context.above).has(kStateFullCollision) || context.sneaking;
        const std::string& aboveName = registry.type(static_cast<int>(registry.state(context.above).block)).name;
        if (!context.sneaking && endsWith(aboveName, "_hanging_sign")) {
            const std::string_view aboveFacing = registry.get(context.above, "facing");
            const std::string_view aboveRotation = registry.get(context.above, "rotation");
            if (!aboveFacing.empty()) {  // a wall hanging sign: its facing's axis
                if ((aboveFacing == "north" || aboveFacing == "south") == playerNorthSouth) attached = false;
            } else if (!aboveRotation.empty()) {  // a ceiling one: segments 0 and 8 run north-south, 4 and 12 east-west (RotationSegment.convertToDirection)
                const int segment = std::atoi(std::string(aboveRotation).c_str());
                if ((segment % 8 == 0 && playerNorthSouth) || (segment % 8 == 4 && !playerNorthSouth)) attached = false;
            }
        }
        set("attached", attached ? "true" : "false");
        if (attached) {
            set("rotation", std::to_string(static_cast<int>(std::floor((context.yaw + 180.0f) * 16.0f / 360.0f + 0.5f)) & 15).c_str());
        } else {
            // SegmentedAnglePrecision.fromDirection of the opposite way: Direction.get2DDataValue (south 0, west 1, north 2, east 3) times four.
            const int back = opposite(player);
            const int quarter = back == kSouth ? 0 : back == kWest ? 1 : back == kNorth ? 2 : 3;
            set("rotation", std::to_string(quarter * 4).c_str());
        }
        const Block ceilingState = state;
        for (const int direction : directions) {
            if (direction == kDown) continue;
            if (direction == kUp) {
                if (stays(ceilingState)) return ceilingState;
            } else if (hangs) {
                return hung;
            }
        }
        return Block::Air;
    }
    // StandingSignBlock, BannerBlock, SkullBlock: one of sixteen turns. A sign or a banner faces the player, a head looks their way
    // (RotationSegment.convertToSegment).
    if (hasProperty(type, "rotation")) {
        const bool head = endsWith(name, "_skull") || endsWith(name, "_head");
        const float degrees = context.yaw + (head ? 0.0f : 180.0f);
        const int segment = static_cast<int>(std::floor(degrees * 16.0f / 360.0f + 0.5f)) & 15;
        set("rotation", std::to_string(segment).c_str());
        return state;
    }

    // VineBlock and MultifaceBlock (glow lichen, sculk veins, resin clumps): the face that is filled is the one against the block clicked.
    if (name == "vine" || name == "glow_lichen" || name == "sculk_vein" || name == "resin_clump") {
        const int against = opposite(clicked);
        if (hasProperty(type, kFaceName[against])) set(kFaceName[against], "true");
        return state;
    }

    // PointedDripstoneBlock.getStateForPlacement: it hangs when put under a block (or aimed upward at a side) and stands otherwise.
    // SpeleothemBlock.getStateForPlacement and calculateTipDirection: the look picks the tip (looking up hangs it, looking down stands it); when
    // that tip cannot stay, the other way is tried, and when neither can, nothing is placed.
    if (name == "pointed_dripstone") {
        const bool lookingUp = context.pitch < 0.0f;
        for (const char* way : {lookingUp ? "down" : "up", lookingUp ? "up" : "down"}) {
            const Block candidate = registry.with(registry.with(state, "tip_direction", way), "thickness", "tip");
            if (!context.stays || context.stays(candidate)) return candidate;
        }
        return Block::Air;
    }

    if (hasProperty(type, "axis") && !endsWith(name, "portal")) {  // logs, pillars, chains, hay: along the face that was clicked
        set("axis", clicked == kEast || clicked == kWest ? "x" : clicked == kUp || clicked == kDown ? "y" : "z");
        return state;
    }
    if (endsWith(name, "_stairs")) {  // StairBlock: faces the player, upside down from the lower half of a side or from underneath
        set("facing", kFaceName[player]);
        set("half", clicked == kDown || (sideClicked && cursorY > 0.5) ? "top" : "bottom");
        return state;
    }
    if (endsWith(name, "_slab") && hasProperty(type, "type")) {  // SlabBlock: the half of the block that was clicked
        set("type", clicked == kDown || (sideClicked && cursorY > 0.5) ? "top" : "bottom");
        return state;
    }
    if (endsWith(name, "_trapdoor")) {  // TrapDoorBlock: a side of a block it was built against; not a side of one it replaces (tall grass, a flower)
        if (sideClicked && !context.replacingClicked) {
            set("facing", kFaceName[clicked]);
            set("half", cursorY > 0.5 ? "top" : "bottom");
        } else {
            set("facing", kFaceName[opposite(player)]);
            set("half", clicked == kUp ? "bottom" : "top");
        }
        return state;
    }
    if (endsWith(name, "_door") && hasProperty(type, "hinge")) {  // DoorBlock: faces the player; the hinge is on the left of the way it faces when the click was on the left
        set("facing", kFaceName[player]);
        set("half", "lower");
        // DoorBlock.getHinge measures the click from the cell the door goes into (BlockPlaceContext.getClickedPos), not from the block aimed at:
        // the cursor is relative to the aimed block, so the offset between the two cells is added back.
        const std::array<int, 3> into = context.replacingClicked ? std::array<int, 3>{context.hit.x, context.hit.y, context.hit.z} : context.hit.placePosition();
        const double clickX = context.cursor[0] + (context.hit.x - into[0]);
        const double clickZ = context.cursor[2] + (context.hit.z - into[2]);
        const int stepX = player == kEast ? 1 : player == kWest ? -1 : 0;
        const int stepZ = player == kSouth ? 1 : player == kNorth ? -1 : 0;
        const bool left = (stepX >= 0 || !(clickZ < 0.5)) && (stepX <= 0 || !(clickZ > 0.5)) && (stepZ >= 0 || !(clickX > 0.5)) && (stepZ <= 0 || !(clickX < 0.5));
        set("hinge", left ? "left" : "right");
        return state;
    }
    if (endsWith(name, "_fence_gate")) {
        set("facing", kFaceName[player]);
        return state;
    }
    if ((name == "lever" || name == "grindstone" || endsWith(name, "_button")) && hasProperty(type, "face")) {  // FaceAttachedHorizontalDirectionalBlock
        if (sideClicked) {
            set("face", "wall");
            set("facing", kFaceName[clicked]);
        } else {
            set("face", clicked == kUp ? "floor" : "ceiling");
            set("facing", kFaceName[player]);
        }
        return state;
    }
    if (name == "repeater" || name == "comparator") {  // facing the player: the input is on the player's side
        set("facing", kFaceName[opposite(player)]);
        return state;
    }
    if (name == "crafter" && hasProperty(type, "orientation")) {
        // CrafterBlock.getStateForPlacement: the block's front (the face it throws what it makes out of) turns toward the player, and its
        // own up is the top. The game builds the twelve front/up pairs from the face that was clicked; the horizontal ones ("north_up", …)
        // are what a placement on the ground or a wall gives, and they are what this chooses.
        const std::string orientation = std::string(kFaceName[opposite(player)]) + "_up";
        if (hasValue(type, "orientation", orientation.c_str())) set("orientation", orientation.c_str());
        return state;
    }
    if (name == "anvil" || name == "chipped_anvil" || name == "damaged_anvil") {
        set("facing", kFaceName[clockwise(player)]);
        return state;
    }
    // LadderBlock.getStateForPlacement: the first horizontal look direction along which the ladder can stay leans on the wall there, facing away
    // from it (up and down are skipped). Nothing to lean on gives air: no ladder goes down.
    if (name == "ladder") {
        for (const int direction : nearestLookingDirections(context.yaw, context.pitch, clicked, context.replacingClicked)) {
            if (direction == kUp || direction == kDown) continue;
            const Block candidate = registry.with(state, "facing", kFaceName[opposite(direction)]);
            if (!context.stays || context.stays(candidate)) return candidate;
        }
        return Block::Air;
    }
    if (name == "cocoa" && sideClicked) {  // CocoaBlock: the pod faces the log it grows on
        set("facing", kFaceName[opposite(clicked)]);
        return state;
    }
    // CampfireBlock, DecoratedPotBlock and CalibratedSculkSensorBlock turn the way the player looks, not back at them.
    if (endsWith(name, "campfire") || name == "decorated_pot" || name == "calibrated_sculk_sensor") {
        set("facing", kFaceName[player]);
        return state;
    }
    // TripWireHookBlock: it sticks out of the wall it was put on.
    if (name == "tripwire_hook" && sideClicked) {
        set("facing", kFaceName[clicked]);
        return state;
    }
    // ShulkerBoxBlock and AmethystClusterBlock: out of the face that was clicked.
    if (endsWith(name, "shulker_box") || name == "amethyst_cluster" || endsWith(name, "_amethyst_bud")) {
        set("facing", kFaceName[clicked]);
        return state;
    }
    // HopperBlock: its spout goes into the block that was clicked, and straight down when that was from above or below.
    if (name == "hopper") {
        set("facing", sideClicked ? kFaceName[opposite(clicked)] : "down");
        return state;
    }
    // ObserverBlock: it watches the way the player looks (getNearestLookingDirection, opposite of the opposite).
    if (name == "observer") {
        set("facing", kFaceName[lookingFace(context.yaw, context.pitch)]);
        return state;
    }
    // BellBlock.getStateForPlacement: standing, hanging, or on a wall, between two walls when there is one behind it as well.
    if (name == "bell") {
        if (sideClicked) {
            set("attachment", "single_wall");
            set("facing", kFaceName[opposite(clicked)]);
        } else {
            set("attachment", clicked == kUp ? "floor" : "ceiling");
            set("facing", kFaceName[player]);
        }
        return state;
    }
    if (name == "end_rod" || endsWith(name, "lightning_rod")) {
        set("facing", kFaceName[clicked]);
        return state;
    }
    if ((endsWith(name, "lantern")) && hasProperty(type, "hanging")) {
        set("hanging", clicked == kDown ? "true" : "false");
        return state;
    }
    if (endsWith(name, "_bed") && hasProperty(type, "part")) {  // BedBlock: the foot is put down facing the player, the head beside it (GameSession places both)
        set("facing", kFaceName[player]);
        set("part", "foot");
        if (hasProperty(type, "occupied")) set("occupied", "false");
        return state;
    }
    if (hasProperty(type, "facing")) {
        if (hasValue(type, "facing", "up")) {  // pistons, dispensers, droppers, observers, barrels: the face is toward the player
            set("facing", kFaceName[opposite(lookingFace(context.yaw, context.pitch))]);
        } else {  // furnaces, chests, pumpkins ...: the front faces the player
            set("facing", kFaceName[opposite(player)]);
        }
        return state;
    }
    if (hasProperty(type, "horizontal_axis")) {
        set("horizontal_axis", player == kEast || player == kWest ? "x" : "z");
    }
    return state;
}

}  // namespace falcon
