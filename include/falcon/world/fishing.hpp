#pragma once

// The fishing bobber a cast rod leaves in the water (the game's FishingHook), on its own: how it flies and floats, how long it waits
// for a bite, how long the bite can be answered, and what makes the water it waits in "open" (which is what decides whether the
// fishing loot table may roll its treasure). No world and no graphics card, so a test can step it: src/game/game_session_fishing.cpp
// is the part that casts it in a world, rolls the loot and draws it.

#include "falcon/world/weather.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <random>
#include <vector>

namespace falcon {

namespace fishing {

// FishingHook.tick: the bobber falls 0.03 a tick out of the water, and its motion is kept at 0.92 of itself at the end of every tick.
inline constexpr double kGravity = 0.03;
inline constexpr double kDrag = 0.92;
// Where a cast starts: 0.3 blocks in front of the player, at eye height, thrown at 0.6 blocks a tick (the FishingHook constructor).
inline constexpr double kCastReach = 0.3;
inline constexpr double kCastSpeed = 0.6;
// FishingHook's own numbers (its constructor): the wait for a fish to be lured, the wait for it to come to the hook, and the bite.
inline constexpr int kMinLureTicks = 100;
inline constexpr int kMaxLureTicks = 600;
inline constexpr int kMinApproachTicks = 20;
inline constexpr int kMaxApproachTicks = 80;
inline constexpr int kMinBiteTicks = 20;  // FishingHook.catchingFish: nibble = Mth.nextInt(random, 20, 40)
inline constexpr int kMaxBiteTicks = 40;
inline constexpr int kMaxGroundTicks = 1200;  // FishingHook.life: a bobber left lying on the ground for a minute is gone
inline constexpr int kMaxDistance = 32;       // FishingHook.shouldStopFishing: more than 32 blocks from the player and it is gone
// FishingHook.retrieve: a caught fish gives 1 to 6 experience points, and the rod wears a point (two for a bobber lifted off the ground).
inline constexpr int kMinCatchExperience = 1;
inline constexpr int kMaxCatchExperience = 6;
// The bobber's box is a quarter of a block: `middle` is its centre, and the game's own y (where it floats, and where the water under it
// is asked for) is the bottom of that box.
inline constexpr double kMiddle = 0.125;

// Mth.nextInt(random, min, max): the whole numbers from min to max, both ends included.
inline int nextInt(std::mt19937& random, int min, int max) { return std::uniform_int_distribution<int>(min, max)(random); }
// RandomSource.nextFloat(): 0 up to (not including) 1.
inline double nextFloat(std::mt19937& random) { return static_cast<double>(std::uniform_real_distribution<float>(0.0f, 1.0f)(random)); }

// What FishingHook.getOpenWaterTypeForBlock sees in one block of the 5x5x4 volume round the bobber.
enum class WaterCell : std::uint8_t {
    Air,         // open air: the game calls that ABOVE_WATER, and it is not open water
    Water,       // water that is not a source, or a source with something in it (a waterlogged slab)
    OpenSource,  // a source of water with no shape of its own (plain water, kelp, seagrass): INSIDE_WATER
};

// FishingHook.calculateOpenWater: the 5x5 area round the bobber, at four levels from one below it to two above. Each level must be all
// one thing - sources of water with nothing in them, or open air (lily pads count as air) - with the water under the air and never the
// other way about, and the lowest level water. `cellAt(x, y, z)` says what each block is.
template <typename CellAt>
[[nodiscard]] bool isOpenWater(int bx, int by, int bz, CellAt&& cellAt) {
    bool below = false, air = false;  // a level has been judged; a level of air has been met
    for (int dy = -1; dy <= 2; ++dy) {
        WaterCell layer = WaterCell::Water;
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dz = -2; dz <= 2; ++dz) {
                const WaterCell cell = cellAt(bx + dx, by + dy, bz + dz);
                if (dx == -2 && dz == -2) layer = cell;
                if (cell == WaterCell::Water || cell != layer) return false;
            }
        }
        if (layer == WaterCell::Air) {
            if (!below) return false;
            air = true;
        } else if (air) {
            return false;
        }
        below = true;
    }
    return true;
}

}  // namespace fishing

