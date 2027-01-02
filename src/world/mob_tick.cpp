#include "falcon/world/block_tags.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/sulfur_cube.hpp"
#include "falcon/world/copper_golem.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/powder_snow.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/world/world_save.hpp"

#include "mob_brain.hpp"
#include "mob_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string_view>

namespace falcon {
using namespace mobimpl;

// ---------------------------------------------------------------------------------------------------------------
// The brain

struct MobBrain final : MobActs {
    using MobActs::MobActs;
    float random() override { return mobs.random(); }
    int randomInt(int bound) override { return mobs.randomInt(bound); }
    void hurtPlayer(float amount, float knockback) override {
        mobs.notePlayerHurt(m.id);  // (LivingEntity.hurt: the player's last hurt-by mob, which a trusting fox goes for)
        if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(amount, in.difficulty), m.x, m.z, knockback);
    }
    void hurtPlayerAsIs(float amount, float knockback) override {
        mobs.notePlayerHurt(m.id);
        if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(amount, m.x, m.z, knockback);
    }
    void effectPlayer(const char* effect, int ticks, int amplifier) override {
        if (mobs.host_.effectPlayer) mobs.host_.effectPlayer(effect, ticks, amplifier);
    }
    bool shielded() const override { return mobs.host_.shieldBlocks && mobs.host_.shieldBlocks(m.x, m.z); }
    void particle(const char* name, double x, double y, double z) override {
        if (mobs.host_.particle) mobs.host_.particle(name, x, y, z, 0.0, 0.0, 0.0);
    }
    bool setBlock(int x, int y, int z, Block b) override { return mobs.host_.setBlock && mobs.host_.setBlock(x, y, z, b); }
    void barter() override {
        if (mobs.host_.barter) mobs.host_.barter(m.x, m.y + static_cast<double>(m.height) * 0.7, m.z);
    }
    void catGift() override {
        if (mobs.host_.catGift) mobs.host_.catGift(m.x, m.y + static_cast<double>(m.height) * 0.5, m.z);
    }
    void heroGift(const std::string& table) override {
        if (mobs.host_.heroGift) mobs.host_.heroGift(table, m.x, m.y + static_cast<double>(m.height) * 0.7, m.z);
    }
    void explode(float power) override {
        if (mobs.host_.explode && in.mobGriefing) mobs.host_.explode(m.x, m.y + static_cast<double>(m.height) * 0.5, m.z, power);
    }
    void drop(const char* item, int count) override {
        const auto found = itemRegistry().find(item);
        if (!found || count <= 0) return;
        // An allay's item is thrown to its player, so the item remembers the allay (AllayAi.throwItem: BehaviorUtils.throwItem sets the thrower).
        if (std::string_view(m.species->id) == "allay" && mobs.host_.allayThrow) mobs.host_.allayThrow(ItemStack(*found, count), m.x, m.y + 0.3, m.z);
        else if (mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*found, count), m.x, m.y + 0.3, m.z);
    }
    void depositOnBlock(const char* item, int count, int bx, int by, int bz, bool likedNear) override {
        const auto found = itemRegistry().find(item);
        if (!found || count <= 0) return;
        // AllayAi.throwItem: the items go to the top of the note block, and the player the allay likes is told what went on which block.
        if (mobs.host_.allayThrow) mobs.host_.allayThrow(ItemStack(*found, count), bx + 0.5, by + 1.0, bz + 0.5);
        if (likedNear && mobs.host_.allayDropOnBlock) mobs.host_.allayDropOnBlock(item);
    }
    void sound(const char* event, float volume, float pitch) override {
        if (mobs.host_.sound) mobs.host_.sound(event, m.x, m.y + 0.5, m.z, volume, pitch, m.species->kind != MobKind::Passive);
    }
    [[nodiscard]] const MobSpecies& sp() const { return *m.species; }
    [[nodiscard]] bool has(std::uint32_t trait) const { return (sp().traits & trait) != 0; }

    [[nodiscard]] bool canSeePlayer() const override {
        return lineClear(level, m.x, m.eyeY(), m.z, in.player[0], in.playerEyeY, in.player[2]);
    }

    struct TempPos {
        double x = 0.0, y = 0.0, z = 0.0;
    };

    [[nodiscard]] bool isVillager() const { return std::string_view(sp().id) == "villager"; }
    [[nodiscard]] bool isWanderingTrader() const { return std::string_view(sp().id) == "wandering_trader"; }

    // NodeEvaluator flags and malus map of the species' 26.4.1 navigation: species constructors/createNavigation install them, and the
    // Sniffer's onPathfindingStart/Done toggles WATER 0 while burning or in water (else -1). PathFinder budget uses FOLLOW_RANGE.
    [[nodiscard]] MobPathOptions pathOptions() const {
        MobPathOptions options = mobSpeciesPathOptions(sp(), m.burn > 0 || m.inWater);
        options.maxVisitedNodesMultiplier = m.maxVisitedNodesMultiplier;
        if (m.canBreakDoors) options.canOpenDoors = true;  // Zombie.setCanBreakDoors: the navigation walks through a closed wooden door (the goal breaks it)
        return options;
    }

    // RestrictSunGoal (AbstractSkeleton, priority 2): a skeleton of any kind, with no helmet, in daylight, has its navigation set to avoid the sun
    // (GroundPathNavigation.setAvoidSun), and trimPath cuts each path it is given at the first node that sees the sky, unless the mob is under the
    // sky already. Every path search made for it passes here (PathNavigation.createPath).
    void trimSunPath(MobPathResult& found) const {
        if (found.cells.empty()) return;
        const std::string_view id = sp().id;
        if (!(id == "skeleton" || id == "stray" || id == "bogged" || id == "wither_skeleton" || id == "parched")) return;
        if (in.darkSteps >= 4.0f || !m.equipment[kMobHead].isEmpty() || !mobs.host().surfaceY) return;
        const auto skyAt = [&](int x, int y, int z) { return y > mobs.host().surfaceY(x, z); };  // (Level.canSeeSky: above the column's top block)
        if (skyAt(fl(m.x), fl(m.y + 0.5), fl(m.z))) return;  // (trimPath: a mob that sees the sky keeps its path)
        for (std::size_t i = 0; i < found.cells.size(); ++i) {
            const auto& c = found.cells[i];
            if (!skyAt(c[0], c[1], c[2])) continue;
            found.cells.resize(i);  // (Path.truncateNodes: the nodes before the first one in the sun stay)
            if (found.kinds.size() > i) found.kinds.resize(i);
            return;
        }
    }

    // GroundPathNavigation.createPath(BlockPos, reachRange): an unloaded goal chunk yields null, then findSurfacePosition runs unless
    // canPathToTargetsBelowSurface was set (TransportItemsBetweenContainers). PathNavigation's own y guard is checked by the callers.
    [[nodiscard]] std::optional<std::array<int, 3>> createPathTarget(const std::array<int, 3>& goal) const {
        if (!level.isLoaded(goal[0], goal[2])) return std::nullopt;
        if (m.canPathToTargetsBelowSurface) return goal;
        return mobPathAdjustGoal(level, goal);
    }

    // GroundPathNavigation.getSurfaceY: a floating mob in water starts from the top of the water column it is in (up to sixteen blocks), else floor(y + 0.5).
    [[nodiscard]] int surfaceY() const {
        if (m.inWater && pathOptions().canFloat) {
            int y = fl(m.y);
            const BlockRegistry& reg = blockRegistry();
            int guard = 0;
            while (reg.state(level.block(fl(m.x), y, fl(m.z))).has(kStateWater)) {
                ++y;
                if (++guard > 16) return fl(m.y);
            }
            return y;
        }
        return fl(m.y + 0.5);
    }

    // AmphibiousPathNavigation.getTempMobPos is Entity.getY(0.5): the middle of the body, wherever it is. GroundPathNavigation uses the surface Y.
    [[nodiscard]] TempPos tempPos() const {
        if (sp().path.amphibious) return {m.x, m.y + static_cast<double>(m.height) * 0.5, m.z};
        return {m.x, static_cast<double>(surfaceY()), m.z};
    }

    // GroundPathNavigation.canUpdatePath: on the ground, in a liquid, or riding. AmphibiousPathNavigation overrides it to always true.
    [[nodiscard]] bool canUpdatePath() const {
        if (sp().path.amphibious) return true;
        return m.onGround || m.inWater || m.inLava || m.vehicle != 0;
    }

    void resetStuckTimeout() {
        m.timeoutCachedNode = {0, 0, 0};
        m.timeoutTimer = 0;
        m.timeoutLimit = 0.0;
        m.navStuck = false;
    }

    void resetStuckCheck() {
        const TempPos pos = tempPos();
        m.lastStuckCheck = m.navTick;
        m.lastStuckCheckX = pos.x;
        m.lastStuckCheckY = pos.y;
        m.lastStuckCheckZ = pos.z;
    }

    // PathNavigation.stop: only the path goes; the doors a villager opened stay in its close list.
    void stop() override {
        m.moveSpeed = 0.0f;
        m.path.clear();
        m.pathKinds.clear();
        m.pathIndex = 0;
    }

    // PathNavigation.trimPath: a path node inside a cauldron climbs onto its rim, and so does the node after it if it was not higher already.
    void trimPath() {
        const BlockRegistry& reg = blockRegistry();
        for (std::size_t i = 0; i < m.path.size(); ++i) {
            const auto node = m.path[i];
            const std::string& name = reg.type(level.block(node[0], node[1], node[2])).name;
            if (name != "cauldron" && name != "water_cauldron" && name != "lava_cauldron" && name != "powder_snow_cauldron") continue;
            m.path[i][1] = node[1] + 1;
            if (i + 1 < m.path.size() && node[1] >= m.path[i + 1][1]) {
                m.path[i + 1][1] = node[1] + 1;
            }
        }
    }

    [[nodiscard]] MobPathKind pathKindAt(std::size_t i) const {
        return i < m.pathKinds.size() ? m.pathKinds[i] : MobPathKind::Walkable;
    }

    static bool canCutCorner(MobPathKind k) { return k != MobPathKind::FireInNeighbor && k != MobPathKind::DamagingInNeighbor && k != MobPathKind::WalkableDoor; }

    // A segment against one block's collision box (world space): true when it meets the box at all, endpoints included.
    static bool segmentHitsBox(const double p[3], const double delta[3], const Aabb& box, int bx, int by, int bz) {
        const double lo[3] = {bx + box.minX, by + box.minY, bz + box.minZ};
        const double hi[3] = {bx + box.maxX, by + box.maxY, bz + box.maxZ};
        double t0 = 0.0, t1 = 1.0;
        for (int a = 0; a < 3; ++a) {
            if (std::abs(delta[a]) < 1.0e-12) {
                if (p[a] < lo[a] || p[a] > hi[a]) return false;
                continue;
            }
            double u0 = (lo[a] - p[a]) / delta[a], u1 = (hi[a] - p[a]) / delta[a];
            if (u0 > u1) std::swap(u0, u1);
            t0 = std::max(t0, u0);
            t1 = std::min(t1, u1);
            if (t0 > t1) return false;
        }
        return true;
    }

    // PathNavigation.isClearForMovementBetween with Block.COLLIDER and Fluid.NONE: true when no block collision shape lies on the segment.
    [[nodiscard]] bool clearColliderSegment(const TempPos& from, const TempPos& to) const {
        double delta[3] = {to.x - from.x, to.y - from.y, to.z - from.z};
        const double length = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        if (length < 1.0e-12) return true;
        const double p[3] = {from.x, from.y, from.z};
        const double dir[3] = {delta[0] / length, delta[1] / length, delta[2] / length};
        int cell[3] = {fl(from.x), fl(from.y), fl(from.z)};
        int step[3];
        double tMax[3], tDelta[3];
        for (int a = 0; a < 3; ++a) {
            step[a] = dir[a] > 0.0 ? 1 : dir[a] < 0.0 ? -1 : 0;
            if (step[a] == 0) {
                tMax[a] = std::numeric_limits<double>::infinity();
                tDelta[a] = std::numeric_limits<double>::infinity();
            } else {
                const double boundary = step[a] > 0 ? cell[a] + 1 : cell[a];
                tMax[a] = (boundary - p[a]) / dir[a];
                tDelta[a] = std::abs(1.0 / dir[a]);
            }
        }
        double travelled = 0.0;
        std::vector<Aabb> boxes;
        while (travelled <= length) {
            if (cell[1] >= kMinY && cell[1] < kMaxY) {
                const Block block = level.block(cell[0], cell[1], cell[2]);
                const VoxelShape shape = collisionShapes().shape(block);
                if (!shape.empty()) {
                    boxes.clear();
                    shape.boxes(boxes);
                    for (const Aabb& box : boxes) {
                        if (segmentHitsBox(p, delta, box, cell[0], cell[1], cell[2])) return false;
                    }
                }
            }
            int axis = 0;
            if (tMax[1] < tMax[axis]) axis = 1;
            if (tMax[2] < tMax[axis]) axis = 2;
            if (tMax[axis] == std::numeric_limits<double>::infinity()) break;
            travelled = tMax[axis];
            if (travelled > length) break;
            cell[axis] += step[axis];
            tMax[axis] += tDelta[axis];
        }
        return true;
    }

    // AmphibiousPathNavigation.canMoveDirectly: in a liquid, a collider-clear segment from the mob to the next node's entity position.
    [[nodiscard]] bool canMoveDirectly(const TempPos& start, const TempPos& stop) const {
        if (!sp().path.amphibious) return false;
        if (!m.inWater && !m.inLava) return false;  // (Entity.isInLiquid)
        const TempPos to{stop.x, stop.y + static_cast<double>(m.height) * 0.5, stop.z};
        return clearColliderSegment(start, to);
    }

    // PathNavigation.shouldTargetNextNodeInDirection: the amphibious direct segment wins if clear; otherwise the next-vs-next2 dot rule.
    [[nodiscard]] bool shouldTargetNextNodeInDirection(const TempPos& pos) const {
        if (m.pathIndex + 1 >= m.path.size()) return false;
        const auto& next = m.path[m.pathIndex];
        const auto& next2 = m.path[m.pathIndex + 1];
        const double cx = next[0] + 0.5, cy = static_cast<double>(next[1]), cz = next[2] + 0.5;
        const double ax = cx - pos.x, ay = cy - pos.y, az = cz - pos.z;
        const double d = ax * ax + ay * ay + az * az;
        if (d >= 4.0) return false;  // (closerThan(center, 2.0))
        const int offset = static_cast<int>(m.width + 1.0f);
        const TempPos nextEntity{static_cast<double>(next[0]) + static_cast<double>(offset) * 0.5, cy,
                                 static_cast<double>(next[2]) + static_cast<double>(offset) * 0.5};
        if (canMoveDirectly(pos, nextEntity)) return true;
        const double bx = next2[0] + 0.5 - pos.x, by = static_cast<double>(next2[1]) - pos.y, bz = next2[2] + 0.5 - pos.z;
        const double e = bx * bx + by * by + bz * bz;
        if (!(e < d || d < 0.5)) return false;
        // (Vec3.normalize: a vector shorter than 1.0E-5f (9.999999747378752E-6) becomes ZERO; dot(ZERO, anything) is 0.)
        const double la = std::sqrt(d), lb = std::sqrt(e);
        constexpr double kNormalizeMin = 1.0e-5f;
        const double nax = la < kNormalizeMin ? 0.0 : ax / la, nay = la < kNormalizeMin ? 0.0 : ay / la, naz = la < kNormalizeMin ? 0.0 : az / la;
        const double nbx = lb < kNormalizeMin ? 0.0 : bx / lb, nby = lb < kNormalizeMin ? 0.0 : by / lb, nbz = lb < kNormalizeMin ? 0.0 : bz / lb;
        return nbx * nax + nby * nay + nbz * naz < 0.0;
    }

    // PathNavigation.doStuckDetection: every hundred ticks the mob must have got a quarter of its speed's square times a hundred away from where it was, in three
    // dimensions; and a path that spends three times its expected travel time on the same node is thrown away.
    void doStuckDetection(const TempPos& pos) {
        if (m.navTick - m.lastStuckCheck > 100) {
            const float sp = m.speedValue();
            const float f = sp >= 1.0f ? sp : sp * sp;
            const float g = f * 100.0f * 0.25f;
            const double ox = pos.x - m.lastStuckCheckX, oy = pos.y - m.lastStuckCheckY, oz = pos.z - m.lastStuckCheckZ;
            if (ox * ox + oy * oy + oz * oz < static_cast<double>(g) * static_cast<double>(g)) {
                m.navStuck = true;
                stop();
            } else {
                m.navStuck = false;
            }
            m.lastStuckCheck = m.navTick;
            m.lastStuckCheckX = pos.x;
            m.lastStuckCheckY = pos.y;
            m.lastStuckCheckZ = pos.z;
        }
        if (m.path.empty() || m.pathIndex >= m.path.size()) return;
        const auto& node = m.path[m.pathIndex];
        const long long now = in.gameTime;
        if (m.timeoutCachedNode == node) {
            m.timeoutTimer += now - m.lastTimeoutCheck;
        } else {
            m.timeoutCachedNode = node;
            const double ox = pos.x - (node[0] + 0.5), oy = pos.y - node[1], oz = pos.z - (node[2] + 0.5);
            const double dist = std::sqrt(ox * ox + oy * oy + oz * oz);
            const float sp = m.speedValue();
            m.timeoutLimit = sp > 0.0f ? dist / static_cast<double>(sp) * 20.0 : 0.0;
        }
        if (m.timeoutLimit > 0.0 && static_cast<double>(m.timeoutTimer) > m.timeoutLimit * 3.0) {
            resetStuckTimeout();
            stop();
        }
        m.lastTimeoutCheck = now;
    }

    [[nodiscard]] double groundY(const TempPos& pos) const {
        if (sp().path.amphibious) return pos.y;  // AmphibiousPathNavigation.getGroundY: the target itself
        const int bx = fl(pos.x), by = fl(pos.y), bz = fl(pos.z);
        const Block below = level.block(bx, by - 1, bz);
        if (blockRegistry().state(below).has(kStateAir)) return pos.y;
        // WalkNodeEvaluator.getFloorLevel(level, pos): the top of the block below's collision shape.
        const VoxelShape shape = collisionShapes().shape(below);
        if (shape.empty()) return static_cast<double>(by - 1);
        return static_cast<double>(by - 1) + shape.bounds().maxY;
    }

    // PathNavigation.followThePath: one node advance at most, then the path's own stuck checks.
    void followThePath(const TempPos& pos) {
        const float waypoint = m.width > 0.75f ? m.width / 2.0f : 0.75f - m.width / 2.0f;
        const auto node = m.path[m.pathIndex];
        const double ox = std::abs(m.x - (node[0] + 0.5)), oy = std::abs(m.y - node[1]), oz = std::abs(m.z - (node[2] + 0.5));
        const bool reached = ox < static_cast<double>(waypoint) && oz < static_cast<double>(waypoint) && oy < 1.0;
        if (reached || (canCutCorner(pathKindAt(m.pathIndex)) && shouldTargetNextNodeInDirection(pos))) {
            ++m.pathIndex;
            resetStuckCheck();
        }
        doStuckDetection(pos);
    }

    // ---- villager doors: InteractWithDoor (brain/behavior/InteractWithDoor.java) ----
    static bool woodenDoorForInteraction(std::string_view name) {
        if (name.size() < 5 || name.compare(name.size() - 5, 5, "_door") != 0) return false;
        return mobDoorOpensByHand(name);  // 26.4.1 mob_interactable_doors: wooden/copper families, never iron or gold
    }

    static std::string doorSound(std::string_view name, bool open) {
        std::string_view family = "wooden";
        if (name.find("iron") != std::string_view::npos) family = "iron";
        else if (name.find("copper") != std::string_view::npos) family = "copper";
        else if (name.rfind("bamboo", 0) == 0) family = "bamboo_wood";
        else if (name.rfind("cherry", 0) == 0) family = "cherry_wood";
        else if (name.rfind("crimson", 0) == 0 || name.rfind("warped", 0) == 0) family = "nether_wood";
        return "block." + std::string(family) + "_door." + (open ? "open" : "close");
    }

    // DoorBlock.setOpen: both halves, open flag set, powered cleared, and the wooden door sound.
    void setDoorOpen(int x, int y, int z, bool open) {
        const BlockRegistry& reg = blockRegistry();
        const Block b = level.block(x, y, z);
        const std::string& name = reg.type(b).name;
        if (!woodenDoorForInteraction(name)) return;
        if ((reg.get(b, "open") == "true") == open) return;
        const auto apply = [&](Block from) { return reg.with(reg.with(from, "open", open ? "true" : "false"), "powered", "false"); };
        setBlock(x, y, z, apply(b));
        const int oy = reg.get(b, "half") == "lower" ? y + 1 : y - 1;
        const Block other = level.block(x, oy, z);
        if (reg.state(other).block == reg.state(b).block) setBlock(x, oy, z, apply(other));
        const std::string snd = doorSound(name, open);
        sound(snd.c_str(), 1.0f, 0.9f + random() * 0.1f);
    }

    [[nodiscard]] bool otherMobComingThroughDoor(const std::array<int, 3>& door) const {
        const double cx = door[0] + 0.5, cy = door[1] + 0.5, cz = door[2] + 0.5;
        for (const Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species) continue;
            const double ox = cx - other.x, oy = cy - other.y, oz = cz - other.z;
            if (ox * ox + oy * oy + oz * oz >= 4.0) continue;
            if (other.path.empty() || other.pathIndex >= other.path.size() || other.pathIndex == 0) continue;
            const auto& prev = other.path[other.pathIndex - 1];
            const auto& next = other.path[other.pathIndex];
            if (prev == door || next == door) return true;
        }
        return false;
    }

    void closeDoorsPassedThrough(const std::array<int, 3>* prev, const std::array<int, 3>* next) {
        const BlockRegistry& reg = blockRegistry();
        for (std::size_t i = 0; i < m.doorsToClose.size();) {
            const auto door = m.doorsToClose[i];
            if ((prev != nullptr && *prev == door) || (next != nullptr && *next == door)) {
                ++i;
                continue;
            }
            const double dx = door[0] + 0.5 - m.x, dy = door[1] + 0.5 - m.y, dz = door[2] + 0.5 - m.z;
            if (dx * dx + dy * dy + dz * dz >= 9.0) {  // (too far away: more than three blocks from its center)
                m.doorsToClose.erase(m.doorsToClose.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            const Block b = level.block(door[0], door[1], door[2]);
            if (!woodenDoorForInteraction(reg.type(b).name) || reg.get(b, "open") != "true" || otherMobComingThroughDoor(door)) {
                m.doorsToClose.erase(m.doorsToClose.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            setDoorOpen(door[0], door[1], door[2], false);
            m.doorsToClose.erase(m.doorsToClose.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

    void rememberDoor(const std::array<int, 3>& door) {
        if (std::find(m.doorsToClose.begin(), m.doorsToClose.end(), door) == m.doorsToClose.end()) m.doorsToClose.push_back(door);
    }

    // InteractWithDoor: on reaching a path node (after the first), a mob whose NodeEvaluator.canOpenDoors is set opens an
    // interactable door (wooden or copper family) at the previous or next node and remembers it; then close the remembered
    // doors it has passed and is no longer using, unless another mob of its kind is walking through it.
    void interactWithDoor() {
        // (a zombie's path goes through a door, but no goal opens one for it: InteractWithDoor is the villagers' behaviour)
        if (!pathOptions().canOpenDoors || m.canBreakDoors) return;
        if (m.path.empty() || m.pathIndex == 0 || m.pathIndex >= m.path.size()) return;
        const auto& prevNode = m.path[m.pathIndex - 1];
        const auto& nextNode = m.path[m.pathIndex];
        if (m.hasLastDoorNode && m.lastDoorNode == nextNode) {
            m.doorCooldown = 20;
        } else if (--m.doorCooldown > 0) {
            return;
        }
        m.lastDoorNode = nextNode;
        m.hasLastDoorNode = true;
        const BlockRegistry& reg = blockRegistry();
        const auto consider = [&](const std::array<int, 3>& node) {
            const Block b = level.block(node[0], node[1], node[2]);
            if (!woodenDoorForInteraction(reg.type(b).name)) return;
            if (reg.get(b, "open") != "true") setDoorOpen(node[0], node[1], node[2], true);
            rememberDoor(node);
        };
        consider(prevNode);
        consider(nextNode);
        closeDoorsPassedThrough(&prevNode, &nextNode);
    }

    [[nodiscard]] bool pathActive() const { return !m.path.empty() && m.pathIndex < m.path.size(); }

    // PathNavigation.shouldRecomputePath(BlockPos): a changed block within the remaining path's node-count radius of the midpoint between
    // the mob and the path's end node asks for the path to be rebuilt (while no recompute is already delayed).
    [[nodiscard]] bool shouldRecomputePath(const std::array<int, 3>& pos) const {
        if (m.hasDelayedRecomputation) return false;
        if (m.path.empty() || m.pathIndex >= m.path.size()) return false;
        const auto& target = m.path.back();
        const double mx = (static_cast<double>(target[0]) + m.x) / 2.0;
        const double my = (static_cast<double>(target[1]) + m.y) / 2.0;
        const double mz = (static_cast<double>(target[2]) + m.z) / 2.0;
        const double ox = (static_cast<double>(pos[0]) + 0.5) - mx;
        const double oy = (static_cast<double>(pos[1]) + 0.5) - my;
        const double oz = (static_cast<double>(pos[2]) + 0.5) - mz;
        const double distance = static_cast<double>(m.path.size() - m.pathIndex);
        return ox * ox + oy * oy + oz * oz < distance * distance;
    }

    // PathNavigation.recomputePath: at most every 21 ticks, rebuild the path towards the retained targetPos/reachRange; otherwise mark the
    // recomputation as delayed for the next tick (tick() retries while the flag is set). Without a targetPos (a path placed by moveTo(Path)
    // never sets one) nothing is rebuilt and the flag is left as it was. The old path is dropped even when the new search fails.
    void recomputePath() {
        const long long now = in.gameTime;
        if (now - m.timeLastRecompute > 20 && canUpdatePath()) {
            if (m.hasTargetPos) {
                m.path.clear();
                m.pathKinds.clear();
                m.pathIndex = 0;
                if (m.y >= static_cast<double>(kMinY)) {
                    MobPathOptions opts = pathOptions();
                    opts.reachRange = m.reachRange;
                    MobPathResult found;
                    if (const auto adjusted = createPathTarget(m.pathGoal)) {
                        found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), opts);
                        trimSunPath(found);
                    }
                    if (!found.cells.empty()) {
                        m.path = std::move(found.cells);
                        m.pathKinds = std::move(found.kinds);
                        m.pathGoal = found.target;
                        resetStuckTimeout();
                    }
                }
                m.timeLastRecompute = now;
                m.hasDelayedRecomputation = false;
            }
        } else {
            m.hasDelayedRecomputation = true;
        }
    }

    // PathNavigation.tick: advance the walked path by one node (or in the air, when the next node lies below), then steer at the next node's center.
    void follow() {
        if (m.navFollowedTick == m.navTick) return;
        m.navFollowedTick = m.navTick;
        if (m.hasDelayedRecomputation) recomputePath();
        if (!pathActive()) return;
        const TempPos pos = tempPos();
        if (canUpdatePath()) {
            interactWithDoor();
            if (!pathActive()) return;
            followThePath(pos);
        } else {
            const auto& node = m.path[m.pathIndex];
            const int offset = static_cast<int>(m.width + 1.0f);
            const TempPos next{static_cast<double>(node[0]) + static_cast<double>(offset) * 0.5, static_cast<double>(node[1]),
                               static_cast<double>(node[2]) + static_cast<double>(offset) * 0.5};
            if (pos.y > next.y && !m.onGround && fl(pos.x) == fl(next.x) && fl(pos.z) == fl(next.z)) {
                ++m.pathIndex;
                resetStuckCheck();
            }
        }
        if (!pathActive()) return;
        const auto& node = m.path[m.pathIndex];
        const int offset = static_cast<int>(m.width + 1.0f);
        const TempPos next{static_cast<double>(node[0]) + static_cast<double>(offset) * 0.5, static_cast<double>(node[1]),
                           static_cast<double>(node[2]) + static_cast<double>(offset) * 0.5};
        m.moveSpeed = m.navSpeed;  // (MoveControl.setWantedPosition gets the stored speedModifier)
        const double ddx = next.x - m.x, ddz = next.z - m.z;
        if (ddx * ddx + ddz * ddz > 1.0e-8) turnBody(yawTo(ddx, ddz), 90.0f);
        (void)groundY(next);  // (the ground height the game feeds its MoveControl; Falcon's walking code only needs the horizontal cell)
        // MoveControl / JumpControl: jump when a wall stops it, or when the next cell is higher and it is nearly there.
        const bool stepUp = node[1] > m.y + 0.5;
        if (m.onGround && (m.horizontalCollision || (stepUp && ddx * ddx + ddz * ddz < 2.25))) m.wantsJump = true;
    }

    // PathNavigation.moveTo(Path, speed): the active path receives the new speed modifier and, only when its nodes changed, a fresh stuck-check origin.
    bool resumePath(float speed, bool pathChanged) {
        if (!pathActive()) return false;
        trimPath();
        if (!pathActive()) return false;
        m.navSpeed = speed;
        if (pathChanged) resetStuckCheck();
        return true;
    }

    // PathNavigation.createPath's new-path branch followed by moveTo(Path, speed): keep every node PathFinder returned, starting at the start cell
    // (index 0). moveTo(Path) compares node coordinates only (Path.sameAs): when the new path walks the same cells as the stored one, the old Path
    // object stays in place (nextNodeIndex, target, node kinds), and if it is already done moveTo returns false without touching the speed.
    bool installPath(MobPathResult&& found, float speed, int reachRange) {
        if (found.cells.empty()) return false;
        const bool pathChanged = found.cells != m.path;
        m.pathGoal = found.target;  // (createPath stores the target it was asked for before moveTo is called)
        m.hasTargetPos = true;
        m.reachRange = reachRange;
        resetStuckTimeout();  // (createPath's resetTimeout runs whenever a path has a target)
        if (pathChanged) {
            m.path = std::move(found.cells);
            m.pathKinds = std::move(found.kinds);
            m.pathIndex = 0;
        } else if (m.pathIndex >= m.path.size()) {
            return false;  // (isDone on the unchanged Path object)
        }
        return resumePath(speed, pathChanged);
    }

    // PathNavigation.moveTo(double,double,double,double) -> createPath(BlockPos, 1): a dry goal is moved above the floor, the active path is reused while
    // its target is the same, and a null path (airborne, unloaded chunk, no route) clears the current one.
    void walkTo(double tx, double ty, double tz, float speed) override {
        if (m.y < static_cast<double>(kMinY)) {  // PathNavigation.createPath: mob below the build floor returns null
            stop();
            return;
        }
        if (!canUpdatePath()) {  // createPath returns null when the navigator cannot update (GroundPathNavigation.canUpdatePath)
            stop();
            return;
        }
        const auto adjusted = createPathTarget({fl(tx), fl(ty), fl(tz)});
        if (!adjusted) {
            stop();
            return;
        }
        if (pathActive() && m.hasTargetPos && m.pathGoal == *adjusted) {
            if (resumePath(speed, false)) follow();
            return;
        }
        MobPathResult found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), pathOptions());
        trimSunPath(found);
        if (found.cells.empty()) {  // moveTo(null, speed) drops the path
            stop();
            return;
        }
        if (!installPath(std::move(found), speed, 1)) return;  // (the new path is empty once trimmed: it is done, nothing to follow)
        follow();
    }

    // PathNavigation.moveTo(Entity, speed) -> createPath(Entity, 1): the target is the entity's block cell below its surface, and a null path (airborne,
    // unloaded chunk, no route) leaves the existing path and speed alone instead of clearing them — the navigation keeps ticking along what it had.
    bool walkToEntity(double tx, double ty, double tz, float speed, int reachRange = 1) override {
        if (m.y < static_cast<double>(kMinY)) {  // PathNavigation.createPath: mob below the build floor returns null
            follow();
            return false;
        }
        if (!canUpdatePath()) {
            follow();
            return false;
        }
        const auto adjusted = createPathTarget({fl(tx), fl(ty), fl(tz)});
        if (!adjusted) {
            follow();
            return false;
        }
        if (pathActive() && m.hasTargetPos && m.pathGoal == *adjusted) {
            const bool ready = resumePath(speed, false);
            follow();
            return ready;
        }
        MobPathOptions options = pathOptions();
        options.reachRange = reachRange;
        MobPathResult found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), options);
        trimSunPath(found);
        if (found.cells.empty()) {  // createPath returned null: PathNavigation.moveTo(Entity) does not touch the old path
            follow();
            return false;
        }
        if (!installPath(std::move(found), speed, reachRange)) {  // moveTo(path, speed) is false when the new path is already done
            follow();
            return false;
        }
        follow();
        return true;
    }

    void turnBody(float target, float maxStep) override {
        const float d = std::clamp(wrapDegrees(target - m.yaw), -maxStep, maxStep);
        m.yaw += d;
    }

    // The head follows what the mob looks at (the player, or straight ahead), at most 75 degrees off the body.
    void lookAt(double tx, double ty, double tz) override {
        const double ddx = tx - m.x, ddz = tz - m.z, ddy = ty - m.eyeY();
        const float wantYaw = std::clamp(wrapDegrees(yawTo(ddx, ddz) - m.yaw), -75.0f, 75.0f);
        const float wantPitch = std::clamp(static_cast<float>(-std::atan2(ddy, std::sqrt(ddx * ddx + ddz * ddz))) * kDegrees, -40.0f, 40.0f);
        m.headYaw += std::clamp(wantYaw - m.headYaw, -30.0f, 30.0f);
        m.headPitch += std::clamp(wantPitch - m.headPitch, -20.0f, 20.0f);
    }
    void lookAhead() override {
        m.headYaw *= 0.8f;
        m.headPitch *= 0.8f;
    }

    // MeleeAttackGoal, from its 26.3 bytecode: canUse checks at most once every 20 ticks (COOLDOWN_BETWEEN_CAN_USE_CHECKS) and asks
    // navigation.createPath(target, 0) — starting when that path exists or the target is already inside the attack box. start() calls
    // navigation.moveTo(path, speed) and zeroes both timers. tick() looks at the target's eyes (30°, 30°), counts the repath timer down
    // and, while the target is in sight (or followingTargetEvenIfNotSeen), recalculates at zero: it skips 5 % of recalculations when the
    // target has not moved a block from the last pathed spot, otherwise sets 4 + rand(7) ticks, +10 past 32 blocks, +5 past 16, +15 when
    // moveTo fails (adjustedTickDelay leaves it unchanged: requiresUpdateEveryTick is true). Then it counts the attack timer down and
    // strikes when that is zero, the target is in the attack box and in sight; the caller resets the timer to 20. canContinueToUse fails
    // when the navigation is done (with followingTargetEvenIfNotSeen false): the goal stops, navigation and all, and the caller drops
    // its target, as stop() sets the mob's target to null for anything but a creative or spectating player.
    bool meleeGoal(double tx, double ty, double tz, double eyeY, double tw, double th, int targetMob, bool visible, bool followEvenIfNotSeen, float speed, bool& attack) override {
        attack = false;
        if (m.meleeRunning && m.meleeTargetMob != targetMob) {  // (another target: the old goal stops first)
            stop();
            m.meleeRunning = false;
        }
        // Mob.isWithinMeleeAttackRange: getAttackBoundingBox() = own bounding box inflated by DEFAULT_ATTACK_REACH = sqrt(2.04F) - 0.6F
        // horizontally (nothing vertically), intersecting the target's box.
        const auto inRange = [&] {
            constexpr double kDefaultAttackReach = 0.8283;  // sqrt(2.04) - 0.6
            const double reach = (static_cast<double>(m.width) + tw) * 0.5 + kDefaultAttackReach;
            return std::abs(tx - m.x) < reach && std::abs(tz - m.z) < reach && ty < m.y + static_cast<double>(m.height) && ty + th > m.y;
        };
        if (!m.meleeRunning) {
            if (m.age - m.meleeLastCanUse < 20) return false;  // canUse's COOLDOWN_BETWEEN_CAN_USE_CHECKS
            m.meleeLastCanUse = m.age;
            bool hasPath = false;
            bool existing = false;
            if (m.y >= static_cast<double>(kMinY) && canUpdatePath()) {  // createPath is null below the floor, when the navigator cannot update, and for an unloaded goal chunk
                const auto adjusted = createPathTarget({fl(tx), fl(ty), fl(tz)});
                if (adjusted) {
                    if (pathActive() && m.hasTargetPos && m.pathGoal == *adjusted) {  // createPath reuses only a live path whose stored targetPos matches
                        hasPath = true;
                        existing = true;
                    } else {
                        MobPathOptions options = pathOptions();
                        options.reachRange = 0;  // (MeleeAttackGoal: navigation.createPath(target, 0))
                        MobPathResult found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), options);
                        trimSunPath(found);
                        if (!found.cells.empty()) hasPath = installPath(std::move(found), speed, 0);
                    }
                }
            }
            if (!hasPath && !inRange()) return false;  // canUse: no path and not within reach
            // start(): navigation.moveTo(path, speed); setAggressive(true); ticksUntilNextPathRecalculation = 0; ticksUntilNextAttack = 0
            if (hasPath && existing) hasPath = resumePath(speed, false);
            if (hasPath) follow();  // (tick(): path timer 0, but the goal's own tick starts on the next tick)
            else stop();                 // (moveTo(null, speed) or a done path: the navigation is left without a live path)
            m.meleeRunning = true;
            m.meleeTargetMob = targetMob;
            m.meleePathTimer = 0;
            m.attackCooldown = 0;
            return true;
        }
        // canContinueToUse: the target is alive (the caller's business); followingTargetEvenIfNotSeen false needs a live navigation.
        if (!followEvenIfNotSeen && !pathActive()) {
            stop();
            m.meleeRunning = false;
            return false;
        }
        lookAt(tx, eyeY, tz);
        m.meleePathTimer = std::max(m.meleePathTimer - 1, 0);
        if ((followEvenIfNotSeen || visible) && m.meleePathTimer <= 0) {
            const double px = tx - m.meleePathedX, py = ty - m.meleePathedY, pz = tz - m.meleePathedZ;
            const bool unchanged = (m.meleePathedX != 0.0 || m.meleePathedY != 0.0 || m.meleePathedZ != 0.0) && px * px + py * py + pz * pz < 1.0 && random() < 0.05f;
            if (!unchanged) {
                m.meleePathedX = tx;
                m.meleePathedY = ty;
                m.meleePathedZ = tz;
                int timer = 4 + randomInt(7);
                const double ox = tx - m.x, oy = ty - m.y, oz = tz - m.z;
                const double targetDistSq = ox * ox + oy * oy + oz * oz;  // (mob.distanceToSqr(target), not the player's)
                if (targetDistSq > 1024.0) timer += 10;
                else if (targetDistSq > 256.0) timer += 5;
                if (!walkToEntity(tx, ty, tz, speed, 0)) timer += 15;  // (MeleeAttackGoal: navigation.moveTo(target, 0, speed))
                m.meleePathTimer = timer;  // (adjustedTickDelay(ticks): requiresUpdateEveryTick() is true, so it stays as it is)
            }
        }
        m.attackCooldown = std::max(m.attackCooldown - 1, 0);
        if (m.attackCooldown <= 0 && inRange() && visible) attack = true;
        follow();  // (PathNavigation.tick runs every tick, goal or no goal; a repeat after walkToEntity above is skipped)
        return true;
    }
    void resetAttackCooldown() override { m.attackCooldown = 20; }
    [[nodiscard]] bool canSeeMob(const Mob& other) const override {
        return lineClear(level, m.x, m.eyeY(), m.z, other.x, other.eyeY(), other.z);
    }

    // ---- the animals (world/breeding.hpp): Animal's love, FollowParentGoal and FollowOwnerGoal ----
    // True when one of them moved the mob, so that the stroll stays out of the way. A tamed one that was told to sit does not move at all, whatever
    // else it would like to do.
    bool animalGoals() {
        if (m.sitting) {
            stop();
            lookAhead();
            return true;
        }
        if (m.trader) {  // (VillagerMakeLove, which runs only for a villager)
            if (m.love <= 0) {
                m.breedPartner = 0;
                m.breedLoveTime = 0;
                return false;
            }
            return seekPartner();
        }
        if (animalRule(sp().id) == nullptr) return false;
        if (m.love <= 0) {  // (BreedGoal.canContinueToUse fails once the love has run out: stop clears partner and loveTime)
            m.breedPartner = 0;
            m.breedLoveTime = 0;
        } else {
            return seekPartner();
        }
        if (tempted()) return true;
        if (m.baby()) return followParent();
        if (m.tamed && !isHorseKind(sp().id)) return followOwner();  // (a tamed horse stays where it was left)
        return false;
    }

    // TemptGoal: food held out within ten blocks is walked after, up to two and a half blocks off. A pig comes for a carrot on a stick too, a strider for
    // its fungus on one. A tamed one minds its owner instead.
    bool tempted() {
        if (m.tamed || m.mount.ridden || in.foods == nullptr || distSq > 100.0) return false;
        bool wanted = false;
        for (const Item held : in.playerHolds) {
            if (held == Item::Air) continue;
            const std::string_view stick = steeringItem(sp().id);
            wanted = wanted || in.foods->isFood(sp().id, held);
            if (!stick.empty()) {
                const auto id = itemRegistry().find(std::string(stick));
                wanted = wanted || (id && *id == held);
            }
        }
        if (!wanted) return false;
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        if (distSq > 6.25) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.2f);
        } else {
            stop();
        }
        return true;
    }

    // HappyGhastAi.initIdleActivity: FollowTemptation(1.25, 3.0, true) over the happy ghast's tempt range (16 blocks, the TEMPT_RANGE attribute). What
    // tempts it is the snowball (happy_ghast_food) and, for an adult, the sixteen harnesses (happy_ghast_tempt_items; a baby takes the snowball only).
    // It walks after the held item at 1.25 and stops three blocks off. False when nothing tempts it, so the passive wander goes on as before.
    bool happyGhastTempted() {
        static const std::vector<Item> items = [] {
            std::vector<Item> found;
            for (const char* name : {"snowball", "white_harness", "orange_harness", "magenta_harness", "light_blue_harness", "yellow_harness", "lime_harness",
                                     "pink_harness", "gray_harness", "light_gray_harness", "cyan_harness", "purple_harness", "blue_harness", "brown_harness",
                                     "green_harness", "red_harness", "black_harness"}) {
                if (const auto id = itemRegistry().find(name)) found.push_back(*id);
            }
            return found;
        }();
        if (m.baby() || m.tamed || m.mount.ridden || m.panic > 0 || distSq > 256.0) return false;
        bool wanted = false;
        for (const Item held : in.playerHolds) {
            for (const Item food : items) wanted = wanted || held == food;
        }
        if (!wanted) return false;
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        if (distSq > 9.0) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.25f);
        } else {
            stop();
        }
        return true;
    }

    // HappyGhast.tick and scanPlayerAboveGhast: a player whose feet are in the box one block round the ghast and up to half its height above its top keeps
    // it still at 10 ticks; otherwise the count runs down once it is past its first three seconds (tickCount above 60). While it is still it does not move.
    bool happyGhastStill() {
        if (m.ghastStill > 0 && m.age > 60) --m.ghastStill;
        const double top = m.y + static_cast<double>(m.height);
        const double halfWidth = static_cast<double>(m.width) / 2.0 + 1.0;
        if (in.playerTargetable && in.player[0] >= m.x - halfWidth && in.player[0] < m.x + halfWidth && in.player[2] >= m.z - halfWidth && in.player[2] < m.z + halfWidth
            && in.player[1] >= top - 1.0e-5 && in.player[1] < top + static_cast<double>(m.height) / 2.0) {
            m.ghastStill = 10;
        }
        if (m.ghastStill <= 0) return false;
        m.vx = m.vy = m.vz = 0.0;
        return true;
    }

    // BabyFollowAdult (HappyGhastAi.initIdleActivity, priorities 2 and 3, at 1.1; ADULT_FOLLOW_RANGE 3 to 16): a baby happy ghast walks after the nearest player
    // it can see at that range (to the eye), and failing that after the nearest adult happy ghast. Its distance is closerThan(17) and not closerThan(3).
    bool happyGhastFollow() {
        if (!m.baby() || m.panic > 0) return false;
        if (in.playerTargetable && canSeePlayer() && distSq >= 9.0 && distSq < 289.0) {
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            walkToEntity(in.player[0], in.playerEyeY, in.player[2], 1.1f);
            return true;
        }
        const Mob* adult = nullptr;
        double best = 289.0;
        for (const Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species || other.baby()) continue;
            const double ddx = other.x - m.x, ddy = other.y - m.y, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddy * ddy + ddz * ddz;
            if (d2 < 9.0 || d2 >= best) continue;
            best = d2;
            adult = &other;
        }
        if (adult == nullptr) return false;
        lookAt(adult->x, adult->y, adult->z);
        walkToEntity(adult->x, adult->y, adult->z, 1.1f);
        return true;
    }

    // BreedGoal.getFreePartner: the nearest of its kind that it can mate with and that is not running in a panic, within eight blocks.
    // PARTNER_TARGETING is non-combat, range 8.0, ignoring line of sight: distanceToSqr <= 64.0, measured from the mob's feet.
    Mob* freePartner() {
        Mob* partner = nullptr;
        const double reach = kAnimalLoveRange * kAnimalLoveRange;
        double best = std::numeric_limits<double>::max();
        for (Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead()) continue;
            if (isHorseKind(sp().id)) {  // Horse.canMate: a horse and a donkey too, and only tamed, unhurt ones
                if (!mountSpeciesMate(sp().id, other.species->id) || !mountCanParent(m) || !mountCanParent(other)) continue;
            } else if (other.species != m.species) {
                continue;
            }
            if (m.turtleHasEgg || other.turtleHasEgg) continue;  // (TurtleBreedGoal.canUse: not while it carries an egg)
            if (!animalCanMate(m.growingAge, m.love, other.growingAge, other.love)) continue;
            if (other.panic > 0) continue;  // (PathfinderMob.isPanicking)
            const double ddx = other.x - m.x, ddy = other.y - m.y, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddy * ddy + ddz * ddz;
            if (d2 > reach || d2 >= best) continue;
            best = d2;
            partner = &other;
        }
        return partner;
    }

    // BreedGoal (Animal, 1.0; VillagerMakeLove walks at its SPEED_MODIFIER of 0.5): while the animal is in love, it claims the nearest free
    // partner, walks to it with entity-target navigation (which leaves the path alone while it is airborne), looks at it, and counts its ticks;
    // at adjustedTickDelay(60) = 30 ticks, within three blocks (distanceToSqr < 9.0), the two breed. canContinueToUse holds while the partner is
    // alive, in love, loveTime < 60 and not panicking; stop() clears partner and loveTime. Starting the goal is the tick it finds a partner, and
    // its first tick comes on the following tick, as GoalSelector.tick starts a goal without ticking it.
    bool seekPartner() {
        const auto continueToUse = [this](const Mob* p) {
            return p != nullptr && !p->dead() && p->love > 0 && m.breedLoveTime < kAnimalBreedLoveTicks && p->panic <= 0;
        };
        Mob* partner = m.breedPartner != 0 ? mobs.find(m.breedPartner) : nullptr;
        if (!continueToUse(partner)) {  // the running goal (if any) stops: partner = null, loveTime = 0
            m.breedPartner = 0;
            m.breedLoveTime = 0;
            if (m.love <= 0) return false;  // (canUse: the animal must be in love)
            partner = freePartner();
            if (partner == nullptr) return false;
            m.breedPartner = partner->id;  // start() — no tick yet
            return true;
        }
        lookAt(partner->x, partner->eyeY(), partner->z);
        walkToEntity(partner->x, partner->y, partner->z, m.trader ? 0.5f : 1.0f);
        if (++m.breedLoveTime >= kAnimalBreedLoveTicks / 2) {
            const double ddx = partner->x - m.x, ddy = partner->y - m.y, ddz = partner->z - m.z;
            if (ddx * ddx + ddy * ddy + ddz * ddz < kAnimalBreedDistance * kAnimalBreedDistance) {
                if (m.trader && partner->trader && !mobs.villagerHasSpareBed(m, in)) {
                    // VillagerMakeLove.tryToGiveBirth: no bed is free for the child, so both get the angry cloud (entity event 13) and there is no
                    // child. Both have eaten for it all the same (eatAndDigestFood), and the love is over.
                    Mobs::villagerDigest(m);
                    Mobs::villagerDigest(*partner);
                    mobs.emitAround(m, "angry_villager", 5);
                    mobs.emitAround(*partner, "angry_villager", 5);
                    m.love = partner->love = 0;
                    m.breedPartner = 0;
                    m.breedLoveTime = 0;
                    return false;
                }
                mobs.breed(m, *partner);  // (the baby is made once every mob has thought: see Mobs::finishBirths)
            }
        }
        return true;
    }

    // FollowParentGoal: a baby walks after the nearest grown one of its kind within eight blocks, and stops once it is within three, so that it is not
    // left behind. With no grown one about it wanders like any animal.
    bool followParent() {
        const Mob* parent = nullptr;
        double best = 64.0;
        for (const Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species || other.baby()) continue;
            if (std::abs(other.y - m.y) > 4.0) continue;
            const double ddx = other.x - m.x, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddz * ddz;
            if (d2 < best) {
                best = d2;
                parent = &other;
            }
        }
        if (parent == nullptr) return false;
        if (best < 9.0) return false;  // (near enough: it can look about on its own)
        walkToEntity(parent->x, parent->y, parent->z, 1.0f);  // (FollowParentGoal: navigation.moveTo(parent, speedModifier))
        return true;
    }

    // FollowOwnerGoal: a tamed animal keeps near the player — it comes past ten blocks and is put beside them past twelve — and a wolf or a cat that ran
    // to the player's side turns its head to them as it stands there.
    bool followOwner() {
        if (distSq > kAnimalTeleportOwner * kAnimalTeleportOwner) {
            if (++m.teleportTimer >= 10) {  // (FollowOwnerGoal waits between its tries at the spot beside the player)
                m.teleportTimer = 0;
                teleportNear(in.player[0], in.player[1], in.player[2]);
            }
            return true;
        }
        m.teleportTimer = 0;
        if (distSq > kAnimalFollowOwner * kAnimalFollowOwner) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);  // (FollowOwnerGoal: navigation.moveTo(owner, speedModifier))
            return true;
        }
        if (distSq < 25.0) lookAt(in.player[0], in.playerEyeY, in.player[2]);
        return false;
    }

    // ---- the turtle (Turtle.registerGoals, in the game's priority order) ----
    // MoveToBlockGoal.findNearestBlock: rings of cells round the mob, nearest first, in the game's own order. The block tested is the one under
    // each cell (y - 1 from the feet), over the heights from `verticalStart` to `verticalRange` in the game's order (0, 1, -1 for the laying
    // search; -1 alone for the water search). The first that `accept` takes is the spot.
    template <typename Accept> bool turtleNearest(int range, int verticalStart, int verticalRange, Accept accept, std::array<int, 3>& found) const {
        const int mx = fl(m.x), my = fl(m.y), mz = fl(m.z);
        for (int y = verticalStart; y <= verticalRange; y = y > 0 ? -y : 1 - y) {
            for (int r = 0; r < range; ++r) {
                for (int x = 0; x <= r; x = x > 0 ? -x : 1 - x) {
                    for (int z = x < r && x > -r ? r : 0; z <= r; z = z > 0 ? -z : 1 - z) {
                        const int bx = mx + x, by = my + y - 1, bz = mz + z;
                        if (accept(bx, by, bz)) {
                            found = {bx, by, bz};
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    }
    [[nodiscard]] bool turtleSandAt(int x, int y, int z) const {  // TurtleEggBlock.isSand
        const std::string_view name = blockRegistry().type(level.block(x, y, z)).name;
        return name == "sand" || name == "red_sand";
    }
    [[nodiscard]] bool turtleWaterAt(int x, int y, int z) const { return std::string_view(blockRegistry().type(level.block(x, y, z)).name) == "water"; }
    [[nodiscard]] bool turtleAirAt(int x, int y, int z) const { return blockRegistry().isAir(level.block(x, y, z)); }
    // Turtle.homePos.closerToCenterThan(position, r): within r of the middle of its home block.
    [[nodiscard]] bool turtleHomeWithin(double r) const {
        const double ox = m.turtleHome[0] + 0.5 - m.x, oy = m.turtleHome[1] + 0.5 - m.y, oz = m.turtleHome[2] + 0.5 - m.z;
        return ox * ox + oy * oy + oz * oz < r * r;
    }
    // DefaultRandomPos.getPosTowards: a random place within `h` across and `v` up of the mob that lies in the cone of `angle` either side of the way
    // to (tx, tz). Ten tries; none in the cone gives false.
    bool turtleTowards(double tx, double tz, int h, int v, double angle, std::array<double, 3>& out) {
        double tox = tx - m.x, toz = tz - m.z;
        const double len = std::sqrt(tox * tox + toz * toz);
        if (len < 1.0e-6) return false;
        tox /= len;
        toz /= len;
        for (int i = 0; i < 10; ++i) {
            const double px = static_cast<double>(randomInt(2 * h + 1) - h), pz = static_cast<double>(randomInt(2 * h + 1) - h);
            const double py = static_cast<double>(randomInt(2 * v + 1) - v);
            const double pl = std::sqrt(px * px + pz * pz);
            if (pl < 1.0e-6 || (px * tox + pz * toz) / pl < std::cos(angle)) continue;
            out = {m.x + px, m.y + py, m.z + pz};
            return true;
        }
        return false;
    }
    // The turtle's goals, in the game's priority: its panic (0), its breeding and laying (1), the food held out to it (2), the water (3), going home (4)
    // and swimming about (7). Whatever does not take the tick falls to the passive brain, which looks about and strolls; a turtle in the water, going
    // home or carrying an egg does not stroll (TurtleRandomStrollGoal), so it stands and looks instead.
    bool turtleGoals() {
        // Turtle.aiStep: a laying turtle digs, and every fifth tick the sand under it breaks out (levelEvent 2001, the sand's own bits).
        const int fx = fl(m.x), fy = fl(m.y), fz = fl(m.z);
        if (m.layEggCounter >= 1 && m.layEggCounter % 5 == 0 && turtleSandAt(fx, fy - 1, fz) && mobs.host_.blockBreak) {
            mobs.host_.blockBreak(level.block(fx, fy - 1, fz), fx, fy, fz);
        }
        // TurtlePanicGoal: a fright runs for water within seven blocks, or else to a place five to eight blocks off, at 1.2.
        if (m.panic > 0) {
            --m.panic;
            if (m.pathIndex >= m.path.size()) {
                std::array<int, 3> water{};
                if (turtleNearest(7, 0, 1, [this](int x, int y, int z) { return turtleWaterAt(x, y, z); }, water)) {
                    walkTo(water[0] + 0.5, water[1], water[2] + 0.5, 1.2f);
                } else {
                    const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 5.0 + static_cast<double>(mobs.random()) * 3.0;
                    walkTo(m.x + std::cos(a) * r, m.y, m.z + std::sin(a) * r, 1.2f);
                }
            } else {
                follow();
            }
            lookAhead();
            return true;
        }
        // TurtleBreedGoal: a grown turtle with no egg breeds as the other animals do (Mobs::breed makes the egg).
        if (!m.turtleHasEgg && seekPartner()) return true;
        // TurtleLayEggGoal: carrying an egg within nine blocks of home, it goes to the sand and lays there.
        if (m.turtleHasEgg && turtleHomeWithin(9.0) && turtleLayEgg()) return true;
        if (tempted()) return true;  // TemptGoal: seagrass held out
        if (turtleGoToWater()) return true;
        if (turtleGoHome()) return true;
        if (turtleTravel()) return true;
        if (m.inWater || m.turtleHasEgg || m.goingHome) {  // (no stroll: it stands and looks about)
            lookAhead();
            return true;
        }
        return false;
    }

    // TurtleLayEggGoal: a MoveToBlockGoal to sand with air over it, within sixteen blocks, re-searched after 100 to 200 ticks (reducedTickDelay of
    // 200 + nextInt(200)). Reached (within one block of the air above the sand), it digs for 200 ticks (adjustedTickDelay(200) is not halved
    // here: MoveToBlockGoal updates every tick) and lays one to four eggs there, and is in love for 600 ticks after. Returns true while it runs.
    bool turtleLayEgg() {
        Mob::TurtleMove& g = m.turtleEgg;
        if (g.spot) {
            const std::array<int, 3> s = *g.spot;
            if (!turtleAirAt(s[0], s[1] + 1, s[2]) || !turtleSandAt(s[0], s[1], s[2]) || g.tries > 1200) g.spot.reset();  // (canContinueToUse)
        }
        if (!g.spot) {
            if (g.wait > 0) {
                --g.wait;
                return false;
            }
            g.wait = (200 + mobs.randomInt(200) + 1) / 2;
            std::array<int, 3> found{};
            if (!turtleNearest(16, 0, 1, [this](int x, int y, int z) { return turtleAirAt(x, y + 1, z) && turtleSandAt(x, y, z); }, found)) return false;
            g.spot = found;  // (start: moveMobToBlock, the tries counted from 0)
            g.tries = 0;
            walkTo(found[0] + 0.5, found[1] + 1.0, found[2] + 0.5, 1.0f);
            return true;
        }
        const std::array<int, 3> s = *g.spot;
        // MoveToBlockGoal.tick: the target is the air above the sand; it is re-pathed every forty ticks until reached.
        const double ox = s[0] + 0.5 - m.x, oy = s[1] + 1.5 - m.y, oz = s[2] + 0.5 - m.z;
        if (ox * ox + oy * oy + oz * oz >= 1.0) {
            if (++g.tries % 40 == 0) walkTo(s[0] + 0.5, s[1] + 1.0, s[2] + 0.5, 1.0f);
            return true;
        }
        --g.tries;
        stop();
        if (m.inWater) return true;  // (no digging in the water)
        if (m.layEggCounter < 1) {  // setLayingEgg(true): the clock starts at one
            m.layEggCounter = 1;
            return true;
        }
        if (m.layEggCounter > 200) {  // TurtleLayEggGoal.tick: the eggs are laid on the sand's top, one to four, and the turtle is in love for 600 ticks
            const int eggs = mobs.randomInt(4) + 1;
            if (const auto egg = blockRegistry().find("turtle_egg")) setBlock(s[0], s[1] + 1, s[2], blockRegistry().with(*egg, "eggs", std::to_string(eggs)));
            sound("entity.turtle.lay_egg", 0.3f, 0.9f + random() * 0.2f);
            m.turtleHasEgg = false;
            m.layEggCounter = 0;
            m.love = 600;
            g.spot.reset();
            return true;
        }
        ++m.layEggCounter;
        return true;
    }

    // TurtleGoToWaterGoal: a baby that is not in the water, or a grown turtle that is not going home, has no egg and is not in the water, walks to the
    // water: a MoveToBlockGoal for water two blocks under its feet, within twenty-four blocks, re-pathed every 160 ticks and given up after 1200.
    // A baby walks at 2.0.
    bool turtleGoToWater() {
        Mob::TurtleMove& g = m.turtleWater;
        if (m.inWater) {  // (canContinueToUse: no longer needed once it is in the water)
            g.spot.reset();
            return false;
        }
        const float speed = m.baby() ? 2.0f : 1.0f;
        if (g.spot) {
            const std::array<int, 3> s = *g.spot;
            if (!turtleWaterAt(s[0], s[1], s[2]) || g.tries > 1200) g.spot.reset();
        }
        if (!g.spot) {
            if (!m.baby() && (m.goingHome || m.turtleHasEgg)) return false;  // (canUse: a grown turtle only when it may)
            if (g.wait > 0) {
                --g.wait;
                return false;
            }
            g.wait = (200 + mobs.randomInt(200) + 1) / 2;
            std::array<int, 3> found{};
            if (!turtleNearest(24, -1, 1, [this](int x, int y, int z) { return turtleWaterAt(x, y, z); }, found)) return false;
            g.spot = found;
            g.tries = 0;
            walkTo(found[0] + 0.5, found[1] + 1.0, found[2] + 0.5, speed);
            return true;
        }
        const std::array<int, 3> s = *g.spot;
        const double ox = s[0] + 0.5 - m.x, oy = s[1] + 1.5 - m.y, oz = s[2] + 0.5 - m.z;
        if (ox * ox + oy * oy + oz * oz >= 1.0) {
            if (++g.tries % 160 == 0) walkTo(s[0] + 0.5, s[1] + 1.0, s[2] + 0.5, speed);
            return true;
        }
        --g.tries;
        stop();
        return true;
    }

    // TurtleGoHomeGoal: a turtle with an egg goes home at once; a grown one that has strayed sixty-four blocks from home goes about one tick in
    // 350 (reducedTickDelay(700)). It stops within seven blocks of home, when it cannot find a way on, or after 300 ticks within sixteen of home
    // without getting there (adjustedTickDelay(600)). On its way it walks to a random place towards home, from its own cone (getPosTowards).
    bool turtleGoHome() {
        Mob::TurtleMove& g = m.turtleHomeMove;
        if (m.baby()) {
            m.goingHome = false;
            return false;
        }
        if (!m.goingHome) {
            if (!m.turtleHasEgg && (mobs.randomInt(350) != 0 || turtleHomeWithin(64.0))) return false;
            m.goingHome = true;  // start(): stuck cleared, the tries counted from 0
            g.stuck = false;
            g.tries = 0;
        }
        if (turtleHomeWithin(7.0) || g.stuck || g.tries > 300) {  // canContinueToUse
            m.goingHome = false;
            return false;
        }
        const double hx = m.turtleHome[0] + 0.5, hz = m.turtleHome[2] + 0.5;
        const bool closeToHome = turtleHomeWithin(16.0);
        if (closeToHome) ++g.tries;
        if (m.pathIndex < m.path.size()) return true;  // (navigation not done: it keeps on)
        std::array<double, 3> next{};
        bool found = turtleTowards(hx, hz, 16, 3, kPi / 10.0, next) || turtleTowards(hx, hz, 8, 7, kPi / 2.0, next);
        if (found && !closeToHome && !turtleWaterAt(fl(next[0]), fl(next[1]), fl(next[2]))) found = turtleTowards(hx, hz, 16, 5, kPi / 2.0, next);
        if (!found) {
            g.stuck = true;
            return true;
        }
        walkTo(next[0], next[1], next[2], 1.0f);
        return true;
    }

    // TurtleTravelGoal: a turtle in the water that is not going home and has no egg picks a place up to 512 blocks off (four blocks up or down, and
    // level with the sea, 63, when that is not so) and swims towards it a step at a time. It stops when the way is gone, and when it leaves the water.
    bool turtleTravel() {
        if (!m.inWater || m.goingHome || m.turtleHasEgg) {
            m.travelPos.reset();
            return false;
        }
        if (!m.travelPos) {
            const int xt = mobs.randomInt(1025) - 512;
            int yt = mobs.randomInt(9) - 4;
            const int zt = mobs.randomInt(1025) - 512;
            if (yt + fl(m.y) > 63 - 1) yt = 0;  // (TurtleTravelGoal.start: the sea level less one)
            m.travelPos = std::array<int, 3>{fl(m.x) + xt, fl(m.y) + yt, fl(m.z) + zt};
        }
        if (m.pathIndex < m.path.size()) return true;
        const std::array<int, 3> t = *m.travelPos;
        std::array<double, 3> next{};
        bool found = turtleTowards(t[0] + 0.5, t[2] + 0.5, 16, 3, kPi / 10.0, next) || turtleTowards(t[0] + 0.5, t[2] + 0.5, 8, 7, kPi / 2.0, next);
        if (found && !level.isLoaded(fl(next[0]), fl(next[2]))) found = false;  // (hasChunksAt: the chunks the swim would reach)
        if (!found) {
            m.travelPos.reset();
            return true;
        }
        walkTo(next[0], next[1], next[2], 1.0f);
        return true;
    }

    // ---- passive ----
    // The speed modifier of a passive creature's random stroll and of its panic. The animals' RandomStrollGoal walks at 1.0 and their PanicGoal at 1.4, but the two villagers
    // do not use those goals: a villager's brain hands every package 0.5 (VillagerGoalPackages), so it strolls at 0.5 (VillageBoundRandomStroll.create(f)) and runs from
    // danger at 0.75 (the panic package's f * 1.5); a wandering trader strolls at 0.35 (WaterAvoidingRandomStrollGoal(this, 0.35)) and runs at 0.5 (PanicGoal(this, 0.5)
    // and its AvoidEntityGoals at 0.5). With the square of the movement speed attribute (Mob.setSpeed makes the forward input the speed too) the villager's rounds are
    // 2.7 blocks a second and its panic 6.1, while the trader's are 2.6 and 5.3.
    float strollSpeed() const {
        const std::string_view id = sp().id;
        return id == "villager" ? 0.5f : id == "wandering_trader" ? 0.35f : 1.0f;
    }
    float panicSpeed() const {
        const std::string_view id = sp().id;
        return id == "villager" ? 0.75f : id == "wandering_trader" ? 0.5f : 1.4f;
    }
    void passive() {
        if (m.sitting) {  // (a tamed animal that was told to sit stays where it is)
            stop();
            lookAhead();
            return;
        }
        if (m.panic > 0) {
            --m.panic;
            if (m.pathIndex >= m.path.size()) {  // away: a point five to seven blocks off in a random direction
                const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 5.0 + static_cast<double>(mobs.random()) * 3.0;
                walkTo(m.x + std::cos(a) * r, m.y, m.z + std::sin(a) * r, panicSpeed());
            } else {
                follow();
            }
            lookAhead();
            return;
        }
        // WanderingTrader.WanderToPositionGoal (priority 2: under the trader's fights and trades, over its stroll): while its wander target is more than two
        // blocks off (the target's centre against the trader's feet, isTooFarAway) it walks there at 0.35, ten blocks at a time when the target is beyond
        // ten. Getting within two blocks stops the goal, and stop() clears the target.
        bool wants = false;
        if (std::string_view(sp().id) == "wandering_trader") {
            if (m.wanderTarget) {
                const double wx = (*m.wanderTarget)[0], wy = (*m.wanderTarget)[1], wz = (*m.wanderTarget)[2];
                const double cx = wx + 0.5 - m.x, cy = wy + 0.5 - m.y, cz = wz + 0.5 - m.z;
                wants = cx * cx + cy * cy + cz * cz >= 4.0;
                if (wants && m.pathIndex >= m.path.size()) {
                    if (cx * cx + cy * cy + cz * cz >= 100.0) {
                        const double ox = wx - m.x, oy = wy - m.y, oz = wz - m.z;
                        const double d = std::sqrt(ox * ox + oy * oy + oz * oz);
                        walkTo(m.x + ox / d * 10.0, m.y + oy / d * 10.0, m.z + oz / d * 10.0, 0.35f);
                    } else {
                        walkTo(wx, wy, wz, 0.35f);
                    }
                }
            }
            if (m.wanderRunning && !wants) {  // (Goal.stop: setWanderTarget(null) and the navigation stops)
                m.wanderTarget.reset();
                stop();
            }
            m.wanderRunning = wants;
        }
        if (animalGoals()) return;
        if (m.pathIndex < m.path.size()) {
            follow();
        } else if (!wants && mobs.randomInt(120) == 0) {  // (a running WanderToPositionGoal holds the MOVE flag: the stroll waits)
            // RandomStrollGoal / VillageBoundRandomStroll: now and then one random place within ten blocks, walked at the species' stroll speed.
            const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
            if (level.isLoaded(tx, tz)) walkTo(tx, m.y, tz, strollSpeed());
        }
        if (distSq < 36.0 && in.playerTargetable && mobs.randomInt(50) < 3) m.flyTimer = 40;  // LookAtPlayerGoal: it looks for two seconds
        if (m.flyTimer > 0) {
            --m.flyTimer;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else {
            lookAhead();
        }
        // Chicken.aiStep: a chick, and a chicken carrying a zombie (isChickenJockey), does not count down its egg time at all.
        if (has(kMobLaysEggs) && !m.baby() && !m.jockeyed && --m.eggTimer <= 0) {
            m.eggTimer = 6000 + mobs.randomInt(6000);
            if (mobs.host_.sound) mobs.host_.sound("entity.chicken.egg", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
            // gameplay/chicken_lay: the egg's colour is the chicken's variant (temperate egg, warm brown_egg, cold blue_egg).
            if (mobs.host_.dropItem && mobs.host_.rollTable) {
                for (const ItemStack& stack : mobs.host_.rollTable("gameplay/chicken_lay", mobLootOf(m, false, nullptr))) mobs.host_.dropItem(stack, m.x, m.y + 0.1, m.z);
            }
        }
    }

    // EnderMan.isBeingStaredBy (isLookingAtMe with the 0.025 cone and a line of sight): the player's view is on its head.
    bool beingStared() {
        const double ddx = m.x - in.player[0], ddy = m.eyeY() - in.playerEyeY, ddz = m.z - in.player[2];
        const double length = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
        if (length < 1.0e-6) return false;
        const double yawRad = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees), pitchRad = static_cast<double>(in.playerPitch) / static_cast<double>(kDegrees);
        const double lx = -std::sin(yawRad) * std::cos(pitchRad), ly = -std::sin(pitchRad), lz = std::cos(yawRad) * std::cos(pitchRad);
        const double dot = (lx * ddx + ly * ddy + lz * ddz) / length;
        return dot > 1.0 - 0.025 / length && canSeePlayer();
    }

    // ---- who it hunts ----
    bool wantsPlayer() {
        if (!in.playerTargetable || in.difficulty == 0) return false;
        // TargetingConditions.test (testInvisible): the range is the follow range times the player's visibility, and at least two blocks.
        const double reach = std::max(static_cast<double>(sp().follow) * in.playerVisibility, 2.0);
        if (distSq > reach * reach) return false;
        if (m.angry > 0) return true;
        // PiglinAi.isWearingSafeArmor: a grown piglin goes for a player with no gold on them.
        if (std::string_view(sp().id) == "piglin") return !in.playerWearsGold && !m.baby() && distSq < 256.0 && (m.target != 0 || canSeePlayer());
        if (has(kMobAngryWhenLookedAt)) {
            if (!beingStared()) return false;
            if (mobs.host_.sound) mobs.host_.sound("entity.enderman.stare", m.x, m.eyeY(), m.z, 2.5f, 1.0f, true);
            m.angry = 600;
            return true;
        }
        // PolarBear's PolarBearAttackPlayersGoal: a grown one with a cub beside it goes for a player who comes within eight blocks.
        if (std::string_view(sp().id) == "polar_bear" && !m.baby() && distSq < 64.0 &&
            std::any_of(mobs.mobs_.begin(), mobs.mobs_.end(), [&](const Mob& o) { return o.species == m.species && o.baby() && std::abs(o.x - m.x) < 8.0 && std::abs(o.z - m.z) < 8.0; })) {
            return true;
        }
        if (has(kMobAngryWhenHurt)) return false;
        if (has(kMobNeutralInDaylight)) {  // a spider only hunts where it is dim (or once it was hit)
            int sky = 0, block = 0;
            if (mobs.host_.light) mobs.host_.light(fl(m.x), fl(m.y + 0.5), fl(m.z), sky, block);
            const float brightness = static_cast<float>(std::max(block, static_cast<int>(std::max(0.0f, static_cast<float>(sky) - in.darkSteps)))) / 15.0f;
            if (brightness > 0.5f && mobs.randomInt(100) != 0) return false;
        }
        return m.target != 0 || canSeePlayer();
    }

    // Llama's RangedAttackGoal: it closes to where it can see, spits after two seconds and lets the matter drop (Llama.didSpit).
    void spitter(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 20.0 || !sees) walkToEntity(in.player[0], in.player[1], in.player[2], 1.25f);
        else stop();
        if (m.shootCooldown <= 0) m.shootCooldown = 40;
        if (--m.shootCooldown > 0 || dist > 20.0 || !sees) return;
        // Llama.spit: at a third of the player's height, a fifth of the distance higher, 1.5 a tick with a scatter of 10.
        // LlamaSpit's constructor: it starts half a block and a half of its width (plus one) out to the side of the body it is spat from, at the eye less
        // 0.1: (x - (width + 1) / 2 sin(yBodyRot), eyeY - 0.1, z + (width + 1) / 2 cos(yBodyRot)). The aim is still taken from the llama itself.
        const double sy = m.eyeY() - 0.1;
        const double side = (static_cast<double>(m.width) + 1.0) * 0.5, body = static_cast<double>(m.yaw) * kPi / 180.0;
        const double startX = m.x - side * std::sin(body), startZ = m.z + side * std::cos(body);
        const double aimX = in.player[0] - m.x, aimZ = in.player[2] - m.z;
        const double aimY = in.player[1] + static_cast<double>(in.playerHeight) / 3.0 - sy + std::sqrt(aimX * aimX + aimZ * aimZ) * 0.2;
        const double length = std::max(1.0e-6, std::sqrt(aimX * aimX + aimY * aimY + aimZ * aimZ));
        const auto spread = [this] { return (static_cast<double>(mobs.random()) - static_cast<double>(mobs.random())) * 0.0172275 * 10.0; };
        mobs.shoot(Projectile::Kind::Spit, startX, sy, startZ, (aimX / length + spread()) * 1.5, (aimY / length + spread()) * 1.5, (aimZ / length + spread()) * 1.5, 1.0f, m.id);
        sound("entity.llama.spit", 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f);
        m.angry = 0;
        m.target = 0;
    }

    // DrownedTridentAttackGoal: a drowned holding a trident keeps within ten blocks and throws it every two seconds, and never strikes with it.
    void thrower(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 10.0 || !sees) walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);
        else {
            stop();
            turnBody(yawTo(dx, dz), 30.0f);
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (!sees || dist > 10.0 || m.shootCooldown > 0) return;
        m.shootCooldown = 40;
        // Drowned.performRangedAttack: aimed as a skeleton's arrow is, 1.6 a tick, with a scatter of 14 less four a difficulty.
        const double sy = m.eyeY() - 0.1;
        const double aimX = in.player[0] - m.x, aimZ = in.player[2] - m.z;
        const double aimY = in.player[1] + static_cast<double>(in.playerHeight) / 3.0 - sy + std::sqrt(aimX * aimX + aimZ * aimZ) * 0.2;
        const double length = std::max(1.0e-6, std::sqrt(aimX * aimX + aimY * aimY + aimZ * aimZ));
        const double scatter = 0.0172275 * static_cast<double>(14 - in.difficulty * 4);
        const auto spread = [this, scatter] { return (static_cast<double>(mobs.random()) - static_cast<double>(mobs.random())) * scatter; };
        mobs.shoot(Projectile::Kind::Trident, m.x, sy, m.z, (aimX / length + spread()) * 1.6, (aimY / length + spread()) * 1.6, (aimZ / length + spread()) * 1.6, 8.0f, m.id);
        sound("entity.drowned.shoot", 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f));
    }

    // ---- llama caravans ----
    // Llama.getCaravanHead: the llama this one walks behind, or null when that llama is gone.
    Mob* caravanHeadOf(const Mob& llama) { return llama.caravanHead != 0 ? mobs.find(llama.caravanHead) : nullptr; }

    // LlamaFollowCaravanGoal.firstIsLeashed: a lead somewhere up the chain, eight links at most.
    bool firstIsLeashed(const Mob& current, int counter) {
        if (counter > 8) return false;
        Mob* head = caravanHeadOf(current);
        if (head == nullptr) return false;
        return head->leashed ? true : firstIsLeashed(*head, counter + 1);
    }

    // Llama.leaveCaravan: the head forgets its tail, and this llama forgets its head.
    void leaveCaravan() {
        if (Mob* head = caravanHeadOf(m); head != nullptr) head->caravanTail = 0;
        m.caravanHead = 0;
    }

    // LlamaFollowCaravanGoal.canContinueToUse, for a llama already in a caravan: the head is alive and a lead is up the chain. Past 26 blocks the
    // pace rises by a fifth each time (to 3 at most); after that the goal gives up once its check counter has run out.
    bool caravanContinues() {
        Mob* head = caravanHeadOf(m);
        if (head == nullptr || head->dead() || !firstIsLeashed(m, 0)) return false;
        const double hx = head->x - m.x, hy = head->y - m.y, hz = head->z - m.z;
        if (hx * hx + hy * hy + hz * hz > 676.0) {
            if (m.caravanSpeed <= 3.0f) {
                m.caravanSpeed *= 1.2f;
                m.caravanCheck = 20;  // (Goal.reducedTickDelay(40))
                return true;
            }
            if (m.caravanCheck == 0) return false;
        }
        if (m.caravanCheck > 0) --m.caravanCheck;
        return true;
    }

    // LlamaFollowCaravanGoal.tick: walk to a point two blocks short of the head along the line to it (nothing when a fence holds this llama).
    void caravanStep() {
        Mob* head = caravanHeadOf(m);
        if (head == nullptr || m.tied) return;
        const double hx = head->x - m.x, hy = head->y - m.y, hz = head->z - m.z;
        const double distance = std::sqrt(hx * hx + hy * hy + hz * hz);
        double dx2 = 0.0, dy2 = 0.0, dz2 = 0.0;
        if (distance >= 1.0e-4) {  // (Vec3.normalize gives zero for a vector this short)
            const double scale = std::max(distance - 2.0, 0.0) / distance;
            dx2 = hx * scale;
            dy2 = hy * scale;
            dz2 = hz * scale;
        }
        walkTo(m.x + dx2, m.y + dy2, m.z + dz2, m.caravanSpeed);
    }

    // LlamaFollowCaravanGoal (Llama.registerGoals, priority 2: under the llama's own fight, over its wandering). A llama on no lead joins the
    // nearest llama that walks in a caravan with no tail yet, or else the nearest one on a lead, when it is two blocks or more away.
    bool llamaCaravan() {
        if (m.caravanHead != 0) {
            if (!caravanContinues()) {
                leaveCaravan();
                m.caravanSpeed = 2.1f;
                return false;
            }
            caravanStep();
            return true;
        }
        if (m.leashed) return false;
        // (the game's box is the llama's, inflated by nine across and four up; the llamas' own widths are counted in)
        const auto inBox = [this](const Mob& other) {
            return std::abs(other.x - m.x) <= 9.45 && std::abs(other.z - m.z) <= 9.45 && std::abs(other.y - m.y) <= 5.9;
        };
        const auto isLlama = [](const Mob& other) { const std::string_view s = other.species->id; return s == "llama" || s == "trader_llama"; };
        Mob* closest = nullptr;
        double closestDistSq = std::numeric_limits<double>::max();
        const auto consider = [&](bool onLead) {
            for (Mob& other : mobs.mobs()) {
                if (other.id == m.id || other.dead() || !isLlama(other) || !inBox(other)) continue;
                if (onLead ? !other.leashed : !(other.caravanHead != 0 && other.caravanTail == 0)) continue;
                if (onLead && other.caravanTail != 0) continue;
                const double ox = other.x - m.x, oy = other.y - m.y, oz = other.z - m.z;
                const double d = ox * ox + oy * oy + oz * oz;
                if (!(d > closestDistSq)) {
                    closestDistSq = d;
                    closest = &other;
                }
            }
        };
        consider(false);
        if (closest == nullptr) consider(true);
        if (closest == nullptr || closestDistSq < 4.0) return false;
        if (!closest->leashed && !firstIsLeashed(*closest, 1)) return false;
        m.caravanHead = closest->id;
        closest->caravanTail = m.id;
        caravanStep();
        return true;
    }

    // ---- hostile and neutral ----
    void hostile() {
        const bool wants = wantsPlayer();
        if (wants) {
            m.target = 1;
            m.unseen = 0;
        } else if (m.target != 0) {
            if (distSq > static_cast<double>(sp().follow) * static_cast<double>(sp().follow) * 1.2 || !in.playerTargetable || ++m.unseen > 60) m.target = 0;
        }
        if (m.angry > 0) --m.angry;
        if (m.target == 0) {
            if (has(kMobCreeper)) m.fuseDir = -1;
            if (m.meleeRunning) {  // (MeleeAttackGoal.stop: the goal is no longer running, so its navigation stops)
                stop();
                m.meleeRunning = false;
            }
            if (std::string_view(sp().id) == "llama" || std::string_view(sp().id) == "trader_llama") {
                if (llamaCaravan()) return;  // (Llama.registerGoals: LlamaFollowCaravanGoal comes before the wandering)
            }
            if (animalGoals()) return;  // (a wolf or a llama in love, a tamed one that sits: it does not wander)
            wander();
            return;
        }
        const double dist = std::sqrt(distSq);
        const auto face = [&] { lookAt(in.player[0], in.playerEyeY, in.player[2]); };
        if (has(kMobCreeper)) { face(); return creeper(dist); }
        if (std::string_view(sp().id) == "illusioner") {  // (SpellcasterIllager: a prepared spell stops it where it stands, before its bow)
            face();
            if (illusioner(dist)) return;
        }
        if (has(kMobArcher)) { face(); return archer(dist); }
        if (has(kMobFireballs)) { face(); return; }  // (the flying brains steer themselves)
        if (has(kMobFangs)) { face(); caster(dist); }
        if (std::string_view(sp().id) == "llama") { face(); return spitter(dist); }
        if (std::string_view(sp().id) == "drowned" && !m.equipment[kMobHand].isEmpty() && m.equipment[kMobHand].type().name == "trident") { face(); return thrower(dist); }
        // Melee: MeleeAttackGoal (ZombieAttackGoal and the rest), followingTargetEvenIfNotSeen false. What it holds adds to the blow: the
        // weapon's own attack damage, as the game's ATTACK_DAMAGE attribute adds the item's modifier to the mob's base. When the goal is not
        // running the lower-priority goals would have the tick (RandomStrollGoal and the look goals), so it wanders instead.
        bool attack = false;
        const bool melee = meleeGoal(in.player[0], in.player[1], in.player[2], in.playerEyeY, static_cast<double>(in.playerWidth), static_cast<double>(in.playerHeight), 0,
                                     canSeePlayer(), false, 1.0f, attack);
        if (!melee) {
            if (has(kMobLeaps) && m.onGround && dist > 2.0 && dist < 4.0 && std::abs(dy) < 1.5 && mobs.randomInt(10) == 0) {  // LeapAtTargetGoal
                m.vx += dx / dist * 0.4 + m.vx * 0.2;
                m.vz += dz / dist * 0.4 + m.vz * 0.2;
                m.vy = 0.4;
            }
            if (has(kMobTeleports)) enderman(dist);
            wander();
            return;
        }
        if (attack) {
            resetAttackCooldown();
            const ItemStack& held = m.equipment[kMobHand];
            // Mob.doHurtTarget: EnchantmentHelper.modifyDamage on the weapon against the target (a player, who is no smite or arthropod
            // kind: only the sharpness-like damage of the data counts), added to the weapon's own attack damage.
            const float weapon = held.isEmpty() ? 0.0f
                                                : held.type().attackDamageBonus +
                                                      (mobs.enchantments_ != nullptr && !held.enchantments.empty() ? enchantmentAttackBonus(held, "player", *mobs.enchantments_) : 0.0f);
            // (HoglinBase.throwTarget: a hoglin's blow throws far harder than a fist.)
            const float shove = std::string_view(sp().id) == "hoglin" ? 1.2f : 0.4f;
            const bool blocked = shielded();  // (asked first: the blow may break the shield)
            // AbstractCubeMob.dealDamage: a slime or magma cube of size one is tiny and does no harm (isTiny); a bigger one hits for its size (Slime.setSize
            // sets ATTACK_DAMAGE to it), and a magma cube two more (MagmaCube.getAttackDamage).
            const bool cube = std::string_view(sp().id) == "slime" || std::string_view(sp().id) == "magma_cube";
            const float cubeBlow = static_cast<float>(m.size) + (std::string_view(sp().id) == "magma_cube" ? 2.0f : 0.0f);
            // Hoglin.ageBoundaryReached: a baby's ATTACK_DAMAGE is 0.5 (an adult's is 6).
            const float blow = cube ? cubeBlow : (std::string_view(sp().id) == "hoglin" && m.baby()) ? 0.5f : sp().attack;
            // MobEffects.STRENGTH on a mob: its attack damage gets 3 for each level (effectAttackDamageBonus, as a player's does). A spider that
            // came with the effect from Hard's roll (Spider.finalizeSpawn) hits harder for as long as it lives.
            float strength = 0.0f;
            for (const Mob::Effect& e : m.effects) {
                if (e.id == "strength") strength += 3.0f * static_cast<float>(e.amplifier + 1);
                if (e.id == "weakness") strength -= 4.0f * static_cast<float>(e.amplifier + 1);  // MobEffects.WEAKNESS: 4 less a level
            }
            if (mobs.host_.hurtPlayer && (!cube || m.size > 1)) mobs.host_.hurtPlayer(scaleForDifficulty(std::max(0.0f, (std::string_view(sp().id) == "iron_golem" ? 7.5f + mobs.random() * 14.0f : blow) + weapon + strength), in.difficulty), m.x, m.z, shove);
            // EnchantmentHelper.doPostAttackEffects: a weapon with fire aspect sets the player it hit alight (4 seconds a level, the data's ignite).
            if (mobs.host_.burnPlayer && !blocked && mobs.enchantments_ != nullptr && !held.enchantments.empty()) {
                const float igniteSeconds = enchantmentIgniteSeconds(held, *mobs.enchantments_);
                if (igniteSeconds > 0.0f) mobs.host_.burnPlayer(static_cast<int>(igniteSeconds * 20.0f));
            }
            // Warden.doHurtTarget broadcasts entity event 4, which starts the attack animation (handleEntityEvent: the roar stops)
            if (std::string_view(sp().id) == "warden") m.animStart[kAnimWardenAttack] = m.age;
            // doHurtTarget's extras: CaveSpider's poison (7 s on Normal, 15 s on Hard), Husk's hunger, WitherSkeleton's wither, and the flames a
            // burning zombie passes on (Zombie.doHurtTarget).
            const std::string_view who = sp().id;
            // Husk.doHurtTarget and Zombie.doHurtTarget take the regional effective difficulty of the place the mob stands in, not the world's.
            const float regional = mobs.difficultyAt(m.x, m.z).effectiveDifficulty();
            if (!blocked) {
                if (who == "cave_spider" && in.difficulty >= 2) effectPlayer("poison", in.difficulty >= 3 ? 300 : 140, 0);
                if (who == "husk" && held.isEmpty()) effectPlayer("hunger", 140 * static_cast<int>(regional), 0);
                if (who == "wither_skeleton") effectPlayer("wither", 200, 0);
                if (who == "zombie" && held.isEmpty() && m.burn > 0 && mobs.random() < regional * 0.3f && mobs.host_.burnPlayer) mobs.host_.burnPlayer(40 * static_cast<int>(regional));
            }
        }
        if (has(kMobLeaps) && m.onGround && dist > 2.0 && dist < 4.0 && std::abs(dy) < 1.5 && mobs.randomInt(10) == 0) {  // LeapAtTargetGoal
            m.vx += dx / dist * 0.4 + m.vx * 0.2;
            m.vz += dz / dist * 0.4 + m.vz * 0.2;
            m.vy = 0.4;
        }
        if (has(kMobTeleports)) enderman(dist);
    }

    void wander() override {
        // PathfindToRaidGoal: a raider with no one to fight makes for the village, some way at a time.
        if (m.raidHome && m.pathIndex >= m.path.size() && mobs.randomInt(20) == 0) {
            const double rx = (*m.raidHome)[0] + 0.5 - m.x, rz = (*m.raidHome)[2] + 0.5 - m.z;
            if (const double far = std::sqrt(rx * rx + rz * rz); far > 12.0) {
                const double step = std::min(far, 16.0) / far;
                const int tx = fl(m.x + rx * step), tz = fl(m.z + rz * step);
                if (level.isLoaded(tx, tz)) walkTo(tx, m.y, tz, 1.0f);
            }
        }
        if (m.pathIndex < m.path.size()) {
            follow();
        } else if (!m.raidHome && mobs.randomInt(120) == 0) {  // (RandomStrollGoal, at 0.8)
            const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
            if (level.isLoaded(tx, tz)) walkTo(tx, m.y, tz, 0.8f);
        }
        // LookAtPlayerGoal: a hostile one that is not hunting still turns its head to a player within eight blocks for two seconds.
        if (distSq < 64.0 && in.playerTargetable && mobs.randomInt(50) < 3) m.flyTimer = 40;
        if (m.flyTimer > 0) {
            --m.flyTimer;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else {
            lookAhead();
        }
    }

    void creeper(double dist) {
        // Swell.Goal: within three blocks (or already swelling and within seven, in sight) it swells, otherwise it calms.
        const bool swell = dist < 3.0 || (m.fuse > 0 && dist < 7.0 && canSeePlayer());
        const int before = m.fuseDir;
        m.fuseDir = swell ? 1 : -1;
        if (swell) {
            stop();  // (Swell.Goal holds MOVE: the navigation is stopped while it swells)
            if (before < 0 && mobs.host_.sound) mobs.host_.sound("entity.creeper.primed", m.x, m.y, m.z, 1.0f, 0.5f, true);
        } else {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);
        }
    }

    // Illusioner's spells (SpellcasterIllager.SpellcasterUseSpellGoal): a spell is prepared for 20 ticks, standing still, then cast. The mirror
    // (IllusionerMirrorSpellGoal) makes it invisible for 1200 ticks, 340 ticks after the last one, and only while it is not. The blindness
    // (IllusionerBlindnessSpellGoal) blinds its target for 400 ticks, 180 ticks after the last one, on Hard only (the regional effective
    // difficulty above 2), and not again on the target it blinded last. Returns true while a spell is being prepared.
    bool illusioner(double dist) {
        if (m.mirrorNext > 0) --m.mirrorNext;
        if (m.blindNext > 0) --m.blindNext;
        if (m.spellWarmup > 0) {
            stop();
            if (--m.spellWarmup == 0) {
                if (m.spellKind == 1) {
                    m.effects.push_back({"invisibility", 1200, 0});
                    sound("entity.illusioner.cast_spell", 1.0f, 1.0f);
                } else if (m.spellKind == 2) {
                    effectPlayer("blindness", 400, 0);
                    sound("entity.illusioner.cast_spell", 1.0f, 1.0f);
                }
                m.spellKind = 0;
            }
            return true;
        }
        if (dist > 18.0) return false;  // (FOLLOW_RANGE: the target is out of its reach)
        const bool regionalHard = mobs.difficultyAt(m.x, m.z).effectiveDifficulty() > 2.0f;
        if (m.mirrorNext <= 0 && !hasEffectId(m.effects, "invisibility")) {
            m.spellKind = 1;
            m.spellWarmup = 20;
            m.mirrorNext = 340;
            sound("entity.illusioner.prepare_mirror", 1.0f, 1.0f);
            stop();
            return true;
        }
        if (m.blindNext <= 0 && regionalHard && m.blindLastTarget != -1) {
            m.spellKind = 2;
            m.spellWarmup = 20;
            m.blindNext = 180;
            m.blindLastTarget = -1;
            sound("entity.illusioner.prepare_blindness", 1.0f, 1.0f);
            stop();
            return true;
        }
        return false;
    }

    void archer(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 14.0 || !sees) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);
        } else {
            stop();
            turnBody(yawTo(dx, dz), 30.0f);
            if (dist < 5.0 && m.onGround) {  // too close: back off
                m.moveSpeed = 0.6f;
                m.yaw = yawTo(-dx, -dz);
            }
        }
        // A pillager has a crossbow, not a bow, and keeps its own timing: an arrow a second.
        if (std::string_view(sp().id) == "pillager") {
            if (m.shootCooldown > 0) --m.shootCooldown;
            if (sees && dist < 15.0 && m.shootCooldown <= 0) {
                m.shootCooldown = 20;
                loose();
            }
            return;
        }
        // RangedBowAttackGoal.tick: the bow is drawn while the target is in sight and the interval has run out, and the arrow leaves once the draw has taken
        // twenty ticks (BowItem.getPowerForTime(20) is full power). The interval runs down only while the bow is not drawn.
        if (m.bowDraw >= 0) {
            if (sees && ++m.bowDraw >= 20) {
                m.bowDraw = -1;
                m.shootCooldown = bowInterval();
                loose();
            }
        } else if (m.shootCooldown > 0) {
            --m.shootCooldown;
        } else if (sees && dist < 15.0) {
            m.bowDraw = 0;  // (LivingEntity.startUsingItem)
        }
    }

    // RangedBowAttackGoal's attackIntervalMin, as each archer sets it: AbstractSkeleton 40 (20 on hard), Bogged and Parched 70 (50 on hard), and an
    // Illusioner 20 on every difficulty.
    [[nodiscard]] int bowInterval() const {
        const bool hard = in.difficulty == 3;
        const std::string_view id = sp().id;
        if (id == "illusioner") return 20;
        if (id == "bogged" || id == "parched") return hard ? 50 : 70;
        return hard ? 20 : 40;
    }

    // The arrow of an archer's shot (AbstractSkeleton.performRangedAttack: 1.6 blocks a tick, the game's inaccuracy for the difficulty, aimed a fifth of the
    // horizontal distance high).
    void loose() {
        const double ax = in.player[0] - m.x, az = in.player[2] - m.z;
        const double ay = (in.playerEyeY - 0.2) - (m.eyeY() - 0.1);
        const double horizontal = std::sqrt(ax * ax + az * az);
        const double inaccuracy = static_cast<double>(14 - in.difficulty * 4);
        const double dirY = ay + horizontal * 0.2;
        const double len = std::sqrt(ax * ax + dirY * dirY + az * az);
        const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15; };
        const double speed = 1.6;
        mobs.shoot(Projectile::Kind::Arrow, m.x, m.eyeY() - 0.1, m.z, (ax / len + gauss() * 0.0075 * inaccuracy) * speed, (dirY / len + gauss() * 0.0075 * inaccuracy) * speed,
                   (az / len + gauss() * 0.0075 * inaccuracy) * speed, 2.0f, m.id);
        // The bow's enchantments on the arrow (AbstractSkeleton.getArrow, the arrow's post-enchant modifiers): power adds to its damage, punch is
        // its knockback, flame sets what it hits alight (the same data the player's arrows read).
        if (mobs.enchantments_ != nullptr && !m.equipment[kMobHand].enchantments.empty()) {
            const ItemStack& bow = m.equipment[kMobHand];
            Projectile& arrow = mobs.shots_.back();
            arrow.damage += enchantmentAttackBonus(bow, std::string_view(), *mobs.enchantments_);
            arrow.knockback = enchantmentEffectValue(bow, "minecraft:knockback", *mobs.enchantments_);
            arrow.flame = enchantmentLevel(bow, "minecraft:flame") > 0;
        }
        // Stray.getArrow, Bogged.getArrow and Parched.getArrow: tipped with slowness (30 s), poison (5 s) or weakness (30 s).
        if (std::string_view(sp().id) == "stray") mobs.shots_.back().effects.push_back({"slowness", 600, 0, true, 1.0f});
        if (std::string_view(sp().id) == "bogged") mobs.shots_.back().effects.push_back({"poison", 100, 0, true, 1.0f});
        if (std::string_view(sp().id) == "parched") mobs.shots_.back().effects.push_back({"weakness", 600, 0, true, 1.0f});
        if (mobs.host_.sound) mobs.host_.sound("entity.skeleton.shoot", m.x, m.eyeY(), m.z, 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f), true);
    }

    // Evoker's attack spell (Evoker.EvokerAttackSpellGoal and Evoker.createSpellEntity): a line of sixteen fangs raised out of the ground from its
    // feet towards its target, 1.25 blocks apart, each one a tick later than the last, and each biting for six when it has come up. The spell takes
    // a moment and leaves it open, so it only casts with the player three blocks off or more, and it still swings at anything that comes closer.
    void caster(double dist) {
        // EvokerSummonSpellGoal: three vexes, when there are not already a swarm of them.
        if (m.stateTicks > 0) {
            --m.stateTicks;
        } else if (dist < 16.0 && canSeePlayer() && std::count_if(mobs.mobs_.begin(), mobs.mobs_.end(), [](const Mob& o) { return std::string_view(o.species->id) == "vex"; }) < 4) {
            m.stateTicks = 340;
            m.shootCooldown = 100;
            for (int i = 0; i < 3; ++i) mobs.queueSpawn("vex", m.x - 2.0 + mobs.randomInt(5), m.y + 1.0, m.z - 2.0 + mobs.randomInt(5));
            sound("entity.evoker.prepare_summon", 1.0f, 1.0f);
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (m.shootCooldown > 0 || dist < 3.0 || dist > 16.0 || !canSeePlayer()) return;
        m.shootCooldown = 100;  // (three seconds between spells; SpellcasterIllager's own timer)
        const double angle = std::atan2(dz, dx);
        const double ca = std::cos(angle), sa = std::sin(angle);
        for (int i = 0; i < 16; ++i) {
            const double reach = 1.25 * static_cast<double>(i + 1);
            const double fx = m.x + ca * reach, fz = m.z + sa * reach;
            const double along = dist > 1.0e-3 ? std::clamp(reach / dist, 0.0, 1.0) : 0.0;
            double fy = m.y + (in.player[1] - m.y) * along;
            // It comes up out of the ground, so it is put on the floor of its own column (a fang that floats would bite nothing).
            const int bx = fl(fx), bz = fl(fz);
            if (level.isLoaded(bx, bz)) {
                int by = fl(fy);
                for (int step = 0; step < 4 && by > kMinY && !mobBlocks(level.block(bx, by - 1, bz)); ++step) --by;
                fy = static_cast<double>(by);
            }
            mobs.shoot(Projectile::Kind::Fangs, fx, fy, fz, 0.0, 0.0, 0.0, 6.0f, m.id, i + 1);
        }
        if (mobs.host_.sound) mobs.host_.sound("entity.evoker.cast_spell", m.x, m.y, m.z, 1.0f, 1.0f, true);
    }

    void enderman(double dist) {
        // EndermanLookForPlayerGoal.tick, with the player as its target: one who stares at it (isBeingStaredBy) from under four blocks makes it
        // teleport, at once and every tick; otherwise, once it is over 16 blocks off, every 30 ticks it is teleported towards the player (teleportTime).
        if (beingStared()) {
            if (dist < 4.0) teleportRandom();
            m.teleportTimer = 0;
        } else if (dist > 16.0 && ++m.teleportTimer >= 30) {
            m.teleportTimer = 0;
            teleportNear(in.player[0], in.player[1], in.player[2]);
        }
    }

    bool teleportTo(double x, double y, double z) {
        // EnderMan.teleport: down to the ground, in a place with room and no water.
        int by = fl(y);
        const int bx = fl(x), bz = fl(z);
        if (!level.isLoaded(bx, bz)) return false;
        while (by > kMinY && !mobBlocks(level.block(bx, by - 1, bz))) --by;
        const BlockRegistry& registry = blockRegistry();
        for (int i = 0; i < 3; ++i) {
            if (mobBlocks(level.block(bx, by + i, bz)) || registry.state(level.block(bx, by + i, bz)).has(kStateLiquid)) return false;
        }
        if (registry.state(level.block(bx, by - 1, bz)).has(kStateLiquid)) return false;
        const double ox = m.x, oy = m.y, oz = m.z;
        m.x = bx + 0.5;
        m.y = by;
        m.z = bz + 0.5;
        m.path.clear();
        m.vx = m.vz = 0.0;
        m.vy = 0.0;
        // EnderMan.teleport: levelEvent 2018 from the block it left to the block it stands in now, drawn over its box (0.6 wide, 2.9 tall).
        if (std::string_view(sp().id) == "enderman" && mobs.host_.enderTeleportBits) {
            mobs.host_.enderTeleportBits(fl(ox), fl(oy), fl(oz), fl(m.x), fl(m.y), fl(m.z), 0.6, 2.9);
        }
        if (mobs.host_.sound) {
            mobs.host_.sound("entity.enderman.teleport", ox, oy, oz, 1.0f, 1.0f, true);
            mobs.host_.sound("entity.enderman.teleport", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
        return true;
    }
    bool teleportRandom() override {
        for (int tries = 0; tries < 6; ++tries) {
            if (teleportTo(m.x + (static_cast<double>(mobs.random()) - 0.5) * 64.0, m.y + static_cast<double>(mobs.randomInt(64)) - 32.0, m.z + (static_cast<double>(mobs.random()) - 0.5) * 64.0)) return true;
        }
        return false;
    }
    bool teleportNear(double px, double py, double pz) {
        for (int tries = 0; tries < 6; ++tries) {
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 3.0 + static_cast<double>(mobs.random()) * 3.0;
            if (teleportTo(px + std::cos(a) * r, py + 1.0, pz + std::sin(a) * r)) return true;
        }
        return false;
    }

    // ---- the ones that fly ----
    void flyer() {
        const bool ghast = std::string(sp().id) == "ghast";
        const bool hunting = m.target != 0 || (in.playerTargetable && in.difficulty > 0 && distSq < static_cast<double>(sp().follow) * static_cast<double>(sp().follow) && canSeePlayer());
        if (hunting && in.playerTargetable && in.difficulty > 0) m.target = 1;
        else m.target = 0;
        // Where it drifts: a point round the player (or round itself), changed now and then (a blaze hovers about three blocks above the player's head height).
        if (--m.flyTimer <= 0 || (m.flyTargetX - m.x) * (m.flyTargetX - m.x) + (m.flyTargetZ - m.z) * (m.flyTargetZ - m.z) < 4.0) {
            m.flyTimer = 60 + mobs.randomInt(60);
            const double cx = m.target != 0 ? in.player[0] : m.x, cy = m.target != 0 ? in.player[1] : m.y, cz = m.target != 0 ? in.player[2] : m.z;
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = ghast ? 12.0 + static_cast<double>(mobs.random()) * 8.0 : 4.0 + static_cast<double>(mobs.random()) * 4.0;
            m.flyTargetX = cx + std::cos(a) * r;
            m.flyTargetZ = cz + std::sin(a) * r;
            m.flyTargetY = cy + (ghast ? 6.0 + static_cast<double>(mobs.random()) * 6.0 : 1.0 + static_cast<double>(mobs.random()) * 3.0);
        }
        double tx = m.flyTargetX - m.x, ty = m.flyTargetY - m.y, tz = m.flyTargetZ - m.z;
        const double length = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
        const double accel = ghast ? 0.05 : 0.04;
        m.vx += tx / length * accel;
        m.vy += ty / length * accel * 0.7;
        m.vz += tz / length * accel;
        const double speed = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz * m.vz);
        const double limit = ghast ? 0.25 : 0.2;
        if (speed > limit) {
            m.vx *= limit / speed;
            m.vy *= limit / speed;
            m.vz *= limit / speed;
        }
        if (m.target != 0) {
            turnBody(yawTo(dx, dz), 20.0f);
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else if (speed > 0.02) {
            turnBody(yawTo(m.vx, m.vz), 10.0f);
        }
        if (m.target == 0 || !canSeePlayer()) {
            m.shootCooldown = std::max(m.shootCooldown, ghast ? -40 : 0);
            return;
        }
        const double dist = std::sqrt(distSq);
        if (ghast) {  // a long look, then a fireball: it charges for a second, shoots, and rests two
            if (dist > 64.0) return;
            ++m.shootCooldown;
            if (m.shootCooldown == 10 && mobs.host_.sound) mobs.host_.sound("entity.ghast.warn", m.x, m.y, m.z, 10.0f, 1.0f, true);
            if (m.shootCooldown >= 20) {
                m.shootCooldown = -40;
                // Ghast.GhastShootFireballGoal: the fireball starts four blocks in front of the ghast, half a block above its middle, and flies
                // at the middle of the player (getY(0.5)). A ghast turns its yaw to the player but never pitches, so its view is level.
                const double viewX = -std::sin(static_cast<double>(m.yaw) / kDegrees), viewZ = std::cos(static_cast<double>(m.yaw) / kDegrees);
                const double sx = m.x + viewX * 4.0, sy = m.y + static_cast<double>(m.height) / 2.0 + 0.5, sz = m.z + viewZ * 4.0;
                const double vx = in.player[0] - sx, vy = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - sy, vz = in.player[2] - sz;
                const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                mobs.shoot(Projectile::Kind::LargeFireball, sx, sy, sz, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 6.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.ghast.shoot", m.x, m.y, m.z, 10.0f, 1.0f, true);
            }
        } else {  // blaze: a charge of three seconds, then three small fireballs six ticks apart, then a rest (Blaze.BlazeAttackGoal: attackTime 60, 6, 100)
            if (dist > static_cast<double>(sp().follow)) return;  // (the blaze's FOLLOW_RANGE, 48)
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.burst == 0 && m.attackCooldown <= 0) {
                m.burst = 3;
                m.shootCooldown = 60;  // the charge: the first fireball is thrown 60 ticks after it starts (attackStep 1 to 2)
            }
            if (m.burst > 0 && --m.shootCooldown <= 0) {
                m.shootCooldown = 6;
                if (--m.burst == 0) m.attackCooldown = 6 + 100;  // the last one's six ticks, then the rest of 100 (attackStep 4 to 0)
                // Blaze.BlazeAttackGoal: the shot is thrown wide, the more the further off its target is (RandomSource.triangle).
                const double spread = 2.297 * std::sqrt(dist) * 0.5;
                const auto triangle = [&](double mean) { return mean + spread * static_cast<double>(mobs.random() - mobs.random()); };
                const double vx = triangle(in.player[0] - m.x), vy = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - (m.y + static_cast<double>(m.height) / 2.0), vz = triangle(in.player[2] - m.z);
                const double l = std::max(1.0e-6, std::sqrt(vx * vx + vy * vy + vz * vz));
                mobs.shoot(Projectile::Kind::SmallFireball, m.x, m.y + static_cast<double>(m.height) / 2.0 + 0.5, m.z, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 5.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.blaze.shoot", m.x, m.y, m.z, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------
void Mobs::addEffect(int id, const std::string& effect, int duration, int amplifier, float scale) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || m->species == nullptr) return;
    const std::string_view name = m->species->id;
    const bool undead = name.find("zombie") != std::string_view::npos || name.find("skeleton") != std::string_view::npos || name.find("zombified") != std::string_view::npos ||
                        name == "husk" || name == "drowned" || name == "stray" || name == "bogged" || name == "parched" || name == "phantom" || name == "wither" || name == "zoglin";
    if (name == "parched" && effect == "weakness") return;  // Parched.canBeAffected: a parched is immune to weakness, which its own arrows carry
    if (effect == "instant_health" || effect == "instant_damage") {  // HealOrHarmMobEffect
        const bool heals = (effect == "instant_health") != undead;
        if (heals) {
            m->health = std::min(m->healthValue(), m->health + static_cast<float>(4 << amplifier) * scale);
        } else {
            hurt(id, static_cast<float>(6 << amplifier) * scale, m->x, m->z, 0.0f, true, true);
        }
        return;
    }
    if (duration <= 0 || (undead && (effect == "poison" || effect == "regeneration"))) return;
    // AbsorptionMobEffect.onEffectStarted: four points a level, unless it already has more.
    if (effect == "absorption") m->absorption = std::max(m->absorption, 4.0f * static_cast<float>(amplifier + 1));
    for (Mob::Effect& e : m->effects) {
        if (e.id != effect) continue;
        if (amplifier > e.amplifier || (amplifier == e.amplifier && duration > e.duration)) e = {effect, duration, amplifier};
        return;
    }
    m->effects.push_back({effect, duration, amplifier});
}

// One tick of one mob

namespace {

// VillagerType.byBiome: 1 desert, 2 jungle, 3 plains, 4 savanna, 5 snow, 6 swamp, 7 taiga.
int villagerTypeOf(std::string_view biome) {
    if (const auto colon = biome.find(':'); colon != std::string_view::npos) biome.remove_prefix(colon + 1);
    const auto any = [biome](std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), biome) != names.end(); };
    if (any({"badlands", "desert", "eroded_badlands", "wooded_badlands"})) return 1;
    if (any({"bamboo_jungle", "jungle", "sparse_jungle"})) return 2;
    if (any({"savanna_plateau", "savanna", "windswept_savanna"})) return 4;
    if (any({"deep_frozen_ocean", "frozen_ocean", "frozen_river", "ice_spikes", "snowy_beach", "snowy_taiga", "snowy_plains", "grove", "snowy_slopes", "frozen_peaks", "jagged_peaks", "ice_caves"})) return 5;
    if (any({"swamp", "mangrove_swamp"})) return 6;
    if (any({"old_growth_spruce_taiga", "old_growth_pine_taiga", "windswept_gravelly_hills", "windswept_hills", "taiga", "windswept_forest"})) return 7;
    return 3;
}

// The look a fresh animal gets from where it stands: the number kept in Mob::variant (0: the species' usual picture), and a sheep's colour.
void rollLook(Mob& m, std::string_view biome, bool fullMoon, const std::function<int(int)>& below) {
    if (const auto colon = biome.find(':'); colon != std::string_view::npos) biome.remove_prefix(colon + 1);
    const std::string_view species = m.species->id;
    const auto any = [biome](std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), biome) != names.end(); };
    const bool snowy = any({"snowy_plains", "ice_spikes", "frozen_ocean", "snowy_taiga", "frozen_river", "snowy_beach", "frozen_peaks", "jagged_peaks", "snowy_slopes", "grove", "ice_caves"});
    // BiomeTags.SPAWNS_COLD_VARIANT_FARM_ANIMALS / SPAWNS_WARM_VARIANT_FARM_ANIMALS
    const bool cold = snowy || any({"deep_dark", "the_end", "end_highlands", "end_midlands", "small_end_islands", "end_barrens", "cold_ocean", "deep_cold_ocean", "old_growth_pine_taiga",
                                    "old_growth_spruce_taiga", "taiga", "windswept_forest", "windswept_gravelly_hills", "windswept_hills", "stony_peaks", "dappled_forest", "deep_frozen_ocean"});
    const bool warm = any({"desert", "warm_ocean", "bamboo_jungle", "jungle", "sparse_jungle", "savanna", "savanna_plateau", "windswept_savanna", "nether_wastes", "soul_sand_valley",
                           "crimson_forest", "warped_forest", "basalt_deltas", "badlands", "eroded_badlands", "wooded_badlands", "mangrove_swamp", "deep_lukewarm_ocean", "lukewarm_ocean"});
    if (species == "pig" || species == "cow" || species == "chicken") {
        m.variant = warm ? 2 : cold ? 3 : 1;
    } else if (species == "sheep") {  // SheepColorSpawnRules (DyeColor's numbers: white 0, pink 6, gray 7, light gray 8, brown 12, black 15)
        const int roll = below(100);
        const std::array<int, 5> colors = warm ? std::array<int, 5>{7, 8, 0, 15, 12} : cold ? std::array<int, 5>{8, 7, 0, 12, 15} : std::array<int, 5>{15, 7, 8, 12, 0};
        m.woolColor = roll < 5 ? colors[0] : roll < 10 ? colors[1] : roll < 15 ? colors[2] : roll < 18 ? colors[3] : colors[4];
        if (roll >= 18 && below(500) == 0) m.woolColor = 6;
    } else if (species == "rabbit") {  // Rabbit.getRandomRabbitVariant (the renderer's list, from 1)
        const int roll = below(100);
        m.variant = snowy ? (roll < 80 ? 2 : 3) : biome == "desert" ? 4 : roll < 50 ? 1 : roll < 90 ? 5 : 6;
    } else if (species == "cat") {  // Cat.finalizeSpawn: VariantUtils.selectVariantToSpawn over the cat_variant files. Ten coats always; all_black (11) joins them
        // only on a full moon (all_black's moon_brightness 0.9 and up: DimensionType.MOON_BRIGHTNESS_PER_PHASE, 1.0 at the full moon). Its swamp hut
        // priority is the witch's hut's own cat (mob_spawn.cpp).
        m.variant = 1 + below(fullMoon ? 11 : 10);
    } else if (species == "panda") {  // Panda.finalizeSpawn: the main gene, then the hidden one, each from sixteen rolls; then its attributes
        m.mainGene = pandaGeneFromRoll(below(16));
        m.hiddenGene = pandaGeneFromRoll(below(16));
        pandaAttributes(m);
        m.health = std::min(m.health, m.healthValue());
    } else if (species == "parrot") {
        m.variant = 1 + below(5);
    } else if (species == "fox") {
        m.variant = snowy ? 1 : 0;
    } else if (species == "wolf") {  // the wolf_variant files' spawn conditions
        m.variant = biome == "snowy_taiga" ? 1 : biome == "old_growth_pine_taiga" ? 2 : biome == "old_growth_spruce_taiga" ? 3 : any({"bamboo_jungle", "jungle", "sparse_jungle"}) ? 4
                    : any({"savanna", "savanna_plateau", "windswept_savanna"}) ? 5 : any({"badlands", "eroded_badlands", "wooded_badlands"}) ? 6 : biome == "forest" ? 7 : biome == "grove" ? 8 : 0;
    }
}

// The footstep of a mob on the ground, as each class's playStepSound plays it. Most are the species' own step at 0.15 of the block's volume (LivingEntity
// does not change that); these are the ones that differ: a camel or a camel husk on sand (or concrete powder) has step_sand, a turtle shambles, an iron
// golem steps at full volume, a warden at ten, and a strider steps with step_lava in lava, at full volume too.
struct FootStep {
    std::string event;
    float volume;
};
FootStep footStep(const Mob& m, bool onSand, bool inLava) {
    const std::string_view id = m.species->id;
    if (id == "camel") return {onSand ? "entity.camel.step_sand" : "entity.camel.step", 1.0f};  // Camel.playStepSound
    if (id == "camel_husk") return {onSand ? "entity.camel_husk.step_sand" : "entity.camel_husk.step", 0.4f};  // CamelHusk.playStepSound
    if (id == "turtle") return {m.baby() ? "entity.turtle.shamble_baby" : "entity.turtle.shamble", 0.15f};  // Turtle.playStepSound
    if (id == "iron_golem") return {"entity.iron_golem.step", 1.0f};  // IronGolem.playStepSound
    if (id == "warden") return {"entity.warden.step", 10.0f};  // Warden.playStepSound
    if (id == "strider") return {inLava ? "entity.strider.step_lava" : "entity.strider.step", 1.0f};  // Strider.playStepSound
    if (id == "horse" && m.baby()) return {"entity.baby_horse.step", 0.15f};  // AbstractHorse.playStepSound: HORSE_STEP_BABY
    return {"entity." + std::string(id) + ".step", 0.15f};
}

}  // namespace

void Mobs::tickMob(Mob& m, const MobTick& in) {
    const Level& level = *in.level;
    m.xo = m.x;
    m.yo = m.y;
    m.zo = m.z;
    m.yawo = m.yaw;
    ++m.age;
    ++m.navTick;  // (PathNavigation.tick: once for every mob, whatever its goals ask of it)
    if (m.needsLook && in.biomeAt) {
        std::string biome;
        if (in.biomeAt(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)), static_cast<int>(std::floor(m.z)), biome)) {
            rollLook(m, biome, daycycle::moonPhase(in.dayTime) == 0, [this](int bound) { return randomInt(bound); });
            // Frog.finalizeSpawn: VariantUtils.selectVariantToSpawn over the frog variant files, by the spawns_warm_variant_frogs and spawns_cold_variant_frogs biome
            // tags (temperate otherwise). Every new frog takes it here, a spawn or a tadpole that grew up (Tadpole.ageUp runs the same finalizeSpawn).
            if (std::string_view(m.species->id) == "frog" && in.biomeInTag) {
                const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
                m.variant = in.biomeInTag(bx, by, bz, "minecraft:spawns_warm_variant_frogs") ? 1 : in.biomeInTag(bx, by, bz, "minecraft:spawns_cold_variant_frogs") ? 2 : 0;
            }
            m.needsLook = false;
        }
    }
    // VillagerType.byBiome, once, where the villager first stands: its clothes stay the same wherever it walks. 0 is "not looked yet".
    if (m.variant == 0 && in.biomeAt && (std::string_view(m.species->id) == "villager" || std::string_view(m.species->id) == "zombie_villager")) {
        std::string biome;
        if (in.biomeAt(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)), static_cast<int>(std::floor(m.z)), biome)) m.variant = villagerTypeOf(biome);
    }
    if (m.hurtTime > 0) --m.hurtTime;
    // Illusioner.aiStep (client side, while invisible): the four mirror images move three ticks at a time. They move when the illusioner is hit (hurtTime 1) or
    // every 1200 ticks, each to a new place within six blocks up to four blocks out, and fold back onto it at the red's end (hurtTime 9, hurtDuration - 1).
    if (std::string_view(m.species->id) == "illusioner" && hasEffectId(m.effects, "invisibility")) {
        if (m.illusionTicks > 0) --m.illusionTicks;
        if (m.hurtTime == 1 || m.age % 1200 == 0) {
            m.illusionTicks = 3;
            for (std::size_t i = 0; i < 4; ++i) {
                m.illusionFrom[i] = m.illusionTo[i];
                m.illusionTo[i] = {(-6.0 + randomInt(13)) * 0.5, static_cast<double>(std::max(0, randomInt(6) - 4)), (-6.0 + randomInt(13)) * 0.5};
            }
        } else if (m.hurtTime == 9) {
            m.illusionTicks = 3;
            for (std::size_t i = 0; i < 4; ++i) {
                m.illusionFrom[i] = m.illusionTo[i];
                m.illusionTo[i] = {0.0, 0.0, 0.0};
            }
        }
    }
    // Warden.tick (client side): the heart beats every heartbeat delay, 40 ticks calm and 10 at the angriest (getHeartBeatDelay), and both
    // animations run down from 10. The anger is the warden's own (its suspects' anger, as getActiveAnger gives it).
    if (std::string_view(m.species->id) == "warden") {
        const float anger = static_cast<float>(wardenActiveAnger(m));
        const int delay = 40 - static_cast<int>(std::floor(std::clamp(anger / 80.0f, 0.0f, 1.0f) * 30.0f));
        if (m.age % delay == 0) m.heart = 10;
        m.tendrilOld = m.tendril;
        if (m.tendril > 0) --m.tendril;
        m.heartOld = m.heart;
        if (m.heart > 0) --m.heart;
    }
    if (m.invulnerable > 0) --m.invulnerable;
    if (!m.effects.empty() && !m.dead()) {
        for (std::size_t i = 0; i < m.effects.size(); ++i) {
            const Mob::Effect e = m.effects[i];
            const int shift = std::min(e.amplifier, 4);
            if (e.id == "regeneration" && m.age % std::max(1, 50 >> shift) == 0) m.health = std::min(m.healthValue(), m.health + 1.0f);
            if (e.id == "poison" && m.age % std::max(1, 25 >> shift) == 0 && m.health > 1.0f) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
            if (e.id == "wither" && m.age % std::max(1, 40 >> shift) == 0) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
        const bool boosted = m.effectLevel("health_boost") > 0;
        for (Mob::Effect& e : m.effects) --e.duration;
        // (AbsorptionMobEffect ends with the last of its hearts)
        std::erase_if(m.effects, [&](const Mob::Effect& e) { return e.duration <= 0 || (e.id == "absorption" && m.absorption <= 0.0f); });
        m.settleEffects(boosted);
    }
    const MobSpecies& sp = *m.species;
    const bool flies = (sp.traits & kMobFlies) != 0;
    if ((sp.traits & kMobCrystal) != 0) {  // (an end crystal hangs where it is until something hurts it)
        // EndCrystal.tick: in the End it keeps a fire burning where it stands.
        if (in.dimension == 2 && host_.lightFire && in.level->block(fl(m.x), fl(m.y), fl(m.z)) == Block::Air) host_.lightFire(fl(m.x), fl(m.y), fl(m.z));
        return;
    }

    // ---- AgeableMob's age, and Animal's love ----
    // The age counts towards 0: a baby's up to being grown (twenty minutes), a parent's down through the five minutes it takes to be ready again. At 0
    // it has grown up, and its box is the species' again.
    const bool monster = sp.kind == MobKind::Hostile || std::string_view(sp.id) == "piglin" || std::string_view(sp.id) == "zombified_piglin";  // (a baby monster never grows up)
    if (m.growingAge != 0 && !(monster && m.growingAge < 0)) {
        const bool young = m.growingAge < 0;
        m.growingAge += young ? 1 : -1;
        if (m.growingAge == 0) applyAgeSize(m);
        // Turtle.ageBoundaryReached: growing up sheds a scute.
        if (m.growingAge == 0 && young && std::string_view(sp.id) == "turtle" && host_.dropItem && host_.rollTable) {  // gameplay/turtle_grow: a gift
            for (const ItemStack& stack : host_.rollTable("gameplay/turtle_grow", mobLootOf(m, false, nullptr))) host_.dropItem(stack, m.x, m.y + 0.1, m.z);
        }
    }
    if (m.growingAge != 0) m.love = 0;  // (Animal.aiStep: hearts are only for a grown animal that is not in a cooldown)
    if (m.love > 0 && --m.love % 10 == 0) emitAround(m, "heart", 1);  // (Animal.aiStep)

    if (std::string_view(sp.id) == "chicken") {  // Chicken.aiStep: the wings beat, faster in the air than on the ground, and a chicken falling slows its fall
        m.oFlap = m.flap;
        m.oFlapSpeed = m.flapSpeed;
        m.flapSpeed = std::clamp(m.flapSpeed + (m.onGround ? -1.0f : 4.0f) * 0.3f, 0.0f, 1.0f);
        if (!m.onGround && m.flapping < 1.0f) m.flapping = 1.0f;
        m.flapping *= 0.9f;
        if (!m.onGround && m.vy < 0.0) m.vy *= 0.6;
        m.flap += m.flapping * 2.0f;
    }
    if ((sp.traits & kMobDragon) != 0) {  // EnderDragon.tick: the wing beat (flapTime) is eased from oFlapTime each frame; a perched dragon beats slowly
        m.oFlapTime = m.flapTime;
        if (!m.dead()) {
            if (dragonSits(m.dragonPhase)) {
                m.flapTime += 0.1f;
            } else {
                const double horizontal = std::sqrt(m.vx * m.vx + m.vz * m.vz);
                float beat = 0.2f / (static_cast<float>(horizontal) * 10.0f + 1.0f);
                beat *= static_cast<float>(std::pow(2.0, m.vy));
                m.flapTime += dragonState(m).inWall ? beat * 0.5f : beat;
            }
        }
    }
    if (m.dead()) {  // the fall to its side: it lies there for a second, then it is gone
        if ((sp.traits & kMobDragon) != 0) {  // EnderDragon.tickDeath: 200 ticks rising, the death sound at the first, its experience in orbs over the last fifty
            ++m.deathTime;
            if (m.deathTime == 1 && host_.sound) host_.sound("entity.ender_dragon.death", m.x, m.y + 0.5, m.z, 5.0f, 1.0f, true);
            if (host_.addExperience) {
                if (m.deathTime > 150 && m.deathTime % 5 == 0) host_.addExperience(static_cast<int>(std::floor(static_cast<float>(m.dragonXp) * 0.08f)), m.x, m.y + 0.5, m.z);
                if (m.deathTime >= 200) host_.addExperience(static_cast<int>(std::floor(static_cast<float>(m.dragonXp) * 0.2f)), m.x, m.y + 0.5, m.z);
            }
            m.vx = m.vy = m.vz = 0.0;
            m.y += 0.1;
        } else {
            ++m.deathTime;
            if (m.deathTime == 20) emitAround(m, "poof", 20);  // (LivingEntity.makePoofParticles, as the body goes)
        }
        m.moveSpeed = 0.0f;
    } else {
        MobBrain brain(*this, m, in);
        m.moveSpeed = 0.0f;
        m.wantsJump = false;
        breakDoorGoal(brain);
        if (m.mount.ridden && !m.tamed && isHorseKind(sp.id) && buckRider(m)) m.panic = std::max(m.panic, 2);  // (it runs about to be rid of them)
        if (m.mount.ridden && m.mount.steered) steerMount(m);  // (the rider has the reins: it wants nothing of its own)
        else if (const std::array<double, 3> end = leadEnd(m, in); m.leashed && (end[0] - m.x) * (end[0] - m.x) + (end[2] - m.z) * (end[2] - m.z) > 4.0)
            brain.walkTo(end[0], end[1], end[2], 1.0f);  // (PathfinderMob: it follows the lead)
        else if (std::string_view(sp.id) == "mannequin") {}
        else if (std::string_view(sp.id) == "cushion") {  // (it goes when what it is on goes, or into a fire)
            const Block under = level.block(fl(m.x), fl(m.y - 0.05), fl(m.z));
            if (m.age % 10 == 0 && (blockRegistry().isAir(under) || m.burn > 0 || m.inLava)) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
        else if (std::string_view(sp.id) == "turtle" && brain.turtleGoals()) brain.follow();  // (PathNavigation.tick runs every tick, whichever goal set the path)
        else if (tickGoals(brain)) {}
        else if (tickSpecialBrain(brain)) {}
        else if (m.jockeyed && in.playerTargetable && in.difficulty > 0 && brain.distSq < 35.0 * 35.0) brain.walkTo(in.player[0], in.player[1], in.player[2], 1.0f);  // (its rider's wish)
        else if (std::string_view(sp.id) == "happy_ghast" && brain.happyGhastStill() && !m.baby()) {}
        else if (std::string_view(sp.id) == "happy_ghast" && (brain.happyGhastTempted() || brain.happyGhastFollow())) {}
        else if (std::string_view(sp.id) == "copper_golem") {  // (CopperGolem.customServerAiStep: its weathering, then the idle walk; the item transport is not made yet)
            copperGolemWeather(m, in.gameTime, [this](int bound) { return randomInt(bound); });
            if (!m.errand || m.panic > 0) {
                brain.passive();
            } else if (m.errandThere) {
                brain.stop();
            } else {
                if (m.pathIndex >= m.path.size() && m.age % 10 == 0) brain.walkTo((*m.errand)[0] + 0.5, (*m.errand)[1], (*m.errand)[2] + 0.5, 1.0f);
                brain.follow();
                brain.lookAhead();
            }
        }
        else if (sp.kind == MobKind::Passive || m.mount.ridden) brain.passive();
        else if ((sp.traits & kMobDragon) != 0) tickDragon(m, in);
        else if (flies) brain.flyer();
        else brain.hostile();
        // Creeper: the fuse swells or calms; at 30 (a second and a half) it goes off. Creeper.explodeCreeper: power 3, and Explosion's hurt for the player and the mobs alike
        // ((impact² + impact) / 2 * 7 * power + 1 at the middle of the blast, nothing past six blocks); only the blocks themselves are held back by mobGriefing.
        if ((sp.traits & kMobCreeper) != 0) {
            if (m.ignited) m.fuseDir = 1;
            m.fuse = std::clamp(m.fuse + m.fuseDir, 0, 30);
            if (m.fuse >= 30) {
                const float kPower = m.charged ? 6.0f : 3.0f;
                const double kReach = static_cast<double>(kPower) * 2.0;
                const double ex = m.x, ey = m.y + static_cast<double>(m.height) / 2.0, ez = m.z;
                m.health = 0.0f;
                m.deathTime = 100;  // (gone at once)
                chargedBlast_ = m.charged;
                if (host_.explode && in.mobGriefing) host_.explode(ex, ey, ez, kPower);
                chargedBlast_ = false;
                const auto blast = [&](double cx, double cy, double cz) {
                    const double bx = cx - ex, by = cy - ey, bz = cz - ez;
                    const double dist = std::sqrt(bx * bx + by * by + bz * bz);
                    if (dist >= kReach) return 0.0f;
                    const double impact = 1.0 - dist / kReach;
                    return static_cast<float>((impact * impact + impact) / 2.0 * 7.0 * static_cast<double>(kPower) + 1.0);
                };
                if (in.playerTargetable && host_.hurtPlayer) {
                    const float amount = blast(in.player[0], in.player[1] + static_cast<double>(in.playerHeight) / 2.0, in.player[2]);
                    if (amount > 0.0f) host_.hurtPlayer(amount, ex, ez, 0.4f);
                }
                // The other mobs near it are hurt by the explosion itself (BlockPhysics::explode, Explosion.hurtEntities, which asks the client for the
                // living things around): doing it here as well would hit each of them twice.
                return;
            }
        }
    }

    // ---- the world's effects ----
    const BlockRegistry& registry = blockRegistry();
    const Block atFeet = level.block(fl(m.x), fl(m.y + 0.1), fl(m.z));
    const Block atBody = level.block(fl(m.x), fl(m.y + static_cast<double>(m.height) * 0.5), fl(m.z));
    m.inWater = registry.state(atFeet).has(kStateWater);
    m.inLava = registry.state(atFeet).has(kStateLava) || registry.state(atBody).has(kStateLava);
    // Entity.isInWaterOrRain: rain puts a fire out, keeps the sun off the undead and hurts what water hurts.
    const bool rained = in.rainsAt && in.rainsAt(fl(m.x), fl(m.y + static_cast<double>(m.height)), fl(m.z));
    // Wolf.aiStep and Wolf.tick: a wolf in water or rain is wet, and once it stands on the ground off any path it shakes the water off (entity event
    // 8). The shake grows by 0.05 a tick to 2, when the wolf is dry again; from 0.4 on, splash particles fly off its body.
    if (std::string_view(m.species->id) == "wolf") {
        if (m.dead()) {  // Wolf.die: dry, and not shaking
            m.wolfWet = m.wolfShaking = false;
            m.shakeAnim = m.shakeAnimO = 0.0f;
        } else {
            // Wolf.tick: the interest eases towards 1 while it begs and back to 0 after, at 0.4 of the gap each tick.
            m.interestedAngleO = m.interestedAngle;
            m.interestedAngle += ((m.interested ? 1.0f : 0.0f) - m.interestedAngle) * 0.4f;
            const bool pathing = m.pathIndex < m.path.size();
            if (m.wolfWet && !m.wolfShaking && !pathing && m.onGround) {  // Wolf.aiStep: it starts to shake
                m.wolfShaking = true;
                m.shakeAnim = m.shakeAnimO = 0.0f;
            }
            if (m.inWater || rained) {  // Entity.isInWaterOrRain: wet, and the water stops a shake (entity event 56)
                m.wolfWet = true;
                m.wolfShaking = false;
                m.shakeAnim = m.shakeAnimO = 0.0f;
            } else if (m.wolfShaking) {
                if (m.shakeAnim == 0.0f && host_.sound) host_.sound("entity.wolf.shake", m.x, m.y, m.z, 0.4f, (random() - random()) * 0.2f + 1.0f, false);
                m.shakeAnimO = m.shakeAnim;
                m.shakeAnim += 0.05f;
                if (m.shakeAnimO >= 2.0f) {
                    m.wolfWet = false;
                    m.wolfShaking = false;
                    m.shakeAnimO = 0.0f;
                    m.shakeAnim = 0.0f;
                }
                if (m.shakeAnim > 0.4f && host_.particle) {
                    const int count = static_cast<int>(std::sin((m.shakeAnim - 0.4f) * 3.14159265f) * 7.0f);
                    const double width = static_cast<double>(m.width);
                    for (int i = 0; i < count; ++i) {
                        const double xo = (random() * 2.0 - 1.0) * width * 0.5, zo = (random() * 2.0 - 1.0) * width * 0.5;
                        host_.particle("splash", m.x + xo, m.y + 0.8, m.z + zo, m.vx, m.vy, m.vz);
                    }
                }
            }
        }
    }

    if (!m.dead()) {
        // Sheep.aiStep on the client: the head dip runs down from 40 ticks. A shorn sheep's wool grows back only by eating (Sheep.ate, in mob_goals.cpp).
        if (m.eatAnimTick > 0) --m.eatAnimTick;
        // LivingEntity.baseTick's freezing and PowderSnowBlock.entityInside: a body in powder snow builds the cold a tick up to 140 (frozen), and one out
        // of it, or one that cannot freeze, thaws two a tick. Frozen, it takes a point of freeze damage every 40 ticks (tickCount % 40, bypassing armour).
        // The kinds of #minecraft:freeze_immune_entity_types never freeze (Skeleton.canFreeze is false too), and a mob in leather does not (the
        // #minecraft:freeze_immune_wearables tag).
        {
            const std::string_view id = m.species->id;
            bool leatherWorn = false;
            for (const MobSlot slot : {kMobHead, kMobChest, kMobLegs, kMobFeet}) {
                leatherWorn = leatherWorn || (!m.equipment[slot].isEmpty() && m.equipment[slot].type().name.starts_with("leather_"));
            }
            const bool immune = id == "skeleton" || id == "stray" || id == "polar_bear" || id == "snow_golem" || id == "wither";
            const bool inSnow = std::string_view(registry.type(atBody).name) == "powder_snow";
            m.freezeTime = powdersnow::freezeStep(m.freezeTime, inSnow, !immune && !leatherWorn);
            if (powdersnow::freezeHurts(m.freezeTime, m.age)) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
        // Zombie.tick, Skeleton.tick, AbstractPiglin and Hoglin.customServerAiStep: the places that turn one creature into another. A zombie held under
        // water drowns into one (600 ticks and 300 more), a husk loses its sand first, a skeleton in powder snow freezes into a stray, and what lives
        // in the Nether rots outside it.
        {
            const std::string_view id = m.species->id;
            const char* into = nullptr;
            const char* sound = nullptr;
            int need = 0;
            if ((id == "zombie" || id == "husk") && registry.state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateWater)) {
                into = id == "husk" ? "zombie" : "drowned";
                sound = id == "husk" ? "entity.husk.converted_to_zombie" : "entity.zombie.converted_to_drowned";
                need = 900;
            } else if (id == "skeleton" && std::string_view(registry.type(atBody).name) == "powder_snow") {
                into = "stray";
                sound = "entity.skeleton.converted_to_stray";
                need = 440;
            } else if (in.dimension != 1 && (id == "piglin" || id == "piglin_brute" || id == "hoglin")) {
                into = id == "hoglin" ? "zoglin" : "zombified_piglin";
                sound = id == "hoglin" ? "entity.hoglin.converted_to_zombified" : "entity.piglin.converted_to_zombified";
                need = 300;
            }
            if (id == "zombie_villager") {  // ZombieVillager.tick: the cure that was begun runs out, and it is a villager again
                if (m.conversion > 0 && --m.conversion == 0) {
                    if (host_.sound) host_.sound("entity.zombie_villager.converted", m.x, m.y + 0.5, m.z, 2.0f, 1.0f, false);
                    convert(m, "villager");
                    // ZombieVillager.finishConversion: the villager is grateful to the player who began the cure (ZOMBIE_VILLAGER_CURED): a MAJOR_POSITIVE
                    // gossip of 20 and a MINOR_POSITIVE of 25 about the player. Its discount follows from them when a trade opens.
                    if (m.trader) {
                        addVillagerGossip(m.trader->gossip, in.gameTime, kPlayerGossipTarget, GossipType::MajorPositive, 20);
                        addVillagerGossip(m.trader->gossip, in.gameTime, kPlayerGossipTarget, GossipType::MinorPositive, 25);
                    }
                    if (host_.villagerCured) host_.villagerCured();
                }
            } else if (into == nullptr) {
                m.conversion = 0;
            } else if (++m.conversion >= need) {
                m.conversion = 0;
                if (host_.sound) host_.sound(sound, m.x, m.y + 0.5, m.z, 2.0f, 1.0f, true);
                convert(m, into);
            }
        }
        // (Every blow the world itself deals goes through the armour: `#minecraft:bypasses_armor` holds in_fire, on_fire, lava, fall and the void, and
        // an enderman's water is the game's magic, which armour does not stop either. Only what a player, a mob or an explosion does is absorbed.)
        const bool fireImmune = (sp.traits & kMobFireImmune) != 0 || m.effectLevel("fire_resistance") > 0;
        if (m.inLava && !fireImmune) {
            if (m.age % 10 == 0) hurt(m.id, 4.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            m.burn = 300;
        }
        // What the blocks it stands in and on do to it (BaseFireBlock and CampfireBlock.entityInside, MagmaBlock.stepOn, CactusBlock's contact).
        // Each at most once in half a second, as the blows' own grace time has it.
        {
            const double half = static_cast<double>(m.width) / 2.0;
            float fire = 0.0f;
            bool cactus = false;
            for (int y = fl(m.y + 0.001); y <= fl(m.y + static_cast<double>(m.height) - 0.001); ++y) {
                for (int x = fl(m.x - half - 0.07); x <= fl(m.x + half + 0.07); ++x) {
                    for (int z = fl(m.z - half - 0.07); z <= fl(m.z + half + 0.07); ++z) {
                        const std::string_view name = registry.type(level.block(x, y, z)).name;
                        if (name == "cactus") cactus = true;  // (its sides stand a sixteenth in, so touching is enough)
                        const bool inside = x + 1 > m.x - half && x < m.x + half && z + 1 > m.z - half && z < m.z + half;
                        if (inside && (name == "fire" || name == "soul_fire")) {
                            fire = std::max(fire, name == "fire" ? 1.0f : 2.0f);
                            if (!fireImmune) m.burn = std::max(m.burn, 160);
                        }
                    }
                }
            }
            const Block under = level.block(fl(m.x), fl(m.y - 0.05), fl(m.z));
            const std::string_view floor = registry.type(under).name;
            if (m.onGround && floor == "magma_block") fire = std::max(fire, 1.0f);
            if ((floor == "campfire" || floor == "soul_campfire") && registry.get(under, "lit") == "true") fire = std::max(fire, floor == "campfire" ? 1.0f : 2.0f);
            if (m.age % 10 == 0) {
                if (fire > 0.0f && !fireImmune) hurt(m.id, fire, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
                else if (cactus) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false);
            }
        }
        if (m.burn > 0) {
            --m.burn;
            if (m.inWater || rained) m.burn = 0;
            if (m.burn % 20 == 0 && !fireImmune) {
                m.invulnerable = 0;
                hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            }
        }
        if ((sp.traits & kMobBurnsInDaylight) != 0 && in.daylightBurns && isDay(in.dayTime) && !m.inWater && !rained && host_.light) {
            int sky = 0, block = 0;
            host_.light(fl(m.x), fl(m.y + static_cast<double>(m.height) - 0.1), fl(m.z), sky, block);
            // Mob.burnUndead: a helmet takes the sun instead, and wears out under it.
            ItemStack& helmet = m.equipment[kMobHead];
            if (sky >= 15 && helmet.isEmpty()) {
                m.burn = std::max(m.burn, 160);  // (sunlight on its head: Zombie.isSunBurnTick)
            } else if (sky >= 15 && helmet.isDamageable() && random() < 0.5f) {
                // Zombie.burnUndead: hurtAndBreak(nextInt(2)) on the helmet, so unbreaking (its remove_binomial roll) may save the point.
                const bool saved = enchantments_ != nullptr && !helmet.enchantments.empty() && durabilityIgnoreChance(helmet, *enchantments_) > random();
                if (!saved && ++helmet.damage >= helmet.maxDamage()) helmet = ItemStack();
            }
        }
        if ((sp.traits & kMobHurtByWater) != 0 && (m.inWater || rained) && m.age % 10 == 0) {
            hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            if ((sp.traits & kMobTeleports) != 0) {
                MobBrain brain(*this, m, in);
                (void)brain.teleportRandom();
            }
        }
        if (std::string_view(m.species->id) == "dolphin") {  // Dolphin.tick: wet skin lasts two minutes out of water and rain, then it dries out
            if (m.inWater || rained) m.moistness = 2400;
            else if (--m.moistness <= 0) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
        } else if ((sp.traits & kMobWaterBound) != 0) {
            if (m.inWater) {
                m.air = 300;
            } else if (--m.air <= -20) {
                m.air = 0;
                hurt(m.id, 2.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            }
        }
        // LivingEntity.baseTick: a head inside a solid block suffocates, a point every half second (Entity.isInWall).
        if ((sp.traits & (kMobNoClip | kMobDragon | kMobRooted)) == 0 && m.age % 10 == 0 && registry.state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateOpaqueCube)) {
            hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
        }
        // LivingEntity.baseTick's air: what breathes drowns after fifteen seconds with its head under. The undead, the golems and what lives in the
        // water do not.
        if ((sp.traits & (kMobWaterBound | kMobSwims)) == 0) {
            const std::string_view id = m.species->id;
            const bool breathless = id.find("zombi") != std::string_view::npos || id.find("skeleton") != std::string_view::npos || id.find("golem") != std::string_view::npos ||
                                    id == "cushion" || id == "husk" || id == "drowned" || id == "stray" || id == "bogged" || id == "phantom" || id == "wither" || id == "zoglin" || id == "warden" || id == "turtle" || id == "parched";  // (the undead tag's skeletons include parched)
            if (breathless || m.effectLevel("water_breathing") > 0 || m.effectLevel("conduit_power") > 0 || !registry.state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateWater)) {
                m.air = 300;
            } else if (--m.air <= -20) {
                m.air = 0;
                hurt(m.id, 2.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            }
        }
        if (m.y < static_cast<double>(kMinY) - 64.0) {
            m.invulnerable = 0;
            hurt(m.id, 4.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
        }
        // Ambient sounds: LivingEntity ambient timer (one in a thousand a tick, once the counter is up).
        if (randomInt(1000) < m.ambientTimer++) {
            m.ambientTimer = -ambientSoundInterval(sp.id, m.mount.ridden);
            std::string ambient = mobSoundEvent(m, "ambient");
            if (std::string_view(sp.id) == "warden") ambient = wardenAmbient(m);  // Warden.getAmbientSound: by its anger, and silent while it roars or digs
            // Creaking.getAmbientSound: silent while it is active (it hunts a player)
            if (std::string_view(sp.id) == "creaking" && m.target != 0) ambient = "";
            // Breeze.playAmbientSound: only with no target or in the air, and then its ground or air idle (getAmbientSound)
            if (std::string_view(sp.id) == "breeze") ambient = m.target == 0 || !m.onGround ? (m.onGround ? "entity.breeze.idle_ground" : "entity.breeze.idle_air") : "";
            // Parrot.getAmbient: off peaceful, one ambient in a thousand is a copy of some creature's sound (a happy ghast's copy is silent).
            if (std::string_view(sp.id) == "parrot" && in.difficulty != 0 && randomInt(1000) == 0) ambient = parrotMimicSound(randomInt(parrotMimicCount()));
            if (host_.sound && !ambient.empty()) host_.sound(ambient, m.x, m.y + 0.5, m.z, soundVolume(sp.id, m.size, m.baby()), voicePitch(sp.id, m.baby(), random() - random()), sp.kind != MobKind::Passive);
        }
    }

    // ---- motion ----
    if ((sp.traits & kMobDragon) != 0) {  // (tickDragon has moved it: it flies through the blocks it meets)
    } else if ((sp.traits & kMobRooted) != 0 || m.immovable) {
        m.vx = m.vy = m.vz = 0.0;
    } else if (std::string_view(sp.id) == "sulfur_cube" && m.variant > 0 && !m.dead()) {  // a ball: it bounces, slides and floats as its block makes it
        const SulfurArchetype& kind = kSulfurArchetypes[static_cast<std::size_t>(std::clamp(m.variant - 1, 0, static_cast<int>(kSulfurArchetypes.size()) - 1))];
        // SulfurCube.playerPush
        const double dx = m.x - in.player[0], dz = m.z - in.player[2], flat = std::hypot(dx, dz);
        const bool touching = flat < 1.3 && in.player[1] <= m.y + static_cast<double>(m.height) && in.player[1] + static_cast<double>(in.playerHeight) > m.y;
        if (touching && flat > 1.0e-4) {
            const double give = std::max(0.0, 1.0 - static_cast<double>(kind.knockbackResistance));
            const double push = std::clamp(playerSpeed_ * 2.0 * 0.3, 0.0, 0.5);
            m.vx += dx / flat * give * push;
            m.vz += dz / flat * give * push;
            if (m.onGround) m.vy += give * 0.3 * push;
        }
        if (touching && kind.contactDamage > 0.0f && in.playerTargetable && m.age % 10 == 0 && host_.hurtPlayer) host_.hurtPlayer(kind.contactDamage, m.x, m.z, 0.0f);
        const bool grounded = m.onGround;
        const double bx = m.vx, by = m.vy, bz = m.vz;
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        const double bounce = std::min(1.0, static_cast<double>(kind.bounciness));
        if (bx != 0.0 && m.vx == 0.0) m.vx = -bx * bounce;
        if (bz != 0.0 && m.vz == 0.0) m.vz = -bz * bounce;
        if (!grounded && m.onGround && by < -0.15) m.vy = -by * bounce;
        // LivingEntity.computeModifiedFriction
        const auto modified = [](double friction, float modifier) { return std::clamp(1.0 - (1.0 - friction) * static_cast<double>(modifier), 0.0, 1.0); };
        const double ground = m.onGround ? modified(static_cast<double>(blockRegistry().state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction), kind.friction) : 1.0;
        m.vy = (m.vy - (m.inWater && kind.buoyant ? -0.02 : 0.08)) * modified(m.inWater ? 0.8 : 0.98, m.inWater ? 1.0f : kind.airDrag);
        m.vx *= ground * modified(m.inWater ? 0.8 : 0.91, m.inWater ? 1.0f : kind.airDrag);
        m.vz *= ground * modified(m.inWater ? 0.8 : 0.91, m.inWater ? 1.0f : kind.airDrag);
        m.fallDistance = 0.0;
    } else if ((sp.traits & kMobSwims) != 0 && m.inWater) {  // (the brain sets the velocity: the water only slows it)
        if (m.mount.ridden && m.mount.steered && !m.dead()) {  // AbstractNautilus.getRiddenInput: it goes where the rider looks, and a quarter as fast backwards
            constexpr double kRadians = 3.14159265358979323846 / 180.0;
            const double yaw = static_cast<double>(m.mount.riderYaw) * kRadians, pitch = static_cast<double>(m.mount.riderPitch) * kRadians;
            const double ahead = m.mount.ahead > 0.0f ? 1.0 : m.mount.ahead < 0.0f ? -0.5 : 0.0;
            const double aside = static_cast<double>(m.mount.sideways), speed = 0.0325 * static_cast<double>(sp.speed);
            const double sy = std::sin(yaw), cy = std::cos(yaw);
            m.vx += (-sy * std::cos(pitch) * ahead + cy * aside) * speed;
            m.vz += (cy * std::cos(pitch) * ahead + sy * aside) * speed;
            m.vy += -std::sin(pitch) * ahead * speed;
            if (m.mount.boostTime > 0) --m.mount.boostTime;  // (the dash's cooldown of forty ticks)
            if (m.mount.jumpPending > 0.0f && m.mount.boostTime == 0) {  // executeRidersJump: a dash along the look
                const double dash = 1.2 * static_cast<double>(m.mount.jumpPending) * static_cast<double>(sp.speed);
                m.vx += -sy * std::cos(pitch) * dash;
                m.vz += cy * std::cos(pitch) * dash;
                m.vy += -std::sin(pitch) * dash;
                m.mount.boostTime = 40;
                if (host_.sound) host_.sound(std::string("entity.") + sp.id + ".dash", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
            m.mount.jumpPending = 0.0f;
        }
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        m.vx *= 0.9;
        m.vy = m.dead() ? m.vy * 0.9 - 0.01 : m.vy * 0.9;
        m.vz *= 0.9;
        m.fallDistance = 0.0;
    } else if ((sp.traits & kMobNoClip) != 0 && !m.dead()) {
        m.x += m.vx;
        m.y += m.vy;
        m.z += m.vz;
        m.vx *= 0.91;
        m.vy *= 0.91;
        m.vz *= 0.91;
    } else if (flies) {
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        m.vx *= 0.91;
        m.vy *= 0.91;
        m.vz *= 0.91;
        if (m.dead()) m.vy -= 0.04;
    } else {
        const double yawRad = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        const double fx = -std::sin(yawRad), fz = std::cos(yawRad);
        // Baby axolotl (Axolotl.tickBabyAnimations): one of its seven animations plays at a time, chosen by whether it plays dead, moves, is in water and is on
        // the ground; the others stop. (The adult's are blends in its model, not these.)
        if (std::string_view(sp.id) == "axolotl" && m.baby()) {
            const bool moving = m.moveSpeed > 0.0f || m.vx * m.vx + m.vz * m.vz > 1.0e-6;
            const ModelAnim chosen = m.stateTicks > 0 ? kAnimAxolotlPlayDead
                                   : moving ? (m.inWater && !m.onGround ? kAnimAxolotlSwim : !m.inWater && m.onGround ? kAnimAxolotlWalk : kAnimAxolotlWalkUnderwater)
                                            : (m.inWater && !m.onGround ? kAnimAxolotlIdleUnderwater : m.inWater && m.onGround ? kAnimAxolotlIdleFloorUnderwater : kAnimAxolotlIdleFloor);
            for (const ModelAnim slot : {kAnimAxolotlSwim, kAnimAxolotlWalk, kAnimAxolotlWalkUnderwater, kAnimAxolotlIdleUnderwater, kAnimAxolotlIdleFloorUnderwater, kAnimAxolotlIdleFloor, kAnimAxolotlPlayDead}) {
                if (slot != chosen) m.animStart[slot] = kAnimNotStarted;
                else if (m.animStart[slot] == kAnimNotStarted) m.animStart[slot] = m.age;  // (startIfStopped)
            }
        }
        // Rabbit (Rabbit.customServerAiStep, aiStep, RabbitMoveControl, RabbitJumpControl): it gets about by hopping. Each landing sets a delay (ten ticks,
        // three when it flees); a hop starts on the ground when that is over and it wants to move, with the jump power of Rabbit.getJumpPower (0.3, 0.2 at a
        // walk, 0.5 up a step or into a wall), and it stands still between hops. A hop lasts fifteen ticks. In water the swim below stays.
        // Rabbit.customServerAiStep: the carrot clock (40 after a raid) runs down by a random 0..2 a tick, in water too.
        if (std::string_view(sp.id) == "rabbit" && m.moreCarrotTicks > 0) m.moreCarrotTicks = std::max(0, m.moreCarrotTicks - randomInt(3));
        if (std::string_view(sp.id) == "rabbit" && !m.inWater) {
            const bool up = m.wantsJump;  // (the step up or the wall the walk met: the jump the generic code would give at once)
            m.wantsJump = false;
            if (m.rabbitJumpDelay > 0) --m.rabbitJumpDelay;
            if (m.onGround && !m.rabbitWasOnGround) m.rabbitJumpDelay = m.panic > 0 ? 3 : 10;  // Rabbit.checkLandingDelay (3 at the flee's speed)
            bool hopped = false;
            if (m.onGround && m.rabbitJumpDelay == 0 && m.rabbitHopDuration == 0 && (m.moveSpeed > 0.0f || up)) {
                const float power = up || m.horizontalCollision ? 0.5f : m.moveSpeed <= 0.6f ? 0.2f : 0.3f;  // Rabbit.getJumpPower
                m.vy = static_cast<double>(power) * static_cast<double>(registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor);
                hopped = true;
                m.rabbitHopTicks = 0;  // Rabbit.startJumping: jumpDuration 15, jumpTicks 0
                m.rabbitHopDuration = 15;
                if (host_.sound) host_.sound("entity.rabbit.jump", m.x, m.y, m.z, 1.0f, ((random() - random()) * 0.2f + 1.0f) * 0.8f, false);
                // Rabbit.jumpFromGround: a hop from rest is pushed forward a little, by moveRelative(0.1, (0, 1.5, 1)), or (0, 0.5, 1) for a baby
                if (m.moveSpeed > 0.0f && m.vx * m.vx + m.vz * m.vz < 0.01) {
                    const double lift = m.baby() ? 0.5 : 1.5, len = std::sqrt(lift * lift + 1.0);
                    m.vy += 0.1 * lift / len;
                    m.vx += fx * 0.1 / len;
                    m.vz += fz * 0.1 / len;
                }
            }
            if (m.onGround && !hopped) m.moveSpeed = 0.0f;  // RabbitMoveControl.tick: on the ground and not jumping, its speed is nothing
            // Rabbit.aiStep: the hop's clock; Rabbit.setupAnimationStates: the head tilt when the idle countdown (180 to 219 ticks) runs out, and the hop's pose
            if (m.rabbitHopTicks != m.rabbitHopDuration) {
                ++m.rabbitHopTicks;
            } else if (m.rabbitHopDuration != 0) {
                m.rabbitHopTicks = 0;
                m.rabbitHopDuration = 0;
            }
            if (m.rabbitIdleTimeout < 0) m.rabbitIdleTimeout = 180 + randomInt(40);
            if (m.rabbitIdleTimeout <= 0 && !m.leashed) {
                m.rabbitIdleTimeout = 180 + randomInt(40);
                m.animStart[kAnimRabbitIdle] = m.age;
            } else if (m.rabbitHopTicks > 0) {
                if (m.animStart[kAnimRabbitHop] == kAnimNotStarted) m.animStart[kAnimRabbitHop] = m.age;
                m.animStart[kAnimRabbitIdle] = kAnimNotStarted;
            } else {
                --m.rabbitIdleTimeout;
                m.animStart[kAnimRabbitHop] = kAnimNotStarted;
            }
            m.rabbitWasOnGround = m.onGround;
        }
        // FloatGoal: an animal in water with its eyes under it paddles up, so it rises to the surface and bobs there instead of walking about the sea floor
        // (the paddling is the jump the game's goal asks for, and the water's own drag and -0.02 below turn it into the bobbing).
        const bool eyesUnderWater =
            m.inWater && registry.state(level.block(fl(m.x), fl(m.y + static_cast<double>(m.height) * 0.85), fl(m.z))).has(kStateWater);
        if (m.inWater && (m.wantsJump || eyesUnderWater)) {
            m.vy += 0.04;  // FloatGoal / JumpControl: it paddles up
        } else if (m.wantsJump && m.onGround) {
            // (MobEffects.JUMP_BOOST: 0.1 more a level, LivingEntity.getJumpBoostPower)
            m.vy = 0.42 * static_cast<double>(registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor) + 0.1 * m.effectLevel("jump_boost");
        }
        if ((sp.traits & kMobClimbs) != 0 && m.horizontalCollision && m.target != 0) m.vy = std::max(m.vy, 0.2);  // a spider climbs a wall
        // (and Strider.setSuffocating: a strider out of the lava shivers along at two thirds of its pace)
        const bool cold = std::string_view(sp.id) == "strider" && !m.inLava && !striderStands(level, m);
        const float speed = m.speedValue() * m.moveSpeed * (monster && m.baby() ? 1.5f : 1.0f) * (cold ? 0.66f : 1.0f);  // (Zombie's baby speed modifier: half as fast again)
        // What a walking mob pushes itself with: Mob.setSpeed makes its forward input its speed too, and the input is 0.98 of that, so it speeds up by its speed times itself (a player's
        // input is 1, so a player speeds up by the speed alone): a zombie (0.23) walks at about 2.3 blocks a second, a panicking pig at about 4.
        const double input = static_cast<double>(speed) * 0.98;
        // Which way the push goes: straight ahead, or (LivingEntity.travelRidden) as the rider's keys say, sideways and back as well.
        const bool reins = m.mount.ridden && m.mount.steered && !m.dead();
        // Camel.refuseToMove (CamelAi's sitting): a camel that sits, or is getting up, does not walk, dash or jump for its rider.
        const bool refuses = (std::string_view(sp.id) == "camel" || std::string_view(sp.id) == "camel_husk") && (m.stateTicks > 0 || m.animStart[kAnimCamelStandUp] != kAnimNotStarted);
        const double ahead = reins ? (refuses ? 0.0 : static_cast<double>(m.mount.ahead)) : input, aside = reins && !refuses ? static_cast<double>(m.mount.sideways) : 0.0;
        const double px = fx * ahead + fz * aside, pz = fz * ahead - fx * aside;
        if (std::string_view(sp.id) == "camel" || std::string_view(sp.id) == "camel_husk") {
            // Camel.executeRidersJump: a dash along the rider's look at 22.2 blocks a second times the jump's scale and the camel's speed, with a lift of
            // 1.4285 times the scale and the jump power (0.42); then 55 ticks of cooldown (mount.boostTime), and no jump until it is done. Camel.tick ends the
            // dash on the ground with under 50 ticks left, and plays the dash-ready sound when the cooldown is over.
            if (m.mount.boostTime > 0 && --m.mount.boostTime == 0 && host_.sound) host_.sound("entity.camel.dash_ready", m.x, m.y, m.z, 1.0f, 1.0f, false);
            if (reins && !refuses && m.mount.jumpPending > 0.0f && m.onGround && m.mount.boostTime == 0) {
                const double scale = static_cast<double>(m.mount.jumpPending);
                const float jumpFactor = registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor;
                const double push = 22.2222 * scale * static_cast<double>(sp.speed);
                m.vx += fx * push;
                m.vz += fz * push;
                m.vy += 1.4285 * scale * 0.42 * static_cast<double>(jumpFactor);
                m.mount.boostTime = 55;
                m.camelDashing = true;
                if (host_.sound) host_.sound("entity.camel.dash", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
            m.mount.jumpPending = 0.0f;  // (a camel's jump is its dash: the horse's jump below does not apply)
            if (m.camelDashing && m.mount.boostTime < 50 && (m.onGround || m.inWater)) m.camelDashing = false;
            // Camel.setupAnimationStates: the dash plays while it dashes; the fidget starts each time its idle countdown (80 to 119 ticks) runs out
            if (m.camelDashing) {
                if (m.animStart[kAnimCamelDash] == kAnimNotStarted) m.animStart[kAnimCamelDash] = m.age;
            } else {
                m.animStart[kAnimCamelDash] = kAnimNotStarted;
            }
            if (m.camelIdleTimeout <= 0) {
                m.camelIdleTimeout = 80 + randomInt(40);
                m.animStart[kAnimCamelIdle] = m.age;
            } else {
                --m.camelIdleTimeout;
            }
        }
        if (reins && m.mount.jumpPending > 0.0f && m.onGround) {  // AbstractHorse.executeRidersJump
            const double scale = static_cast<double>(m.mount.jumpPending);
            const float jumpFactor = registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor;
            m.vy = static_cast<double>(m.mount.jumpStrength) * scale * static_cast<double>(jumpFactor);
            if (ahead > 0.0) {  // (and a push forward)
                m.vx += fx * 0.4 * scale;
                m.vz += fz * 0.4 * scale;
            }
            m.mount.jumpPending = 0.0f;
            if (host_.sound) host_.sound("entity.horse.jump", m.x, m.y, m.z, 0.4f, 1.0f, false);
        }
        if (m.inWater) {
            if (m.moveSpeed > 0.0f) { m.vx += px * 0.02; m.vz += pz * 0.02; }
            if (m.moveSpeed > 0.0f && m.horizontalCollision) m.vy += 0.04;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            m.vx *= 0.8;
            m.vz *= 0.8;
            m.vy = m.vy * 0.8 - 0.02;
            m.fallDistance = 0.0;
        } else if (m.inLava && !striderStands(level, m)) {
            if (m.moveSpeed > 0.0f) { m.vx += px * 0.02; m.vz += pz * 0.02; }
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            m.vx *= 0.5;
            m.vz *= 0.5;
            m.vy = m.vy * 0.5 - 0.02;
            m.fallDistance = 0.0;
        } else {
            const float blockFriction = m.onGround ? registry.state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction : 1.0f;
            const double friction = static_cast<double>(blockFriction) * 0.91;
            // On slippery ground (more than 0.6) the speed is cut by the cube of the BLOCK's friction (not of the block's times 0.91); in the air 0.02.
            const double groundSpeed = blockFriction > 0.6f ? static_cast<double>(speed) * (0.21600002 / (static_cast<double>(blockFriction) * blockFriction * blockFriction)) : static_cast<double>(speed);
            const double accel = m.onGround ? groundSpeed : reins ? static_cast<double>(speed) * 0.1 : 0.02;  // (a ridden one's flying speed is a tenth of its speed)
            m.vx += px * accel;
            m.vz += pz * accel;
            const bool wasGround = m.onGround;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            if (m.onGround && !wasGround) {  // landed: the fall is paid for
                // AbstractCubeMob.tick: a slime, a magma cube or a sulfur cube that lands puts its goo out in a ring round its foot: size * 16 bits, where size is
                // twice the width, scattered over a radius of half of it. (The goo's particle is ITEM_SLIME, FLAME or SULFUR_CUBE_GOO.)
                if ((m.species->traits & kMobCube) != 0 && host_.particle) {
                    const float size = m.width * 2.0f;
                    const double radius = static_cast<double>(size) / 2.0;
                    const std::string_view cube = m.species->id;
                    const char* goo = cube == "sulfur_cube" ? "sulfur_cube_goo" : cube == "magma_cube" ? "flame" : "item_slime";
                    for (int i = 0; static_cast<float>(i) < size * 16.0f; ++i) {
                        const float dir = random() * 6.2831855f;
                        const float d = random() * 0.5f + 0.5f;
                        const double xd = static_cast<double>(std::sin(dir) * static_cast<float>(radius) * d);
                        const double zd = static_cast<double>(std::cos(dir) * static_cast<float>(radius) * d);
                        host_.particle(goo, m.x + xd, m.y, m.z + zd, 0.0, 0.0, 0.0);
                    }
                }
                if ((m.species->traits & kMobCube) != 0 && host_.sound) {
                    // AbstractCubeMob.tick: then the squish of the landing, at getSquishSound's event (the tiny one's own; a sulfur cube with a block inside
                    // bounces, SulfurCube.getSquishSound), getSoundVolume and the pitch ((random - random) * 0.2 + 1) / 0.8.
                    const std::string_view cube = sp.id;
                    std::string squish;
                    if (cube == "sulfur_cube") squish = m.size <= 1 ? "entity.small_sulfur_cube.squish" : m.carried != Block::Air ? "entity.sulfur_cube.bounce" : "entity.sulfur_cube.squish";
                    else if (cube == "magma_cube") squish = m.size <= 1 ? "entity.magma_cube.squish_small" : "entity.magma_cube.squish";
                    else squish = m.size <= 1 ? "entity.slime.squish_small" : "entity.slime.squish";
                    const float pitch = ((random() - random()) * 0.2f + 1.0f) / 0.8f;
                    host_.sound(squish, m.x, m.y + 0.5, m.z, soundVolume(sp.id, m.size, m.baby()), pitch, sp.kind != MobKind::Passive);
                }
                const double fall = m.fallDistance;
                if (m.mount.ridden) m.mount.landedFall = static_cast<float>(fall);
                // FarmlandBlock.fallOn: a living thing that lands from more than half a block may trample the farmland under it (a chance of the fall
                // less a half), when mob griefing is on and its box is over 0.512 in width squared times height; it turns to dirt (turnToBaseBlock).
                if (fall > 0.5 && in.mobGriefing && m.width * m.width * m.height > 0.512f && host_.setBlock) {
                    const int footX = fl(m.x), fy = fl(m.y - 0.500001), footZ = fl(m.z);
                    if (random() < fall - 0.5 && registry.type(level.block(footX, fy, footZ)).name == "farmland") {
                        if (const auto dirt = registry.find("dirt")) host_.setBlock(footX, fy, footZ, *dirt);
                    }
                }
                const bool horse = isHorseKind(sp.id);  // (safe_fall_distance 6 and fall_damage_multiplier 0.5)
                const double safe = (horse ? 6.0 : 3.0) + m.effectLevel("jump_boost");  // (jump boost lengthens the safe fall)
                if (fall > safe && (sp.traits & kMobNoFallDamage) == 0 && !m.dead()) {
                    m.invulnerable = 0;
                    const double damage = horse ? std::floor((fall + 1.0e-6 - safe) * 0.5) : std::ceil(fall - safe);
                    if (damage > 0.0) hurt(m.id, static_cast<float>(damage), m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
                }
            }
            if (m.onGround) m.fallDistance = 0.0;
            // LivingEntity.travelInAir: levitation pulls the climb towards 0.05 a level; slow falling lightens a fall to 0.01 a tick. Neither lands hard.
            const int levitation = m.effectLevel("levitation");
            const bool floating = m.effectLevel("slow_falling") > 0;
            m.vy = (levitation > 0 ? m.vy + (0.05 * levitation - m.vy) * 0.2 : m.vy - (floating && m.vy <= 0.0 ? 0.01 : 0.08)) * 0.98;
            if (levitation > 0 || floating) m.fallDistance = 0.0;
            if ((sp.traits & kMobSlowFall) != 0 && m.vy < -0.1) m.vy = -0.1;  // a chicken flaps
            m.vx *= friction;
            m.vz *= friction;
        }
        striderFloat(level, m);
        // (A path the mob cannot walk — a wall it did not know about — is given up in follow(), as PathNavigation.doStuckDetection does.)
    }

    // ---- looks ----
    // The body turns to face where it is going; the head's turn pulls the body round when it is beyond 75 degrees (kept by lookAt).
    const double travelled = std::sqrt((m.x - m.xo) * (m.x - m.xo) + (m.z - m.zo) * (m.z - m.zo));
    m.limbSpeedO = m.limbSpeed;
    m.limbPosO = m.limbPos;
    m.limbSpeed += (std::min(static_cast<float>(travelled) * 4.0f, 1.0f) - m.limbSpeed) * 0.4f;
    m.limbPos += m.limbSpeed;
    // Footsteps: every 1.7 blocks or so (Entity.walkDist and nextStep).
    if (!m.dead() && m.onGround && !m.inWater && travelled > 0.0) {
        m.stepDist += travelled;
        if (m.stepDist > 1.7) {
            m.stepDist = 0.0;
            if (host_.sound) {
                // The block the mob stands on (Entity.playStepSound's onPos) and the one at its feet: camel sand, and a strider in lava.
                const BlockRegistry& reg = blockRegistry();
                const Block below = in.level != nullptr ? in.level->block(fl(m.x), fl(m.y - 0.2), fl(m.z)) : Block::Air;
                const Block feet = in.level != nullptr ? in.level->block(fl(m.x), fl(m.y), fl(m.z)) : Block::Air;
                const bool onSand = in.tags != nullptr && in.tags->contains("#minecraft:camel_sand_step_sound_blocks", static_cast<std::size_t>(reg.state(below).block));
                const bool inLava = reg.type(feet).name == "lava";
                const FootStep step = footStep(m, onSand, inLava);
                host_.sound(step.event, m.x, m.y, m.z, step.volume, 1.0f, sp.kind != MobKind::Passive);
            }
        }
    }

    if (m.trader) tickVillager(m, in);
}

// ---------------------------------------------------------------------------------------------------------------
// The villagers' jobs

// Whether another live villager already works at this block (the POI claim: one job site, one villager).
bool Mobs::workstationClaimed(int selfId, const std::array<int, 3>& pos) const {
    for (const Mob& other : mobs_) {
        if (other.id == selfId || other.dead() || !other.trader) continue;
        if (other.trader->workstation == pos) return true;
    }
    return false;
}

// Villager.updateTrades: the offers of one level of its profession, drawn from the game's trade sets, added to the ones it already makes.
bool Mobs::addTrades(Mob& m, int level, const MobTick& in) {
    if (in.trades == nullptr || !m.trader || m.trader->profession.empty()) return false;
    std::vector<MerchantOffer> offers = in.trades->rollOffers(m.trader->profession, level, tradeRng_, in.enchantments, villagerTypeName(m.variant));
    if (offers.empty()) return false;
    m.trader->offers.insert(m.trader->offers.end(), std::make_move_iterator(offers.begin()), std::make_move_iterator(offers.end()));
    return true;
}

// The job of a villager, once a second: a free workstation within sixteen blocks gives it a profession and the two offers of a novice
// (Villager.assignProfessionWhenSpawned and the "acquire_job" behaviour, PoiManager's sixteen-block search); a workstation that is gone takes
// the job and its offers away. (A used-up offer comes back at the job site: see villagerWork in mob_goals.cpp.)
void Mobs::tickVillager(Mob& m, const MobTick& in) {
    if (!m.trader || in.level == nullptr || m.dead() || m.baby()) return;  // (a child has no job)
    tickVillagerLove(m);
    VillagerTrader& trader = *m.trader;
    const Level& level = *in.level;
    const bool check = m.age % 20 == 0;

    if (check && trader.profession.empty() && in.trades != nullptr) {
        const int bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
        std::array<int, 3> best{-1, -1, -1};
        std::string profession;
        int bestDistance = std::numeric_limits<int>::max();
        for (int dy = -4; dy <= 3; ++dy) {
            for (int dz = -16; dz <= 16; ++dz) {
                for (int dx = -16; dx <= 16; ++dx) {
                    const int distance = dx * dx + dz * dz;
                    if (distance > 16 * 16 || distance >= bestDistance) continue;
                    if (!level.isLoaded(bx + dx, bz + dz)) continue;
                    const Block block = level.block(bx + dx, by + dy, bz + dz);
                    const char* job = professionOfWorkstation(blockRegistry().type(block).name);
                    if (job == nullptr || *job == '\0') continue;
                    const std::array<int, 3> pos{bx + dx, by + dy, bz + dz};
                    if (workstationClaimed(m.id, pos)) continue;
                    best = pos;
                    bestDistance = distance;
                    profession = job;
                }
            }
        }
        if (best[0] >= 0 && !profession.empty()) {  // a free job site: it takes the profession the block gives, and becomes a novice
            trader.workstation = best;
            trader.profession = profession;
            trader.level = 1;
            trader.xp = 0;
            trader.offers.clear();
            addTrades(m, 1, in);
            falcon::log::line("villager #%d took the job of %s at %d %d %d\n", m.id, profession.c_str(), best[0], best[1], best[2]);
        }
    }

    if (check && !trader.profession.empty() && trader.workstation[0] >= 0) {  // the job site is still there, and still the same job
        const std::array<int, 3> pos = trader.workstation;
        if (level.isLoaded(pos[0], pos[2])) {
            const char* job = professionOfWorkstation(blockRegistry().type(level.block(pos[0], pos[1], pos[2])).name);
            if (job == nullptr || *job == '\0' || trader.profession != job) {  // Villager loses its job when its workstation is gone
                falcon::log::line("villager #%d lost the job of %s\n", m.id, trader.profession.c_str());
                trader.profession.clear();
                trader.level = 0;
                trader.xp = 0;
                trader.workstation = {-1, -1, -1};
                trader.offers.clear();
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Shots

// ServerLevel.sendBlockUpdated: when a block's collision shape changed, every mob whose active path runs near that block re-plans
// (PathNavigation.shouldRecomputePath, then recomputePath). The list is collected first, as the game does, so recomputing one path
// cannot disturb the sweep over the others.
void Mobs::blockUpdated(int x, int y, int z, Block before, Block after) {
    if (level_ == nullptr) return;
    const VoxelShape shapeBefore = collisionShapes().shape(before);
    const VoxelShape shapeAfter = collisionShapes().shape(after);
    if (shapeBefore.empty() && shapeAfter.empty()) return;
    std::vector<Aabb> boxesBefore, boxesAfter;
    if (!shapeBefore.empty()) shapeBefore.boxes(boxesBefore);
    if (!shapeAfter.empty()) shapeAfter.boxes(boxesAfter);
    if (boxesBefore.size() == boxesAfter.size()) {
        bool same = true;
        for (std::size_t i = 0; i < boxesBefore.size(); ++i) {
            const Aabb& a = boxesBefore[i];
            const Aabb& b = boxesAfter[i];
            if (a.minX != b.minX || a.minY != b.minY || a.minZ != b.minZ || a.maxX != b.maxX || a.maxY != b.maxY || a.maxZ != b.maxZ) {
                same = false;
                break;
            }
        }
        if (same) return;  // (Shapes.joinIsNotEmpty with NOT_SAME: an unchanged collision shape is no news to the navigators)
    }
    MobTick navTick;
    navTick.level = level_;
    navTick.gameTime = gameTime_;
    const std::array<int, 3> pos{x, y, z};
    std::vector<int> affected;
    for (const Mob& m : mobs_) {
        if (m.dead()) continue;
        MobBrain brain(*this, const_cast<Mob&>(m), navTick);  // (only the navigation geometry is read)
        if (brain.shouldRecomputePath(pos)) affected.push_back(m.id);
    }
    for (const int id : affected) {
        if (Mob* m = find(id)) {
            MobBrain brain(*this, *m, navTick);
            brain.recomputePath();
        }
    }
}

// EnderMan.hurtServer for a shot about to meet it: it is somewhere else before the arrow gets there.
namespace mobimpl {

void dodgeShot(Mobs& mobs, Mob& m, const MobTick& in) {
    MobBrain brain(mobs, m, in);
    (void)brain.teleportRandom();
}

}  // namespace mobimpl

}  // namespace falcon
