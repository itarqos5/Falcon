// The Ender Dragon, as the game runs it: EnderDragon.aiStep and hurt, and the eleven phases of EnderDragonPhaseManager
// (net.minecraft.world.entity.boss.enderdragon). It flies through the world: the game sets noPhysics, so nothing stops it, and the blocks it
// passes through are broken instead.

#include "falcon/world/mob.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace falcon {
namespace {

constexpr double kPiD = 3.14159265358979323846;
constexpr float kRad = 0.017453292f;
constexpr float kDeg = 57.295776f;

int fl(double v) { return static_cast<int>(std::floor(v)); }

float wrap(double degrees) {
    const double d = std::remainder(degrees, 360.0);
    return static_cast<float>(d >= 180.0 ? d - 360.0 : d);
}

float damageFor(float damage, int difficulty) {  // Player.hurtServer's scaling of a creature's blow
    if (difficulty <= 0) return 0.0f;
    if (difficulty == 1) return std::min(damage / 2.0f + 1.0f, damage);
    if (difficulty == 3) return damage * 3.0f / 2.0f;
    return damage;
}

// Which of the 24 points each one joins on to (EnderDragon.findClosestNode's nodeAdjacency): twelve on an outer ring, eight on a middle one, four inside.
constexpr std::array<std::uint32_t, 24> kAdjacency = {6146,    8197,    8202,    16404,   32808,   32848,   65696,    131392,
                                                      131712,  263424,  526848,  525313,  1581057, 3166214, 2138120,  6373424,
                                                      4358208, 12910976, 9044480, 9706496, 15216640, 13688832, 11763712, 8257536};

float nodeDistance(const std::array<int, 3>& a, const std::array<int, 3>& b) {
    const float dx = static_cast<float>(b[0] - a[0]), dy = static_cast<float>(b[1] - a[1]), dz = static_cast<float>(b[2] - a[2]);
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Entity.calculateViewVector, for the dragon's yaw as the game keeps it (half a turn round from other creatures').
std::array<double, 3> viewVector(float yRot, float xRot) {
    const double yaw = static_cast<double>(-yRot * kRad), pitch = static_cast<double>(xRot * kRad);
    return {std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
}

}  // namespace

// One tick of one dragon, with everything the phases ask about.
struct DragonTick {
    Mobs& mobs;
    Mob& m;
    const MobTick& in;
    DragonState& d;

    [[nodiscard]] float random() const { return mobs.random(); }
    [[nodiscard]] int randomInt(int bound) const { return mobs.randomInt(bound); }
    [[nodiscard]] double gaussian() const {
        const double a = std::max(1.0e-9, static_cast<double>(random())), b = static_cast<double>(random());
        return std::sqrt(-2.0 * std::log(a)) * std::cos(2.0 * kPiD * b);
    }
    void sound(const char* event, float volume, float pitch) const {
        if (mobs.host_.sound) mobs.host_.sound(event, m.x, m.y, m.z, volume, pitch, true);
    }
    void particle(const char* name, double x, double y, double z, double vx, double vy, double vz) const {
        if (mobs.host_.particle) mobs.host_.particle(name, x, y, z, vx, vy, vz);
    }

    // The player as TargetingConditions.forCombat finds one: alive, in survival or adventure, and not in peaceful.
    [[nodiscard]] bool playerThere() const { return in.playerTargetable && in.difficulty > 0; }
    [[nodiscard]] double playerDistanceSq() const {
        const double x = in.player[0] - m.x, y = in.player[1] - m.y, z = in.player[2] - m.z;
        return x * x + y * y + z * z;
    }
    // The block over the exit portal's pillar: where it perches and where it dies.
    [[nodiscard]] std::array<int, 3> egg() const { return {fl(in.dragonPerch[0]), fl(in.dragonPerch[1]), fl(in.dragonPerch[2])}; }
    [[nodiscard]] double distanceSqTo(const std::array<double, 3>& p) const {
        const double x = p[0] - m.x, y = p[1] - m.y, z = p[2] - m.z;
        return x * x + y * y + z * z;
    }

    [[nodiscard]] int aliveCrystals() const {
        return static_cast<int>(std::count_if(mobs.mobs_.begin(), mobs.mobs_.end(), [](const Mob& o) { return (o.species->traits & kMobCrystal) != 0 && !o.dead(); }));
    }

    // ---- the flight graph ----
    void placeNodes() {
        if (d.nodesPlaced) return;
        for (int i = 0; i < 24; ++i) {
            int lift = 5;
            double radius = 60.0, step = kPiD / 12.0;
            int index = i;
            if (i >= 20) {
                radius = 20.0;
                step = kPiD / 4.0;
                index = i - 20;
            } else if (i >= 12) {
                radius = 40.0;
                step = kPiD / 8.0;
                index = i - 12;
                lift += 10;
            }
            const float angle = 2.0f * (static_cast<float>(-kPiD) + static_cast<float>(step) * static_cast<float>(index));
            const int x = fl(static_cast<double>(static_cast<float>(radius) * std::cos(angle))), z = fl(static_cast<double>(static_cast<float>(radius) * std::sin(angle)));
            const int ground = mobs.host_.surfaceY ? mobs.host_.surfaceY(x, z) + 1 : 0;
            d.nodes[static_cast<std::size_t>(i)] = {x, std::max(73, ground + lift), z};
        }
        d.nodesPlaced = true;
    }

