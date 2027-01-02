#include "falcon/world/minecart.hpp"

#include "player_internal.hpp"  // mthFloor, collideAabb, aabbCollides

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// A minecart riding a rail: AbstractMinecart's own tick, kept to what a straight or an ascending rail does (RailBlock's shapes). The cart
// follows the rail's line, is slowed by its own friction, gathers speed down a slope and loses it up one, is pushed along by a powered rail
// that redstone has lit (PoweredRailBlock) and held on a slope by one that has not; a rider only pushes a cart that stands still. Off a rail it falls.

namespace falcon {

namespace {

// AbstractMinecart's own numbers.
constexpr double kFriction = 0.96;         // a cart on a rail loses 4% of the speed it has each tick
constexpr double kFrictionRidden = 0.997;  // with a player in it it keeps almost all of it
constexpr double kPoweredPush = 0.06;      // what a lit powered rail adds to the speed along it, a tick
constexpr double kLaunched = 0.02;         // ... and the speed it starts a cart that stands still at
constexpr double kRiderPush = 0.001;       // what a rider's walk adds to a cart that stands nearly still, a tick (OldMinecartBehavior.moveAlongTrack)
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
    return name == "powered_rail";  // (an activator rail neither pushes a cart nor brakes it)
}

bool isDetectorRail(const BlockRegistry& registry, Block block) { return registry.type(block).name == "detector_rail"; }

namespace {

struct RailCell {
    int x, y, z;
};

// net.minecraft.world.level.block.RailState.
class RailState {
public:
    using At = std::function<Block(int, int, int)>;
    using Set = std::function<void(int, int, int, Block)>;

    RailState(const BlockRegistry& registry, RailCell pos, const At& at, const Set* set) : registry_(registry), pos_(pos), at_(at), set_(set) {
        const Block block = at_(pos.x, pos.y, pos.z);
        straight_ = registry_.type(block).name != "rail";  // (only the plain rail turns corners)
        updateConnections(railShapeOf(registry_, block).value_or(RailShape::NorthSouth));
    }

    // RailState.place
    void place(bool powered, bool first) {
        const RailShape current = railShapeOf(registry_, at_(pos_.x, pos_.y, pos_.z)).value_or(RailShape::NorthSouth);
        const RailCell north{pos_.x, pos_.y, pos_.z - 1}, south{pos_.x, pos_.y, pos_.z + 1}, west{pos_.x - 1, pos_.y, pos_.z}, east{pos_.x + 1, pos_.y, pos_.z};
        const bool n = hasNeighbourRail(north), s = hasNeighbourRail(south), w = hasNeighbourRail(west), e = hasNeighbourRail(east);
        const bool ns = n || s, we = w || e;
        std::optional<RailShape> shape;
        if (ns && !we) shape = RailShape::NorthSouth;
        if (we && !ns) shape = RailShape::EastWest;
        const bool se = s && e, sw = s && w, ne = n && e, nw = n && w;
        if (!straight_) {
            if (se && !n && !w) shape = RailShape::SouthEast;
            if (sw && !n && !e) shape = RailShape::SouthWest;
            if (nw && !s && !e) shape = RailShape::NorthWest;
            if (ne && !s && !w) shape = RailShape::NorthEast;
        }
        if (!shape) {
            if (ns && we) shape = current;
            else if (ns) shape = RailShape::NorthSouth;
            else if (we) shape = RailShape::EastWest;
            if (!straight_) {
                if (powered) {
                    if (se) shape = RailShape::SouthEast;
                    if (sw) shape = RailShape::SouthWest;
                    if (ne) shape = RailShape::NorthEast;
                    if (nw) shape = RailShape::NorthWest;
                } else {
                    if (nw) shape = RailShape::NorthWest;
                    if (ne) shape = RailShape::NorthEast;
                    if (sw) shape = RailShape::SouthWest;
                    if (se) shape = RailShape::SouthEast;
                }
            }
        }
        const RailShape chosen = ascending(shape.value_or(current));
        updateConnections(chosen);
        const bool changed = write(chosen);
        if (!first && !changed) return;
        for (const RailCell& c : connections_) {
            std::optional<RailState> other = railAt(c);
            if (!other) continue;
            other->removeSoftConnections();
            if (other->canConnectTo(*this)) other->connectTo(*this);
        }
    }

private:
    [[nodiscard]] bool isRailAt(int x, int y, int z) const { return isRail(registry_, at_(x, y, z)); }

