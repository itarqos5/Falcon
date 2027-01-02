#pragma once

// What the Ender Dragon keeps that no other creature does: the record of where it has flown (the game's DragonFlightHistory, which its neck and
// tail are posed from), the eight boxes a blow can land on (EnderDragonPart), and what its current phase is doing. The AI is in world/mob_dragon.cpp.

#include "falcon/world/collision_shapes.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace falcon {

// EnderDragonPhase's ids.
enum DragonPhaseId : int {
    kDragonHolding = 0,
    kDragonStrafe = 1,
    kDragonLandingApproach = 2,
    kDragonLanding = 3,
    kDragonTakeoff = 4,
    kDragonFlaming = 5,
    kDragonScanning = 6,
    kDragonAttacking = 7,
    kDragonCharging = 8,
    kDragonDying = 9,
    kDragonHovering = 10,
};
[[nodiscard]] constexpr bool dragonSits(int phase) { return (phase >= kDragonFlaming && phase <= kDragonAttacking) || phase == kDragonHovering; }

struct DragonFlightHistory {
    struct Sample {
        double y = 0.0;
        float yRot = 0.0f;
    };
    std::array<Sample, 64> samples{};
    int head = -1;

    void record(double y, float yRot) {
        const Sample sample{y, yRot};
        if (head < 0) samples.fill(sample);
        head = (head + 1) & 63;
        samples[static_cast<std::size_t>(head)] = sample;
    }
    [[nodiscard]] Sample get(int delay) const { return samples[static_cast<std::size_t>((head - delay) & 63)]; }
    [[nodiscard]] Sample get(int delay, float partial) const {
        const Sample a = get(delay), b = get(delay + 1);
        const float turn = static_cast<float>(std::remainder(static_cast<double>(a.yRot - b.yRot), 360.0));
        return {b.y + (a.y - b.y) * static_cast<double>(partial), b.yRot + turn * partial};
    }
};

// The parts in the game's order: head, neck, body, three of tail, two wings. Only the head and the neck take a blow in full.
inline constexpr int kDragonHead = 0, kDragonNeck = 1, kDragonBody = 2, kDragonWingLeft = 6, kDragonWingRight = 7;

struct DragonPart {
    double x = 0.0, y = 0.0, z = 0.0;  // the middle of its foot
    float width = 1.0f, height = 1.0f;
    [[nodiscard]] Aabb box() const {
        const double half = static_cast<double>(width) / 2.0;
        return {x - half, y, z - half, x + half, y + static_cast<double>(height), z + half};
    }
};

struct DragonState {
    DragonFlightHistory history;
    std::array<DragonPart, 8> parts{{{0, 0, 0, 1.0f, 1.0f}, {0, 0, 0, 3.0f, 3.0f}, {0, 0, 0, 5.0f, 3.0f}, {0, 0, 0, 2.0f, 2.0f},
                                     {0, 0, 0, 2.0f, 2.0f}, {0, 0, 0, 2.0f, 2.0f}, {0, 0, 0, 4.0f, 2.0f}, {0, 0, 0, 4.0f, 2.0f}}};
    int struckPart = kDragonBody;  // the part the next blow lands on (the crosshair or a shot picks it; a blast hits the body)
    float yRotA = 0.0f;            // the turn it carries from tick to tick
    bool inWall = false;           // something it cannot break is in its head, neck or body: it slows
    bool strafeNext = false;       // a crystal was just broken: the holding pattern turns on whoever did it
    // The 24 points it flies between, placed once over the ground, and the path it is on.
    bool nodesPlaced = false;
    std::array<std::array<int, 3>, 24> nodes{};
    bool hasPath = false;
    std::vector<std::array<int, 3>> path;
    std::size_t pathAt = 0;
    [[nodiscard]] bool pathDone() const { return pathAt >= path.size(); }
    bool hasTarget = false;
    std::array<double, 3> target{};
    // What the phases remember (each phase object of the game is kept for the dragon's whole life).
    bool clockwise = false, strafeClockwise = false;
    int fireballCharge = 0;
    int clock = 0;  // attackingTicks, flameTicks, scanningTime, timeSinceCharge or the death phase's time
    bool firstTick = false;
    int growlTime = 100;
};

}  // namespace falcon