    [[nodiscard]] int closestNode(double x, double y, double z) {
        placeNodes();
        const std::array<int, 3> at{fl(x), fl(y), fl(z)};
        float closest = 10000.0f;
        int found = 0;
        for (int i = aliveCrystals() == 0 ? 12 : 0; i < 24; ++i) {
            const float distance = nodeDistance(d.nodes[static_cast<std::size_t>(i)], at);
            if (distance * distance < closest) {
                closest = distance * distance;
                found = i;
            }
        }
        return found;
    }
    [[nodiscard]] int closestNode() { return closestNode(m.x, m.y, m.z); }

    // EnderDragon.findPath: A* over the graph. `finalNode`, when given, is one more step off its end.
    bool findPath(int start, int end, const std::array<int, 3>* finalNode) {
        placeNodes();
        std::array<float, 24> g{}, f{};
        std::array<int, 24> from{};
        std::array<bool, 24> closed{}, open{};
        from.fill(-1);
        const auto node = [&](int i) -> const std::array<int, 3>& { return d.nodes[static_cast<std::size_t>(i)]; };
        const auto at = [](auto& array, int i) -> decltype(auto) { return array[static_cast<std::size_t>(i)]; };
        const int lowest = aliveCrystals() == 0 ? 12 : 0;
        at(open, start) = true;
        at(f, start) = nodeDistance(node(start), node(end));
        int closest = start;
        const auto reconstruct = [&](int to, bool extra) {
            d.path.clear();
            for (int i = to; i >= 0; i = at(from, i)) d.path.push_back(node(i));
            std::reverse(d.path.begin(), d.path.end());
            if (extra) d.path.push_back(*finalNode);
            d.pathAt = 0;
            d.hasPath = true;
            return true;
        };
        for (;;) {
            int current = -1;
            for (int i = 0; i < 24; ++i) {
                if (at(open, i) && (current < 0 || at(f, i) < at(f, current))) current = i;
            }
            if (current < 0) break;
            at(open, current) = false;
            if (current == end) return reconstruct(end, finalNode != nullptr);
            if (nodeDistance(node(current), node(end)) < nodeDistance(node(closest), node(end))) closest = current;
            at(closed, current) = true;
            for (int next = lowest; next < 24; ++next) {
                if ((kAdjacency[static_cast<std::size_t>(current)] & (1u << next)) == 0 || at(closed, next)) continue;
                const float tentative = at(g, current) + nodeDistance(node(current), node(next));
                if (at(open, next) && tentative >= at(g, next)) continue;
                at(from, next) = current;
                at(g, next) = tentative;
                at(f, next) = tentative + nodeDistance(node(next), node(end));
                at(open, next) = true;
            }
        }
        if (closest == start) {
            d.hasPath = false;
            d.path.clear();
            return false;
        }
        return reconstruct(closest, finalNode != nullptr);
    }

    void advance() { ++d.pathAt; }

    // The phases' navigateToNextPathNode: fly for the next point of the path, up to twenty blocks above it.
    void nextPathTarget() {
        if (!d.hasPath || d.pathDone()) return;
        const std::array<int, 3> node = d.path[d.pathAt];
        advance();
        d.target = {static_cast<double>(node[0]), static_cast<double>(node[1]) + static_cast<double>(random() * 20.0f), static_cast<double>(node[2])};
        d.hasTarget = true;
    }

    // The next point round a ring of the graph, now and then turning back the other way (the holding and strafing phases).
    void ringPath(bool& clockwise, bool outer) {
        const int current = closestNode();
        int target = current;
        if (randomInt(8) == 0) {
            clockwise = !clockwise;
            target = current + 6;
        }
        target += clockwise ? 1 : -1;
        if (outer) {
            target %= 12;
            if (target < 0) target += 12;
        } else {
            target -= 12;
            target &= 7;
            target += 12;
        }
        if (findPath(current, target, nullptr)) advance();
    }

    // The head's look (EnderDragon.getHeadLookVector): down at the podium while it lands and takes off, up while it sits.
    [[nodiscard]] std::array<double, 3> headLook() const {
        const int phase = m.dragonPhase;
        if (phase == kDragonLanding || phase == kDragonTakeoff) {
            const std::array<int, 3> top = egg();
            const double x = top[0] + 0.5 - m.x, y = top[1] + 0.5 - m.y, z = top[2] + 0.5 - m.z;
            const float distance = std::max(static_cast<float>(std::sqrt(x * x + y * y + z * z)) / 4.0f, 1.0f);
            return viewVector(m.yaw, -(6.0f / distance) * 1.5f * 5.0f);
        }
        return viewVector(m.yaw, dragonSits(phase) ? -45.0f : 0.0f);
    }