    [[nodiscard]] std::optional<RailState> railAt(RailCell c) const {
        for (const int dy : {0, 1, -1}) {
            if (isRailAt(c.x, c.y + dy, c.z)) return RailState(registry_, {c.x, c.y + dy, c.z}, at_, set_);
        }
        return std::nullopt;
    }

    void updateConnections(RailShape shape) {
        const int x = pos_.x, y = pos_.y, z = pos_.z;
        const RailCell north{x, y, z - 1}, south{x, y, z + 1}, west{x - 1, y, z}, east{x + 1, y, z};
        switch (shape) {
            case RailShape::NorthSouth: connections_ = {north, south}; break;
            case RailShape::EastWest: connections_ = {west, east}; break;
            case RailShape::AscendingEast: connections_ = {west, {x + 1, y + 1, z}}; break;
            case RailShape::AscendingWest: connections_ = {{x - 1, y + 1, z}, east}; break;
            case RailShape::AscendingNorth: connections_ = {{x, y + 1, z - 1}, south}; break;
            case RailShape::AscendingSouth: connections_ = {north, {x, y + 1, z + 1}}; break;
            case RailShape::SouthEast: connections_ = {east, south}; break;
            case RailShape::SouthWest: connections_ = {west, south}; break;
            case RailShape::NorthWest: connections_ = {west, north}; break;
            case RailShape::NorthEast: connections_ = {east, north}; break;
        }
    }

    [[nodiscard]] bool hasConnection(RailCell c) const {
        return std::ranges::any_of(connections_, [c](const RailCell& o) { return o.x == c.x && o.z == c.z; });
    }

    // RailState.removeSoftConnections: the sides this rail points at where no rail points back are given up.
    void removeSoftConnections() {
        std::vector<RailCell> kept;
        for (const RailCell& c : connections_) {
            const std::optional<RailState> other = railAt(c);
            if (other && other->hasConnection(pos_)) kept.push_back(other->pos_);
        }
        connections_ = std::move(kept);
    }

    [[nodiscard]] bool canConnectTo(const RailState& o) const { return hasConnection(o.pos_) || connections_.size() != 2; }

    [[nodiscard]] bool hasNeighbourRail(RailCell c) const {
        std::optional<RailState> other = railAt(c);
        if (!other) return false;
        other->removeSoftConnections();
        return other->canConnectTo(*this);
    }

    // A straight line that meets a rail one block higher climbs to it.
    [[nodiscard]] RailShape ascending(RailShape shape) const {
        const int x = pos_.x, y = pos_.y + 1, z = pos_.z;
        if (shape == RailShape::NorthSouth) {
            if (isRailAt(x, y, z - 1)) shape = RailShape::AscendingNorth;
            if (isRailAt(x, y, z + 1)) shape = RailShape::AscendingSouth;
        }
        if (shape == RailShape::EastWest) {
            if (isRailAt(x + 1, y, z)) shape = RailShape::AscendingEast;
            if (isRailAt(x - 1, y, z)) shape = RailShape::AscendingWest;
        }
        return shape;
    }

    bool write(RailShape shape) {
        const Block now = at_(pos_.x, pos_.y, pos_.z);
        const Block next = registry_.with(now, "shape", kShapeNames[static_cast<int>(shape)]);
        if (next == now) return false;
        (*set_)(pos_.x, pos_.y, pos_.z, next);
        return true;
    }

