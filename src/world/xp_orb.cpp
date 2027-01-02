#include "falcon/world/xp_orb.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/world/player.hpp"  // collideAabb, aabbCollides

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace falcon {
namespace {

// ExperienceOrb.getExperienceValue's ladder, largest first.
constexpr int kRungs[] = {2477, 1237, 617, 307, 149, 73, 37, 17, 7, 3, 1};

int blockFloor(double v) { return static_cast<int>(std::floor(v)); }

// A number in [0, 1) that changes with the orb and the tick. The game draws the lava jitter from the orb's own random (ExperienceOrb.tick);
// an orb here has no random source of its own, so the number is hashed from its id and the tick instead.
double orbRandom(int id, long long tick, int salt) {
    std::uint64_t h = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(id)) << 32) ^ (static_cast<std::uint64_t>(tick) * 0x9E3779B97F4A7C15ULL) ^
                      (static_cast<std::uint64_t>(salt) * 0xC2B2AE3D27D4EB4FULL);
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDULL;
    h ^= h >> 33;
    return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0);
}

}  // namespace

int xpOrbValue(int amount) {
    for (const int rung : kRungs) {
        if (amount >= rung) return rung;
    }
    return 1;  // (the bottom of the ladder: anything over nothing is at least one orb of one point)
}

std::vector<int> xpOrbSplit(int amount) {
    std::vector<int> out;
    while (amount > 0) {
        const int value = xpOrbValue(amount);
        out.push_back(value);
        amount -= value;
    }
    return out;
}

// Player.dropExperience: seven points a level, a hundred at most (the game caps what a death scatters even at level 30 and beyond).
int deathXpPoints(int level) { return level <= 0 ? 0 : std::min(level * 7, 100); }

Aabb xpOrbReach(const Aabb& playerBox) {
    return {playerBox.minX - 1.0, playerBox.minY - 1.0, playerBox.minZ - 1.0, playerBox.maxX + 1.0, playerBox.maxY + 1.0, playerBox.maxZ + 1.0};
}

std::array<double, 3> xpOrbAttraction(const std::array<double, 3>& orb, const std::array<double, 3>& eyes) {
    const double dx = eyes[0] - orb[0], dy = eyes[1] - orb[1], dz = eyes[2] - orb[2];
    const double distanceSq = dx * dx + dy * dy + dz * dz;
    if (distanceSq >= 64.0 || distanceSq <= 1.0E-12) return {0.0, 0.0, 0.0};  // (out of reach, or already there: no pull)
    const double distance = std::sqrt(distanceSq);
    const double reach = 1.0 - distance / 8.0;  // the game's e: 1 at the player, 0 at eight blocks
    const double scale = reach * reach * 0.1 / distance;
    return {dx * scale, dy * scale, dz * scale};
}

Aabb XpOrb::box() const { return {x - kSize / 2.0, y, z - kSize / 2.0, x + kSize / 2.0, y + kSize, z + kSize / 2.0}; }

XpOrb& XpOrbs::spawn(int value, double x, double y, double z, double vx, double vy, double vz) {
    XpOrb orb;
    orb.value = xpOrbValue(value);
    orb.x = orb.xo = x;
    orb.y = orb.yo = y;
    orb.z = orb.zo = z;
    orb.vx = vx;
    orb.vy = vy;
    orb.vz = vz;
    orb.id = nextId_++;
    orbs_.push_back(orb);
    falcon::log::line("xp orb #%d worth %d at %.1f %.1f %.1f\n", orb.id, orb.value, x, y, z);
    return orbs_.back();
}

// ExperienceOrb.award: the points become the orbs of its ladder, each one joining an orb of that value that is already there where it can.
int XpOrbs::award(int points, double x, double y, double z) {
    if (points <= 0) return 0;
    int count = 0;
    for (const int value : xpOrbSplit(points)) {
        if (!mergeIntoExisting(value, x, y, z)) spawn(value, x, y, z, 0.0, 0.0, 0.0);
        ++count;
    }
    return count;
}