    // ---- the phases ----
    void strafe() {
        mobs.setDragonPhase(m, kDragonStrafe);
        strafeAt();
    }

    // DragonStrafePlayerPhase.setTarget
    void strafeAt() {
        const int current = closestNode();
        const int target = closestNode(in.player[0], in.player[1], in.player[2]);
        const int x = fl(in.player[0]), z = fl(in.player[2]);
        const double xd = x - m.x, zd = z - m.z;
        const double flat = std::sqrt(xd * xd + zd * zd);
        const double lift = std::min(static_cast<double>(0.4f) + flat / 80.0 - 1.0, 10.0);
        const std::array<int, 3> last{x, fl(in.player[1] + lift), z};
        if (findPath(current, target, &last)) {
            advance();
            nextPathTarget();
        }
    }

    void holding() {
        const double distance = d.hasTarget ? distanceSqTo(d.target) : 0.0;
        if (distance >= 100.0 && distance <= 22500.0) return;
        if (d.hasPath && d.pathDone()) {
            const std::array<int, 3> top = egg();
            const int crystals = aliveCrystals();
            if (randomInt(crystals + 3) == 0) {
                mobs.setDragonPhase(m, kDragonLandingApproach);
                return;
            }
            double reach = 64.0;
            if (playerThere()) {
                const double x = top[0] + 0.5 - in.player[0], y = top[1] + 0.5 - in.player[1], z = top[2] + 0.5 - in.player[2];
                reach = (x * x + y * y + z * z) / 512.0;
            }
            if (playerThere() && (randomInt(static_cast<int>(reach + 2.0)) == 0 || randomInt(crystals + 2) == 0)) {
                strafe();
                return;
            }
        }
        if (!d.hasPath || d.pathDone()) ringPath(d.clockwise, true);  // (aliveCrystals() >= 0 in the game's holding pattern: always the outer ring)
        nextPathTarget();
    }

    void strafing() {
        if (!playerThere()) {
            mobs.setDragonPhase(m, kDragonHolding);
            return;
        }
        if (d.hasPath && d.pathDone()) {
            const double x = in.player[0] - m.x, z = in.player[2] - m.z;
            const double lift = std::min(static_cast<double>(0.4f) + std::sqrt(x * x + z * z) / 80.0 - 1.0, 10.0);
            d.target = {in.player[0], in.player[1] + lift, in.player[2]};
            d.hasTarget = true;
        }
        const double distance = d.hasTarget ? distanceSqTo(d.target) : 0.0;
        if (distance < 100.0 || distance > 22500.0) {
            if (!d.hasPath || d.pathDone()) ringPath(d.strafeClockwise, aliveCrystals() > 0);
            nextPathTarget();
        }
        const bool sees = in.level != nullptr && mobs.sightLine(*in.level, m.x, m.y + static_cast<double>(m.height) * 0.85, m.z, in.player[0], in.playerEyeY, in.player[2]);
        if (playerDistanceSq() >= 4096.0 || !sees) {
            if (d.fireballCharge > 0) --d.fireballCharge;
            return;
        }
        ++d.fireballCharge;
        const double ax = in.player[0] - m.x, az = in.player[2] - m.z;
        const double aim = std::max(1.0e-9, std::sqrt(ax * ax + az * az));
        const double dot = (std::sin(static_cast<double>(m.yaw * kRad)) * ax - std::cos(static_cast<double>(m.yaw * kRad)) * az) / aim;
        const double angle = std::acos(std::clamp(dot, -1.0, 1.0)) * static_cast<double>(kDeg) + 0.5;
        if (d.fireballCharge < 5 || angle >= 10.0) return;
        const std::array<double, 3> view = viewVector(m.yaw, 0.0f);
        const DragonPart& head = d.parts[kDragonHead];
        const double x = head.x - view[0], y = head.y + static_cast<double>(head.height) * 0.5 + 0.5, z = head.z - view[2];
        const double tx = in.player[0] - x, ty = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - y, tz = in.player[2] - z;
        const double length = std::max(1.0e-9, std::sqrt(tx * tx + ty * ty + tz * tz));
        sound("entity.ender_dragon.shoot", 10.0f, (random() - random()) * 0.2f + 1.0f);  // (level event 1017)
        mobs.shoot(Projectile::Kind::DragonFireball, x, y, z, tx / length * 0.1, ty / length * 0.1, tz / length * 0.1, 6.0f, m.id);
        d.fireballCharge = 0;
        d.pathAt = d.path.size();
        mobs.setDragonPhase(m, kDragonHolding);
    }

