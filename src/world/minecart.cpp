#include "falcon/world/minecart.hpp"

#include "player_internal.hpp"  // mthFloor, collideAabb, aabbCollides

#include <algorithm>
#include <cmath>
#include <string>

// A minecart riding a rail: AbstractMinecart's own tick, kept to what a straight or an ascending rail does (RailBlock's shapes). The cart
// follows the rail's line, is slowed by its own friction, gathers speed down a slope and loses it up one, is pushed along by a powered rail
// that redstone has lit (PoweredRailBlock) and held on a slope by one that has not; a rider steers nothing. Off a rail it falls.

namespace falcon {

namespace {

// AbstractMinecart's own numbers.
constexpr double kFriction = 0.96;         // a cart on a rail loses 4% of the speed it has each tick
constexpr double kFrictionRidden = 0.997;  // with a player in it it keeps almost all of it
constexpr double kPoweredPush = 0.06;      // what a lit powered rail adds to the speed along it, a tick
constexpr double kLaunched = 0.02;         // ... and the speed it starts a cart that stands still at
// Gravity along a rail that climbs a block over a block: Entity's 0.04 a tick, times the sine of the slope.
constexpr double kSlopeAcceleration = 0.028284271247461902;
// The rail climbs a block over a block of ground, so the cart tips with it.
constexpr float kSlopeTilt = 45.0f;
constexpr double kStill = 1.0e-4;  // (a cart that goes slower than this is standing still)
constexpr double kRadToDeg = 57.29577951308232;

constexpr const char* kShapeNames[10] = {"north_south", "east_west", "ascending_east", "ascending_west", "ascending_north",
                                         "ascending_south", "south_east", "south_west", "north_east", "north_west"};

float wrapDegrees(double degrees) {
    double d = std::fmod(degrees, 360.0);
    if (d >= 180.0) d -= 360.0;
    if (d < -180.0) d += 360.0;
    return static_cast<float>(d);
}

}  // namespace

bool railShapeAscends(RailShape shape) {
    return shape == RailShape::AscendingEast || shape == RailShape::AscendingWest || shape == RailShape::AscendingNorth || shape == RailShape::AscendingSouth;
}

bool railShapeRunsAlongZ(RailShape shape) {
    switch (shape) {
        case RailShape::NorthSouth:
        case RailShape::AscendingNorth:
        case RailShape::AscendingSouth: return true;
        default: return false;
    }
}

std::optional<RailShape> railShapeOf(const BlockRegistry& registry, Block block) {
    const std::string_view shape = registry.get(block, "shape");
    if (shape.empty()) return std::nullopt;
    for (int i = 0; i < 10; ++i) {
        if (shape == kShapeNames[i]) return static_cast<RailShape>(i);
    }
    return std::nullopt;
}

bool isRail(const BlockRegistry& registry, Block block) {
    const std::string& name = registry.type(block).name;
    return name == "rail" || name == "powered_rail" || name == "detector_rail" || name == "activator_rail";
}

bool isPoweredRail(const BlockRegistry& registry, Block block) {
    const std::string& name = registry.type(block).name;
    return name == "powered_rail" || name == "activator_rail";
}

bool isDetectorRail(const BlockRegistry& registry, Block block) { return registry.type(block).name == "detector_rail"; }

// RailBlock.updateDir (its RailState): a rail joins the rails beside it that run the same way, so a line laid along x or z follows that line.
// The curved and the ascending shapes are RailState's own walk over the neighbours, which is not ported: a rail put down on the ground is
// straight, along x when the rails beside it run that way and along z otherwise (the game's default shape).
Block railStateForPlacement(const BlockRegistry& registry, Block placed, int x, int y, int z, const std::function<Block(int, int, int)>& at) {
    if (!isRail(registry, placed)) return placed;
    const auto runs = [&](int nx, int nz, bool alongZ) {
        const std::optional<RailShape> shape = railShapeOf(registry, at(nx, y, nz));
        return shape.has_value() && railShapeRunsAlongZ(*shape) == alongZ;
    };
    const bool alongX = runs(x + 1, z, false) || runs(x - 1, z, false);
    const bool alongZ = runs(x, z + 1, true) || runs(x, z - 1, true);
    if (alongX && !alongZ) return registry.with(placed, "shape", "east_west");
    if (alongZ && !alongX) return registry.with(placed, "shape", "north_south");
    return placed;
}

Aabb MinecartBody::boundingBox() const {
    const double half = kWidth / 2.0;
    return {x - half, y, z - half, x + half, y + kHeight, z + half};
}

bool MinecartBody::collides(const Level& level) const { return aabbCollides(level, boundingBox()); }

std::array<double, 3> MinecartBody::seat() const { return {x, y + kRiderHeight, z}; }

// Entity.move(SELF) for the cart's box: what it is allowed to move by, and the speed it loses against a wall.
void MinecartBody::move(const Level& level) {
    const std::array<double, 3> allowed = collideAabb(level, boundingBox(), vx, vy, vz);
    if (std::abs(allowed[0]) + std::abs(allowed[1]) + std::abs(allowed[2]) > 1.0E-7) {
        x += allowed[0];
        y += allowed[1];
        z += allowed[2];
    }
    const bool blockedX = std::abs(allowed[0] - vx) > 1.0E-7, blockedZ = std::abs(allowed[2] - vz) > 1.0E-7;
    const bool vertical = std::abs(allowed[1] - vy) > 1.0E-7;
    horizontalCollision = blockedX || blockedZ;
    if (blockedX) vx = 0.0;
    if (blockedZ) vz = 0.0;
    onGround = vertical && vy < 0.0;
    if (vertical) vy = 0.0;
}

// Off a rail: Entity's gravity and the drag of the air or of the ground, without the game's own steps up a block (a cart does not climb).
void MinecartBody::fall(const Level& level) {
    vy -= 0.04;
    const double drag = onGround ? 0.7 : 0.98;
    vx *= drag;
    vz *= drag;
    move(level);
}

// VehicleEntity.hurtServer: the way it is hit flips, it shakes for ten ticks, and the blow counts ten times its damage.
void MinecartBody::hurt(float amount) {
    hurtDir = -hurtDir;
    hurtTime = 10;
    damage += amount * 10.0f;
}

void MinecartBody::tick(const Level& level, const RailSignal& powered, bool ridden) {
    if (hurtTime > 0) --hurtTime;
    if (damage > 0.0f) damage = std::max(0.0f, damage - 1.0f);
    // Entity.setOldPosAndRot's bookkeeping is the session's (it keeps where the cart was a tick ago, for the frames between ticks).
    const BlockRegistry& registry = blockRegistry();
    // AbstractMinecart.getCurrentRailPosition: the block the cart is in, or the one under it when that is a rail.
    int rx = mthFloor(x), ry = mthFloor(y), rz = mthFloor(z);
    if (isRail(registry, level.block(rx, ry - 1, rz))) --ry;
    const Block railBlock = level.block(rx, ry, rz);
    const std::optional<RailShape> shape = railShapeOf(registry, railBlock);
    onRails = shape.has_value();
    railCell = {rx, ry, rz};
    onPoweredRail = onDetectorRail = poweredRailLit = false;
    if (!onRails) {
        tilt = 0.0f;
        fall(level);
        return;
    }
    railShape = *shape;
    onPoweredRail = isPoweredRail(registry, railBlock);
    onDetectorRail = isDetectorRail(registry, railBlock);
    // PoweredRailBlock.isRailPowered: redstone power at the rail or at the block above it (a redstone block laid over a rail lights it).
    if (onPoweredRail && powered) poweredRailLit = powered(rx, ry, rz) > 0 || powered(rx, ry + 1, rz) > 0;

    const bool alongZ = railShapeRunsAlongZ(railShape);
    double speed = alongZ ? vz : vx;
    // The rail holds the cart on the middle of its line (RailState): one that comes at it an angle is put straight onto it.
    if (alongZ) {
        x = static_cast<double>(rx) + 0.5;
        vx = 0.0;
        vz = speed;
    } else {
        z = static_cast<double>(rz) + 0.5;
        vz = 0.0;
        vx = speed;
    }
    speed *= ridden ? kFrictionRidden : kFriction;
    if (railShapeAscends(railShape)) {
        // The rail climbs toward east or south (the two ascending shapes that do) or toward west or north: the pull is to the low end.
        const bool climbsForward = railShape == RailShape::AscendingEast || railShape == RailShape::AscendingSouth;
        speed += climbsForward ? -kSlopeAcceleration : kSlopeAcceleration;
    }
    if (onPoweredRail) {
        if (poweredRailLit) {
            if (std::abs(speed) < kStill) {
                // Nothing says which way the rail runs while the cart stands still: it leaves the way it points.
                const bool forward = alongZ ? std::sin(static_cast<double>(yaw) / kRadToDeg) > 0.0 : std::cos(static_cast<double>(yaw) / kRadToDeg) > 0.0;
                speed = (forward ? kLaunched : -kLaunched);
            } else {
                speed += (speed > 0.0 ? kPoweredPush : -kPoweredPush);
            }
        } else if (railShapeAscends(railShape)) {
            speed = 0.0;  // a powered rail with no power holds a cart on its slope (it does not roll back down)
        }
    }
    speed = std::clamp(speed, -kMaxSpeed, kMaxSpeed);

    // It rides the rail: no fall, and the block under it carries it up the ramp of a slope.
    vy = 0.0;
    if (alongZ) {
        vz = speed;
    } else {
        vx = speed;
    }
    move(level);
    onGround = true;  // (the rail holds it up, whether or not the move was stopped by a wall)

    // How high the rail stands under the cart: a flat rail a sixteenth up, a slope by how far along the ramp it has come.
    double railY = static_cast<double>(ry) + kRailTop;
    if (railShapeAscends(railShape)) {
        double along = 0.0;
        switch (railShape) {
            case RailShape::AscendingEast: along = x - static_cast<double>(rx); break;  // low at the west end, high at the east
            case RailShape::AscendingWest: along = 1.0 - (x - static_cast<double>(rx)); break;
            case RailShape::AscendingSouth: along = z - static_cast<double>(rz); break;
            case RailShape::AscendingNorth: along = 1.0 - (z - static_cast<double>(rz)); break;
            default: break;
        }
        railY += std::clamp(along, 0.0, 1.0);
    }
    y = railY;

    // The way the cart points follows the way it goes (AbstractMinecart's atan2(dx, dz) measured on the model's own axis: the cart's
    // length is along x, so 0 degrees is east and 90 south, which is what AbstractMinecartRenderer turns it by).
    if (std::abs(speed) > kStill) {
        const double headingX = alongZ ? 0.0 : speed, headingZ = alongZ ? speed : 0.0;
        yaw = wrapDegrees(std::atan2(headingZ, headingX) * kRadToDeg);
    }
    if (railShapeAscends(railShape)) {
        const double climbX = railShape == RailShape::AscendingEast ? 1.0 : railShape == RailShape::AscendingWest ? -1.0 : 0.0;
        const double climbZ = railShape == RailShape::AscendingSouth ? 1.0 : railShape == RailShape::AscendingNorth ? -1.0 : 0.0;
        const double pointX = std::cos(static_cast<double>(yaw) / kRadToDeg), pointZ = std::sin(static_cast<double>(yaw) / kRadToDeg);
        tilt = pointX * climbX + pointZ * climbZ >= 0.0 ? kSlopeTilt : -kSlopeTilt;
    } else {
        tilt = 0.0f;
    }
}

}  // namespace falcon