// ExperienceOrb.tryMergeToExisting: a box a block across at the place, and an orb of that value inside it whose id is in the drawn bucket
// takes one more. The bucket is a 1-in-40 draw, so most drops of a heap stay separate orbs, as they do in the game.
bool XpOrbs::mergeIntoExisting(int value, double x, double y, double z) {
    // ExperienceOrb.tryMergeToExisting draws a bucket of 40 ids (random.nextInt(40)) and takes only an orb whose id falls in it (canMerge).
    // The draw is hashed from the id the next orb would get and the tick, as this port has no random source of its own here.
    const int bucket = static_cast<int>(orbRandom(nextId_, tickCount_, 9) * 40.0);
    const Aabb near{x - 0.5, y - 0.5, z - 0.5, x + 0.5, y + 0.5, z + 0.5};
    for (XpOrb& orb : orbs_) {
        if (orb.count <= 0 || orb.value != value || (orb.id - bucket) % 40 != 0 || !orb.box().intersects(near)) continue;
        ++orb.count;
        orb.age = 0;  // tryMergeToExisting: orb.age = 0
        falcon::log::line("xp orb #%d worth %d at %.1f %.1f %.1f took another (now %d)\n", orb.id, orb.value, orb.x, orb.y, orb.z, orb.count);
        return true;
    }
    return false;
}

// ExperienceOrb.tick.
void XpOrbs::tick(const Level& level, const XpOrbTarget& target, const std::function<bool(int chunkX, int chunkZ)>& isChunkRendered,
                  const std::function<void(int points, const XpOrb& taken)>& collected) {
    ++tickCount_;
    if (collectDelay_ > 0) --collectDelay_;
    const BlockRegistry& registry = blockRegistry();
    for (XpOrb& orb : orbs_) {
        // A chunk outside the drawn ones is left alone rather than thrown away: an orb far away is still experience (a dropped item is
        // thrown away there instead, which is right for a block and wrong for this).
        if (isChunkRendered && !isChunkRendered(chunkOf(blockFloor(orb.x)), chunkOf(blockFloor(orb.z)))) continue;
        orb.xo = orb.x;
        orb.yo = orb.y;
        orb.zo = orb.z;
        if (target.present) {
            const std::array<double, 3> pull = xpOrbAttraction({orb.x, orb.y, orb.z}, target.eyes);
            orb.vx += pull[0];
            orb.vy += pull[1];
            orb.vz += pull[2];
        }
        const StateInfo& here = registry.state(level.block(blockFloor(orb.x), blockFloor(orb.y + 0.1), blockFloor(orb.z)));
        if (here.has(kStateWater)) {  // Entity.move under water: it is slowed and floats up slowly
            orb.vx *= 0.99;
            orb.vz *= 0.99;
            orb.vy += orb.vy < 0.06 ? 5.0E-4 : 0.0;
            // EntityFluidInteraction: a current carries it along.
            const std::array<double, 3> flow = FluidSimulator::flowAt(level, blockFloor(orb.x), blockFloor(orb.y + 0.1), blockFloor(orb.z));
            orb.vx += flow[0] * 0.014;
            orb.vy += flow[1] * 0.014;
            orb.vz += flow[2] * 0.014;
        } else {
            orb.vy -= XpOrb::kGravity;
        }
        // ExperienceOrb.tick: in lava (the fluid at the orb's own block) its velocity is set anew each tick: a sideways jitter of up to 0.2 of a
        // block a tick each way and a steady 0.2 up, so it floats out of the lava.
        if (registry.state(level.block(blockFloor(orb.x), blockFloor(orb.y), blockFloor(orb.z))).has(kStateLava)) {
            orb.vx = (orbRandom(orb.id, tickCount_, 0) - orbRandom(orb.id, tickCount_, 1)) * 0.2;
            orb.vy = 0.2;
            orb.vz = (orbRandom(orb.id, tickCount_, 2) - orbRandom(orb.id, tickCount_, 3)) * 0.2;
        }
        // A block was put where it is: the game pushes it to the nearest free space, here it is lifted out.
        if (aabbCollides(level, orb.box().deflated(1.0E-7))) {
            orb.y += 0.1;
            orb.vy = 0.0;
            orb.onGround = false;
        } else if (!orb.onGround || orb.vx * orb.vx + orb.vz * orb.vz > 1.0E-5 || (tickCount_ + orb.id) % 4 == 0) {
            const double vyBefore = orb.vy;  // (what it lands with: the bounce below is half of this)
            const auto actual = collideAabb(level, orb.box(), orb.vx, orb.vy, orb.vz);
            orb.x += actual[0];
            orb.y += actual[1];
            orb.z += actual[2];
            if (std::abs(orb.vx - actual[0]) > 1.0E-5) orb.vx = 0.0;  // a wall stops it
            if (std::abs(orb.vz - actual[2]) > 1.0E-5) orb.vz = 0.0;
            const bool verticalHit = std::abs(orb.vy - actual[1]) > 1.0E-5;
            orb.onGround = verticalHit && orb.vy < 0.0;
            if (verticalHit) orb.vy = 0.0;
            // The drag of an orb is its own flat 0.98, not the friction of the block it lies on (an item's slide dies on grass, an orb's does
            // not: that is what lets the pull carry it over the ground to the player from eight blocks away).
            orb.vx *= 0.98;
            orb.vy *= 0.98;
            orb.vz *= 0.98;
            if (orb.onGround && vyBefore < -0.06) {  // the orb's own bounce: half of what it really fell with comes back, and the slide is cut
                orb.vx *= 0.7;                       // to seven tenths. A resting orb is pushed into the ground by gravity every tick, and a
                orb.vz *= 0.7;                       // bounce on that would stop it dead: the pull could then carry it a fifth of a block a second.
                orb.vy = -0.5 * vyBefore * 0.98;
            }
        }
        ++orb.age;
        // ExperienceOrb.tick: scanForMerges runs on the ticks where the orb's own tickCount is 1 more than a multiple of 20.
        if (orb.age % 20 == 1) mergeWithNeighbours(orb);
        // Taken by the player it touches (ExperienceOrb.playerTouch): its points are handed over, and the next orb waits the two ticks
        // the player's own takeXpDelay holds it back for, so a heap of orbs arrives as one sound after another.
        if (collectDelay_ == 0 && target.present && orb.count > 0 && orb.box().intersects(target.reach)) {
            const int points = orb.points();
            if (collected) collected(points, orb);
            orb.count = 0;
            collectDelay_ = XpOrb::kPickupDelayTicks;
            continue;
        }
        if (orb.age >= XpOrb::kLifetimeTicks || orb.y < static_cast<double>(kMinY) - 64.0) orb.count = 0;
    }
    orbs_.erase(std::remove_if(orbs_.begin(), orbs_.end(), [](const XpOrb& orb) { return orb.count <= 0; }), orbs_.end());
}