    void landingApproach() {
        const double distance = d.hasTarget ? distanceSqTo(d.target) : 0.0;
        if (distance >= 100.0 && distance <= 22500.0) return;
        if (!d.hasPath || d.pathDone()) {
            const int current = closestNode();
            const std::array<int, 3> top = egg();
            int target = 0;
            if (playerThere()) {  // from the far side of the island to the player
                const double flat = std::max(1.0e-9, std::sqrt(in.player[0] * in.player[0] + in.player[2] * in.player[2]));
                target = closestNode(-in.player[0] / flat * 40.0, 105.0, -in.player[2] / flat * 40.0);
            } else {
                target = closestNode(40.0, top[1], 0.0);
            }
            if (findPath(current, target, &top)) advance();
        }
        nextPathTarget();
        if (d.hasPath && d.pathDone()) mobs.setDragonPhase(m, kDragonLanding);
    }

    void landing() {
        if (!d.hasTarget) {
            d.target = {in.dragonPerch[0], in.dragonPerch[1], in.dragonPerch[2]};
            d.hasTarget = true;
        }
        if (distanceSqTo(d.target) < 1.0) {
            m.dragonFlameCount = 0;  // (DragonSittingFlamingPhase.resetFlameCount)
            mobs.setDragonPhase(m, kDragonScanning);
        }
    }

    void takeoff() {
        if (!d.firstTick && d.hasPath) {
            const std::array<int, 3> top = egg();
            const double x = top[0] + 0.5 - m.x, y = top[1] + 0.5 - m.y, z = top[2] + 0.5 - m.z;
            if (x * x + y * y + z * z >= 100.0) mobs.setDragonPhase(m, kDragonHolding);
            return;
        }
        d.firstTick = false;
        const int current = closestNode();
        const std::array<double, 3> look = headLook();
        int target = closestNode(-look[0] * 40.0, 105.0, -look[2] * 40.0);
        if (aliveCrystals() > 0) {
            target %= 12;
            if (target < 0) target += 12;
        } else {
            target -= 12;
            target &= 7;
            target += 12;
        }
        if (findPath(current, target, nullptr)) {
            advance();
            if (!d.pathDone()) nextPathTarget();
        }
    }

    void scanning() {
        ++d.clock;
        const double y = std::abs(in.player[1] - m.y);
        if (playerThere() && playerDistanceSq() <= 400.0 && y <= 10.0) {
            if (d.clock > 25) {
                mobs.setDragonPhase(m, kDragonAttacking);
                return;
            }
            const double ax = in.player[0] - m.x, az = in.player[2] - m.z;
            const double aim = std::max(1.0e-9, std::sqrt(ax * ax + az * az));
            const double dot = (std::sin(static_cast<double>(m.yaw * kRad)) * ax - std::cos(static_cast<double>(m.yaw * kRad)) * az) / aim;
            const double angle = std::acos(std::clamp(dot, -1.0, 1.0)) * static_cast<double>(kDeg) + 0.5;
            if (angle > 10.0) {  // it turns its head end towards them
                const DragonPart& head = d.parts[kDragonHead];
                const double x = in.player[0] - head.x, z = in.player[2] - head.z;
                const float turn = std::clamp(wrap(180.0 - std::atan2(x, z) * static_cast<double>(kDeg) - static_cast<double>(m.yaw)), -100.0f, 100.0f);
                d.yRotA *= 0.8f;
                float distance = static_cast<float>(std::sqrt(x * x + z * z)) + 1.0f;
                const float speed = distance;
                distance = std::min(distance, 40.0f);
                d.yRotA += turn * (0.7f / distance / speed);
                m.yaw += d.yRotA;
            }
        } else if (d.clock >= 100) {
            const bool charge = playerThere() && playerDistanceSq() <= 150.0 * 150.0;
            mobs.setDragonPhase(m, kDragonTakeoff);
            if (charge) {
                const std::array<double, 3> at = {in.player[0], in.player[1], in.player[2]};
                mobs.setDragonPhase(m, kDragonCharging);
                d.target = at;
                d.hasTarget = true;
            }
        }
    }

    void flaming() {
        ++d.clock;
        if (d.clock >= 200) {
            mobs.setDragonPhase(m, m.dragonFlameCount >= 4 ? kDragonTakeoff : kDragonScanning);
        } else if (d.clock == 10) {  // the cloud, on the ground two and a half blocks past its head
            const DragonPart& head = d.parts[kDragonHead];
            double x = head.x - m.x, z = head.z - m.z;
            const double flat = std::max(1.0e-9, std::sqrt(x * x + z * z));
            x = head.x + x / flat * 2.5;
            z = head.z + z / flat * 2.5;
            const double start = head.y + static_cast<double>(head.height) * 0.5;
            double y = start;
            while (in.level != nullptr && blockRegistry().isAir(in.level->block(fl(x), fl(y), fl(z)))) {
                if (--y < 0.0) {
                    y = start;
                    break;
                }
            }
            if (mobs.host_.dragonFlame) mobs.host_.dragonFlame(true, x, std::floor(y) + 1.0, z);
        }
    }