// What the bobber asks of the world it hangs in, once a tick.
struct FishingLevel {
    // The water of the block that (x, y, z) is in, and how high its top stands in the world. False when it holds no water the bobber
    // can float on. (The game asks about the block the hook's own position is in: the bottom of its box, not its middle.)
    std::function<bool(double x, double y, double z, double& top)> water;
    // Whether the bobber's own little box at that point is inside a block's collision shape (the ground, a wall).
    std::function<bool(double x, double y, double z)> blocked;
    // FishingHook.calculateOpenWater for the block the bobber floats over.
    std::function<bool(int x, int y, int z)> openWater;
    // Whether the weather falls on a block (Level.isRainingAt) and whether the sky is open over it (Level.canSeeSky): the wait for a fish
    // is shorter in the rain and longer under a roof. Unset: no weather to tell, and the wait moves a tick every tick.
    std::function<bool(int x, int y, int z)> rainsHere;
    std::function<bool(int x, int y, int z)> seeSky;
};

// The bobber of a cast fishing rod (FishingHook), with the game's own motion and its own clock: it flies out, lands on water, floats,
// and after a while a fish bites it (a dip and a splash) for a moment that a right click must answer.
struct FishingBobber {
    enum class State : std::uint8_t { Flying, Floating };  // FishingHook.FishHookState, without the hooked-in-an-entity one

    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;  // per tick, as the game's delta movement
    double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, for the frames between ticks
    State state = State::Flying;
    bool onGround = false;
    bool openWater = true;        // FishingHook.openWater: the flag the loot table's treasure entries are rolled by
    int outOfWaterTicks = 0;      // FishingHook.outOfWaterTime
    int lureTicks = 0;            // FishingHook.timeUntilLured: the wait for a fish to be lured to the hook
    int approachTicks = 0;        // FishingHook.timeUntilHooked: the wait for it to come to the bobber
    int biteTicks = 0;            // FishingHook.nibble: the dip a right click reels in, and how long it lasts
    int groundTicks = 0;          // FishingHook.life
    int dimension = 0;            // the dimension it was cast in (a bobber does not swim through a portal)
    int timeReductionTicks = 0;   // lure: what the rod takes off the wait it rolls (the data's fishing_time_reduction, five seconds a level)
    double fishAngle = 0.0;       // FishingHook.fishAngle: the degrees the wake points, which wander while a fish is on its way
    // A particle the wake of this tick puts out (FishingHook.catchingFish's sendParticles). The bobber has no particle system, so the
    // caller spawns these and clears the list before each tick.
    struct WakeParticle {
        const char* name;
        double x, y, z;
        double vx, vy, vz;
    };
    std::vector<WakeParticle> wake;

    [[nodiscard]] bool biting() const { return biteTicks > 0; }  // a right click now catches something
    [[nodiscard]] bool floating() const { return state == State::Floating; }
    // Left lying on the ground for a minute (FishingHook.life >= 1200): the game discards it.
    [[nodiscard]] bool wornOut() const { return onGround && groundTicks >= fishing::kMaxGroundTicks; }

