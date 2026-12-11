#pragma once

#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"

#include <array>
#include <functional>
#include <vector>

namespace falcon {

// The experience a sum of points is dropped as, one orb at a time (ExperienceOrb.award and ExperienceOrb.getExperienceValue): the largest of
// the game's rungs, 2477, 1237, 617, 307, 149, 73, 37, 17, 7, 3, 1, that is not above the amount, then the rest of it the same way. A kill
// worth five points becomes three orbs, of 3, 1 and 1.
[[nodiscard]] int xpOrbValue(int amount);
// ExperienceOrb.award's loop: the value of each orb `amount` points are dropped as, largest first. Empty when there is nothing to drop.
[[nodiscard]] std::vector<int> xpOrbSplit(int amount);

// Player.dropExperience: what a death leaves on the ground — seven points for every level the player had, and a hundred at most. The
// levels themselves are lost with the death (unless keep_inventory is on); this is only what the orbs are worth.
[[nodiscard]] int deathXpPoints(int level);

// What an orb is pulled to and what takes it: the player, as far as an orb cares.
struct XpOrbTarget {
    Aabb reach;                    // the player's box grown by a block: an orb whose box meets it is taken
    std::array<double, 3> eyes{};  // the middle of the eyes, which is where the pull points (ExperienceOrb.tick)
    bool present = false;          // there is a player to fly to (alive, not a spectator); false: the orbs only fall
};
// AABB.inflate(1.0): the box around the player an orb is taken in.
[[nodiscard]] Aabb xpOrbReach(const Aabb& playerBox);
// The velocity an orb gains this tick from the player (ExperienceOrb.tick): nothing at all beyond eight blocks, and towards the middle of
// the eyes otherwise, a tenth of a block a tick at the closest, falling off to nothing at the edge of that reach.
[[nodiscard]] std::array<double, 3> xpOrbAttraction(const std::array<double, 3>& orb, const std::array<double, 3>& eyes);

// An experience orb (ExperienceOrb): a small glowing thing that falls and slides like an item, is pulled to a player within eight blocks,
// is taken by touching them, joins the orbs of its own value that lie within half a block of it, and is gone after five minutes. Positions
// are the middle of its bottom, velocities in blocks a tick.
struct XpOrb {
    static constexpr double kSize = 0.25;  // the box: a quarter of a block across and as high
    static constexpr double kGravity = 0.03;
    static constexpr int kLifetimeTicks = 6000;  // ExperienceOrb.LIFETIME
    static constexpr double kMergeDistance = 0.5;  // ExperienceOrb.ORB_MERGE_DISTANCE
    static constexpr int kMergeAgeTicks = 20;      // (this port's own: a new orb waits a second before it joins another, so one kill stays several orbs for a while)
    static constexpr int kPickupDelayTicks = 2;    // Player.takeXpDelay: two ticks after one orb is taken before another may be

    int value = 1;  // what one orb of it is worth: a rung of xpOrbValue
    int count = 1;  // how many orbs of that value it stands for (ExperienceOrb.count, joined by merging)
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, for drawing between ticks
    int age = 0;
    int id = 0;
    bool onGround = false;

    [[nodiscard]] int points() const { return value * count; }
    [[nodiscard]] Aabb box() const;
    // Which of the sixteen pictures of the game's sheet it shows (ExperienceOrb.icon): they cycle as it ages, which is its whole animation.
    [[nodiscard]] int icon() const { return (age / 4) % 16; }
};

class XpOrbs {
public:
    // One orb of `value` put down at that place, thrown with that velocity. (The game's constructor draws the throw from its own random
    // numbers; here the caller owns them, and award() drops orbs at rest.)
    XpOrb& spawn(int value, double x, double y, double z, double vx, double vy, double vz);
    // ExperienceOrb.award: `points` of experience dropped at a place, as the few orbs its ladder makes of it. An orb of that same value
    // lying within a block that holds one takes one more instead of a new orb being put down (ExperienceOrb.tryMergeToExisting and its
    // canMerge), so five points lie as two orbs (3, and 1 that stands for two) and a heap of kills is a heap of orbs, not a cloud.
    // Returns how many rungs of the ladder it dealt with.
    int award(int points, double x, double y, double z);
    // One game tick for every orb: the pull towards the player, the gravity and the move, the friction and the bounce off the ground,
    // merging, ageing, and taking what touches the player. `collected` is told what an orb handed over (its points) and where, and the orb
    // is gone from the list.
    void tick(const Level& level, const XpOrbTarget& target, const std::function<bool(int chunkX, int chunkZ)>& isChunkRendered = nullptr,
              const std::function<void(int points, const XpOrb& taken)>& collected = nullptr);

    [[nodiscard]] std::vector<XpOrb>& orbs() { return orbs_; }
    [[nodiscard]] const std::vector<XpOrb>& orbs() const { return orbs_; }
    // The orbs of another dimension, or of a save.
    void setOrbs(std::vector<XpOrb> orbs);
    void clear() { orbs_.clear(); }
    // Player.takeXpDelay: the ticks left before another orb may be taken.
    [[nodiscard]] int takeXpDelay() const { return collectDelay_; }

    // ExperienceOrb's merge rule: two orbs of one value whose boxes lie within half a block of each other either way (not one above the
    // other). The age is not part of the rule itself; tick() holds a new orb back for kMergeAgeTicks first.
    [[nodiscard]] static bool canMerge(const XpOrb& a, const XpOrb& b);

private:
    void mergeWithNeighbours(XpOrb& orb);
    bool mergeIntoExisting(int value, double x, double y, double z);
    std::vector<XpOrb> orbs_;
    int nextId_ = 1;
    long long tickCount_ = 0;
    int collectDelay_ = 0;  // Player.takeXpDelay
};

}  // namespace falcon