    void charging() {
        if (!d.hasTarget) {
            mobs.setDragonPhase(m, kDragonHolding);
        } else if (d.clock > 0 && d.clock++ >= 10) {
            mobs.setDragonPhase(m, kDragonHolding);
        } else {
            const double distance = distanceSqTo(d.target);
            if (distance < 100.0 || distance > 22500.0) ++d.clock;
        }
    }

    void dying() {
        ++d.clock;
        if (!d.hasTarget) {
            d.target = {in.dragonPerch[0], in.dragonPerch[1], in.dragonPerch[2]};
            d.hasTarget = true;
        }
        const double distance = distanceSqTo(d.target);
        if (distance < 100.0 || distance > 22500.0) {
            m.health = 0.0f;
            m.deathTime = 0;
            mobs.deaths_.push_back({m.id, m.species->id, m.x, m.y, m.z});
        } else {
            m.health = 1.0f;
        }
    }

    // doServerTick
    void phaseTick() {
        switch (m.dragonPhase) {
        case kDragonHolding: holding(); break;
        case kDragonStrafe: strafing(); break;
        case kDragonLandingApproach: landingApproach(); break;
        case kDragonLanding: landing(); break;
        case kDragonTakeoff: takeoff(); break;
        case kDragonFlaming: flaming(); break;
        case kDragonScanning: scanning(); break;
        case kDragonAttacking:
            if (d.clock++ >= 40) mobs.setDragonPhase(m, kDragonFlaming);
            break;
        case kDragonCharging: charging(); break;
        case kDragonDying: dying(); break;
        case kDragonHovering:
            if (!d.hasTarget) {
                d.target = {m.x, m.y, m.z};
                d.hasTarget = true;
            }
            break;
        default: mobs.setDragonPhase(m, kDragonHolding); break;
        }
    }

    // doClientTick: what the phase shows.
    void phaseEffects() {
        const DragonPart& head = d.parts[kDragonHead];
        const double hx = head.x, hy = head.y + static_cast<double>(head.height) * 0.5, hz = head.z;
        const auto breathLook = [&]() {
            std::array<double, 3> look = headLook();
            const double length = std::max(1.0e-9, std::sqrt(look[0] * look[0] + look[1] * look[1] + look[2] * look[2]));
            for (double& v : look) v /= length;
            return look;  // (the game turns it with Vec3.yRot and drops the result, so every puff goes the same way)
        };
        switch (m.dragonPhase) {
        case kDragonLanding: {
            const std::array<double, 3> look = breathLook();
            for (int i = 0; i < 8; ++i) {
                particle("dragon_breath", hx + gaussian() / 2.0, hy + gaussian() / 2.0, hz + gaussian() / 2.0, -look[0] * 0.08 + m.vx, -look[1] * 0.3 + m.vy,
                         -look[2] * 0.08 + m.vz);
            }
            break;
        }
        case kDragonFlaming: {
            if (d.clock % 2 != 0 || d.clock >= 10) break;
            const std::array<double, 3> look = breathLook();
            for (int i = 0; i < 8; ++i) {
                const double x = hx + gaussian() / 2.0, y = hy + gaussian() / 2.0, z = hz + gaussian() / 2.0;
                for (int j = 0; j < 6; ++j) particle("dragon_breath", x, y, z, -look[0] * 0.08 * j, -look[1] * 0.6, -look[2] * 0.08 * j);
            }
            break;
        }
        case kDragonAttacking: sound("entity.ender_dragon.growl", 2.5f, 0.8f + random() * 0.3f); break;
        case kDragonDying:
            if (d.clock % 10 == 0) {
                particle("explosion_emitter", m.x + static_cast<double>((random() - 0.5f) * 8.0f), m.y + 2.0 + static_cast<double>((random() - 0.5f) * 4.0f),
                         m.z + static_cast<double>((random() - 0.5f) * 8.0f), 0.0, 0.0, 0.0);
            }
            break;
        default: break;
        }
    }

    // ---- aiStep ----
    void checkCrystals() {
        if (m.dragonCrystalId >= 0) {
            const Mob* crystal = mobs.find(m.dragonCrystalId);
            if (crystal == nullptr || crystal->dead() || (crystal->species->traits & kMobCrystal) == 0) m.dragonCrystalId = -1;
            else if (m.age % 10 == 0 && m.health < m.healthValue()) m.health = std::min(m.healthValue(), m.health + 1.0f);
        }
        if (randomInt(10) != 0) return;
        const double reachX = static_cast<double>(m.width) * 0.5 + 32.0, reachY = static_cast<double>(m.height) + 32.0;
        int nearest = -1;
        double nearestDistance = 0.0;
        for (const Mob& other : mobs.mobs_) {
            if ((other.species->traits & kMobCrystal) == 0 || other.dead()) continue;
            if (std::abs(other.x - m.x) > reachX || std::abs(other.z - m.z) > reachX || other.y < m.y - 33.0 || other.y > m.y + reachY) continue;
            const double distance = (other.x - m.x) * (other.x - m.x) + (other.y - m.y) * (other.y - m.y) + (other.z - m.z) * (other.z - m.z);
            if (nearest < 0 || distance < nearestDistance) {
                nearest = other.id;
                nearestDistance = distance;
            }
        }
        m.dragonCrystalId = nearest;
    }