    // One game tick. `random` is the world's (the same one the rest of the game's rolls use). True on the tick a fish bites: the
    // caller plays the splash.
    bool tick(const FishingLevel& level, std::mt19937& random) {
        xo = x;
        yo = y;
        zo = z;
        groundTicks = onGround ? groundTicks + 1 : 0;  // FishingHook.tick: its life counts the ticks on the ground, and starts again off it
        double top = 0.0;
        const bool inWater = level.water != nullptr && level.water(x, y - fishing::kMiddle, z, top);
        if (state == State::Flying) {
            if (inWater) {  // FishingHook.tick: a bobber that reaches water stops dead in it and starts to float
                vx *= 0.3;
                vy *= 0.2;
                vz *= 0.3;
                state = State::Floating;
                onGround = false;
                lureTicks = approachTicks = biteTicks = 0;
                return false;  // (the game returns here, before the drag of the tick)
            }
            vy -= fishing::kGravity;
            move(level);
            if (onGround) vx = vy = vz = 0.0;  // FishingHook.tick: a bobber that touches the ground or a wall stops
            vx *= fishing::kDrag;
            vy *= fishing::kDrag;
            vz *= fishing::kDrag;
            return false;
        }
        // FishingHook's bobbing: the bobber is pulled back to the surface (the further it is from it, the harder) and its sideways
        // motion is damped, so it settles where it fell.
        if (inWater) {
            double d = (y - fishing::kMiddle + vy) - top;
            if (std::abs(d) < 0.01) d += d >= 0.0 ? 0.1 : -0.1;
            vy -= d * fishing::nextFloat(random) * 0.2;
            onGround = false;
        }
        vx *= 0.9;
        vz *= 0.9;
        // The open-water flag, as FishingHook.tick keeps it: true while the bobber waits, judged again as a fish comes in.
        if (biteTicks <= 0 && approachTicks <= 0) {
            openWater = true;
        } else {
            openWater = openWater && outOfWaterTicks < 10 && level.openWater != nullptr &&
                         level.openWater(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y - fishing::kMiddle)), static_cast<int>(std::floor(z)));
        }
        bool bit = false;
        if (inWater) {
            outOfWaterTicks = std::max(0, outOfWaterTicks - 1);
            if (biteTicks > 0) vy -= 0.1 * fishing::nextFloat(random);  // the dip the bite gives
            bit = catchingFish(level, random);
        } else {
            outOfWaterTicks = std::min(10, outOfWaterTicks + 1);
        }
        if (!inWater) vy -= fishing::kGravity;
        move(level);
        if (onGround) vx = vy = vz = 0.0;
        vx *= fishing::kDrag;
        vy *= fishing::kDrag;
        vz *= fishing::kDrag;
        return bit;
    }

    // FishingHook.catchingFish's wake while a fish is on its way: the angle wanders (a triangle of 9.188 degrees either side), and the
    // point over the water below that the angle and the wait reach (a tenth of a block a tick of the wait) is where a bubble rises one
    // time in seven, and two fishing particles leave across the wake.
    void makeWake(const FishingLevel& level, std::mt19937& random) {
        fishAngle += (fishing::nextFloat(random) - fishing::nextFloat(random)) * 9.188;
        const double radians = fishAngle * 0.017453292;
        const double s = std::sin(radians), c = std::cos(radians);
        const double reach = static_cast<double>(approachTicks) * 0.1;
        const double px = x + s * reach, pz = z + c * reach, py = std::floor(y) + 1.0;
        double top = 0.0;
        if (!level.water || !level.water(px, py - 1.0, pz, top)) return;
        if (fishing::nextFloat(random) < 0.15) wake.push_back({"bubble", px, py - 0.1, pz, s, 0.1, c});
        const double fx = s * 0.04, fz = c * 0.04;
        wake.push_back({"fishing", px, py, pz, fz, 0.01, -fx});
        wake.push_back({"fishing", px, py, pz, -fz, 0.01, fx});
    }

    // While the wait runs out a fish now and then splashes on the water a few blocks off, more often as the wait ends.
    void tease(const FishingLevel& level, std::mt19937& random) {
        double chance = 0.15;
        if (lureTicks < 20) chance += (20 - lureTicks) * 0.05;
        else if (lureTicks < 40) chance += (40 - lureTicks) * 0.02;
        else if (lureTicks < 60) chance += (60 - lureTicks) * 0.01;
        if (fishing::nextFloat(random) >= chance) return;
        const double angle = fishing::nextFloat(random) * 360.0 * 0.017453292, reach = (25.0 + fishing::nextFloat(random) * 35.0) * 0.1;
        const double px = x + std::sin(angle) * reach, pz = z + std::cos(angle) * reach, py = std::floor(y) + 1.0;
        double top = 0.0;
        if (!level.water || !level.water(px, py - 1.0, pz, top)) return;
        std::normal_distribution<double> spread(0.0, 1.0);
        for (int i = fishing::nextInt(random, 2, 3); i > 0; --i) wake.push_back({"splash", px + spread(random) * 0.1, py, pz + spread(random) * 0.1, 0.0, 0.0, 0.0});
    }

    // The game's clock of the bite (FishingHook.catchingFish). a tick of the wait is a step of one, two when it rains on the bobber (a
    // quarter of them) and none while the sky is out of sight over it (half of them). True on the tick of the bite.
    bool catchingFish(const FishingLevel& level, std::mt19937& random) {
        int step = 1;
        if (level.rainsHere && level.seeSky) {  // (the two rolls are only drawn when the world can answer: a bobber in a test has no weather)
            const float rainRoll = static_cast<float>(fishing::nextFloat(random));
            const float skyRoll = static_cast<float>(fishing::nextFloat(random));
            const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
            step = weather::fishingStep(rainRoll, level.rainsHere(bx, by + 1, bz), skyRoll, level.seeSky(bx, by + 1, bz));
        }
        if (biteTicks > 0) {  // the bite: a right click within it catches, otherwise the fish is away and the wait starts again
            biteTicks -= 1;  // (FishingHook.catchingFish: the nibble counts down a tick at a time, whatever the rain and the sky say)
            if (biteTicks <= 0) {
                lureTicks = 0;
                approachTicks = 0;
            }
            return false;
        }
        if (approachTicks > 0) {
            approachTicks -= step;
            if (approachTicks > 0) {
                makeWake(level, random);
                return false;
            }
            // The bite: a burst of bubbles and wake at the bobber, and it is pulled under.
            std::normal_distribution<double> spread(0.0, 1.0);
            for (const char* name : {"bubble", "fishing"}) {
                for (int i = 0; i < 6; ++i) {
                    wake.push_back({name, x + spread(random) * 0.25, y - fishing::kMiddle + 0.5, z + spread(random) * 0.25, spread(random) * 0.2, spread(random) * 0.2, spread(random) * 0.2});
                }
            }
            vy = -0.4 * (0.6 + 0.4 * fishing::nextFloat(random));
            biteTicks = fishing::nextInt(random, fishing::kMinBiteTicks, fishing::kMaxBiteTicks);
            return true;
        }
        if (lureTicks > 0) {
            lureTicks -= step;
            tease(level, random);
            if (lureTicks <= 0) {
                approachTicks = fishing::nextInt(random, fishing::kMinApproachTicks, fishing::kMaxApproachTicks);
                fishAngle = fishing::nextFloat(random) * 360.0;
            }
            return false;
        }
        lureTicks = std::max(0, fishing::nextInt(random, fishing::kMinLureTicks, fishing::kMaxLureTicks) - timeReductionTicks);
        return false;
    }

private:
    // The move, in steps small enough that the bobber cannot pass through a block or the water's surface between two of them.
    void move(const FishingLevel& level) {
        const double dx = vx, dy = vy, dz = vz;
        const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
        const int steps = std::max(1, static_cast<int>(std::ceil(length / 0.2)));
        for (int i = 0; i < steps; ++i) {
            x += dx / steps;
            y += dy / steps;
            z += dz / steps;
            if (level.blocked != nullptr && level.blocked(x, y, z)) {
                x -= dx / steps;
                y -= dy / steps;
                z -= dz / steps;
                onGround = true;
                return;
            }
            if (state == State::Flying && level.water != nullptr) {  // (the tick after this one starts the float)
                double top = 0.0;
                if (level.water(x, y - fishing::kMiddle, z, top)) return;
            }
        }
    }
};

}  // namespace falcon
