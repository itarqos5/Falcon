#pragma once

#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"

#include <cstdint>

namespace falcon {

// The keys that steer a boat: the rider's left, right, forward and back (AbstractBoat.setInput).
struct BoatInput {
    bool left = false;
    bool right = false;
    bool up = false;
    bool down = false;
};

// Where a boat is, as AbstractBoat.Status says: afloat, under the surface (still or flowing water), on the ground, or in the air.
enum class BoatStatus : std::uint8_t { InWater, UnderWater, UnderFlowingWater, OnLand, InAir };

// A boat (or raft) driven by the player on this machine, with the game's own motion: AbstractBoat.tick as the driver's client runs it (the status from the water and ground round
// it, floatBoat, controlBoat and the move). The server does not move a boat that a player rides: it checks what this says.
// Not in this port: bubble columns, the damage of a hard landing (which only the server deals), and other entities that push.
class BoatBody {
public:
    static constexpr double kWidth = 1.375;
    static constexpr double kHeight = 0.5625;

    double x = 0.0, y = 0.0, z = 0.0;
    float yaw = 0.0f;                // degrees, as the player's
    double vx = 0.0, vy = 0.0, vz = 0.0;  // per tick
    float deltaRotation = 0.0f;      // how fast it is turning, degrees a tick
    bool onGround = false;
    bool horizontalCollision = false;
    bool paddleLeft = false, paddleRight = false;  // what the paddles do (ServerboundPaddleBoatPacket)
    // VehicleEntity's damage: a blow adds ten times its damage; at more than 40 the boat breaks (four bare-handed blows, one
    // sword blow). It heals a point a tick; hurtTime is the ten ticks of the blow's shake and hurtDir which way it rocks.
    float damage = 0.0f;
    int hurtTime = 0;
    int hurtDir = 1;

    int underwaterTicks = 0;         // AbstractBoat.outOfControlTicks: at 60 it throws its riders out
    bool playerAboard = false;       // (a bubble column throws a boat with a player in it higher)
    bool ejectRiders = false;        // set by a tick in which a bubble column dragged the boat under

    // Whether the last tick's stroke of a paddle (0 left, 1 right) is one that is heard: once a turn, as it passes a quarter of the way round.
    [[nodiscard]] bool stroke(int paddle) const { return stroke_[paddle == 0 ? 0 : 1]; }

    // VehicleEntity.hurtServer: a blow lands (the boat rocks, its damage grows). The caller breaks it when the damage passes 40.
    void hurt(float amount);

    // One game tick with the keys the rider holds.
    void tick(const Level& level, const BoatInput& input);
    [[nodiscard]] Aabb boundingBox() const;
    // Whether the boat, where it is now, would be inside a block: BoatItem checks this before it puts a boat down.
    [[nodiscard]] bool collides(const Level& level) const;
    [[nodiscard]] BoatStatus status() const { return status_; }

    // Where a rider sits (AbstractBoat.getPassengerAttachmentPoint and Entity.positionRider): above the boat's floor by a third of its height (0.889 of it for a raft), the first of
    // two a little forward and the second back, turned with the boat; less the player's own attachment of 0.6. `index` is the rider's place, `riders` how many there are.
    // An Animal with another rider sits a fifth further along (AbstractBoat.getPassengerAttachmentPoint: offset += 0.2), so two animals sit at 0.4 and -0.4.
    [[nodiscard]] std::array<double, 3> seat(bool raft, int index, int riders, bool chest = false, bool animal = false) const;

    // How far a paddle has rowed (radians), between the last two ticks as AbstractBoat.getRowingTime gives it: 0 while the paddle is still. `paddle` is 0 for the left, 1 for the
    // right. The renderer turns the paddles by this.
    [[nodiscard]] float rowingTime(int paddle, float partialTick) const;

private:
    [[nodiscard]] BoatStatus findStatus(const Level& level);
    [[nodiscard]] bool checkInWater(const Level& level);
    [[nodiscard]] bool underwaterStatus(const Level& level, BoatStatus& out);
    [[nodiscard]] float waterLevelAbove(const Level& level) const;
    [[nodiscard]] float groundFriction(const Level& level) const;
    void floatBoat(const Level& level);
    void controlBoat(const BoatInput& input);
    void move(const Level& level);
    void bubbleColumn(const Level& level);

    BoatStatus status_ = BoatStatus::InAir;
    BoatStatus oldStatus_ = BoatStatus::InAir;
    double waterLevel_ = 0.0;
    float landFriction_ = 0.0f;
    double lastYd_ = 0.0;
    int bubbleTicks_ = 0;
    bool bubbleDown_ = false;
    bool stroke_[2] = {false, false};
    float paddlePositions_[2] = {0.0f, 0.0f};  // radians each paddle has rowed (AbstractBoat.paddlePositions; PADDLE_SPEED a tick while it rows)
};

// The top of the water in a block (where a boat put down over it sits), or false if it is not water. `surface` is the world height of the fluid's top.
[[nodiscard]] bool boatWaterSurfaceAt(const Level& level, int bx, int by, int bz, double& surface);

}  // namespace falcon