    void fly() {
        if (!d.hasTarget) return;
        const int phase = m.dragonPhase;
        double xdd = d.target[0] - m.x, ydd = d.target[1] - m.y, zdd = d.target[2] - m.z;
        const double distance = xdd * xdd + ydd * ydd + zdd * zdd;
        const float most = phase == kDragonCharging || phase == kDragonDying ? 3.0f : phase == kDragonLanding ? 1.5f : phase == kDragonHovering ? 1.0f : 0.6f;
        const double flat = std::sqrt(xdd * xdd + zdd * zdd);
        if (flat > 0.0) ydd = std::clamp(ydd / flat, static_cast<double>(-most), static_cast<double>(most));
        m.vy += ydd * 0.01;
        m.yaw = wrap(m.yaw);
        const double ax = d.target[0] - m.x, ay = d.target[1] - m.y, az = d.target[2] - m.z;
        const double aimLength = std::max(1.0e-9, std::sqrt(ax * ax + ay * ay + az * az));
        const double sinYaw = std::sin(static_cast<double>(m.yaw * kRad)), cosYaw = std::cos(static_cast<double>(m.yaw * kRad));
        const double dirLength = std::max(1.0e-9, std::sqrt(sinYaw * sinYaw + m.vy * m.vy + cosYaw * cosYaw));
        const double dirX = sinYaw / dirLength, dirY = m.vy / dirLength, dirZ = -cosYaw / dirLength;
        const float dot = std::max((static_cast<float>(dirX * ax / aimLength + dirY * ay / aimLength + dirZ * az / aimLength) + 0.5f) / 1.5f, 0.0f);
        if (std::abs(xdd) > 1.0e-5 || std::abs(zdd) > 1.0e-5) {
            const float turn = std::clamp(wrap(180.0 - std::atan2(xdd, zdd) * static_cast<double>(kDeg) - static_cast<double>(m.yaw)), -50.0f, 50.0f);
            const float rotSpeed = static_cast<float>(std::sqrt(m.vx * m.vx + m.vz * m.vz)) + 1.0f;
            const float capped = std::min(rotSpeed, 40.0f);
            const float turnSpeed = phase == kDragonLanding ? capped / rotSpeed : 0.7f / capped / rotSpeed;
            d.yRotA *= 0.8f;
            d.yRotA += turn * turnSpeed;
            m.yaw += d.yRotA * 0.1f;
        }
        const float span = static_cast<float>(2.0 / (distance + 1.0));
        const float push = 0.06f * (dot * span + (1.0f - span));
        m.vx += static_cast<double>(push) * std::sin(static_cast<double>(m.yaw * kRad));
        m.vz -= static_cast<double>(push) * std::cos(static_cast<double>(m.yaw * kRad));
        const double slow = d.inWall ? static_cast<double>(0.8f) : 1.0;
        m.x += m.vx * slow;
        m.y += m.vy * slow;
        m.z += m.vz * slow;
        const double length = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz * m.vz);
        const double along = length < 1.0e-9 ? 0.0 : (m.vx * dirX + m.vy * dirY + m.vz * dirZ) / length;
        const double slide = 0.8 + 0.15 * (along + 1.0) / 2.0;
        m.vx *= slide;
        m.vy *= static_cast<double>(0.91f);
        m.vz *= slide;
    }

    void placePart(int index, double x, double y, double z) {
        DragonPart& part = d.parts[static_cast<std::size_t>(index)];
        part.x = m.x + x;
        part.y = m.y + y;
        part.z = m.z + z;
    }

