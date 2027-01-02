#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

namespace falcon {

// A rail's shape, the game's RailShape (`rail[shape=north_south]`): the two straight ones, the four that climb a block, and the four a
// corner takes. A cart in this port follows a straight or an ascending rail; a corner's two curved shapes are known (so that a corner is not
// read as a straight rail) but a cart is not carried round them yet.
enum class RailShape : std::uint8_t {
    NorthSouth,
    EastWest,
    AscendingEast,
    AscendingWest,
    AscendingNorth,
    AscendingSouth,
    SouthEast,
    SouthWest,
    NorthEast,
    NorthWest,
};

// RailShape.isAscending: the rail climbs from one end of its block to the other.
[[nodiscard]] bool railShapeAscends(RailShape shape);
// Whether a cart on this shape runs along z (north_south and the two that climb along it) rather than along x.
[[nodiscard]] bool railShapeRunsAlongZ(RailShape shape);

// The shape of a rail block state, or nothing if the block is not one of the four rails.
[[nodiscard]] std::optional<RailShape> railShapeOf(const BlockRegistry& registry, Block block);
[[nodiscard]] bool isRail(const BlockRegistry& registry, Block block);
// The powered rail, which pushes a cart when lit and brakes it when not.
[[nodiscard]] bool isPoweredRail(const BlockRegistry& registry, Block block);
// DetectorRailBlock: the rail that gives a signal while a cart stands on it.
[[nodiscard]] bool isDetectorRail(const BlockRegistry& registry, Block block);

// RailState: the rail at (x, y, z) takes the shape that joins it to the rails around it (straight, up a slope, or for a plain rail round a
// corner), and the rails it now meets turn to meet it. `first` is true as it is put down (BaseRailBlock.updateDir); `powered` says a signal
// reaches it, which is what picks the branch at a junction.
void connectRail(const BlockRegistry& registry, int x, int y, int z, const std::function<Block(int, int, int)>& at, const std::function<void(int, int, int, Block)>& set, bool powered, bool first);
// RailState.countPotentialConnections: how many of the four sides have a rail (level, one up or one down).
[[nodiscard]] int railNeighbourCount(const BlockRegistry& registry, int x, int y, int z, const std::function<Block(int, int, int)>& at);

// The power at a place: the strength of the redstone signal reaching the block there (GameSession asks its Redstone; a lot of 0 is silence).
using RailSignal = std::function<int(int, int, int)>;

// A minecart (or one of the five that carry cargo) on this machine: AbstractMinecart's own tick. On a rail it moves along the rail's shape,
// is slowed by its own friction, gathers speed down a slope and loses it up one, is pushed by a powered rail that has redstone power and held
// on a slope by one that has none; a rider only pushes a cart that stands still. Off a rail it falls like an entity. Its box is 0.98 by 0.7 of a block.
//
// The cart is not simulated by the server that owns a world of this computer: like a boat, the first player to sit in it is the one that
// moves it, and the game's own client does the same.
class MinecartBody {
public:
    static constexpr double kWidth = 0.98;
    static constexpr double kHeight = 0.7;
    // The game rule max_minecart_speed is 8 blocks a second: a cart's speed along its rail is held to 0.4 of a block a tick.
    static constexpr double kMaxSpeed = 0.4;
    // Where the cart sits on a rail: a sixteenth of a block up, the thickness of the rail it rides.
    static constexpr double kRailTop = 0.0625;
    // Where a rider sits on it: the cart's passenger attachment (0.1875 up) less the player's own 0.6.
    static constexpr double kRiderHeight = 0.1875 - 0.6;

    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;  // per tick
    float yaw = 0.0f;    // degrees: the way the cart points, along its rail (0 south, 90 west, 180 north, 270 east)
    float tilt = 0.0f;   // degrees it tips down a slope (what AbstractMinecartRenderer turns it by), 0 on flat rail
    bool onGround = false;
    bool horizontalCollision = false;
    bool onRails = false;
    // The rail the cart is on this tick: its block, its shape, and what kind of rail it is (the session presses a detector rail under a cart
    // and lights a powered one).
    std::array<int, 3> railCell{};
    RailShape railShape = RailShape::NorthSouth;
    bool onPoweredRail = false;
    bool poweredRailLit = false;
    bool onDetectorRail = false;
    // MinecartFurnace: a furnace cart is pushed along the way it was fuelled (its push is kept and turned to its movement); the session sets furnace.
    bool furnace = false;
    // The cart is in water (the session says so): the top speed is halved (NewMinecartBehavior.getMaxSpeed), and a furnace's push is slowed to a tenth.
    bool inWater = false;
    // The top speed per tick: the game rule max_minecart_speed (blocks a second) over 20; the session sets it from the rule.
    double maxSpeed = kMaxSpeed;
    double pushX = 0.0, pushZ = 0.0;

    // VehicleEntity's damage: a blow adds ten times its damage; at more than 40 the cart breaks into its item. It heals a point a tick;
    // hurtTime is the ten ticks of the blow's shake.
    float damage = 0.0f;
    int hurtTime = 0;
    int hurtDir = 1;

    // Entity.fallDistance: the blocks the cart has fallen off its rail since it last stood on something. landedFall is what it fell the tick
    // it landed (0 otherwise): MinecartTNT.causeFallDamage blows a TNT cart up when that is three blocks or more.
    float fallDistance = 0.0f;
    float landedFall = 0.0f;

    // One game tick. `powered` says whether the redstone at a place reaches a rail there; `ridden` is whether the player sits in it (a ridden
    // cart keeps more of its speed, as the game's does). `riderX`/`riderZ` are the rider's move intent on the ground (the keys turned with the
    // yaw, to a length of one; zero for none): a rider pushes a cart that stands still (ServerPlayer.getLastClientMoveIntent).
    void tick(const Level& level, const RailSignal& powered, bool ridden, double riderX = 0.0, double riderZ = 0.0);
    [[nodiscard]] Aabb boundingBox() const;
    // Whether the cart, where it is now, would be inside a block: what MinecartItem checks before it puts a cart down, and what a cart that
    // runs into a wall is stopped by.
    [[nodiscard]] bool collides(const Level& level) const;
    // Where a rider sits (Entity.positionRider on a cart's passenger attachment).
    [[nodiscard]] std::array<double, 3> seat() const;

    // VehicleEntity.hurtServer: a blow lands (the cart shakes, its damage grows by ten times the blow).
    void hurt(float amount);

private:
    // Entity.move for the cart's box: what it is stopped by, and the speed it loses there.
    void move(const Level& level);
    // Off a rail: gravity and the drag of the air or the ground.
    void fall(const Level& level);
    // MinecartFurnace.applyNaturalSlowdown: returns true when the push took the place of the drag (a furnace with a push).
    bool applyFurnacePush();
};

}  // namespace falcon