bool XpOrbs::canMerge(const XpOrb& a, const XpOrb& b) {
    if (a.count <= 0 || b.count <= 0 || a.value != b.value) return false;
    // ExperienceOrb.canMerge: the two ids agree modulo 40, so of a heap of orbs only those a multiple of 40 apart ever join.
    if ((a.id - b.id) % 40 != 0) return false;
    const double half = XpOrb::kSize / 2.0;
    const Aabb near{a.x - half - XpOrb::kMergeDistance, a.y, a.z - half - XpOrb::kMergeDistance, a.x + half + XpOrb::kMergeDistance, a.y + XpOrb::kSize,
                    a.z + half + XpOrb::kMergeDistance};
    return b.box().intersects(near);
}

// ExperienceOrb.scanForMerges and merge: the orb that scans takes the count of every matching orb in its reach (and the younger age of the
// two); the others are gone.
void XpOrbs::mergeWithNeighbours(XpOrb& orb) {
    if (orb.count <= 0) return;
    for (XpOrb& other : orbs_) {
        if (&other == &orb || !canMerge(orb, other)) continue;
        orb.count += other.count;
        orb.age = std::min(orb.age, other.age);
        falcon::log::line("xp orb #%d worth %d joined #%d (now %d)\n", other.id, other.value, orb.id, orb.count);
        other.count = 0;
    }
}

void XpOrbs::setOrbs(std::vector<XpOrb> orbs) {
    orbs_ = std::move(orbs);
    nextId_ = 1;
    for (const XpOrb& orb : orbs_) nextId_ = std::max(nextId_, orb.id + 1);
}

}  // namespace falcon