    // The eight parts, each where the flight record says that stretch of the dragon is.
    void placeParts() {
        const float tilt = static_cast<float>(d.history.get(5).y - d.history.get(10).y) * 10.0f * kRad;
        const float cosTilt = std::cos(tilt), sinTilt = std::sin(tilt);
        const float yaw = m.yaw * kRad;
        const float sy = std::sin(yaw), cy = std::cos(yaw);
        placePart(kDragonBody, sy * 0.5f, 0.0, -cy * 0.5f);
        placePart(kDragonWingLeft, cy * 4.5f, 2.0, sy * 4.5f);
        placePart(kDragonWingRight, cy * -4.5f, 2.0, sy * -4.5f);
        const float headYaw = m.yaw * kRad - d.yRotA * 0.01f;
        const float sh = std::sin(headYaw), ch = std::cos(headYaw);
        const float lift = dragonSits(m.dragonPhase) ? -1.0f : static_cast<float>(d.history.get(5).y - d.history.get(0).y);
        placePart(kDragonHead, sh * 6.5f * cosTilt, lift + sinTilt * 6.5f, -ch * 6.5f * cosTilt);
        placePart(kDragonNeck, sh * 5.5f * cosTilt, lift + sinTilt * 5.5f, -ch * 5.5f * cosTilt);
        const DragonFlightHistory::Sample base = d.history.get(5);
        for (int i = 0; i < 3; ++i) {
            const DragonFlightHistory::Sample sample = d.history.get(12 + i * 2);
            const float turned = yaw + wrap(static_cast<double>(sample.yRot - base.yRot)) * kRad;
            const float along = static_cast<float>(i + 1) * 2.0f;
            placePart(3 + i, -(sy * 1.5f + std::sin(turned) * along) * cosTilt, sample.y - base.y - static_cast<double>((along + 1.5f) * sinTilt) + 1.5,
                      (cy * 1.5f + std::cos(turned) * along) * cosTilt);
        }
    }

    // EnderDragon.checkWalls: the blocks inside a part are gone, unless nothing can take them, and then they slow it.
    bool breakInto(const DragonPart& part, bool& broke, std::array<int, 3>& brokeAt) {
        if (in.level == nullptr || in.tags == nullptr) return false;
        const double half = static_cast<double>(part.width) / 2.0;
        bool hit = false;
        const BlockRegistry& registry = blockRegistry();
        for (int x = fl(part.x - half); x <= fl(part.x + half); ++x) {
            for (int y = fl(part.y); y <= fl(part.y + static_cast<double>(part.height)); ++y) {
                for (int z = fl(part.z - half); z <= fl(part.z + half); ++z) {
                    const Block block = in.level->block(x, y, z);
                    if (registry.isAir(block)) continue;
                    const std::size_t type = static_cast<std::size_t>(registry.state(block).block);
                    if (in.tags->contains("#minecraft:dragon_transparent", type)) continue;
                    if (in.mobGriefing && !in.tags->contains("#minecraft:dragon_immune", type)) {
                        if (mobs.host_.setBlock && mobs.host_.setBlock(x, y, z, Block{})) {
                            broke = true;
                            brokeAt = {x, y, z};
                        }
                    } else {
                        hit = true;
                    }
                }
            }
        }
        return hit;
    }