    // RailState.connectTo: this rail turns to take `o` in.
    void connectTo(const RailState& o) {
        connections_.push_back(o.pos_);
        const bool n = hasConnection({pos_.x, pos_.y, pos_.z - 1}), s = hasConnection({pos_.x, pos_.y, pos_.z + 1});
        const bool w = hasConnection({pos_.x - 1, pos_.y, pos_.z}), e = hasConnection({pos_.x + 1, pos_.y, pos_.z});
        std::optional<RailShape> shape;
        if (n || s) shape = RailShape::NorthSouth;
        if (w || e) shape = RailShape::EastWest;
        if (!straight_) {
            if (s && e && !n && !w) shape = RailShape::SouthEast;
            if (s && w && !n && !e) shape = RailShape::SouthWest;
            if (n && w && !s && !e) shape = RailShape::NorthWest;
            if (n && e && !s && !w) shape = RailShape::NorthEast;
        }
        write(ascending(shape.value_or(RailShape::NorthSouth)));
    }

    const BlockRegistry& registry_;
    RailCell pos_;
    const At& at_;
    const Set* set_;
    bool straight_ = false;
    std::vector<RailCell> connections_;
};

// AbstractMinecart.EXITS: the two ends of each shape, from the middle of its block.
struct RailExits {
    int ax, ay, az, bx, by, bz;
};
constexpr RailExits kExits[10] = {{0, 0, -1, 0, 0, 1},  {-1, 0, 0, 1, 0, 0},  {-1, -1, 0, 1, 0, 0}, {-1, 0, 0, 1, -1, 0}, {0, 0, -1, 0, -1, 1},
                                  {0, -1, -1, 0, 0, 1}, {0, 0, 1, 1, 0, 0},   {0, 0, 1, -1, 0, 0},  {0, 0, -1, -1, 0, 0}, {0, 0, -1, 1, 0, 0}};

// The height of the rail's top under the point (px, pz), the rail being the block (cx, cy, cz) of this shape: a flat rail is a sixteenth of a
// block up; a slope climbs a block over its block, so it is that sixteenth plus how far along the ramp the point has come (the same heights as
// OldMinecartBehavior.getPos).
double railHeightOn(RailShape shape, int cx, int cy, int cz, double px, double pz) {
    const double height = static_cast<double>(cy) + MinecartBody::kRailTop;
    if (!railShapeAscends(shape)) return height;
    double along = 0.0;
    switch (shape) {
        case RailShape::AscendingEast: along = px - static_cast<double>(cx); break;  // low at the west end, high at the east
        case RailShape::AscendingWest: along = 1.0 - (px - static_cast<double>(cx)); break;
        case RailShape::AscendingSouth: along = pz - static_cast<double>(cz); break;
        case RailShape::AscendingNorth: along = 1.0 - (pz - static_cast<double>(cz)); break;
        default: break;
    }
    return height + std::clamp(along, 0.0, 1.0);
}

}  // namespace

void connectRail(const BlockRegistry& registry, int x, int y, int z, const std::function<Block(int, int, int)>& at, const std::function<void(int, int, int, Block)>& set, bool powered,
                 bool first) {
    if (!isRail(registry, at(x, y, z))) return;
    RailState(registry, {x, y, z}, at, &set).place(powered, first);
}

int railNeighbourCount(const BlockRegistry& registry, int x, int y, int z, const std::function<Block(int, int, int)>& at) {
    int count = 0;
    for (const auto& [dx, dz] : {std::pair{0, -1}, std::pair{0, 1}, std::pair{-1, 0}, std::pair{1, 0}}) {
        count += isRail(registry, at(x + dx, y, z + dz)) || isRail(registry, at(x + dx, y + 1, z + dz)) || isRail(registry, at(x + dx, y - 1, z + dz));
    }
    return count;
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

// MinecartFurnace.applyNaturalSlowdown and calculateNewPushAlong: with a push, the speed is kept at 0.8 of itself and the push added, and the push is turned
// to run along the way the cart moves (Vec3.projectedOn, normalize, scale to its own length). With none it only loses 2% of its speed.
bool MinecartBody::applyFurnacePush() {
    if (!furnace) return false;
    const double pushSq = pushX * pushX + pushZ * pushZ;
    if (pushSq <= 1e-7) {
        vx *= 0.98;
        vz *= 0.98;
        return false;
    }
    const double moveSq = vx * vx + vz * vz;
    if (pushSq > 1e-4 && moveSq > 1e-3) {
        const double dot = pushX * vx + pushZ * vz;
        const double sign = dot > 0.0 ? 1.0 : dot < 0.0 ? -1.0 : 0.0;
        const double moveLen = std::sqrt(moveSq), pushLen = std::sqrt(pushSq);
        pushX = sign * vx / moveLen * pushLen;
        pushZ = sign * vz / moveLen * pushLen;
    }
    // In water the whole motion, push and all, is scaled to a tenth (MinecartFurnace.applyNaturalSlowdown).
    const double wet = inWater ? 0.1 : 1.0;
    vx = (vx * 0.8 + pushX) * wet;
    vz = (vz * 0.8 + pushZ) * wet;
    return true;
}

// Off a rail: AbstractMinecart.applyGravity (0.04 a tick, 0.005 in water) and AbstractMinecart.comeOffTrack: the speed is held to the top speed,
// halved on the ground, moved, and in the air slowed to 0.95 of itself (getAirDrag). A furnace's push is not used off the rail.
void MinecartBody::fall(const Level& level) {
    vy -= inWater ? 0.005 : 0.04;
    // Entity.move: a cart in the air counts the blocks it falls; the tick it lands, that is what it fell (causeFallDamage).
    if (!onGround && vy < 0.0) fallDistance += static_cast<float>(-vy);
    double cap = furnace ? (inWater ? maxSpeed * 0.5 * 0.75 : maxSpeed * 0.5) : (inWater ? maxSpeed * 0.5 : maxSpeed);
    vx = std::clamp(vx, -cap, cap);
    vz = std::clamp(vz, -cap, cap);
    if (onGround) {
        vx *= 0.5;
        vy *= 0.5;
        vz *= 0.5;
    }
    move(level);
    if (onGround && fallDistance > 0.0f) {
        landedFall = fallDistance;
        fallDistance = 0.0f;
    }
    if (!onGround) {
        vx *= 0.95;
        vy *= 0.95;
        vz *= 0.95;
    }
}

// VehicleEntity.hurtServer: the way it is hit flips, it shakes for ten ticks, and the blow counts ten times its damage.
void MinecartBody::hurt(float amount) {
    hurtDir = -hurtDir;
    hurtTime = 10;
    damage += amount * 10.0f;
}

void MinecartBody::tick(const Level& level, const RailSignal& powered, bool ridden, double riderX, double riderZ) {
    if (hurtTime > 0) --hurtTime;
    if (damage > 0.0f) damage = std::max(0.0f, damage - 1.0f);
    landedFall = 0.0f;  // (a landing is told for the tick it happens in only)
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
    fallDistance = 0.0f;  // (AbstractMinecart.moveAlongTrack: a cart on a rail has not fallen)
    onPoweredRail = isPoweredRail(registry, railBlock);
    onDetectorRail = isDetectorRail(registry, railBlock);
    // PoweredRailBlock.isRailPowered: redstone power at the rail or at the block above it (a redstone block laid over a rail lights it).
    // (The "powered" state carries the power along a line of them: world/redstone.cpp.)
    if (onPoweredRail) poweredRailLit = registry.get(railBlock, "powered") == "true" || (powered && (powered(rx, ry, rz) > 0 || powered(rx, ry + 1, rz) > 0));

    // OldMinecartBehavior.getPos: the height of the rail under a point, read from the rail in the block the point is in (or one up or down from
    // the cart's own rail level), none if there is no rail there.
    const auto heightUnder = [&](double px, double pz) -> std::optional<double> {
        const int cx = mthFloor(px), cz = mthFloor(pz);
        for (const int dy : {0, 1, -1}) {
            if (const std::optional<RailShape> s = railShapeOf(registry, level.block(cx, ry + dy, cz))) return railHeightOn(*s, cx, ry + dy, cz, px, pz);
        }
        return std::nullopt;
    };

    // OldMinecartBehavior.moveAlongTrack first pulls a cart on a slope down it by 1/128 a tick (a fifth of that in water).
    const double slide = 0.0078125 * (inWater ? 0.2 : 1.0);
    if (railShape == RailShape::AscendingEast) vx -= slide;
    else if (railShape == RailShape::AscendingWest) vx += slide;
    else if (railShape == RailShape::AscendingNorth) vz += slide;
    else if (railShape == RailShape::AscendingSouth) vz -= slide;

    const RailExits& exits = kExits[static_cast<int>(railShape)];
    // The speed is turned to run along the rail, whichever way it was going of the two.
    double dirX = exits.bx - exits.ax, dirZ = exits.bz - exits.az;
    const double length = std::hypot(dirX, dirZ);
    dirX /= length;
    dirZ /= length;
    if (vx * dirX + vz * dirZ < 0.0) {
        dirX = -dirX;
        dirZ = -dirZ;
    }
    applyFurnacePush();
    double speed = std::min(2.0, std::hypot(vx, vz));
    // OldMinecartBehavior.moveAlongTrack: a rider who walks while the cart is nearly standing still (speed squared under 0.01) pushes it a thousandth
    // of a block a tick the way they go, and that push stops the rail from halting it this tick. The push is kept (below) for the next tick.
    const bool pushed = ridden && (riderX != 0.0 || riderZ != 0.0) && speed * speed < 0.01;
    if (onPoweredRail && !poweredRailLit && !pushed) {
        // An unpowered powered rail brakes the cart: a slower one stops, a faster one loses half its speed (OldMinecartBehavior's haltTrack).
        speed = speed < 0.03 ? 0.0 : speed * 0.5;
    }
    // The height under the cart before it moves (OldMinecartBehavior.moveAlongTrack's oldPos), read where it is, before it is put on the line.
    const std::optional<double> startHeight = heightUnder(x, z);
    // And the cart is put on the line between the rail's two ends.
    const double x0 = rx + 0.5 + exits.ax * 0.5, z0 = rz + 0.5 + exits.az * 0.5;
    const double lineX = (exits.bx - exits.ax) * 0.5, lineZ = (exits.bz - exits.az) * 0.5;
    const double onLine = lineX == 0.0 ? z - rz : lineZ == 0.0 ? x - rx : ((x - x0) * lineX + (z - z0) * lineZ) * 2.0;
    x = x0 + lineX * onLine;
    z = z0 + lineZ * onLine;
    // NewMinecartBehavior.getMaxSpeed: a plain cart's top speed is halved in water; MinecartFurnace.getMaxSpeed halves it again on dry rail
    // and takes three quarters of it in water.
    const double base = inWater ? maxSpeed * 0.5 : maxSpeed;
    // OldMinecartBehavior.moveAlongTrack: only the distance moved is held to the top speed, and a cart with a rider moves 0.75 of its speed. The
    // speed the cart keeps (the next tick's) is not capped, so a cart that comes down a hill faster than the top speed slows from there.
    const double cap = furnace ? base * (inWater ? 0.75 : 0.5) : base;
    const double moved = std::min(speed * (ridden ? 0.75 : 1.0), cap);

    // It rides the rail: no fall, and the block under it carries it along the rail.
    vy = 0.0;
    vx = moved * dirX;
    vz = moved * dirZ;
    move(level);
    // A wall that stopped the cart has taken its speed along that axis (move zeroes it).
    const bool keepX = vx != 0.0, keepZ = vz != 0.0;
    // AbstractMinecart.applyNaturalSlowdown: the friction, and 0.95 more of the speed in water.
    speed *= (ridden ? kFrictionRidden : kFriction) * (inWater ? 0.95 : 1.0);
    // OldMinecartBehavior.moveAlongTrack: the rail's height change over the move adds to the speed, 5% of the drop (a cart going down a slope
    // gains, one going up loses); a speed turned negative sends the cart back the way it came.
    if (const std::optional<double> endHeight = heightUnder(x, z); startHeight && endHeight) speed += (*startHeight - *endHeight) * 0.05;
    // The speed it keeps goes on to the next tick, unless a wall took it.
    if (keepX) vx = speed * dirX;
    if (keepZ) vz = speed * dirZ;
    if (pushed) {  // (the push is in the velocity the next tick reads, so it also decides which way a cart at rest goes off)
        vx += riderX * kRiderPush;
        vz += riderZ * kRiderPush;
    }
    onGround = true;  // (the rail holds it up, whether or not the move was stopped by a wall)
    // Past an end of this rail, it goes on the way that end faces and is put on the line of the rail it has entered.
    if (const int nx = mthFloor(x), nz = mthFloor(z); (nx != rx || nz != rz) && speed != 0.0 && !horizontalCollision) {
        const double step = std::hypot(vx, vz);
        const double moveX = static_cast<double>(nx - rx), moveZ = static_cast<double>(nz - rz);
        std::optional<RailShape> nextShape;
        for (const int dy : {0, 1, -1}) {
            nextShape = railShapeOf(registry, level.block(nx, ry + dy, nz));
            if (nextShape) break;
        }
        if (nextShape) {
            const RailExits& next = kExits[static_cast<int>(*nextShape)];
            const double x0 = nx + 0.5 + next.ax * 0.5, z0 = nz + 0.5 + next.az * 0.5;
            const double lineX = (next.bx - next.ax) * 0.5, lineZ = (next.bz - next.az) * 0.5;
            if (lineX == 0.0) {
                x = nx + 0.5;
            } else if (lineZ == 0.0) {
                z = nz + 0.5;
            } else {
                const double t = ((x - x0) * lineX + (z - z0) * lineZ) / (lineX * lineX + lineZ * lineZ);
                x = x0 + lineX * t;
                z = z0 + lineZ * t;
            }
            double dirX = next.bx - next.ax, dirZ = next.bz - next.az;
            const double length = std::hypot(dirX, dirZ);
            dirX /= length;
            dirZ /= length;
            if (moveX * dirX + moveZ * dirZ < 0.0) {
                dirX = -dirX;
                dirZ = -dirZ;
            }
            vx = step * dirX;
            vz = step * dirZ;
        } else {
            vx = step * moveX;
            vz = step * moveZ;
        }
    }

    // OldMinecartBehavior.moveAlongTrack's powerTrack: a lit powered rail adds 0.06 to a cart going faster than 0.01 along it, in the way it
    // goes. A cart that is (nearly) standing still on a flat lit rail is kicked 0.02 away from the redstone conductor beside it (a solid block
    // that carries power; the game's isRedstoneConductor is read here as an opaque cube).
    if (onPoweredRail && poweredRailLit) {
        if (std::fabs(speed) > 0.01) {
            vx += std::copysign(kPoweredPush, speed) * dirX;
            vz += std::copysign(kPoweredPush, speed) * dirZ;
        } else {
            const auto conductor = [&](int cx, int cy, int cz) { return registry.state(level.block(cx, cy, cz)).has(kStateOpaqueCube); };
            if (railShape == RailShape::EastWest) {
                if (conductor(rx - 1, ry, rz)) vx = kLaunched;
                else if (conductor(rx + 1, ry, rz)) vx = -kLaunched;
            } else if (railShape == RailShape::NorthSouth) {
                if (conductor(rx, ry, rz - 1)) vz = kLaunched;
                else if (conductor(rx, ry, rz + 1)) vz = -kLaunched;
            }
        }
    }

    // How high the rail stands under the cart, in the block it is in now (a flat rail a sixteenth up, a slope by how far along the ramp it is).
    y = heightUnder(x, z).value_or(static_cast<double>(ry) + kRailTop);

    // The way the cart points follows the way it goes (AbstractMinecart's atan2(dx, dz) measured on the model's own axis: the cart's
    // length is along x, so 0 degrees is east and 90 south, which is what AbstractMinecartRenderer turns it by).
    if (std::hypot(vx, vz) > kStill) yaw = wrapDegrees(std::atan2(vz, vx) * kRadToDeg);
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