    // The wings throw what is under them aside, and the head and neck bite (EnderDragon.knockBack and hurt).
    void strike() {
        if (m.hurtTime > 0) return;
        const DragonPart& body = d.parts[kDragonBody];
        const auto touches = [](const DragonPart& part, double grow, double growY, double drop, double x, double y, double z, double halfWidth, double height) {
            const double reach = static_cast<double>(part.width) / 2.0 + grow;
            return x + halfWidth > part.x - reach && x - halfWidth < part.x + reach && z + halfWidth > part.z - reach && z - halfWidth < part.z + reach &&
                   y + height > part.y - growY + drop && y < part.y + static_cast<double>(part.height) + growY + drop;
        };
        const double halfPlayer = static_cast<double>(in.playerWidth) / 2.0, playerTall = static_cast<double>(in.playerHeight);
        for (const int wing : {kDragonWingLeft, kDragonWingRight}) {
            const DragonPart& part = d.parts[static_cast<std::size_t>(wing)];
            if (in.playerTargetable && touches(part, 4.0, 2.0, -2.0, in.player[0], in.player[1], in.player[2], halfPlayer, playerTall)) {
                const double x = in.player[0] - body.x, z = in.player[2] - body.z;
                const double square = std::max(x * x + z * z, 0.1);
                if (mobs.host_.pushPlayer) mobs.host_.pushPlayer(x / square * 4.0, static_cast<double>(0.2f), z / square * 4.0);
                if (!dragonSits(m.dragonPhase) && mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(damageFor(5.0f, in.difficulty), m.x, m.z, 0.0f);
            }
            std::vector<int> under;
            for (const Mob& other : mobs.mobs_) {
                if (&other == &m || other.dead() || (other.species->traits & (kMobCrystal | kMobDragon)) != 0) continue;
                if (touches(part, 4.0, 2.0, -2.0, other.x, other.y, other.z, static_cast<double>(other.width) / 2.0, static_cast<double>(other.height))) under.push_back(other.id);
            }
            for (const int id : under) {
                if (Mob* other = mobs.find(id)) {
                    const double x = other->x - body.x, z = other->z - body.z;
                    const double square = std::max(x * x + z * z, 0.1);
                    other->vx += x / square * 4.0;
                    other->vy += static_cast<double>(0.2f);
                    other->vz += z / square * 4.0;
                    if (!dragonSits(m.dragonPhase)) mobs.hurt(id, 5.0f, m.x, m.z, 0.0f, false);
                }
            }
        }
        for (const int index : {kDragonHead, kDragonNeck}) {
            const DragonPart& part = d.parts[static_cast<std::size_t>(index)];
            if (in.playerTargetable && touches(part, 1.0, 1.0, 0.0, in.player[0], in.player[1], in.player[2], halfPlayer, playerTall) && mobs.host_.hurtPlayer) {
                mobs.host_.hurtPlayer(damageFor(10.0f, in.difficulty), m.x, m.z, 0.4f);
            }
            std::vector<int> bitten;
            for (const Mob& other : mobs.mobs_) {
                if (&other == &m || other.dead() || (other.species->traits & (kMobCrystal | kMobDragon)) != 0) continue;
                if (touches(part, 1.0, 1.0, 0.0, other.x, other.y, other.z, static_cast<double>(other.width) / 2.0, static_cast<double>(other.height))) bitten.push_back(other.id);
            }
            for (const int id : bitten) mobs.hurt(id, 10.0f, m.x, m.z, 0.4f, false);
        }
    }

    void step() {
        if (!dragonSits(m.dragonPhase) && --d.growlTime < 0) {
            sound("entity.ender_dragon.growl", 2.5f, 0.8f + random() * 0.3f);
            d.growlTime = 200 + randomInt(200);
        }
        const float before = std::cos(m.oFlapTime * 2.0f * static_cast<float>(kPiD)), now = std::cos(m.flapTime * 2.0f * static_cast<float>(kPiD));
        if (before <= -0.3f && now >= -0.3f) sound("entity.ender_dragon.flap", 5.0f, 0.8f + random() * 0.3f);
        checkCrystals();
        m.yaw = wrap(m.yaw);
        d.history.record(m.y, m.yaw);
        if (d.strafeNext && m.dragonPhase == kDragonHolding && playerThere()) strafe();
        d.strafeNext = false;
        const int phase = m.dragonPhase;
        phaseTick();
        if (m.dragonPhase != phase && !m.dead()) phaseTick();
        if (m.dead()) return;
        fly();  // (a sitting phase names no target, so nothing moves)
        placeParts();
        phaseEffects();
        strike();
        bool broke = false;
        std::array<int, 3> at{};
        const bool head = breakInto(d.parts[kDragonHead], broke, at);
        const bool neck = breakInto(d.parts[kDragonNeck], broke, at);
        const bool body = breakInto(d.parts[kDragonBody], broke, at);
        d.inWall = head || neck || body;
        if (broke) particle("explosion", at[0] + 0.5, at[1] + 0.5, at[2] + 0.5, 0.0, 0.0, 0.0);  // (level event 2008)
    }
};

DragonState& Mobs::dragonState(Mob& m) {
    if (!m.dragonState) {
        m.dragonState = std::make_shared<DragonState>();
        m.dragonState->history.record(m.y, m.yaw);
        m.dragonState->firstTick = true;
        for (DragonPart& part : m.dragonState->parts) {
            part.x = m.x;
            part.y = m.y;
            part.z = m.z;
        }
    }
    return *m.dragonState;
}

// EnderDragonPhaseManager.setPhase: the old phase ends (the flames go out) and the new one begins with a clean slate.
void Mobs::setDragonPhase(Mob& m, int phase) {
    DragonState& d = dragonState(m);
    if (m.dragonPhase == kDragonFlaming && host_.dragonFlame) host_.dragonFlame(false, 0.0, 0.0, 0.0);
    m.dragonPhase = phase;
    d.clock = 0;
    d.hasTarget = false;
    d.hasPath = false;
    d.path.clear();
    d.pathAt = 0;
    d.fireballCharge = 0;
    d.firstTick = phase == kDragonTakeoff;
    if (phase == kDragonFlaming) ++m.dragonFlameCount;
}

void Mobs::tickDragon(Mob& m, const MobTick& in) {
    DragonState& d = dragonState(m);
    if (m.age == 40) {  // a test aid: FALCON_DRAGON_PHASE=<id> puts the dragon into that phase two seconds in
        if (const char* phase = std::getenv("FALCON_DRAGON_PHASE")) setDragonPhase(m, std::atoi(phase));
    }
    DragonTick{*this, m, in, d}.step();
}

// EnderDragonFight.onCrystalDestroyed, its part in the dragon: the crystal that was healing it takes ten from its head, and the phase may turn on
// whoever broke it.
void Mobs::dragonCrystalDestroyed(int crystalId, double x, double z, bool byPlayer) {
    const double dx = x - playerAt_[0], dz = z - playerAt_[1];
    const bool near = byPlayer || dx * dx + dz * dz <= 64.0 * 64.0;
    for (Mob& m : mobs_) {
        if ((m.species->traits & kMobDragon) == 0 || m.dead()) continue;
        const int id = m.id;
        if (near) dragonState(m).strafeNext = true;
        if (m.dragonCrystalId == crystalId && near) hurtByExplosion(id, 10.0f, kDragonHead);
    }
}

}  // namespace falcon
