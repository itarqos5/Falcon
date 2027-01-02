// The wits of the species that do not fit the shared ones (walk, strike, shoot): each is a short form of the game's goals for it.
#include "mob_brain.hpp"

#include "falcon/world/sulfur_cube.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {
namespace {

constexpr float kDegrees = 57.29577951308232f;

float yawTowards(double dx, double dz) { return static_cast<float>(std::atan2(-dx, dz)) * kDegrees; }

// AbstractCubeMob's move control: it sits, then hops towards the player (or anywhere), more often when it hunts; a touch is its attack.
void cube(MobActs& a) {
    Mob& m = a.m;
    const bool sulfur = std::string_view(m.species->id) == "sulfur_cube";
    if (sulfur) {
        if (!m.baby() && m.size < 2) a.mobs.setCubeSize(m, 2);  // (SulfurCube.ageBoundaryReached)
        if (a.mobs.host().swallow) a.mobs.host().swallow(m);
        if (m.ignited) {  // SulfurCube.tickFuse, and its explosion
            const SulfurArchetype& kind = kSulfurArchetypes[static_cast<std::size_t>(std::clamp(m.variant - 1, 0, static_cast<int>(kSulfurArchetypes.size()) - 1))];
            if (--m.stateTicks <= 0) {
                m.health = 0.0f;
                m.deathTime = 100;
                if (a.mobs.host().explode) a.mobs.host().explode(m.x, m.y + 0.0625, m.z, kind.power);
                const double dist = std::sqrt(a.dx * a.dx + a.dy * a.dy + a.dz * a.dz), reach = static_cast<double>(kind.power) * 2.0;
                if (a.in.playerTargetable && dist < reach) {
                    const double impact = 1.0 - dist / reach;
                    a.hurtPlayer(static_cast<float>((impact * impact + impact) / 2.0 * 7.0 * static_cast<double>(kind.power) + 1.0), 0.4f);
                }
                return;
            }
        }
        if (m.variant > 0) {  // (with a block inside it has no mind of its own)
            m.moveSpeed = 0.0f;
            a.lookAhead();
            return;
        }
    }
    const bool magma = std::string_view(m.species->id) == "magma_cube";
    const double range = static_cast<double>(m.species->follow);
    // Slime.addTargetingGoals and MagmaCube.addTargetingGoals: a player only counts when they are within four blocks up or down (the predicate
    // |target.y - y| <= 4, kept while it hunts too), and is seen (mustSee).
    const bool hunting = !sulfur && a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < range * range && std::abs(a.dy) <= 4.0 && a.canSeePlayer();
    m.target = hunting ? 1 : 0;
    if (m.attackCooldown > 0) --m.attackCooldown;
    if (hunting) {
        a.turnBody(yawTowards(a.dx, a.dz), 10.0f);
        a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
    } else {
        a.lookAhead();
    }
    if (m.onGround) {
        if (--m.repathTimer <= 0) {
            m.repathTimer = (a.randomInt(20) + 10) * (magma ? 4 : 1) / (hunting ? 3 : 1);
            if (!hunting && a.randomInt(3) == 0) m.yaw = a.random() * 360.0f - 180.0f;
            const double yaw = static_cast<double>(m.yaw / kDegrees);
            const double push = 0.2 + 0.05 * static_cast<double>(m.size);
            m.vx = -std::sin(yaw) * push;
            m.vz = std::cos(yaw) * push;
            m.vy = 0.42 + (magma ? 0.1 * static_cast<double>(m.size) : 0.0);
            a.sound(m.size > 1 ? (magma ? "entity.magma_cube.jump" : "entity.slime.jump") : (magma ? "entity.magma_cube.squish_small" : "entity.slime.jump_small"),
                    0.4f * static_cast<float>(m.size), (a.random() - a.random()) * 0.2f + 1.0f);
        }
    } else {
        m.moveSpeed = 1.0f;
    }
    // Slime.isDealsDamage: the smallest slime is harmless, the smallest magma cube is not.
    const double reach = static_cast<double>(m.width) * 0.6 + 0.3;
    // (the grown one comes after what it can swallow, the baby after slime balls)
    if (sulfur && a.distSq < 64.0 && a.mobs.host().wantsHeld && (a.mobs.host().wantsHeld(m, a.in.playerHolds[0]) || a.mobs.host().wantsHeld(m, a.in.playerHolds[1]))) m.yaw = yawTowards(a.dx, a.dz);
    if (hunting && (magma || m.size > 1) && m.attackCooldown <= 0 && a.dx * a.dx + a.dz * a.dz < reach * reach && std::abs(a.dy) < static_cast<double>(m.height)) {
        m.attackCooldown = 20;
        a.hurtPlayer(static_cast<float>(magma ? m.size + 2 : m.size), 0.4f);
        a.sound("entity.slime.attack", 1.0f, 1.0f);
    }
}

// How fast a swimmer goes, in blocks a tick.
double swimSpeed(std::string_view id) {
    if (id == "dolphin") return 0.3;
    if (id == "tadpole") return 0.06;
    return 0.1;
}

// Water at a cell and in the one above it, so that a swimmer does not head for the air.
bool wet(const Level& level, int x, int y, int z) {
    return level.isLoaded(x, z) && blockRegistry().state(level.block(x, y, z)).has(kStateWater);
}

// Steers towards a point in the water (the velocity is pulled a tenth of the way there each tick).
void swimTo(MobActs& a, double tx, double ty, double tz, double speed) {
    Mob& m = a.m;
    const double x = tx - m.x, y = ty - m.y, z = tz - m.z;
    const double length = std::sqrt(x * x + y * y + z * z);
    if (length < 0.3) return;
    m.vx += (x / length * speed - m.vx) * 0.1;
    m.vy += (y / length * speed - m.vy) * 0.1;
    m.vz += (z / length * speed - m.vz) * 0.1;
    a.turnBody(yawTowards(x, z), 10.0f);
}

// RandomSwimmingGoal: a new place in the water round it now and then, or straight away from the player when it was hit (PanicGoal).
void swimAround(MobActs& a, double speed) {
    Mob& m = a.m;
    a.lookAhead();
    if (m.panic > 0) {
        --m.panic;
        speed *= 2.0;
        m.flyTargetX = m.x - a.dx;
        m.flyTargetY = m.y - a.dy * 0.3;
        m.flyTargetZ = m.z - a.dz;
    } else if (--m.flyTimer <= 0) {
        m.flyTimer = 40 + a.randomInt(80);
        for (int tries = 0; tries < 8; ++tries) {
            const double x = m.x + a.randomInt(17) - 8, y = m.y + a.randomInt(7) - 3, z = m.z + a.randomInt(17) - 8;
            const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
            if (!wet(a.level, bx, by, bz) || !wet(a.level, bx, by + 1, bz)) continue;
            m.flyTargetX = x;
            m.flyTargetY = y;
            m.flyTargetZ = z;
            break;
        }
    }
    if (m.flyTargetX != 0.0 || m.flyTargetZ != 0.0) swimTo(a, m.flyTargetX, m.flyTargetY, m.flyTargetZ, speed);
}

// Out of the water: a fish throws itself about (AbstractFish.aiStep), the rest lie where they are.
void beached(MobActs& a) {
    Mob& m = a.m;
    a.lookAhead();
    const std::string_view id = m.species->id;
    if (m.onGround && (id == "cod" || id == "salmon" || id == "pufferfish" || id == "tropical_fish" || id == "tadpole")) {
        m.vx = static_cast<double>(a.random() - 0.5f) * 0.1;
        m.vy = 0.4;
        m.vz = static_cast<double>(a.random() - 0.5f) * 0.1;
        a.sound(id == "tadpole" ? "entity.tadpole.flop" : "entity.cod.flop", 1.0f, 1.0f);
    }
}

bool playerInWater(const MobActs& a) {
    return wet(a.level, static_cast<int>(std::floor(a.in.player[0])), static_cast<int>(std::floor(a.in.player[1] + 0.4)), static_cast<int>(std::floor(a.in.player[2])));
}

// Dolphin: rams back at whoever hit it, keeps a swimmer company and gives them Dolphin's Grace (DolphinSwimWithPlayerGoal), and leaps (DolphinJumpGoal).
void dolphin(MobActs& a) {
    Mob& m = a.m;
    if (m.attackCooldown > 0) --m.attackCooldown;
    if (m.angry > 0) --m.angry;
    // DolphinSwimToTreasureGoal (priority 1, ahead of the rest): with a fish eaten and air to spare it swims to the treasure it was sent to, and
    // stops within four blocks of it, when it has no fish any more. Its air is the water's 300 (mob.cpp), so the goal's 100 is the same test.
    if (m.gotFish && m.air >= 100) {
        const double tx = m.treasure[0] + 0.5, tz = m.treasure[2] + 0.5;
        const double dx = tx - m.x, dy = std::floor(m.y) + 0.5 - m.y, dz = tz - m.z;  // (BlockPos.closerToCenterThan: the block at the dolphin's height)
        if (dx * dx + dy * dy + dz * dz < 16.0) {
            m.gotFish = false;
            return;
        }
        swimTo(a, tx, m.y, tz, 0.3);
        // DolphinSwimToTreasureGoal.tick sends entity event 38 one tick in 80, and Dolphin.handleEntityEvent then calls addParticlesAroundSelf: seven
        // bits of happy villager in the dolphin's box (0.9 wide, 0.6 tall, Entity.getRandomX/Z/Y), the height starting 0.2 above its feet. (The
        // particles' small starting speeds, gaussian times 0.01, are not passed: the particle host takes a position only.)
        if (a.m.age % 80 == 0) {
            for (int i = 0; i < 7; ++i) {
                const double px = m.x + 0.9 * (2.0 * a.random() - 1.0), py = m.y + 0.6 * a.random() + 0.2, pz = m.z + 0.9 * (2.0 * a.random() - 1.0);
                a.particle("happy_villager", px, py, pz);
            }
        }
        return;
    }
    const bool targetable = a.in.playerTargetable && a.distSq < 100.0;
    if (m.angry > 0 && targetable && a.in.difficulty > 0) {
        a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
        swimTo(a, a.in.player[0], a.in.player[1] + 0.5, a.in.player[2], 0.3);
        if (a.distSq < 3.0 && m.attackCooldown <= 0) {
            m.attackCooldown = 20;
            a.hurtPlayer(m.species->attack, 0.4f);
            a.sound("entity.dolphin.attack", 1.0f, 1.0f);
        }
        return;
    }
    if (targetable && playerInWater(a)) {
        a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
        if (a.distSq > 6.0) swimTo(a, a.in.player[0], a.in.player[1], a.in.player[2], 0.25);
        // DolphinSwimWithPlayerGoal.tick: a swimmer gets Dolphin's Grace for 100 ticks on a tick in six (nextInt(6) == 0), not every 40 ticks.
        if (a.randomInt(6) == 0) a.effectPlayer("dolphins_grace", 100, 0);
        return;
    }
    swimAround(a, 0.3);
    const int x = static_cast<int>(std::floor(m.x)), y = static_cast<int>(std::floor(m.y)), z = static_cast<int>(std::floor(m.z));
    // DolphinJumpGoal.canUse (interval 10, reduced to 5 by Goal.reducedTickDelay, so one tick in five): it leaps when the water runs on for
    // the steps 0, 1 and 4 to 7 blocks ahead along its facing (Direction from its yaw), with air in the two blocks above each of them.
    // DolphinJumpGoal.start adds 0.6 forward and 0.7 up to its velocity.
    if (a.randomInt(5) == 0) {
        const int quarter = static_cast<int>(std::floor(static_cast<double>(m.yaw) * 4.0 / 360.0 + 0.5)) & 3;  // Direction.fromYRot: 0 south, 1 west, 2 north, 3 east
        const int stepX = quarter == 1 ? -1 : quarter == 3 ? 1 : 0, stepZ = quarter == 0 ? 1 : quarter == 2 ? -1 : 0;
        bool clear = true;
        for (const int step : {0, 1, 4, 5, 6, 7}) {
            const int cx = x + stepX * step, cz = z + stepZ * step;
            if (!wet(a.level, cx, y, cz) || blockRegistry().type(a.level.block(cx, y + 1, cz)).name != "air" || blockRegistry().type(a.level.block(cx, y + 2, cz)).name != "air") {
                clear = false;
                break;
            }
        }
        if (clear) {
            m.vx += stepX * 0.6;
            m.vy += 0.7;
            m.vz += stepZ * 0.6;
            a.sound("entity.dolphin.jump", 1.0f, 1.0f);
        }
    }
}

// Nautilus (NautilusAi's fight activity, ChargeAttack): one that was hit charges at the player while they are within eleven blocks and in its sight, at
// 0.6 a tick in a straight line, for up to twelve blocks from where the charge began. A blow is its attack damage with a knockback of 1.2 (the speed
// factor 0.6 times the knockback force 2.0); then it waits 80 ticks (CHARGE_COOLDOWN). While it waits it swims about.
void nautilus(MobActs& a) {
    Mob& m = a.m;
    if (m.attackCooldown > 0) --m.attackCooldown;
    if (m.angry > 0) --m.angry;
    const bool target = m.angry > 0 && !m.tamed && a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 11.0 * 11.0 && a.canSeePlayer();
    if (m.nautilusCharging) {
        const double moved = (m.x - m.nautilusChargeStart[0]) * (m.x - m.nautilusChargeStart[0]) + (m.y - m.nautilusChargeStart[1]) * (m.y - m.nautilusChargeStart[1]) +
                             (m.z - m.nautilusChargeStart[2]) * (m.z - m.nautilusChargeStart[2]);
        if (!target || moved >= 12.0 * 12.0) {  // (ChargeAttack.canStillUse)
            m.nautilusCharging = false;
            m.attackCooldown = 80;
            return;
        }
        a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
        m.vx = m.nautilusChargeDir[0] * 0.6;  // (ChargeAttack.tick: the velocity is set each tick)
        m.vy = m.nautilusChargeDir[1] * 0.6;
        m.vz = m.nautilusChargeDir[2] * 0.6;
        // (the player's box, against the nautilus's: the two widths and the player's height above its feet)
        const double reach = (static_cast<double>(m.width) + static_cast<double>(a.in.playerWidth)) * 0.5;
        if (std::abs(a.dx) < reach && std::abs(a.dz) < reach && a.dy < static_cast<double>(m.height) && a.dy + static_cast<double>(a.in.playerHeight) > 0.0) {
            a.hurtPlayer(m.species->attack, 1.2f);
            m.nautilusCharging = false;
            m.attackCooldown = 80;
        }
        return;
    }
    if (target && m.attackCooldown <= 0) {  // (ChargeAttack.start: the direction to the player, and the dash sound)
        const double len = std::sqrt(a.dx * a.dx + a.dy * a.dy + a.dz * a.dz);
        if (len > 1.0e-6) {
            m.nautilusCharging = true;
            m.nautilusChargeStart = {m.x, m.y, m.z};
            m.nautilusChargeDir = {a.dx / len, a.dy / len, a.dz / len};
            a.sound("entity.nautilus.dash", 1.0f, 1.0f);
            return;
        }
    }
    swimAround(a, 0.1);
}

// The nearest live creature the test takes, within `range`.
template <typename Test> Mob* nearestMob(MobActs& a, double range, Test test) {
    Mob* found = nullptr;
    double best = range * range;
    for (Mob& other : a.mobs.mobs()) {
        if (&other == &a.m || other.dead() || !test(other)) continue;
        const double x = other.x - a.m.x, y = other.y - a.m.y, z = other.z - a.m.z;
        if (x * x + y * y + z * z < best) {
            best = x * x + y * y + z * z;
            found = &other;
        }
    }
    return found;
}

// Axolotl: hunts fish, squid, tadpoles, drowned and guardians (AxolotlAi), and plays dead when it is hurt in the water (Axolotl.hurtServer).
void axolotl(MobActs& a) {
    Mob& m = a.m;
    if (m.attackCooldown > 0) --m.attackCooldown;
    if (m.stateTicks > 0) {  // playing dead: it lies still and mends (Regeneration I)
        --m.stateTicks;
        if (m.stateTicks % 50 == 0) m.health = std::min(m.healthValue(), m.health + 1.0f);
        a.lookAhead();
        return;
    }
    Mob* prey = nearestMob(a, 8.0, [](const Mob& o) {
        const std::string_view id = o.species->id;
        return id == "cod" || id == "salmon" || id == "pufferfish" || id == "tropical_fish" || id == "squid" || id == "glow_squid" || id == "tadpole" || id == "drowned" ||
               id == "guardian" || id == "elder_guardian";
    });
    if (prey != nullptr) {
        m.preyId = prey->id;
        if (m.inWater) swimTo(a, prey->x, prey->y, prey->z, 0.15);
        else a.walkToEntity(prey->x, prey->y, prey->z, 0.6f);
        const double x = prey->x - m.x, y = prey->y - m.y, z = prey->z - m.z;
        if (x * x + y * y + z * z < 1.5 && m.attackCooldown <= 0) {
            m.attackCooldown = 20;
            a.sound("entity.axolotl.attack", 1.0f, 1.0f);
            a.mobs.hurt(prey->id, m.species->attack, m.x, m.z, 0.4f, false);
        }
        return;
    }
    m.preyId = -1;
    if (m.inWater) swimAround(a, 0.1);
    else a.wander();
}

bool longJump(MobActs& a, const char* jumpSound, const char* landSound, int minCooldown, int maxCooldown, int height, int width, const char* preferredTag = nullptr);

// Frog: hops about, and its tongue takes the small slimes and magma cubes (ShootTongue); a magma cube leaves it a froglight of the frog's own colour.
void frog(MobActs& a) {
    Mob& m = a.m;
    if (m.stateTicks > 0) --m.stateTicks;
    // Frog.onSyncedDataUpdated: the jump's pose ends when the mid-jump ends on landing (LongJumpMidJump.stop), the tongue's about ten ticks after the
    // catch (ShootTongue: the catch, the eat, then DONE and STANDING), and swimIdleAnimationState runs while in water and not walking (Frog.aiStep).
    if (m.onGround) m.animStart[kAnimFrogJump] = kAnimNotStarted;
    if (m.animStart[kAnimFrogTongue] != kAnimNotStarted && m.age - m.animStart[kAnimFrogTongue] >= 10) m.animStart[kAnimFrogTongue] = kAnimNotStarted;
    {
        const bool walking = std::hypot(m.vx, m.vz) > 0.01;  // (WalkAnimationState.isMoving, approximated by the ground speed)
        if (m.inWater && !walking) {
            if (m.animStart[kAnimFrogSwimIdle] == kAnimNotStarted) m.animStart[kAnimFrogSwimIdle] = m.age;
        } else {
            m.animStart[kAnimFrogSwimIdle] = kAnimNotStarted;
        }
    }
    // FrogAttackablesSensor.TARGET_DETECTION_DISTANCE: a small slime or magma cube within ten blocks is a target for the tongue (the sensor is closerThan 10).
    Mob* prey = nearestMob(a, 10.0, [](const Mob& o) { return o.size == 1 && (o.species->traits & kMobCube) != 0 && std::string_view(o.species->id) != "sulfur_cube"; });
    if (prey != nullptr) {
        const double x = prey->x - m.x, z = prey->z - m.z;
        a.turnBody(yawTowards(x, z), 30.0f);
        if (x * x + z * z > 4.0) {
            if (m.inWater) swimTo(a, prey->x, prey->y, prey->z, 0.12);
            else a.walkToEntity(prey->x, prey->y, prey->z, 1.0f);
        } else if (m.stateTicks == 0) {
            m.stateTicks = 30;
            a.sound("entity.frog.tongue", 1.0f, 1.0f);
            const int colour = m.variant;
            // The tongue is the attacker, a frog of its climate: the tables of slime and magma cube ask for it (their froglights and slime balls).
            prey->killAttacker = "frog";
            prey->killAttackerVariant = colour == 1 ? "warm" : colour == 2 ? "cold" : "temperate";
            m.animStart[kAnimFrogTongue] = m.age;  // ShootTongue: the catch sets USING_TONGUE
            a.mobs.hurt(prey->id, 100.0f, m.x, m.z, 0.0f, false, true);
            prey->killAttacker.clear();
            prey->killAttackerVariant.clear();
            a.sound("entity.frog.eat", 1.0f, 1.0f);
        }
        return;
    }
    // FrogAi.initJumpActivity (LONG_JUMP, before swimming and idling): LongJumpToPreferredBlock with a cooldown of 100 to 140 ticks, reaching two
    // blocks up and four across. Run in the water too: a leap that lands in it must end there.
    const bool jumpingBefore = m.longJumping;
    if (longJump(a, "entity.frog.long_jump", "entity.frog.step", 100, 140, 2, 4, "#minecraft:frog_prefer_jump_to")) {
        if (!jumpingBefore && m.longJumping) m.animStart[kAnimFrogJump] = m.age;  // LongJumpMidJump.start: the pose LONG_JUMPING until it lands
        return;
    }
    if (m.inWater) {
        swimAround(a, 0.1);
        return;
    }
    // Croak (FrogAi's idle RunOne, a choice among its strolls and looks): on land and standing still, the frog croaks for up to 60 ticks
    // (Croak.CROAK_TICKS) and does not move meanwhile. Falcon picks it one tick in a hundred, where the game's RunOne picks it by weight.
    if (m.animStart[kAnimFrogCroak] != kAnimNotStarted) {
        a.stop();
        if (++m.croakTicks >= 60) {
            m.croakTicks = 0;
            m.animStart[kAnimFrogCroak] = kAnimNotStarted;  // Croak.stop: the pose is STANDING again
        }
        return;
    }
    if (m.onGround && std::hypot(m.vx, m.vz) < 0.01 && a.randomInt(100) == 0) {
        m.animStart[kAnimFrogCroak] = m.age;  // Croak.start: the pose CROAKING (not in a liquid, which the water branch above has taken)
        a.stop();
        return;
    }
    a.wander();
}

// Guardian and ElderGuardian: a beam that charges while the player is held in sight (GuardianAttackGoal), and the elder's curse of Mining Fatigue on
// everyone near (ElderGuardian.customServerAiStep).
void guardian(MobActs& a) {
    Mob& m = a.m;
    const bool elder = std::string_view(m.species->id) == "elder_guardian";
    if (elder && (m.age + m.id) % 1200 == 0 && a.in.playerTargetable && a.distSq < 50.0 * 50.0) {
        a.effectPlayer("mining_fatigue", 6000, 2);
        // ClientPacketListener GUARDIAN_ELDER_EFFECT: the curse's sound is played at the player who is cursed (HOSTILE, 1.0, 1.0), not at the guardian.
        if (a.mobs.host().sound) a.mobs.host().sound("entity.elder_guardian.curse", a.in.player[0], a.in.player[1], a.in.player[2], 1.0f, 1.0f, true);
    }
    const bool hunting = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 16.0 * 16.0 && a.distSq > 9.0 && a.canSeePlayer();
    m.target = hunting ? 1 : 0;
    if (!hunting) {
        m.stateTicks = 0;
        if (m.inWater) swimAround(a, 0.1);
        else beached(a);
        return;
    }
    a.turnBody(yawTowards(a.dx, a.dz), 30.0f);
    a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
    ++m.stateTicks;
    // (the charge's sound is the looping beam the client plays while it has a target: GameSession.tickGuardianAndSnifferSounds)
    // (the beam, drawn as a run of bubbles from its eye to the player)
    if (m.stateTicks > 10 && m.stateTicks % 2 == 0) {
        for (double t = 0.1; t < 1.0; t += 0.1) {
            a.particle("bubble", m.x + a.dx * t, m.eyeY() + (a.in.playerEyeY - 0.3 - m.eyeY()) * t, m.z + a.dz * t);
        }
    }
    // Guardian.GuardianAttackGoal: attackTime starts at -10 and the beam (the active target) comes at 0; the blow is struck at ATTACK_TIME, 80
    // (an elder's getAttackDuration, 60), so it comes ten ticks after the beam's start: 90 (70) ticks from the first tick of the attack.
    if (m.stateTicks >= (elder ? 70 : 90)) {
        m.stateTicks = -20;
        // The laser is indirect magic of 1 (2 more on hard, 2 more for an elder) that armour does not stop, and then the guardian's bite
        // (Guardian.doHurtTarget: its attack damage, 6, or 8 for an elder).
        const float magic = 1.0f + (a.in.difficulty >= 3 ? 2.0f : 0.0f) + (elder ? 2.0f : 0.0f);
        a.hurtPlayerAsIs(magic, 0.0f);
        a.hurtPlayer(m.species->attack, 0.0f);
    }
}

// Shulker: shut in its shell (where little can hurt it), it opens now and then, and while it is open it sends bullets after the player (ShulkerPeekGoal,
// ShulkerAttackGoal); hurt, it may move to another place (Shulker.hurtServer's teleport).
void shulker(MobActs& a) {
    Mob& m = a.m;
    // ShulkerNearestAttackGoal: a player it can see within its follow range (16 blocks) becomes its target. ShulkerAttackGoal keeps that target
    // while it is under 20 blocks off (distanceToSqr below 400), and drops it beyond.
    const bool wasTargeting = m.target != 0;
    const bool inRange = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 400.0;
    const bool hunting = inRange && (wasTargeting || (a.distSq < 16.0 * 16.0 && a.canSeePlayer()));
    m.target = hunting ? 1 : 0;
    if (hunting && !wasTargeting) {  // ShulkerAttackGoal.start: the first bullet comes 20 ticks on, and the shell opens all the way (the open sound)
        m.shootCooldown = 20;
        a.sound("entity.shulker.open", 1.0f, 1.0f);
    }
    if (m.stateTicks > 0) --m.stateTicks;
    if (hunting) {
        m.stateTicks = 2;  // (open while it attacks: ShulkerAttackGoal sets the peek to 100)
    } else if (wasTargeting) {
        m.stateTicks = 0;  // ShulkerAttackGoal.stop: it shuts at once
    } else if (m.stateTicks == 0 && a.randomInt(340) == 0) {
        m.stateTicks = 20 + a.randomInt(40);
        a.sound("entity.shulker.open", 1.0f, 1.0f);
    }
    const float want = m.stateTicks > 0 ? (hunting ? 1.0f : 0.3f) : 0.0f;
    if (m.action > 0.0f && want == 0.0f && m.action <= 0.05f) a.sound("entity.shulker.close", 1.0f, 1.0f);
    m.action += std::clamp(want - m.action, -0.05f, 0.05f);
    if (m.action < 0.001f) m.action = 0.0f;
    if (m.hurtTime == 9 && m.health < m.healthValue() * 0.5f && a.randomInt(4) == 0) a.teleportRandom();
    // ShulkerAttackGoal.tick: the attack time goes down each tick; at zero a bullet leaves from the middle of the shell and the time is set to 20 to
    // 110 ticks (20 + nextInt(10) * 10).
    if (hunting && --m.shootCooldown <= 0) {
        m.shootCooldown = 20 + a.randomInt(10) * 10;
        a.mobs.shoot(Projectile::Kind::ShulkerBullet, m.x, m.y + m.height * 0.5, m.z, 0.0, 0.0, 0.0, 4.0f, m.id);
        a.sound("entity.shulker.shoot", 2.0f, (a.random() - a.random()) * 0.2f + 1.0f);
    }
}

// Vex: drifts round, then charges the player through whatever is in the way (VexChargeAttackGoal); a summoned one does not last (its limited life).
void vex(MobActs& a) {
    Mob& m = a.m;
    // Vex: its target is the nearest player it can see within its follow range (NearestAttackableTargetGoal, mustSee; FOLLOW_RANGE 16).
    const double follow = static_cast<double>(m.species->follow);
    const bool hunting = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < follow * follow && a.canSeePlayer();
    m.target = hunting ? 1 : 0;
    if (!m.persistent && m.age > 600 && m.age % 20 == 0) a.mobs.hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
    // VexChargeAttackGoal.canUse: with a target more than two blocks off, one tick in seven (nextInt(reducedTickDelay(7))) it charges.
    if (hunting && m.variant == 0 && a.distSq > 4.0 && a.randomInt(7) == 0) {
        m.variant = 1;  // (charging: its picture turns red)
        a.sound("entity.vex.charge", 1.0f, 1.0f);
    }
    double tx = m.flyTargetX, ty = m.flyTargetY, tz = m.flyTargetZ;
    if (m.variant == 1 && hunting) {
        tx = a.in.player[0];
        ty = a.in.playerEyeY;  // (VexChargeAttackGoal aims at the player's eyes)
        tz = a.in.player[2];
        const double x = tx - m.x, y = ty - m.y, z = tz - m.z;
        if (x * x + y * y + z * z < 1.0) {
            a.hurtPlayer(m.species->attack + (m.equipment[kMobHand].isEmpty() ? 0.0f : m.equipment[kMobHand].type().attackDamageBonus), 0.4f);  // (with its iron sword)
            m.variant = 0;
        }
    } else {
        m.variant = 0;
        if (--m.flyTimer <= 0) {
            m.flyTimer = 40 + a.randomInt(40);
            const bool near = hunting;
            m.flyTargetX = (near ? a.in.player[0] : m.x) + a.randomInt(15) - 7;
            m.flyTargetY = (near ? a.in.player[1] + 2.0 : m.y) + a.randomInt(5) - 2;
            m.flyTargetZ = (near ? a.in.player[2] : m.z) + a.randomInt(15) - 7;
            tx = m.flyTargetX;
            ty = m.flyTargetY;
            tz = m.flyTargetZ;
        }
    }
    const double x = tx - m.x, y = ty - m.y, z = tz - m.z;
    const double length = std::max(1.0e-6, std::sqrt(x * x + y * y + z * z));
    // VexMoveControl: each tick it adds speed * 0.05 towards the wanted point, at the speed of the goal (1.0 charging, 0.25 drifting).
    const double accel = m.variant == 1 ? 0.05 : 0.0125;
    m.vx += x / length * accel;
    m.vy += y / length * accel;
    m.vz += z / length * accel;
    a.turnBody(yawTowards(x, z), 30.0f);
}

// WitherBoss.performRangedAttack: a skull from one of its heads (0 the middle one, 1 and 2 at its sides: WitherBoss.getHeadX, getHeadY and getHeadZ,
// the sides 1.3 out from the body and 2.2 up, the middle 3 up) towards a point, at a speed of 0.1 a tick.
void witherSkull(MobActs& a, Mob& m, int head, double tx, double ty, double tz) {
    double hx = m.x, hy = m.y + 3.0, hz = m.z;
    if (head > 0) {
        const double angle = (static_cast<double>(m.yaw) + 180.0 * static_cast<double>(head - 1)) * 3.14159265358979 / 180.0;
        hx += std::cos(angle) * 1.3;
        hy = m.y + 2.2;
        hz += std::sin(angle) * 1.3;
    }
    const double xd = tx - hx, yd = ty - hy, zd = tz - hz;
    const double length = std::max(1.0e-6, std::sqrt(xd * xd + yd * yd + zd * zd));
    a.mobs.shoot(Projectile::Kind::WitherSkull, hx, hy, hz, xd / length * 0.1, yd / length * 0.1, zd / length * 0.1, 8.0f, m.id);
    a.sound("entity.wither.shoot", 3.0f, 1.0f);
}

// WitherBoss: forms for eleven seconds and goes off, then hangs over the player and throws skulls from its three heads; hurt below half, it comes down.
void wither(MobActs& a) {
    Mob& m = a.m;
    if (m.stateTicks > 0) {
        m.variant = 1;
        m.vx = m.vy = m.vz = 0.0;
        if (m.age % 10 == 0) m.health = std::min(m.healthValue(), m.health + 10.0f);
        if (m.stateTicks == 1) {  // (still untouchable while its own blast goes)
            a.explode(7.0f);
            a.sound("entity.wither.spawn", 4.0f, 1.0f);
        }
        if (--m.stateTicks == 0) m.variant = 0;
        return;
    }
    m.variant = 0;
    if (m.age % 20 == 0) m.health = std::min(m.healthValue(), m.health + 1.0f);
    const bool hunting = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 40.0 * 40.0;
    m.target = hunting ? 1 : 0;
    const bool low = m.health <= m.healthValue() * 0.5f;
    // WitherBoss.customServerAiStep: the side heads look for a shot on their own clock (nextHeadUpdate: every 10 to 19 ticks), whether or not the
    // player is hunted. On Normal and Hard a head that has looked fifteen times (idleHeadUpdates) fires at a random point near the wither (10
    // blocks across, 5 up and down); one with a target fires at it while it is within 30 blocks and seen, and then waits 40 to 59 ticks.
    for (int i = 0; i < 2; ++i) {
        if (m.age < m.witherHeadNext[static_cast<std::size_t>(i)]) continue;
        m.witherHeadNext[static_cast<std::size_t>(i)] = m.age + 10 + a.randomInt(10);
        if (a.in.difficulty >= 2 && m.witherHeadIdle[static_cast<std::size_t>(i)]++ > 15) {
            const double xt = m.x - 10.0 + static_cast<double>(a.random()) * 20.0;
            const double yt = m.y - 5.0 + static_cast<double>(a.random()) * 10.0;
            const double zt = m.z - 10.0 + static_cast<double>(a.random()) * 20.0;
            witherSkull(a, m, i + 1, xt, yt, zt);
            m.witherHeadIdle[static_cast<std::size_t>(i)] = 0;
        }
        if (m.witherHeadTarget[static_cast<std::size_t>(i)]) {
            // (WitherBoss.canAttack, within 30 blocks of the player and seen: a shot at them, else the head lets the target go)
            if (hunting && a.distSq <= 900.0 && a.canSeePlayer()) {
                witherSkull(a, m, i + 1, a.in.player[0], a.in.player[1] + static_cast<double>(a.in.playerEyeY - a.in.player[1]) * 0.5, a.in.player[2]);
                m.witherHeadNext[static_cast<std::size_t>(i)] = m.age + 40 + a.randomInt(20);
                m.witherHeadIdle[static_cast<std::size_t>(i)] = 0;
            } else {
                m.witherHeadTarget[static_cast<std::size_t>(i)] = false;
            }
        } else if (hunting && std::abs(a.dx) <= 20.0 && std::abs(a.dy) <= 8.0 && std::abs(a.dz) <= 20.0) {
            // (the nearest living thing in the box of 20 by 8 by 20: the player is the only one the wither knows)
            m.witherHeadTarget[static_cast<std::size_t>(i)] = true;
        }
    }
    if (!hunting) {
        m.vy += 0.002;
        return;
    }
    a.turnBody(yawTowards(a.dx, a.dz), 20.0f);
    a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
    // WitherBoss.aiStep, with the player as its target: the height falls to 0.6 of the tick's, and it climbs to their height (to five above it
    // unless powered, which is low health) with a push of 0.3 when it is under that; then it steers towards them, pushed 0.3 a tick while more than
    // three blocks off (0.6 of its own speed is taken off each tick).
    m.vy *= 0.6;
    if (m.y < a.in.player[1] || (!low && m.y < a.in.player[1] + 5.0)) {
        const double climb = std::max(0.0, m.vy);
        m.vy = climb + 0.3 - climb * 0.6;
    }
    const double horizontal = std::sqrt(a.dx * a.dx + a.dz * a.dz);
    if (horizontal > 3.0) {
        m.vx += a.dx / horizontal * 0.3 - m.vx * 0.6;
        m.vz += a.dz / horizontal * 0.3 - m.vz * 0.6;
    }
    // (WitherBoss.aiStep's rule for the sides: the middle head, which RangedAttackGoal fires every 40 ticks from within 20 blocks, while it sees them)
    // (RangedAttackGoal.tick: its count runs every tick the target lives, and a shot waits for the player to be within 20 blocks and seen)
    if (--m.shootCooldown <= 0) {
        if (a.distSq <= 400.0 && a.canSeePlayer()) {
            m.shootCooldown = 40;
            witherSkull(a, m, 0, a.in.player[0], a.in.player[1] + static_cast<double>(a.in.playerEyeY - a.in.player[1]) * 0.5, a.in.player[2]);
        } else {
            m.shootCooldown = 0;
        }
    }
}

// Ravager and Zoglin: they charge and toss what they hit. A zoglin goes for any creature but its own kind and creepers (ZoglinAi); a ravager tramples
// leaves and crops in its way where mobs may (Ravager.aiStep).
void brute(MobActs& a) {
    Mob& m = a.m;
    const bool ravager = std::string_view(m.species->id) == "ravager";
    if (m.attackCooldown > 0) --m.attackCooldown;
    const double range = static_cast<double>(m.species->follow);
    bool hunting = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < range * range && (m.target != 0 || a.canSeePlayer());
    Mob* other = nullptr;
    if (!ravager) {
        other = nearestMob(a, 10.0, [](const Mob& o) {
            const std::string_view id = o.species->id;
            return id != "zoglin" && id != "creeper" && id != "end_crystal" && (o.species->traits & kMobSwims) == 0;
        });
        if (other != nullptr && hunting) {
            const double x = other->x - m.x, z = other->z - m.z;
            if (x * x + z * z >= a.distSq) other = nullptr;
        }
    }
    m.target = hunting && other == nullptr ? 1 : 0;
    const double reach = static_cast<double>(m.width) * 0.5 + 1.0;
    // Zoglin.ATTACK_INTERVAL 40, and a baby's 15 with an attack of 0.5 (Zoglin.ageBoundaryReached sets ATTACK_DAMAGE to BABY_ATTACK_DAMAGE).
    const float blow = !ravager && m.baby() ? 0.5f : m.species->attack;
    if (other != nullptr) {
        a.walkToEntity(other->x, other->y, other->z, 1.0f);
        const double x = other->x - m.x, z = other->z - m.z;
        if (x * x + z * z < reach * reach && std::abs(other->y - m.y) < 2.0 && m.attackCooldown <= 0) {
            m.attackCooldown = !ravager && m.baby() ? 15 : 40;
            const int id = other->id;
            a.mobs.hurt(id, blow, m.x, m.z, 1.0f, false);
            a.sound("entity.zoglin.attack", 1.0f, 1.0f);
        }
    } else if (hunting) {
        a.walkToEntity(a.in.player[0], a.in.player[1], a.in.player[2], 1.0f);
        a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
        if (a.distSq < reach * reach && m.attackCooldown <= 0) {
            m.attackCooldown = ravager ? 20 : m.baby() ? 15 : 40;
            a.hurtPlayer(blow, ravager ? 1.5f : 1.0f);
            a.sound(ravager ? "entity.ravager.attack" : "entity.zoglin.attack", 1.0f, 1.0f);
        }
    } else {
        a.wander();
    }
    if (ravager && a.in.mobGriefing && m.horizontalCollision) {
        const BlockRegistry& registry = blockRegistry();
        const int half = 1;
        const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
        for (int x = bx - half; x <= bx + half; ++x) {
            for (int z = bz - half; z <= bz + half; ++z) {
                for (int y = by; y <= by + 2; ++y) {
                    const std::string_view name = registry.type(a.level.block(x, y, z)).name;
                    if (name.ends_with("_leaves") || name == "wheat" || name == "carrots" || name == "potatoes" || name == "beetroots") a.setBlock(x, y, z, Block::Air);
                }
            }
        }
    }
}

// Camel: now and then it lies down for a while (CamelAi's RandomSitting) and gets up when it is hit. False while it stands, for the shared stroll.
bool camel(MobActs& a) {
    Mob& m = a.m;
    const bool wasSitting = m.stateTicks > 0;
    // Camel.actuallyHurt and Camel.tick: standUpInstantly, when it is hit or a sitting camel is in water. Nothing plays and there is no standing-up
    // pose: the pose time starts at 53 (resetLastPoseChangeTickToFullStand), and CamelAi.RandomSitting wants 400 ticks of pose time before a sit.
    const bool instant = m.hurtTime > 0 || (m.inWater && wasSitting);
    if (instant) {
        m.stateTicks = -347;
        m.animStart[kAnimCamelSit] = kAnimNotStarted;
        m.animStart[kAnimCamelSitPose] = kAnimNotStarted;
        m.animStart[kAnimCamelStandUp] = kAnimNotStarted;
    } else if (wasSitting && m.mount.ridden && m.mount.ahead > 0.0f && m.animStart[kAnimCamelSit] == kAnimNotStarted) {
        // Camel.travelRidden: a rider's forward key stands a camel that has finished sitting down (Camel.standUp: the stand sound, and a pose time
        // that must reach 400 again before the next sit)
        m.stateTicks = -400;
        a.sound("entity.camel.stand", 1.0f, 1.0f);
    }
    if (m.stateTicks > 0) {  // sitting
        --m.stateTicks;
        a.stop();
        a.lookAhead();
        if (m.stateTicks == 0) {
            m.stateTicks = -400;  // (standUp resets the pose time, and RandomSitting needs 400 ticks of it)
            a.sound("entity.camel.stand", 1.0f, 1.0f);
        }
    } else if (m.stateTicks < 0) {
        ++m.stateTicks;
    } else if (m.onGround && !m.inWater && !m.leashed && !m.mount.ridden && m.panic == 0 && a.randomInt(600) == 0) {
        // CamelAi.RandomSitting.checkExtraStartConditions: in no water, not leashed, with no rider, on the ground, with room to sit
        m.stateTicks = 600 + a.randomInt(600);
        m.animStart[kAnimCamelSit] = m.age;  // Camel.setupAnimationStates: the sit down starts
        a.sound("entity.camel.sit", 1.0f, 1.0f);
    }
    // Camel.setupAnimationStates: the sit down lasts 40 ticks (CAMEL_SIT), then the sitting pose holds (CAMEL_SIT_POSE); getting up
    // (CAMEL_STANDUP) lasts 52 ticks, and it starts when the camel stops sitting, whether it stood up or was hit (but not when it was
    // stood up at once: standUpInstantly has no pose change to show).
    if (wasSitting && m.stateTicks <= 0 && !instant) {
        m.animStart[kAnimCamelSit] = kAnimNotStarted;
        m.animStart[kAnimCamelSitPose] = kAnimNotStarted;
        m.animStart[kAnimCamelStandUp] = m.age;
    }
    if (m.stateTicks > 0 && m.animStart[kAnimCamelSit] != kAnimNotStarted && m.age - m.animStart[kAnimCamelSit] >= 40) {
        m.animStart[kAnimCamelSitPose] = m.animStart[kAnimCamelSit] + 40;
        m.animStart[kAnimCamelSit] = kAnimNotStarted;
    }
    if (m.animStart[kAnimCamelStandUp] != kAnimNotStarted && m.age - m.animStart[kAnimCamelStandUp] >= 52) m.animStart[kAnimCamelStandUp] = kAnimNotStarted;
    m.action = std::clamp(m.action + (m.stateTicks > 0 ? 0.05f : -0.05f), 0.0f, 1.0f);
    return m.stateTicks > 0;
}

// Rabbit.RaidGardenGoal (with mob griefing on): a rabbit whose carrot clock has run out (moreCarrotTicks 0) makes for the nearest fully grown carrot on
// farmland within sixteen blocks (and a block up or down), at a walk of 0.7, and eats it: a carrot at age 0 goes, any other drops back one age, and
// the clock is set to 40. The goal looks again ten ticks later. True while it walks there.
bool rabbitRaid(MobActs& a) {
    Mob& m = a.m;
    const BlockRegistry& registry = blockRegistry();
    if (m.rabbitRaidDelay > 0) --m.rabbitRaidDelay;
    if (!a.in.mobGriefing) return false;
    // (isValidTarget: the farmland, with a carrot above it at its maximum age, 7)
    const auto ripeAbove = [&](int x, int y, int z) {
        const Block above = a.level.block(x, y + 1, z);
        return registry.type(a.level.block(x, y, z)).name == "farmland" && registry.type(above).name == "carrots" && registry.get(above, "age") == "7";
    };
    if (m.rabbitCrop && !ripeAbove((*m.rabbitCrop)[0], (*m.rabbitCrop)[1], (*m.rabbitCrop)[2])) m.rabbitCrop.reset();  // (eaten, or not ripe any more)
    if (!m.rabbitCrop) {
        if (m.rabbitRaidDelay > 0 || m.moreCarrotTicks > 0) return false;  // (wantsMoreFood: the clock is over)
        // MoveToBlockGoal's search: the nearest crop in range; if there is none, the next look is in twenty ticks
        const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
        int bestDist = 0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -16; dx <= 16; ++dx) {
                for (int dz = -16; dz <= 16; ++dz) {
                    if (!ripeAbove(bx + dx, by + dy, bz + dz)) continue;
                    const int dist = dx * dx + dy * dy + dz * dz;
                    if (!m.rabbitCrop || dist < bestDist) {
                        m.rabbitCrop = std::array<int, 3>{bx + dx, by + dy, bz + dz};
                        bestDist = dist;
                    }
                }
            }
        }
        if (!m.rabbitCrop) {
            m.rabbitRaidDelay = 20;
            return false;
        }
    }
    const int cx = (*m.rabbitCrop)[0], cy = (*m.rabbitCrop)[1], cz = (*m.rabbitCrop)[2];
    const double tx = cx + 0.5, tz = cz + 0.5;
    if ((tx - m.x) * (tx - m.x) + (tz - m.z) * (tz - m.z) > 1.0) {  // (not there yet: it walks on at 0.7, and looks at the crop)
        a.lookAt(tx, cy + 1.0, tz);
        a.walkTo(tx, cy + 1.0, tz, 0.7f);
        return true;
    }
    // RaidGardenGoal.tick at the crop: the carrot goes at age 0, otherwise it drops back one age; the clock is 40 ticks
    const Block above = a.level.block(cx, cy + 1, cz);
    const int age = std::stoi(std::string(registry.get(above, "age")));
    if (age == 0) {
        a.setBlock(cx, cy + 1, cz, Block::Air);
        a.drop("carrot", 1);  // (the game drops it where the carrot was; here it comes out where the rabbit stands)
    } else {
        a.setBlock(cx, cy + 1, cz, registry.with(above, "age", std::to_string(age - 1)));
    }
    m.moreCarrotTicks = 40;
    m.rabbitCrop.reset();
    m.rabbitRaidDelay = 10;
    return false;
}

// Armadillo.ArmadilloState: IDLE, ROLLING (10 ticks), SCARED (for as long as the danger lasts) and UNROLLING (the last 30 ticks before it is gone).
enum : int { kArmadilloIdle, kArmadilloRolling, kArmadilloScared, kArmadilloUnrolling };

// ArmadilloState.shouldHideInShell: rolled up, only the ball shows (the rolling one only after five ticks, the unrolling one until 26).
bool armadilloHides(const Mob& m) {
    switch (m.armadilloState) {
        case kArmadilloRolling: return m.armadilloInState > 5;
        case kArmadilloScared: return true;
        case kArmadilloUnrolling: return m.armadilloInState < 26;
        default: return false;
    }
}

// Armadillo.canStayRolledUp: not panicking, not in water, not on a lead, not riding anything and nothing riding it.
bool armadilloCanStayRolledUp(const Mob& m) { return m.panic == 0 && !m.inWater && !m.leashed && m.vehicle == 0 && !m.mount.ridden; }

// Armadillo.switchToState, and Armadillo.setupAnimationStates: the keyed animation of the new state starts and the others stop. The peek of SCARED
// starts fast-forwarded by its 50 ticks, so the first one does not open the ball at once.
void armadilloSwitch(Mob& m, int state) {
    m.armadilloState = state;
    m.armadilloInState = 0;
    m.animStart[kAnimArmadilloRollUp] = state == kArmadilloRolling ? m.age : kAnimNotStarted;
    m.animStart[kAnimArmadilloRollOut] = state == kArmadilloUnrolling ? m.age : kAnimNotStarted;
    m.animStart[kAnimArmadilloPeek] = state == kArmadilloScared ? m.age - 50 : kAnimNotStarted;
}

// The undead (the undead tag: skeletons, zombies, wither, phantom) and the like that Armadillo.isScaredBy counts.
bool armadilloUndead(std::string_view id) {
    return id.find("zombie") != std::string_view::npos || id.find("skeleton") != std::string_view::npos || id == "stray" || id == "bogged" ||
           id == "parched" || id == "husk" || id == "drowned" || id == "wither" || id == "phantom";
}

// Armadillo.isScaredBy within the sensor's reach: an undead mob, or a sprinting player (not a spectator), in its box inflated by seven blocks across and
// two up and down (ARMADILLO_SCARE_DETECTED). Boxes are approximated from the feet and the sizes of the two.
bool armadilloThreatNear(MobActs& a) {
    const Mob& m = a.m;
    const double armadilloHalf = static_cast<double>(m.width) * 0.5;
    const auto inBox = [&](double x, double y, double z, double width, double height) {
        const double half = width * 0.5 + armadilloHalf + 7.0;  // (the armadillo's box inflated by 7 across, and the other's half width)
        return std::abs(x - m.x) < half && std::abs(z - m.z) < half && y < m.y + m.height + 2.0 && y + height > m.y - 2.0;
    };
    if (a.in.playerAlive && !a.in.playerSpectating && a.in.playerSprinting && inBox(a.in.player[0], a.in.player[1], a.in.player[2], a.in.playerWidth, a.in.playerHeight)) return true;
    for (const Mob& other : a.mobs.mobs()) {
        if (&other == &m || other.dead() || !armadilloUndead(other.species->id)) continue;
        if (inBox(other.x, other.y, other.z, other.width, other.height)) return true;
    }
    return false;
}

// Armadillo: rolls into a ball from a blow or from a danger near it (ArmadilloAi's ball-up), peeks out while the danger lasts, unrolls when it has
// gone, and sheds a scute now and then. False while it is about its ordinary business.
bool armadillo(MobActs& a) {
    Mob& m = a.m;
    // Armadillo.customServerAiStep: the scute is due after 5 to 10 minutes (pickNextScuteDropTime: 6000 + up to 6000 ticks), counted down every
    // tick, and it drops only when the armadillo is grown (shouldDropLoot). The countdown is picked the first time it is needed.
    if (m.scuteTime == 0) m.scuteTime = 6000 + a.randomInt(6000);
    if (--m.scuteTime <= 0 && !m.baby()) {
        a.drop("armadillo_scute", 1);
        a.sound("entity.armadillo.scute_drop", 1.0f, 1.0f);
        m.scuteTime = 6000 + a.randomInt(6000);
    }
    // The sensor: every five ticks (scanRate 5), a danger near it sets the 80 ticks of DANGER_DETECTED_RECENTLY; when it cannot stay rolled up the
    // sensor clears that memory instead (MobSensor.doTick's readyTest).
    if (m.armadilloDanger > 0) --m.armadilloDanger;
    if (--m.armadilloScan <= 0) {
        m.armadilloScan = 5;
        if (!armadilloCanStayRolledUp(m)) m.armadilloDanger = 0;
        else if (armadilloThreatNear(a)) m.armadilloDanger = 80;
    }
    // Armadillo.ARMADILLO_ROLLING_OUT (core) and ArmadilloPanic: it unrolls when the danger is gone, or it cannot stay rolled up.
    if (m.armadilloState != kArmadilloIdle && (m.armadilloDanger == 0 || !armadilloCanStayRolledUp(m))) {
        a.sound("entity.armadillo.unroll_finish", 1.0f, 1.0f);
        armadilloSwitch(m, kArmadilloIdle);
    }
    // ArmadilloAi.initScaredActivity: with danger about and not panicking, it rolls up (Armadillo.rollUp: a reset of love, the roll sound).
    if (m.armadilloState == kArmadilloIdle && m.armadilloDanger > 0 && armadilloCanStayRolledUp(m) && m.onGround) {
        m.love = 0;  // (Animal.resetLove)
        a.stop();
        a.sound("entity.armadillo.roll", 1.0f, 1.0f);
        armadilloSwitch(m, kArmadilloRolling);
    }
    // ArmadilloBallUp.tick while it runs: ROLLING turns SCARED after ten ticks; SCARED peeks every 150 to 450 ticks while the danger is around
    // (the danger counts as around when the sensor refreshed it in the last five ticks) and unrolls when it has under 30 ticks left; UNROLLING goes
    // back to SCARED when the danger is renewed.
    if (m.armadilloState != kArmadilloIdle && m.armadilloDanger > 0 && armadilloCanStayRolledUp(m)) {
        if (m.armadilloPeek > 0) --m.armadilloPeek;
        if (m.armadilloState == kArmadilloRolling && m.armadilloInState > 10) {
            armadilloSwitch(m, kArmadilloScared);
            if (m.onGround) a.sound("entity.armadillo.land", 1.0f, 1.0f);
        } else {
            const bool around = m.armadilloDanger > 75;
            if (around != m.armadilloDangerWas) m.armadilloPeek = 50 + 100 + a.randomInt(301);  // (pickNextPeekTimer: 50 + 100..400)
            m.armadilloDangerWas = around;
            if (m.armadilloState == kArmadilloScared) {
                if (m.armadilloPeek == 0 && m.onGround && around) {
                    m.animStart[kAnimArmadilloPeek] = m.age;  // (entity event 64: the peek restarts)
                    a.sound("entity.armadillo.peek", 1.0f, 1.0f);
                    m.armadilloPeek = 50 + 100 + a.randomInt(301);
                }
                if (m.armadilloDanger < 30) {
                    a.sound("entity.armadillo.unroll_start", 1.0f, 1.0f);
                    armadilloSwitch(m, kArmadilloUnrolling);
                }
            } else if (m.armadilloState == kArmadilloUnrolling && m.armadilloDanger > 30) {
                armadilloSwitch(m, kArmadilloScared);
            }
        }
    }
    if (m.armadilloState != kArmadilloIdle) ++m.armadilloInState;  // (Armadillo.tick: inStateTicks, counted for every state)
    m.action = armadilloHides(m) ? 1.0f : 0.0f;  // what the renderer shows: only the ball while it is hidden in its shell
    if (m.armadilloState == kArmadilloIdle) return false;
    a.stop();
    a.lookAhead();
    return true;
}

// Bat.customServerAiStep: it flies to a point a few blocks off (six across, two down, three up) and picks another when it gets there, or when
// the one it had is not air any more, or one in thirty ticks. Now and then (one tick in a hundred) it hangs from a solid block above it, and
// there it stays until a player comes within four blocks or the block above goes. The takeoff is the level event 1025's quiet sound.
// (isRedstoneConductor is approximated by mobBlocks, the solid test the mobs use.)
void bat(MobActs& a) {
    Mob& m = a.m;
    // Bat.setupAnimationStates: one of the two animations plays at a time, each from the tick it last started (startIfStopped)
    if (m.stateTicks != 0) {
        m.animStart[kAnimBatFly] = kAnimNotStarted;
        if (m.animStart[kAnimBatRest] == kAnimNotStarted) m.animStart[kAnimBatRest] = m.age;
    } else {
        m.animStart[kAnimBatRest] = kAnimNotStarted;
        if (m.animStart[kAnimBatFly] == kAnimNotStarted) m.animStart[kAnimBatFly] = m.age;
    }
    const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
    const bool ceiling = mobBlocks(a.level.block(bx, by + 1, bz));
    if (m.stateTicks != 0) {  // resting (Bat.FLAG_RESTING): it hangs with its top against the ceiling and does not move
        const bool near = a.in.playerAlive && !a.in.playerSpectating && a.distSq < 4.0 * 4.0;
        if (!ceiling || near) {
            m.stateTicks = 0;
            a.sound("entity.bat.takeoff", 0.05f, (a.random() - a.random()) * 0.2f + 1.0f);
            return;
        }
        m.vx = 0.0;
        m.vy = 0.0;
        m.vz = 0.0;
        m.y = std::floor(m.y) + 1.0 - static_cast<double>(m.height);
        return;
    }
    // Bat.targetPosition is a block: the one it had goes when it is no longer air, and a new one is picked when there is none, when one in thirty
    // ticks says so, or when the bat is within two of its centre.
    const auto targetAir = [&]() {
        return a.level.isLoaded(static_cast<int>(std::floor(m.flyTargetX)), static_cast<int>(std::floor(m.flyTargetZ))) &&
               blockRegistry().isAir(a.level.block(static_cast<int>(std::floor(m.flyTargetX)), static_cast<int>(std::floor(m.flyTargetY)),
                                                    static_cast<int>(std::floor(m.flyTargetZ))));
    };
    if (m.flyTimer == 0 || !targetAir() || a.randomInt(30) == 0 ||
        (m.flyTargetX - m.x) * (m.flyTargetX - m.x) + (m.flyTargetY - m.y) * (m.flyTargetY - m.y) + (m.flyTargetZ - m.z) * (m.flyTargetZ - m.z) < 4.0) {
        m.flyTimer = 1;  // (the target is set: 0 until the first one is picked)
        m.flyTargetX = std::floor(m.x + static_cast<double>(a.randomInt(7) - a.randomInt(7))) + 0.5;
        m.flyTargetY = std::floor(m.y + static_cast<double>(a.randomInt(6) - 2)) + 0.5;
        m.flyTargetZ = std::floor(m.z + static_cast<double>(a.randomInt(7) - a.randomInt(7))) + 0.5;
    }
    const double dx = m.flyTargetX - m.x, dy = m.flyTargetY - 0.4 - m.y, dz = m.flyTargetZ - m.z;
    const auto sign = [](double v) { return v > 0.0 ? 1.0 : (v < 0.0 ? -1.0 : 0.0); };
    m.vx += (sign(dx) * 0.5 - m.vx) * 0.1;
    m.vy += (sign(dy) * 0.7 - m.vy) * 0.1;
    m.vz += (sign(dz) * 0.5 - m.vz) * 0.1;
    a.turnBody(yawTowards(m.vx, m.vz), 180.0f);
    if (a.randomInt(100) == 0 && ceiling) m.stateTicks = 1;
}

// Parrot.aiStep and imitateNearbyMobs: one tick in 400, and then one time in two, a parrot copies the sound of a creature within twenty blocks
// (never another parrot's), which is what parrotMimicOf gives for its kind. A parrot with nothing near to copy says nothing.
void parrotImitate(MobActs& a) {
    Mob& m = a.m;
    if (a.randomInt(400) != 0 || a.randomInt(2) != 0) return;
    std::vector<const Mob*> near;
    for (const Mob& other : a.mobs.mobs()) {
        if (&other == &m || other.dead() || std::string_view(other.species->id) == "parrot") continue;
        if (std::abs(other.x - m.x) > 20.0 || std::abs(other.y - m.y) > 20.0 || std::abs(other.z - m.z) > 20.0) continue;
        near.push_back(&other);
    }
    if (near.empty()) return;
    const std::string event = parrotMimicOf(near[static_cast<std::size_t>(a.randomInt(static_cast<int>(near.size())))]->species->id);
    if (event.empty()) return;  // (a happy ghast's copy is EMPTY: nothing is heard)
    a.sound(event.c_str(), 0.7f, (a.random() - a.random()) * 0.2f + 1.0f);
}

// Sniffer.transitionTo and Sniffer.onSyncedDataUpdated: a change of state stops the five states' animations, and the new state's own starts from
// this tick (the dig, the sniff, the rise, the happy and the scent; searching and idling have none).
void setSnifferState(Mob& m, SnifferMind::State state) {
    SnifferMind& s = m.sniffer;
    s.state = state;
    s.stateAge = 0;
    for (const ModelAnim slot : {kAnimSnifferDig, kAnimSnifferSniff, kAnimSnifferRise, kAnimSnifferHappy, kAnimSnifferScent}) m.animStart[slot] = kAnimNotStarted;
    switch (state) {
        case SnifferMind::State::Digging: m.animStart[kAnimSnifferDig] = m.age; break;
        case SnifferMind::State::Rising: m.animStart[kAnimSnifferRise] = m.age; break;
        case SnifferMind::State::FeelingHappy: m.animStart[kAnimSnifferHappy] = m.age; break;
        case SnifferMind::State::Scenting: m.animStart[kAnimSnifferScent] = m.age; break;
        case SnifferMind::State::Sniffing: m.animStart[kAnimSnifferSniff] = m.age; break;
        default: break;  // Idling and Searching have no animation of their own
    }
}

// Sniffer.resetSniffing: the dig and its place are given up, and it is idle again (AnimalPanic and a dig that did not run its course).
void resetSniffing(Mob& m) {
    m.sniffer.digging = false;
    m.sniffer.hasTarget = false;
    setSnifferState(m, SnifferMind::State::Idling);
}

// Sniffer.canSniff: no food is tempting it, it is not panicking, in water, in love, riding or on a lead, and it stands on the ground.
bool snifferCanSniff(const MobActs& a) {
    const Mob& m = a.m;
    if (a.in.foods != nullptr && a.distSq <= 100.0) {  // (Sniffer.isTempted: TEMPTING_PLAYER, a player within ten blocks holding its food)
        for (const Item held : a.in.playerHolds) {
            if (held != Item::Air && a.in.foods->isFood("sniffer", held)) return false;
        }
    }
    return m.panic <= 0 && !m.inWater && m.love <= 0 && m.onGround && m.vehicle == 0 && !m.leashed;
}

// #minecraft:sniffer_diggable_block (the blocks a sniffer may dig up).
bool snifferDiggableGround(std::string_view ground) {
    return ground == "grass_block" || ground == "dirt" || ground == "podzol" || ground == "coarse_dirt" || ground == "moss_block" || ground == "mud";
}

// Entity.getBlockStateOn (the cell 0.500001 under the feet) and Entity.getInBlockState (the cell the eyes are in): where the particle emitters of the
// warden, the sniffer and the breeze take the block they throw bits of.
Block blockUnder(const MobActs& a) {
    const Mob& m = a.m;
    return a.level.block(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y - 0.500001)), static_cast<int>(std::floor(m.z)));
}
Block blockIn(const MobActs& a) {
    const Mob& m = a.m;
    return a.level.block(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.eyeY())), static_cast<int>(std::floor(m.z)));
}

// Sniffer.canDig: it may sniff, is not a baby, and the block under its head is one it digs, where it has not dug before. The head is 2.25 blocks
// ahead of it (Sniffer.getHeadPosition), and the block below that (getHeadBlock().below()) is the one.
bool snifferCanDig(const MobActs& a) {
    const Mob& m = a.m;
    if (m.baby() || !snifferCanSniff(a)) return false;
    const double yaw = static_cast<double>(m.yaw / kDegrees);
    const double headX = m.x - std::sin(yaw) * 2.25, headZ = m.z + std::cos(yaw) * 2.25;
    const int x = static_cast<int>(std::floor(headX)), y = static_cast<int>(std::floor(m.y + 0.2)) - 1, z = static_cast<int>(std::floor(headZ));
    const std::string_view ground = blockRegistry().type(a.level.block(x, y, z)).name;
    if (!snifferDiggableGround(ground)) return false;
    for (const std::array<int, 3>& explored : m.sniffer.explored) {
        if (explored[0] == x && explored[1] == y && explored[2] == z) return false;
    }
    return true;
}

// Sniffer.storeExploredPosition: the block it stands on goes first in its list, which keeps at most twenty of the older places (limit(20)).
void storeSnifferExplored(Mob& m) {
    std::vector<std::array<int, 3>>& explored = m.sniffer.explored;
    if (explored.size() > 20) explored.resize(20);
    explored.insert(explored.begin(), std::array<int, 3>{static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y - 0.2)), static_cast<int>(std::floor(m.z))});
}

// Sniffer.calculateDigPosition: five tries, LandRandomPos.getPos at 10, 12, 14, 16 and 18 blocks, each a random place in that square (a place
// on the ground, with air above it), and the first whose block below is one it digs and that it has not dug before. The walk to it is the
// Searching state. (Falcon takes the first ground it finds in that column, not the game's weighted pick, and does not test the path.)
std::optional<std::array<int, 3>> snifferDigSpot(MobActs& a) {
    const Mob& m = a.m;
    const int baseX = static_cast<int>(std::floor(m.x)), baseY = static_cast<int>(std::floor(m.y)), baseZ = static_cast<int>(std::floor(m.z));
    for (int idx = 0; idx < 5; ++idx) {
        const int range = 10 + 2 * idx;
        const int x = baseX + a.randomInt(2 * range + 1) - range;
        const int z = baseZ + a.randomInt(2 * range + 1) - range;
        for (int y = baseY + 3; y >= baseY - 3; --y) {  // the first air with ground under it, from three up
            if (!blockRegistry().isAir(a.level.block(x, y, z))) continue;
            if (!snifferDiggableGround(blockRegistry().type(a.level.block(x, y - 1, z)).name)) break;
            bool explored = false;  // (storeSnifferExplored keeps the ground block under the feet)
            for (const std::array<int, 3>& place : m.sniffer.explored) explored = explored || (place[0] == x && place[1] == y - 1 && place[2] == z);
            if (!explored) return std::array<int, 3>{x, y, z};
            break;
        }
    }
    return std::nullopt;
}

// Sniffer and SnifferAi (the DIG activity): it noses the ground now and then and digs for a seed. The dig lasts 160 to 180 ticks, the seed comes up
// 120 ticks in (Sniffer.onDiggingStart, dropSeed), and a dig that runs its course sends it up for 40 ticks (FinishedDigging: RISING), stores the place,
// and makes it happy. The cooldown of 9600 ticks starts then (Digging.stop). A dig that the conditions stop is given up at once. The search for the
// place is the Searching state (SnifferAi.Searching): a walk to the spot the sniff found (snifferDigSpot), then the dig there. The scent and sniff of SnifferAi's
// idle moves are here, and so is the happiness after a dig.
bool sniffer(MobActs& a) {
    Mob& m = a.m;
    SnifferMind& s = m.sniffer;
    if (s.cooldown > 0) --s.cooldown;  // SNIFF_COOLDOWN
    if (m.age == s.seedAt) {  // Sniffer.dropSeed: on its tick, whatever the dig has done since
        // (the gift table gameplay/sniffer_digging: torchflower seeds or a pitcher pod, one roll, from the block its head is in)
        const MobsHost& host = a.mobs.host();
        if (host.rollTable && host.dropItem) {
            for (const ItemStack& stack : host.rollTable("gameplay/sniffer_digging", mobLootOf(m, false, nullptr))) {
                host.dropItem(stack, std::floor(m.x), std::floor(m.eyeY()), std::floor(m.z));
            }
        }
        a.sound("entity.sniffer.drop_seed", 1.0f, 1.0f);
        s.seedAt = -1;
    }
    if (m.hurtTime > 0 || m.panic > 0) {  // AnimalPanic.start: resetSniffing
        resetSniffing(m);
        return false;
    }
    ++s.stateAge;
    // Sniffer.emitDiggingParticles (DIGGING, from 1.7 to 6 seconds into the dig, on the client's tick): 30 bits of the block under its head, thrown
    // from the middle of its cell, 0.65 below the top of it (the head block is where getHeadPosition, 2.25 ahead, puts the sniffer's y + 0.2).
    if (s.state == SnifferMind::State::Digging && s.stateAge * 50 > 1700 && s.stateAge * 50 < 6000 && a.mobs.host().blockParticle) {
        const double yaw = static_cast<double>(m.yaw / kDegrees);
        const int hx = static_cast<int>(std::floor(m.x - std::sin(yaw) * 2.25)), hy = static_cast<int>(std::floor(m.y + 0.2));
        const int hz = static_cast<int>(std::floor(m.z + std::cos(yaw) * 2.25));
        const Block below = a.level.block(hx, hy - 1, hz);
        for (int i = 0; i < 30; ++i) a.mobs.host().blockParticle(below, hx + 0.5, hy + 0.5 - 0.65, hz + 0.5, 0.0, 0.0, 0.0);
    }
    switch (s.state) {
        case SnifferMind::State::Digging:
            // Digging.canStillUse: the dig is on, the place can still be dug and it is not in love. Its own clock runs out after its length.
            if (!s.digging || !snifferCanDig(a) || m.love > 0) {
                resetSniffing(m);
                return false;
            }
            if (s.stateAge >= s.stateLength) {  // Digging.stop, timed out: the cooldown starts, and FinishedDigging rises it
                s.cooldown = 9600;
                setSnifferState(m, SnifferMind::State::Rising);
                a.sound("entity.sniffer.digging_stop", 1.0f, 1.0f);  // (transitionTo RISING)
            }
            a.stop();
            a.lookAhead();
            return true;
        case SnifferMind::State::Rising:
            // FinishedDigging: 40 ticks, then the place is explored, the dig is over, and the sniffer is happy.
            if (s.stateAge >= 40) {
                storeSnifferExplored(m);
                s.digging = false;
                s.happy = true;
                setSnifferState(m, SnifferMind::State::Idling);
            }
            a.stop();
            a.lookAhead();
            return true;
        case SnifferMind::State::FeelingHappy:
            // FeelingHappy(40, 100): it is happy for that long after a dig, then SNIFFER_HAPPY is erased (FeelingHappy.stop).
            if (s.stateAge >= s.stateLength) {
                s.happy = false;
                setSnifferState(m, SnifferMind::State::Idling);
                return false;
            }
            a.stop();
            return true;
        case SnifferMind::State::Scenting:
            // Scenting(40, 80): it sniffs the air where it stands, then goes back to idling.
            if (s.stateAge >= s.stateLength) {
                setSnifferState(m, SnifferMind::State::Idling);
                return false;
            }
            a.stop();
            a.lookAhead();
            return true;
        case SnifferMind::State::Searching: {
            // Searching (600 ticks): it walks to the place it smelled (WALK_TARGET at 1.25) and ends there, or when the time is up, or when it can no
            // longer sniff. Then it digs if it may dig where it stands (Searching.stop: SNIFFER_DIGGING), and otherwise it is idle.
            if (!snifferCanSniff(a)) {
                s.hasTarget = false;
                setSnifferState(m, SnifferMind::State::Idling);
                return false;
            }
            const bool arrived = s.hasTarget && static_cast<int>(std::floor(m.x)) == s.target[0] && static_cast<int>(std::floor(m.z)) == s.target[2];
            if (arrived || s.stateAge >= 600 || !s.hasTarget) {
                s.hasTarget = false;
                if (snifferCanDig(a)) {  // the dig: the same start as a place it stands on (Digging.start)
                    s.digging = true;
                    s.stateLength = 160 + a.randomInt(21);  // Digging(160, 180)
                    s.seedAt = m.age + 120;                 // Sniffer.onDiggingStart: DIGGING_DROP_SEED_OFFSET_TICKS
                    setSnifferState(m, SnifferMind::State::Digging);
                    a.stop();
                    a.lookAhead();
                    return true;
                }
                setSnifferState(m, SnifferMind::State::Idling);
                return false;
            }
            if (m.age % 20 == 0) a.sound("entity.sniffer.searching", 1.0f, 1.0f);  // (Sniffer.playSearchingSound: every 20 ticks)
            a.walkTo(s.target[0] + 0.5, s.target[1], s.target[2] + 0.5, 1.25f);
            return true;
        }
        case SnifferMind::State::Sniffing:
            // Sniffing(40, 80): it keeps its head up while it can sniff (canStillUse: canSniff), and ends when the time is up.
            if (s.stateAge >= s.stateLength || !snifferCanSniff(a)) {
                // Sniffing.stop: when the time ran out, the place to dig is found and it walks there (SNIFFER_SNIFFING_TARGET, WALK_TARGET).
                if (s.stateAge >= s.stateLength && snifferCanSniff(a)) {
                    if (const std::optional<std::array<int, 3>> spot = snifferDigSpot(a)) {
                        s.target = *spot;
                        s.hasTarget = true;
                        s.stateAge = 0;
                        setSnifferState(m, SnifferMind::State::Searching);
                        a.walkTo(s.target[0] + 0.5, s.target[1], s.target[2] + 0.5, 1.25f);
                        return true;
                    }
                }
                setSnifferState(m, SnifferMind::State::Idling);
                return false;
            }
            a.stop();
            a.lookAhead();
            return true;
        case SnifferMind::State::Idling:
            // FeelingHappy starts first once a dig has been finished (SNIFFER_HAPPY).
            if (s.happy) {
                s.stateLength = 40 + a.randomInt(61);
                setSnifferState(m, SnifferMind::State::FeelingHappy);
                a.sound("entity.sniffer.happy", 1.0f, 1.0f);
                a.stop();
                return true;
            }
            // SnifferAi's RunOne gives Scenting and Sniffing a weight of 1 each out of 8 (the walk, look, stroll and pause are the generic brain's).
            // Falcon's idle moves are not RunOne yet, so a sniff starts about once in 300 ticks while it may sniff, which is a guess at that rate.
            if (!m.baby() && s.cooldown <= 0 && snifferCanSniff(a) && a.randomInt(300) == 0) {
                s.stateLength = 40 + a.randomInt(41);
                if (a.randomInt(2) == 0) {
                    setSnifferState(m, SnifferMind::State::Scenting);
                    a.sound("entity.sniffer.scenting", 1.0f, m.baby() ? 1.3f : 1.0f);
                } else {
                    setSnifferState(m, SnifferMind::State::Sniffing);
                    a.sound("entity.sniffer.sniffing", 1.0f, 1.0f);
                }
                a.stop();
                return true;
            }
            return false;
        default:
            return false;
    }
}

// One item out of the allay's hand: AllayAi.throwItem removes one (removeItem(0, 1)), and GoAndGiveItemsToTarget sets the pickup cooldown to 60 after it.
static void allayThrowsOne(Mob& m) {
    if (--m.equipment[kMobHand].count <= 0) m.equipment[kMobHand] = ItemStack();
    m.shootCooldown = 60;
}

// Allay: flies to the items it is gathering (mob.cpp's pickUpItems finds them), brings them to the note block or the player it likes, and throws one
// item a tick while it is within three blocks of its target (AllayAi, GoAndGiveItemsToTarget.tick). The sound plays on every seventh game tick, nine
// times in ten (AllayAi.throwItem).
void allay(MobActs& a) {
    Mob& m = a.m;
    if (m.shootCooldown > 0) --m.shootCooldown;
    if (m.allayDuplicateCooldown > 0) --m.allayDuplicateCooldown;  // (Allay.updateDuplicationCooldown, each server tick)
    if (m.likedNoteblockCooldown > 0) --m.likedNoteblockCooldown;  // (CountDownCooldownTicks for LIKED_NOTEBLOCK_COOLDOWN_TICKS)
    if (m.age % 10 == 0) m.health = std::min(m.healthValue(), m.health + 1.0f);
    const bool holds = !m.equipment[kMobHand].isEmpty();
    const std::string held = holds ? m.equipment[kMobHand].type().name : std::string();
    // AllayAi.getItemDepositPosition: what it holds goes to the note block it likes while that is still a note block and the liking has not run out;
    // otherwise to the player it likes (getLikedPlayer: the one that gave it its items). A liking that no longer holds is forgotten.
    const bool noteBlock = holds && m.likedNoteblock && m.likedNoteblockCooldown > 0 &&
                           blockRegistry().type(a.level.block((*m.likedNoteblock)[0], (*m.likedNoteblock)[1], (*m.likedNoteblock)[2])).name == "note_block";
    if (holds && m.likedNoteblock && !noteBlock) m.likedNoteblock.reset();
    const bool toPlayer = holds && m.likedPlayer && a.distSq < 64.0 * 64.0;
    double tx = m.x, ty = m.y, tz = m.z;
    if (holds && m.flyTimer > 0) {
        --m.flyTimer;
        tx = m.flyTargetX;
        ty = m.flyTargetY;
        tz = m.flyTargetZ;
    } else if (noteBlock) {
        // The top of the note block (the deposit's BlockPosTracker is the block above the one liked); it gives within three blocks of it.
        const std::array<int, 3> nb = *m.likedNoteblock;
        tx = nb[0] + 0.5;
        ty = nb[1] + 1.0;
        tz = nb[2] + 0.5;
        const double dx = tx - m.x, dy = ty - m.y, dz = tz - m.z;
        if (dx * dx + dy * dy + dz * dz < 9.0) {
            a.depositOnBlock(held.c_str(), 1, nb[0], nb[1], nb[2], m.likedPlayer && a.distSq < 64.0 * 64.0);
            if (m.age % 7 == 0 && a.random() < 0.9f) a.sound("entity.allay.item_thrown", 1.0f, 1.0f);
            allayThrowsOne(m);
        }
    } else if (toPlayer) {
        tx = a.in.player[0];
        ty = a.in.player[1] + 1.2;
        tz = a.in.player[2];
        if (a.distSq < 9.0) {
            a.drop(held.c_str(), 1);
            if (m.age % 7 == 0 && a.random() < 0.9f) a.sound("entity.allay.item_thrown", 1.0f, 1.0f);
            allayThrowsOne(m);
        }
    } else {
        tx = m.x + std::sin(static_cast<double>(m.age) * 0.03) * 2.0;
        tz = m.z + std::cos(static_cast<double>(m.age) * 0.03) * 2.0;
        ty = m.y + std::sin(static_cast<double>(m.age) * 0.1) * 0.5;
    }
    const double x = tx - m.x, y = ty - m.y, z = tz - m.z;
    const double length = std::sqrt(x * x + y * y + z * z);
    if (length > 1.5 || (holds && m.flyTimer > 0 && length > 0.2)) {
        m.vx += x / length * 0.02;
        m.vy += y / length * 0.02;
        m.vz += z / length * 0.02;
        a.turnBody(yawTowards(x, z), 20.0f);
    }
    a.lookAhead();
}

// Breeze.setPose (and its client side, Breeze.onSyncedDataUpdated): a change of pose stops the idle, shoot, inhale and leap states, and the new
// pose's own state starts from this tick.
void setBreezePose(Mob& m, BreezeMind::Pose pose) {
    BreezeMind& b = m.breeze;
    if (b.pose == pose) return;
    b.pose = pose;
    b.poseAge = 0;
    for (const ModelAnim slot : {kAnimBreezeIdle, kAnimBreezeShoot, kAnimBreezeInhale, kAnimBreezeJump}) m.animStart[slot] = kAnimNotStarted;
    if (pose == BreezeMind::Pose::Shooting) m.animStart[kAnimBreezeShoot] = m.age;
    if (pose == BreezeMind::Pose::Inhaling) m.animStart[kAnimBreezeInhale] = m.age;
    if (pose == BreezeMind::Pose::LongJumping) m.animStart[kAnimBreezeJump] = m.age;
    // (the slide is not one of the states a pose change stops: it starts only if it is stopped, and it ends in Breeze.tick)
    if (pose == BreezeMind::Pose::Sliding && m.animStart[kAnimBreezeSlide] == kAnimNotStarted) m.animStart[kAnimBreezeSlide] = m.age;
}

// RandomSource.nextGaussian (a Box-Muller draw from the mob's own random).
double breezeGaussian(MobActs& a) {
    const double u1 = std::max(1.0e-12, static_cast<double>(a.random())), u2 = static_cast<double>(a.random());
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307 * u2);
}

// The point a breeze aims at behind its target (randomPointBehindTarget): four to eight blocks from the target, in the direction it faces, swung
// by a gaussian of 45 degrees. Returns the x and z of that point.
std::array<double, 2> breezeBehindTarget(MobActs& a) {
    const double viewYaw = static_cast<double>(a.in.playerYaw) + 180.0 + breezeGaussian(a) * 90.0 / 2.0;
    const double r = 4.0 + 4.0 * static_cast<double>(a.random());  // Mth.lerp(random, 4, 8)
    const double rad = viewYaw * 3.14159265358979 / 180.0;
    return {a.in.player[0] - std::sin(rad) * r, a.in.player[2] + std::cos(rad) * r};
}

// LongJumpUtil.calculateJumpVectorForAngle without its collision test (a breeze asks with checkCollision false): the launch that carries the
// mob to `target` at `angle` degrees, or nothing when that needs more than maxJumpVelocity. Gravity is the living entity's 0.08.
std::optional<std::array<double, 3>> breezeLaunch(const Mob& m, const std::array<double, 3>& target, double maxJumpVelocity, int angle) {
    // (the aim is half a block short of the target on the ground plane; a zero direction stays zero, as Vec3.normalize gives it)
    const double planarX = target[0] - m.x, planarZ = target[2] - m.z;
    const double planar = std::sqrt(planarX * planarX + planarZ * planarZ);
    const double unitX = planar < 1.0e-4 ? 0.0 : planarX / planar, unitZ = planar < 1.0e-4 ? 0.0 : planarZ / planar;
    const double dx = target[0] - unitX * 0.5 - m.x, dy = target[1] - m.y, dz = target[2] - unitZ * 0.5 - m.z;
    const double angrad = static_cast<double>(angle) * 3.14159265358979 / 180.0;
    const double cosA = std::cos(angrad), sinA = std::sin(angrad);
    const double xzAng = std::atan2(dz, dx);
    const double r2 = dx * dx + dz * dz;
    const double r = std::sqrt(r2);
    const double g = 0.08;
    const double v0sqr = r2 * g / (r * std::sin(2.0 * angrad) - 2.0 * dy * cosA * cosA);
    if (!(v0sqr >= 0.0)) return std::nullopt;  // (no real launch at this angle: v0sqr < 0)
    const double v0 = std::sqrt(v0sqr);
    if (v0 > maxJumpVelocity) return std::nullopt;
    const double v0r = v0 * cosA, v0y = v0 * sinA;
    return std::array<double, 3>{v0r * std::cos(xzAng) * 0.95, v0y * 0.95, v0r * std::sin(xzAng) * 0.95};
}

// LongJump.canRun with randomPointBehindTarget and snapToSurface: the block a leap lands on, 4 to 8 blocks behind the player (from its facing,
// swung by a gaussian of 45 degrees), on the surface found within ten blocks of that point (first down, then up). Nothing when the breeze is too
// close, has something within four blocks above it, or finds no surface. Not checked: the danger of the block it lands on and the line of sight.
std::optional<std::array<double, 3>> breezeLeapTarget(MobActs& a) {
    const Mob& m = a.m;
    if (a.distSq <= 16.0) return std::nullopt;  // LongJump.tooCloseForJump: distance - 4 <= 0
    const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
    if (blockRegistry().type(a.level.block(bx, by, bz)).name == "honey_block") return std::nullopt;
    for (int i = 1; i <= 4; ++i) {  // canJumpFromCurrentPosition: only air or water over it
        const Block above = a.level.block(bx, by + i, bz);
        if (!blockRegistry().isAir(above) && blockRegistry().type(above).name != "water") return std::nullopt;
    }
    const std::array<double, 2> behind = breezeBehindTarget(a);
    const int x = static_cast<int>(std::floor(behind[0])), z = static_cast<int>(std::floor(behind[1]));
    const int base = static_cast<int>(std::floor(a.in.player[1]));
    std::optional<int> surface;
    for (int y = base - 1; y >= base - 10 && !surface; --y) {  // the ray down: the top of the first block is a point in block y + 1
        if (!blockRegistry().isAir(a.level.block(x, y, z))) surface = y + 2;
    }
    for (int y = base; y <= base + 10 && !surface; ++y) {  // the ray up: its first block, and the block above it
        if (!blockRegistry().isAir(a.level.block(x, y, z))) surface = y + 1;
    }
    if (!surface) return std::nullopt;
    return std::array<double, 3>{x + 0.5, static_cast<double>(*surface), z + 0.5};
}

// LongJump.start: the breeze draws breath for its leap at the block it chose (startBreezeLeap is the whole of that behaviour's start).
bool startBreezeLeap(MobActs& a, Mob& m, BreezeMind& b) {
    const std::optional<std::array<double, 3>> target = breezeLeapTarget(a);
    if (!target) return false;
    b.jumpTarget = *target;
    setBreezePose(m, BreezeMind::Pose::Inhaling);
    a.sound("entity.breeze.charge", 1.0f, 1.0f);
    a.lookAt((*target)[0], (*target)[1], (*target)[2]);
    return true;
}

// Slide.start and SlideToTargetSink.start: the block it slides to is picked half the time behind the player (randomPointBehindTarget) and half the
// time in the middle circle, between four and eight blocks short of the player along the line to it (randomPointInMiddleCircle). Inside the inner
// ring of the player the game first tries a point away from it (DefaultRandomPos.getPosAway, not ported), so both choices are made the same way
// there. The slide starts with its sound, walks there at 0.6 of its speed, and lasts 20 to 40 ticks (MoveToTargetSink) at most.
void startBreezeSlide(MobActs& a, Mob& m, BreezeMind& b) {
    std::array<double, 3> point{};
    if (a.random() < 0.5f) {  // (RandomSource.nextBoolean)
        const std::array<double, 2> behind = breezeBehindTarget(a);
        point = {behind[0], a.in.player[1], behind[1]};
    } else {
        const double length = std::sqrt(a.dx * a.dx + a.dy * a.dy + a.dz * a.dz);
        const double distance = length - (8.0 - 4.0 * static_cast<double>(a.random()));  // Mth.lerp(random, 8, 4)
        const double k = length < 1.0e-4 ? 0.0 : distance / length;  // (Vec3.normalize of a zero direction is zero)
        point = {m.x + a.dx * k, m.y + a.dy * k, m.z + a.dz * k};
    }
    b.slideTarget = {std::floor(point[0]) + 0.5, std::floor(point[1]), std::floor(point[2]) + 0.5};  // (WalkTarget on the block it is in)
    b.slideLimit = 20 + a.randomInt(21);  // MoveToTargetSink(20, 40)
    setBreezePose(m, BreezeMind::Pose::Sliding);
    a.sound("entity.breeze.slide", 1.0f, 1.0f);  // SlideToTargetSink.start: BREEZE_SLIDE
    a.walkTo(b.slideTarget[0], b.slideTarget[1], b.slideTarget[2], 0.6f);
}

// Breeze: never stays put - long leaps round the player (LongJump), and a wind charge between them (Shoot).
void breeze(MobActs& a) {
    Mob& m = a.m;
    BreezeMind& b = m.breeze;
    // Breeze.tick's particles, by the pose it is in: standing, shooting and inhaling reset the leap's trail and put one bit of the ground under its
    // middle (emitGroundParticles(1)), sliding puts twenty, and a leap puts three bits at its next spot for the first five ticks of the jump.
    // The ground is the block it is in if that is not air, else the one it stands on (emitGroundParticles and emitJumpTrailParticles).
    if (a.mobs.host().blockParticle) {
        const BlockRegistry& registry = blockRegistry();
        const Block inside = blockIn(a);
        const Block ground = registry.isAir(inside) ? blockUnder(a) : inside;
        const MobsHost& host = a.mobs.host();
        if (b.pose == BreezeMind::Pose::Standing || b.pose == BreezeMind::Pose::Shooting || b.pose == BreezeMind::Pose::Inhaling) {
            b.jumpTrailTicks = 0;
            if (m.vehicle == 0) host.blockParticle(ground, m.x, m.y, m.z, 0.0, 0.0, 0.0);
        } else if (b.pose == BreezeMind::Pose::Sliding) {
            if (m.vehicle == 0) {
                for (int i = 0; i < 20; ++i) host.blockParticle(ground, m.x, m.y, m.z, 0.0, 0.0, 0.0);
            }
        } else if (b.pose == BreezeMind::Pose::LongJumping && ++b.jumpTrailTicks <= 5) {
            for (int i = 0; i < 3; ++i) host.blockParticle(ground, m.x + m.vx, m.y + m.vy + 0.1, m.z + m.vz, 0.0, 0.0, 0.0);
        }
    }
    // Breeze.tick: the idle runs from the first tick on
    if (m.animStart[kAnimBreezeIdle] == kAnimNotStarted) m.animStart[kAnimBreezeIdle] = m.age;
    if (b.shootCooldown > 0) --b.shootCooldown;
    if (b.shootMemory > 0) --b.shootMemory;
    if (b.jumpCooldown > 0) --b.jumpCooldown;
    ++b.poseAge;
    // Breeze.tick: a slide the pose has left plays its slide back (slideBack.start restarts it), and the slide state stops
    if (b.pose != BreezeMind::Pose::Sliding && m.animStart[kAnimBreezeSlide] != kAnimNotStarted) {
        m.animStart[kAnimBreezeSlideBack] = m.age;
        m.animStart[kAnimBreezeSlide] = kAnimNotStarted;
    }
    // Breeze.tick: the whirl is drawn from one to eighty ticks, and when the count comes to nothing it plays (playWhirlSound: the pitch is 0.7 to 1.1,
    // the volume 0.8 to 1.0, both drawn from the breeze's random, the pitch first).
    b.whirlTicks = b.whirlTicks == 0 ? 1 + a.randomInt(80) : b.whirlTicks - 1;
    if (b.whirlTicks == 0) {
        const float pitch = 0.7f + 0.4f * a.random();
        const float volume = 0.8f + 0.2f * a.random();
        a.sound("entity.breeze.whirl", volume, pitch);
    }
    const double range = static_cast<double>(m.species->follow);
    const bool hunting = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < range * range && (m.target != 0 || a.canSeePlayer());
    m.target = hunting ? 1 : 0;
    if (!hunting) {
        if (b.pose == BreezeMind::Pose::Shooting) {  // Shoot.stop: the shot is over, and the next one waits for the cooldown
            b.shootCooldown = 10;
            b.shootMemory = 0;
        }
        setBreezePose(m, BreezeMind::Pose::Standing);  // (LongJump.stop: a leap in its inhale is given up)
        a.wander();
        return;
    }
    a.turnBody(yawTowards(a.dx, a.dz), 30.0f);
    a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
    if (b.pose == BreezeMind::Pose::Inhaling) {
        // LongJump.tick: the inhale lasts 10 ticks (INHALING_DURATION_TICKS); then it leaps at the first of the angles, shuffled, that reaches the
        // target. maxJumpVelocity is 0.058333334 times the follow range (24): 1.4.
        if (b.poseAge >= 10) {
            std::array<int, 5> angles{40, 55, 60, 75, 80};
            for (int i = 4; i > 0; --i) std::swap(angles[static_cast<std::size_t>(i)], angles[static_cast<std::size_t>(a.randomInt(i + 1))]);
            std::optional<std::array<double, 3>> launch;
            for (const int angle : angles) {
                if ((launch = breezeLaunch(m, b.jumpTarget, 0.058333334 * 24.0, angle))) break;
            }
            if (!launch) {
                setBreezePose(m, BreezeMind::Pose::Standing);  // (no launch reaches it: STANDING again, the leap is not taken)
            } else {
                a.sound("entity.breeze.jump", 1.0f, 1.0f);
                setBreezePose(m, BreezeMind::Pose::LongJumping);
                m.vx = (*launch)[0];
                m.vy = (*launch)[1];
                m.vz = (*launch)[2];
            }
        }
    } else if (b.pose == BreezeMind::Pose::LongJumping) {
        // LongJump.isFinishedJumping: it lands on the ground (the tick after the leap, at the earliest), and the cooldown is 2 when it was hurt
        if (m.onGround && b.poseAge >= 1) {
            a.sound("entity.breeze.land", 1.0f, 1.0f);
            setBreezePose(m, BreezeMind::Pose::Standing);
            b.jumpCooldown = m.hurtTime > 0 ? 2 : 10;
            b.shootMemory = 100;  // BREEZE_SHOOT for 100 ticks after a leap
        }
    } else if (b.pose == BreezeMind::Pose::Standing) {
        // BreezeAi's FIGHT activity, in its priority: Shoot (it may shoot, is off cooldown and the player is within sixteen blocks: distanceToSqr below
        // 256), LongJump (it may not shoot, is off its leap cooldown and stands on the ground), ShootWhenStuck (in water it may shoot), and Slide
        // (on the ground, the same memories as the leap, when no leap is found).
        const bool mayLeap = b.shootMemory <= 0 && b.jumpCooldown <= 0 && m.onGround;
        if (b.shootCooldown <= 0 && b.shootMemory > 0 && a.distSq < 256.0) {
            setBreezePose(m, BreezeMind::Pose::Shooting);
            a.sound("entity.breeze.inhale", 1.0f, 1.0f);  // (Shoot.start)
        } else if (mayLeap && startBreezeLeap(a, m, b)) {
            // (the leap's inhale has started)
        } else if (m.inWater && b.shootMemory <= 0) {
            b.shootMemory = 60;  // ShootWhenStuck.start: BREEZE_SHOOT for 60 ticks
        } else if (mayLeap) {
            startBreezeSlide(a, m, b);  // Slide.start
        }
    } else if (b.pose == BreezeMind::Pose::Sliding) {
        // SlideToTargetSink: it walks to its block, and stops there, or when its 20 to 40 ticks are up. Then it stands, and may shoot for 60 ticks
        // while it still has a target (SlideToTargetSink.stop).
        const double toX = b.slideTarget[0] - m.x, toZ = b.slideTarget[2] - m.z;
        if (b.poseAge > b.slideLimit || toX * toX + toZ * toZ < 1.0) {
            setBreezePose(m, BreezeMind::Pose::Standing);
            if (hunting) b.shootMemory = 60;
        }
    } else if (b.pose == BreezeMind::Pose::Shooting) {
        // Shoot.tick: the charge is 15 ticks (SHOOT_INITIAL_DELAY_TICKS); then the wind charge goes off at the player's eyes (firing height:
        // Breeze.getFiringYPosition, target at 0.3 of its height), and the recovery of 4 ticks ends the shot after 20 ticks.
        if (b.poseAge == 15) {
            const double y = m.y + static_cast<double>(m.height) / 2.0 + 0.3;
            const double tx = a.dx, ty = a.in.player[1] + 0.3 * static_cast<double>(a.in.playerHeight) - y, tz = a.dz;
            const double length = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
            // Shoot.tick: the charge is sent with an uncertainty of 5 - 4 * difficulty (Projectile.shoot: the direction is scattered by a triangle of
            // 0.0172275 times that), at a speed of 0.7 (PROJECTILE_MOVEMENT_SCALE).
            const double spread = 0.0172275 * static_cast<double>(5 - 4 * a.in.difficulty);
            const auto scatter = [&a, spread] { return (static_cast<double>(a.random()) - static_cast<double>(a.random())) * spread; };
            const double sx = tx / length + scatter(), sy = ty / length + scatter(), sz = tz / length + scatter();
            a.mobs.shoot(Projectile::Kind::WindCharge, m.x, y, m.z, sx * 0.7, sy * 0.7, sz * 0.7, 1.0f, m.id);
            a.sound("entity.breeze.shoot", 1.5f, 1.0f);
        }
        if (b.poseAge >= 20 || b.shootMemory <= 0) {  // Shoot.stop
            b.shootCooldown = 10;
            b.shootMemory = 0;
            setBreezePose(m, BreezeMind::Pose::Standing);
        }
    }
}

// PhantomCircleAroundAnchorGoal.selectNext: the target point is on the circle round the anchor, 15 degrees further on, at its radius and at the
// circle's height (the anchor's lower corner, four below plus the height).
void phantomSelectNext(Mob& m) {
    constexpr float kStep = 15.0f * (3.14159265f / 180.0f);
    m.circleAngle += m.circleClockwise * kStep;
    m.flyTargetX = m.phantomAnchor[0] + static_cast<double>(m.circleDistance * std::cos(m.circleAngle));
    m.flyTargetY = m.phantomAnchor[1] + static_cast<double>(-4.0f + m.circleHeight);
    m.flyTargetZ = m.phantomAnchor[2] + static_cast<double>(m.circleDistance * std::sin(m.circleAngle));
}

// PhantomCircleAroundAnchorGoal.start: a new circle five to fifteen blocks out, at a height of minus four to plus five (-4 + 9 random), turning
// either way.
void phantomCircleStart(MobActs& a, Mob& m) {
    m.circleDistance = 5.0f + a.random() * 10.0f;
    m.circleHeight = -4.0f + a.random() * 9.0f;
    m.circleClockwise = a.randomInt(2) == 0 ? 1.0f : -1.0f;  // (Random.nextBoolean)
    phantomSelectNext(m);
}

// PhantomCircleAroundAnchorGoal.tick: the height is redrawn one tick in 350, the radius grows a block one tick in 250 (and past fifteen it starts
// again at five, turning back), the angle is redrawn one tick in 450, and the target is reached or an obstacle met by picking the next point.
void phantomCircleTick(MobActs& a, Mob& m) {
    if (a.randomInt(350) == 0) m.circleHeight = -4.0f + a.random() * 9.0f;
    if (a.randomInt(250) == 0) {
        m.circleDistance += 1.0f;
        if (m.circleDistance > 15.0f) {
            m.circleDistance = 5.0f;
            m.circleClockwise = -m.circleClockwise;
        }
    }
    if (a.randomInt(450) == 0) {
        m.circleAngle = a.random() * 2.0f * 3.14159265f;
        phantomSelectNext(m);
    }
    // PhantomMoveTargetGoal.touchingTarget: within two blocks of the target point (distanceToSqr below 4)
    const double tx = m.flyTargetX - m.x, ty = m.flyTargetY - m.y, tz = m.flyTargetZ - m.z;
    if (tx * tx + ty * ty + tz * tz < 4.0) phantomSelectNext(m);
    const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
    if (m.flyTargetY < m.y && a.level.block(bx, by - 1, bz) != Block::Air) {  // (the block below is not empty: it must climb)
        m.circleHeight = std::max(1.0f, m.circleHeight);
        phantomSelectNext(m);
    }
    if (m.flyTargetY > m.y && a.level.block(bx, by + 1, bz) != Block::Air) {  // (the block above is not empty: it must drop)
        m.circleHeight = std::min(-1.0f, m.circleHeight);
        phantomSelectNext(m);
    }
}

// Phantom: it circles high over its anchor (PhantomCircleAroundAnchorGoal) and now and then swoops down to bite (PhantomSweepAttackGoal); a blow
// sends it back up. stateTicks counts down to the next swoop, variant is set while it is on its way down.
void phantom(MobActs& a) {
    Mob& m = a.m;
    const bool hunting = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 64.0 * 64.0;
    m.target = hunting ? 1 : 0;
    if (!hunting) m.variant = 0;
    else if (m.variant == 0 && --m.stateTicks <= 0) {
        m.variant = 1;
        m.circling = false;  // (the circle goal stops while it swoops)
        a.sound("entity.phantom.swoop", 10.0f, 1.0f);
    }
    double tx = 0.0, ty = 0.0, tz = 0.0;
    if (m.variant == 1) {
        tx = a.in.player[0];
        ty = a.in.player[1] + 0.5;
        tz = a.in.player[2];
        const double x = tx - m.x, y = ty - m.y, z = tz - m.z;
        const bool met = x * x + y * y + z * z < 2.0;
        if (met) {
            a.hurtPlayer(6.0f, 0.4f);  // (Phantom.updatePhantomSizeInfo: 6 and a point a size)
            a.sound("entity.phantom.bite", 0.3f, 1.0f);
        }
        if (met || m.hurtTime > 0 || m.horizontalCollision) {
            m.variant = 0;
            m.stateTicks = (8 + a.randomInt(4)) * 20;  // Phantom.PhantomSweepAttackGoal: the next swoop comes in 8 to 11 seconds (nextSweepTick)
        }
    } else {
        // The circle goal runs whenever it is not swooping: it starts afresh (PhantomCircleAroundAnchorGoal.start) and then steers on its target point.
        if (!m.circling) {
            phantomCircleStart(a, m);
            m.circling = true;
        }
        phantomCircleTick(a, m);
        tx = m.flyTargetX;
        ty = m.flyTargetY;
        tz = m.flyTargetZ;
    }
    const double x = tx - m.x, y = ty - m.y, z = tz - m.z;
    const double length = std::max(1.0e-6, std::sqrt(x * x + y * y + z * z));
    const double accel = m.variant == 1 ? 0.06 : 0.03;
    m.vx += x / length * accel;
    m.vy += y / length * accel;
    m.vz += z / length * accel;
    a.turnBody(yawTowards(m.vx, m.vz), 20.0f);
    a.lookAhead();
}

// Bee: it drifts about in the air, and once angered flies at the player and stings once, poisoning them (Bee.doHurtTarget); having lost its sting it
// dies within the minute.
void bee(MobActs& a) {
    Mob& m = a.m;
    if (m.stateTicks > 0) {  // stung: stateTicks is Bee.timeSinceSting + 1
        // Bee.aiStep: every 5 ticks after a sting the bee may die, with odds 1 in (1200 - timeSinceSting), so most die well before the 1200th tick.
        const int since = m.stateTicks++;
        if (since % 5 == 0 && a.randomInt(std::clamp(1200 - since, 1, 1200)) == 0) a.mobs.hurt(m.id, 1000.0f, m.x, m.z, 0.0f, false, true);
        m.angry = 0;
    }
    if (m.angry > 0) --m.angry;
    double tx = m.flyTargetX, ty = m.flyTargetY, tz = m.flyTargetZ;
    const bool hunting = m.angry > 0 && a.in.playerTargetable && a.in.difficulty > 0;
    m.target = hunting ? 1 : 0;
    if (hunting) {
        tx = a.in.player[0];
        ty = a.in.player[1] + 1.0;
        tz = a.in.player[2];
        if (a.distSq < 2.0) {
            const bool blocked = a.shielded();
            a.hurtPlayer(m.species->attack, 0.2f);
            if (!blocked && a.in.difficulty >= 2) a.effectPlayer("poison", a.in.difficulty >= 3 ? 360 : 200, 0);
            a.sound("entity.bee.sting", 1.0f, 1.0f);
            m.stateTicks = 1;  // Bee.setHasStung: timeSinceSting starts at 0
            m.angry = 0;
        }
    } else if (--m.flyTimer <= 0) {
        m.flyTimer = 40 + a.randomInt(60);
        m.flyTargetX = m.x + a.randomInt(11) - 5;
        m.flyTargetY = m.y + a.randomInt(5) - 2;
        m.flyTargetZ = m.z + a.randomInt(11) - 5;
        tx = m.flyTargetX, ty = m.flyTargetY, tz = m.flyTargetZ;
    }
    const double x = tx - m.x, y = ty - m.y, z = tz - m.z;
    const double length = std::sqrt(x * x + y * y + z * z);
    if (length > 0.3) {
        const double accel = hunting ? 0.04 : 0.015;
        m.vx += x / length * accel;
        m.vy += y / length * accel;
        m.vz += z / length * accel;
        a.turnBody(yawTowards(x, z), 20.0f);
    }
    a.lookAhead();
}

// LongJumpToRandomPos and LongJumpMidJump: with its cooldown run out, on the ground and dry, the mob picks a block within `width` across and `height`
// up (the candidates weighted by their squared distance, WeightedRandom), not straight under it, that it cannot walk to (PathNavigation.createPath)
// and that a leap at 65, 70, 75 or 80 degrees reaches (LongJumpUtil). It stands for 40 ticks, leaps, and lands; the cooldown then runs again for
// minCooldown to maxCooldown ticks, or half of that when it found no leap. True while the leap is on, which is when the mob's own goals stand aside.
// Falcon tries the candidates in one go where the game tries one a tick, and makes no collision test of the leap's arc (breezeLaunch has none).
// preferredTag (a frog's #minecraft:frog_prefer_jump_to): LongJumpToPreferredBlock. Half the leaps (preferredBlocksChance 0.5, drawn at the start)
// want a block with that tag under the landing cell, or on it; those cells are tried first, in weighted order, and the rest wait behind them.
// A landing on that tag is accepted even without the solid floor the default check asks for (FrogAi.isAcceptableLandingSpot), but never in a fluid.
bool longJump(MobActs& a, const char* jumpSound, const char* landSound, int minCooldown, int maxCooldown, int height, int width, const char* preferredTag) {
    Mob& m = a.m;
    const auto cooldownSpan = [&] { return minCooldown + a.randomInt(maxCooldown - minCooldown + 1); };
    if (m.longJumping) {
        if (!m.onGround) return true;
        // LongJumpMidJump.stop: the landing takes nine tenths of the sideways speed, plays its sound, and starts the cooldown.
        m.vx *= 0.1;
        m.vz *= 0.1;
        a.sound(landSound, 2.0f, 1.0f);
        m.longJumping = false;
        m.longJumpCooldown = cooldownSpan();
        return false;
    }
    if (m.longJumpPrepare >= 0) {
        // LongJumpToRandomPos.canStillUse: it must still stand where it chose, on the ground and dry, else the cooldown is halved.
        if (!m.onGround || m.inWater || std::abs(m.x - m.longJumpStart[0]) > 1.0e-6 || std::abs(m.z - m.longJumpStart[2]) > 1.0e-6) {
            m.longJumpPrepare = -1;
            m.longJumpCooldown = cooldownSpan() / 2;
            return false;
        }
        a.stop();
        if (++m.longJumpPrepare >= 40) {  // LongJumpToRandomPos.tick: PREPARE_JUMP_DURATION, then the velocity is set and the mid-jump memory starts
            m.vx = m.longJumpVector[0];
            m.vy = m.longJumpVector[1];
            m.vz = m.longJumpVector[2];
            m.longJumpPrepare = -1;
            m.longJumping = true;
            a.sound(jumpSound, 1.0f, 1.0f);
        }
        return true;
    }
    if (m.longJumpCooldown < 0) m.longJumpCooldown = cooldownSpan();  // (initMemories: the cooldown is rolled when the brain is made)
    if (m.longJumpCooldown > 0) {  // CountDownCooldownTicks
        --m.longJumpCooldown;
        return false;
    }
    // LongJumpToRandomPos.checkExtraStartConditions: on the ground, not in water, and not on honey (which holds it there).
    const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
    if (!m.onGround || m.inWater || blockRegistry().type(a.level.block(bx, by, bz)).name == "honey_block") {
        m.longJumpCooldown = cooldownSpan() / 2;
        return false;
    }
    struct Candidate {
        std::array<int, 3> at;
        int weight;  // the ceiling of the squared distance (Mth.ceil of BlockPos.distSqr, a whole number already)
    };
    std::vector<Candidate> candidates;
    for (int dx = -width; dx <= width; ++dx) {
        for (int dy = -height; dy <= height; ++dy) {
            for (int dz = -width; dz <= width; ++dz) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                candidates.push_back({{bx + dx, by + dy, bz + dz}, dx * dx + dy * dy + dz * dz});
            }
        }
    }
    // JUMP_STRENGTH of a mob (0.42) times LongJumpToRandomPos's multiplier (3.5714288, the jump velocity reached by 2 to 4 blocks)
    const double maxJumpVelocity = 0.42 * 3.5714288;
    // LongJumpToPreferredBlock.start: the draw that picks the kind of leap (nextFloat below 0.5)
    const bool wantPreferred = preferredTag != nullptr && a.random() < 0.5f;
    const auto isPreferred = [&](const std::array<int, 3>& at) {
        return a.in.tags != nullptr && a.in.tags->contains(preferredTag, static_cast<std::size_t>(blockRegistry().state(a.level.block(at[0], at[1] - 1, at[2])).block));
    };
    // The weighted draw of LongJumpToRandomPos.getJumpCandidate (WeightedRandom.getRandomItem), which takes the candidate out of the list.
    const auto draw = [&]() {
        int total = 0;
        for (const Candidate& c : candidates) total += c.weight;
        int pick = static_cast<int>(a.random() * static_cast<float>(total));
        std::size_t index = 0;
        for (; index + 1 < candidates.size(); ++index) {
            if (pick < candidates[index].weight) break;
            pick -= candidates[index].weight;
        }
        const Candidate cell = candidates[index];
        candidates[index] = candidates.back();
        candidates.pop_back();
        return cell;
    };
    std::vector<Candidate> deferred;  // LongJumpToPreferredBlock.notPrefferedJumpCandidates: the cells without the tag, in the order drawn
    std::optional<std::array<double, 3>> chosen;
    while (!candidates.empty() && !chosen) {
        // LongJumpToPreferredBlock.getJumpCandidate: draw until one has the tag; when none does, the first of the rest is given alone, and
        // pickCandidate then stops (the list is empty).
        std::optional<Candidate> next;
        if (wantPreferred) {
            while (!candidates.empty() && !next) {
                const Candidate cell = draw();
                if (isPreferred(cell.at)) next = cell;
                else deferred.push_back(cell);
            }
            if (!next && !deferred.empty()) {
                next = deferred.front();
                deferred.erase(deferred.begin());
            }
        } else {
            next = draw();
        }
        if (!next) break;
        const Candidate cell = *next;
        // LongJumpToRandomPos.isAcceptableLandingPosition: not the mob's own column, then the landing spot.
        if (cell.at[0] == bx && cell.at[2] == bz) continue;
        const bool solidLanding = mobBlocks(a.level.block(cell.at[0], cell.at[1] - 1, cell.at[2])) && !mobBlocks(a.level.block(cell.at[0], cell.at[1], cell.at[2])) &&
                                  !mobBlocks(a.level.block(cell.at[0], cell.at[1] + 1, cell.at[2]));
        if (preferredTag != nullptr) {
            // FrogAi.isAcceptableLandingSpot: no fluid in the cell, the one under it or the one above; a preferred block is taken at once, else the
            // default spot (solid under it, room to stand in).
            const auto fluid = [&](int y) {
                const std::string& name = blockRegistry().type(a.level.block(cell.at[0], y, cell.at[2])).name;
                return name == "water" || name == "lava";
            };
            if (fluid(cell.at[1]) || fluid(cell.at[1] - 1) || fluid(cell.at[1] + 1)) continue;
            const bool onTag = a.in.tags != nullptr && a.in.tags->contains(preferredTag, static_cast<std::size_t>(blockRegistry().state(a.level.block(cell.at[0], cell.at[1], cell.at[2])).block));
            if (!onTag && !isPreferred(cell.at) && !solidLanding) continue;
        } else if (!solidLanding) {
            continue;  // defaultAcceptableLandingSpot: solid under it, and room to stand in
        }
        // calculateOptimalJumpVector: the angles in a random order, the first that reaches the block's centre
        std::array<int, 4> angles{65, 70, 75, 80};
        for (int i = 3; i > 0; --i) std::swap(angles[static_cast<std::size_t>(i)], angles[static_cast<std::size_t>(a.randomInt(i + 1))]);
        const std::array<double, 3> centre{cell.at[0] + 0.5, cell.at[1] + 0.5, cell.at[2] + 0.5};
        std::optional<std::array<double, 3>> launch;
        for (const int angle : angles) {
            launch = breezeLaunch(m, centre, maxJumpVelocity, angle);
            if (launch) break;
        }
        if (!launch) continue;
        // PathNavigation.createPath(target, 0, 8) with canReach: a block the mob can walk to is not leapt at.
        const MobPathResult path = findMobPathFrom(a.level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, cell.at, mobPathBudget(*m.species),
                                                   mobSpeciesPathOptions(*m.species));
        if (!path.cells.empty() && path.cells.back() == cell.at) continue;
        chosen = launch;
    }
    if (!chosen) {
        m.longJumpCooldown = cooldownSpan() / 2;
        return false;
    }
    m.longJumpVector = *chosen;
    m.longJumpStart = {m.x, m.y, m.z};
    m.longJumpPrepare = 0;
    a.stop();
    return true;
}

// Goat (GoatAi's PrepareRamNearestTarget and RamTarget): every half minute to five minutes it lines up on a player a few blocks off and charges.
// Running into stone, ore, packed ice or a log instead breaks off a horn. False while it is not charging. variant: the ticks left of a charge;
// stateTicks: until the next one; flyTarget: the way it is going.
bool goat(MobActs& a) {
    Mob& m = a.m;
    // A baby rams too: GoatAi's ram activity (PrepareRamNearestTarget and RamTarget) has no age test, and Goat.java gives a baby its own head limit
    // for a ram (52.5 degrees against 30). It hits for 1 and knocks back by 1.0 (see the blow below).
    // GoatAi.initLongJumpActivity: TIME_BETWEEN_LONG_JUMPS is 600 to 1200 ticks, the jump reaches 5 blocks up and across, and the landing sound is the
    // step. A screaming goat has its own jump sound. Not while it rams (the ram activity comes first).
    if (m.variant == 0 && longJump(a, m.screaming ? "entity.goat.screaming.long_jump" : "entity.goat.long_jump", "entity.goat.step", 600, 1200, 5, 5)) return true;
    if (m.variant == 0) {
        // RamTarget.finishRam: the next ram is 600 to 6000 ticks away (TIME_BETWEEN_RAMS), or 100 to 300 for a screaming goat (TIME_BETWEEN_RAMS_SCREAMER).
        if (m.stateTicks == 0) m.stateTicks = m.screaming ? 100 + a.randomInt(201) : 600 + a.randomInt(5401);
        if (--m.stateTicks > 0) return false;
        if (!a.in.playerTargetable || a.in.difficulty == 0 || a.distSq < 16.0 || a.distSq > 100.0 || std::abs(a.dy) > 1.0 || !a.canSeePlayer()) {
            // PrepareRamNearestTarget.stop: a ram that never got going sets RAM_COOLDOWN_TICKS to TIME_BETWEEN_RAMS.minInclusive() (600; 100 for a screamer).
            m.stateTicks = m.screaming ? 100 : 600;
            return false;
        }
        const double length = std::sqrt(a.dx * a.dx + a.dz * a.dz);
        m.flyTargetX = a.dx / length;
        m.flyTargetZ = a.dz / length;
        m.variant = 40;
        a.sound("entity.goat.prepare_ram", 1.0f, 1.0f);
    }
    --m.variant;
    a.turnBody(yawTowards(m.flyTargetX, m.flyTargetZ), 90.0f);
    a.lookAhead();
    if (m.variant > 20) {  // (lowering its head)
        a.stop();
        return true;
    }
    m.vx = m.flyTargetX * 0.45;
    m.vz = m.flyTargetZ * 0.45;
    m.moveSpeed = 1.0f;
    if (a.distSq < 2.0) {
        // RamTarget.tick: the blow is the goat's ATTACK_DAMAGE (2 as an adult, 1 as a baby, Goat.registerGoalsAndAttributes) and it knocks back by
        // speedFactor times the knockback force (GoatAi: 2.5 adult, 1.0 baby). speedFactor is clamp(getSpeed * 1.65, 0.2, 3.0): a goat ramming at
        // the 3.0 of its WalkTarget moves at 3.0 times its 0.2 movement speed (MoveControl), so getSpeed is 0.6 and the factor 0.99.
        const bool baby = m.baby();
        const float speedFactor = std::clamp(0.6f * 1.65f, 0.2f, 3.0f);
        a.hurtPlayer(baby ? 1.0f : m.species->attack, speedFactor * (baby ? 1.0f : 2.5f));
        a.sound("entity.goat.ram_impact", 1.0f, 1.0f);
        m.variant = 0;
    } else if (m.horizontalCollision) {
        const std::string_view hit = blockRegistry().type(a.level.block(static_cast<int>(std::floor(m.x + m.flyTargetX * 0.8)), static_cast<int>(std::floor(m.y + 0.5)),
                                                                     static_cast<int>(std::floor(m.z + m.flyTargetZ * 0.8)))).name;
        const bool hard = hit == "stone" || hit == "packed_ice" || hit == "iron_ore" || hit == "coal_ore" || hit == "copper_ore" || hit == "emerald_ore" || hit.ends_with("_log");
        if (hard && m.hornsLost < 2) {
            ++m.hornsLost;
            a.drop("goat_horn", 1);
            a.sound("entity.goat.horn_break", 1.0f, 1.0f);
        }
        a.sound("entity.goat.ram_impact", 1.0f, 1.0f);
        m.variant = 0;
    }
    return true;
}

// Witch.aiStep: a witch drinks a potion of its own before it does anything else: water breathing in water (15 in 100 a tick), fire resistance
// on fire (15), healing when it is hurt (5), swiftness when the player is over 11 blocks off (50). The drink takes 33 ticks (the potion's 32 and
// the game's one more tick), then the effects come. While it drinks the drinking modifier (-0.25) takes its whole walking speed (0.25): it stands still.
// stateTicks: the ticks left of a drink; witchPotion: the potion it drinks.
void witch(MobActs& a) {
    Mob& m = a.m;
    const bool hunting = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 16.0 * 16.0 && a.canSeePlayer();
    m.target = hunting ? 1 : 0;
    const auto has = [&m](std::string_view effect) {
        for (const Mob::Effect& e : m.effects) {
            if (e.id == effect) return true;
        }
        return false;
    };
    // Witch.aiStep: one tick in 7.5E-4 the witch broadcasts entity event 15, and Witch.handleEntityEvent then puts out 10 to 44 magic particles
    // (ParticleTypes.WITCH) over its head: a gaussian spread of 0.13 round the middle of its top, half a block up. Box-Muller draws, as the game's.
    if (a.random() < 7.5e-4f) {
        const auto gaussian = [&a] {
            const double u = std::max(1.0e-12, static_cast<double>(a.random())), v = static_cast<double>(a.random());
            return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * 3.14159265358979323846 * v);
        };
        const int puffs = 10 + a.randomInt(35);
        for (int i = 0; i < puffs; ++i) {
            const double px = m.x + gaussian() * 0.13, py = m.y + m.height + 0.5 + gaussian() * 0.13, pz = m.z + gaussian() * 0.13;
            a.particle("witch", px, py, pz);
        }
    }
    if (m.stateTicks > 0) {
        if (--m.stateTicks == 0) {
            switch (m.witchPotion) {
                case 1: a.mobs.addEffect(m.id, "water_breathing", 3600, 0); break;  // Potions.WATER_BREATHING
                case 2: a.mobs.addEffect(m.id, "fire_resistance", 3600, 0); break;  // Potions.FIRE_RESISTANCE
                case 3: a.mobs.addEffect(m.id, "instant_health", 1, 0); break;      // Potions.HEALING: four hearts
                case 4: a.mobs.addEffect(m.id, "speed", 3600, 0); break;            // Potions.SWIFTNESS
                default: break;
            }
            m.witchPotion = 0;
        }
    } else {
        const bool wetEye = wet(a.level, static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.eyeY())), static_cast<int>(std::floor(m.z)));
        int potion = 0;
        if (a.random() < 0.15f && wetEye && !has("water_breathing")) potion = 1;
        else if (a.random() < 0.15f && m.burn > 0 && !has("fire_resistance")) potion = 2;
        else if (a.random() < 0.05f && m.health < m.healthValue()) potion = 3;
        else if (a.random() < 0.5f && hunting && !has("speed") && a.distSq > 121.0) potion = 4;
        if (potion != 0) {
            m.witchPotion = potion;
            m.stateTicks = 33;
            a.sound("entity.witch.drink", 1.0f, 0.8f + a.random() * 0.4f);  // Witch.aiStep: WITCH_DRINK at 0.8 to 1.2
        }
    }
    if (!hunting) {
        if (m.stateTicks > 0) a.stop();
        else a.wander();
        return;
    }
    a.turnBody(yawTowards(a.dx, a.dz), 30.0f);
    a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
    if (m.stateTicks > 0) {  // drinking: no walk and no throw
        a.stop();
        return;
    }
    if (a.distSq > 100.0) a.walkToEntity(a.in.player[0], a.in.player[1], a.in.player[2], 1.0f);
    else a.stop();
    if (m.shootCooldown > 0) --m.shootCooldown;
    if (m.shootCooldown > 0 || a.distSq > 100.0) return;
    m.shootCooldown = 60;
    // Witch.performRangedAttack: the player is aimed at where they will be (their position plus their motion), and the distance is taken to that
    // point. The potion is the first of these that fits: slowness from eight blocks off (unless they have it), poison while they have eight hearts
    // or more (unless they have it), weakness within three blocks a quarter of the time (unless they have it), and otherwise harming.
    const double aimX = a.dx + a.in.playerVx, aimZ = a.dz + a.in.playerVz;
    const double horizontal = std::sqrt(aimX * aimX + aimZ * aimZ);
    const MobEffectSpec effect = horizontal >= 8.0 && !a.in.playerSlowed ? MobEffectSpec{"slowness", 1800, 0, true, 1.0f}
                                 : a.in.playerHealth >= 8.0f && !a.in.playerPoisoned ? MobEffectSpec{"poison", 900, 0, true, 1.0f}
                                 : horizontal <= 3.0 && !a.in.playerWeakened && a.random() < 0.25f ? MobEffectSpec{"weakness", 1800, 0, true, 1.0f}
                                                                                                    : MobEffectSpec{"instant_damage", 1, 0, true, 1.0f};
    // Witch.performRangedAttack: aimed at the player's eyes less 1.1 from the witch's feet (getY), a fifth of the horizontal distance high, at
    // power 0.45 within two blocks and 0.75 beyond. Projectile.getMovementToShoot then scatters it with triangle(0, 0.0172275 * 8) on each axis
    // (rangedAttackUncertainty is 8).
    const double y = a.in.playerEyeY - 1.1 - m.y + horizontal * 0.2;
    const double length = std::max(1.0e-6, std::sqrt(aimX * aimX + y * y + aimZ * aimZ));
    const double power = horizontal <= 2.0 ? 0.45 : 0.75;
    const auto scatter = [&a] {
        const float first = a.random();
        return (static_cast<double>(first) - static_cast<double>(a.random())) * 0.0172275 * 8.0;
    };
    const double vx = aimX / length + scatter(), vy = y / length + scatter(), vz = aimZ / length + scatter();
    a.mobs.shoot(Projectile::Kind::Potion, m.x, m.eyeY() - 0.1, m.z, vx * power, vy * power, vz * power, 0.0f, m.id);
    a.mobs.projectiles().back().effects.push_back(effect);
    a.sound("entity.witch.throw", 1.0f, 0.8f + a.random() * 0.4f);
}

// Silverfish: hurt, it calls the others out of the infested blocks round it (SilverfishWakeUpFriendsGoal); with nothing to do it burrows into a
// stone beside it (SilverfishMergeWithStoneGoal). False, so that it goes on as any monster does.
bool silverfish(MobActs& a) {
    Mob& m = a.m;
    const BlockRegistry& registry = blockRegistry();
    const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y + 0.5)), bz = static_cast<int>(std::floor(m.z));
    if (m.hurtTime == 9 && m.stateTicks == 0) m.stateTicks = 20;
    if (m.stateTicks > 0 && --m.stateTicks == 0) {
        for (int dy = -5; dy <= 5; ++dy) {
            for (int dz = -10; dz <= 10; ++dz) {
                for (int dx = -10; dx <= 10; ++dx) {
                    const std::string_view name = registry.type(a.level.block(bx + dx, by + dy, bz + dz)).name;
                    if (!name.starts_with("infested_") || !a.in.mobGriefing || !a.setBlock(bx + dx, by + dy, bz + dz, Block::Air)) continue;
                    a.mobs.queueSpawn("silverfish", bx + dx + 0.5, by + dy, bz + dz + 0.5);
                    if (a.random() < 0.5f) return false;
                }
            }
        }
    }
    if (m.target == 0 && a.in.mobGriefing && a.randomInt(100) == 0) {
        const int side = a.randomInt(4);
        const int x = bx + (side == 0 ? 1 : side == 1 ? -1 : 0), z = bz + (side == 2 ? 1 : side == 3 ? -1 : 0);
        const std::string name = registry.type(a.level.block(x, by, z)).name;
        const auto infested = name == "stone" || name == "cobblestone" || name == "stone_bricks" || name == "deepslate" ? registry.find("infested_" + name) : std::nullopt;
        if (infested && a.setBlock(x, by, z, *infested)) {
            a.particle("poof", m.x, m.y + 0.2, m.z);
            m.health = 0.0f;
            m.deathTime = 100;
            return true;
        }
    }
    return false;
}

// LivingEntity.isLookingAtMe as Creaking.checkCanMove asks it: the creaking is the one looked at, the player's sight cone is 0.5 wide (a dot above
// 0.5 with the unit direction to the creaking, no distance scaling), and it is tried at three heights on the creaking: its eyes, its middle and the
// point between. The line of sight is the creaking's own (canSeePlayer), not the game's clip from each height.
bool creakingLookedAt(const MobActs& a, const Mob& m) {
    const double yaw = static_cast<double>(a.in.playerYaw / kDegrees), pitch = static_cast<double>(a.in.playerPitch / kDegrees);
    const double lookX = -std::sin(yaw) * std::cos(pitch), lookY = -std::sin(pitch), lookZ = std::cos(yaw) * std::cos(pitch);
    const double heights[] = {m.eyeY(), m.y + 0.5, (m.eyeY() + m.y) / 2.0};
    for (const double height : heights) {
        const double x = m.x - a.in.player[0], y = height - a.in.playerEyeY, z = m.z - a.in.player[2];
        const double length = std::sqrt(x * x + y * y + z * z);
        if (length > 1.0e-9 && (lookX * x + lookY * y + lookZ * z) / length > 0.5 && a.canSeePlayer()) return true;
    }
    return false;
}

// Creaking: it only moves while the player is not looking at it (Creaking.checkCanMove), and strikes when it gets there.
void creaking(MobActs& a) {
    Mob& m = a.m;
    if (m.attackCooldown > 0) --m.attackCooldown;
    // Creaking.customServerAiStep: the attack state runs 15 ticks from a strike, the flinch 8 ticks from a blow taken while heart-bound
    if (m.animStart[kAnimCreakingAttack] != kAnimNotStarted && m.age - m.animStart[kAnimCreakingAttack] >= 15) m.animStart[kAnimCreakingAttack] = kAnimNotStarted;
    if (m.animStart[kAnimCreakingInvulnerable] != kAnimNotStarted && m.age - m.animStart[kAnimCreakingInvulnerable] >= 8) m.animStart[kAnimCreakingInvulnerable] = kAnimNotStarted;
    // NEAREST_PLAYERS: a player within sixteen blocks who may be attacked (a creaking is not in peaceful)
    const bool potential = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 16.0 * 16.0;
    const bool wasActive = m.target != 0;  // ATTACK_TARGET: it is active (Creaking.isActive)
    bool frozen = false;
    // Creaking.checkCanMove: a player looking at it freezes it while it is active; an inactive one is woken by a look from within twelve blocks
    // (activate), and that tick it is frozen too. An active one is not frozen for a player wearing a carved pumpkin (PLAYER_NOT_WEARING_DISGUISE_ITEM).
    if (potential && (!wasActive || !a.in.playerWearsGazeDisguise) && creakingLookedAt(a, m)) {
        if (wasActive) {
            frozen = true;
        } else if (a.distSq < 12.0 * 12.0) {
            m.target = 1;  // Creaking.activate: it hunts the player from now on
            a.sound("entity.creaking.activate", 1.0f, 1.0f);
            frozen = true;
        }
    }
    if (!potential && wasActive) {  // Creaking.deactivate: no player is near enough for it to hunt
        m.target = 0;
        a.sound("entity.creaking.deactivate", 1.0f, 1.0f);
    }
    if (frozen && m.action == 0.0f) a.sound("entity.creaking.freeze", 1.0f, 1.0f);  // (stopInPlace and CREAKING_FREEZE)
    if (!frozen && m.action != 0.0f) a.sound("entity.creaking.unfreeze", 1.0f, 1.0f);
    m.action = frozen ? 1.0f : 0.0f;  // (the renderer's walk stops while this is 1)
    if (frozen) {
        a.stop();
        return;
    }
    if (m.target == 0) {
        a.wander();
        return;
    }
    a.walkToEntity(a.in.player[0], a.in.player[1], a.in.player[2], 1.0f);
    a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
    if (a.distSq < 4.0 && m.attackCooldown <= 0) {
        m.attackCooldown = 40;
        a.hurtPlayer(m.species->attack, 0.4f);
        m.animStart[kAnimCreakingAttack] = m.age;  // Creaking.doHurtTarget: attackAnimationRemainingTicks = 15
        a.sound("entity.creaking.attack", 1.0f, 1.0f);
    }
}

// ---- Schooling fish ----------------------------------------------------------------------------------------------------------------------------------
// AbstractSchoolingFish (cod, salmon and tropical fish; the pufferfish is a plain AbstractFish): a fish that finds others of its kind within eight
// blocks makes them follow it, and a fish that follows another goes where it goes (FollowFlockLeaderGoal, priority 5; the random swim does not
// run for a follower, AbstractSchoolingFish.canRandomSwim). Falcon's water fish swim all the time, so the school goal takes the fish whenever its
// canUse holds; while it runs the random swim waits.
bool isSchoolingFish(std::string_view id) { return id == "cod" || id == "salmon" || id == "tropical_fish"; }

// AbstractSchoolingFish.getMaxSchoolSize: a salmon's school is five; the other two use AbstractFish.getMaxSpawnClusterSize, which is eight.
int maxSchoolSize(std::string_view id) { return id == "salmon" ? 5 : 8; }

// AABB.intersects of the fish's box inflated by `grow` blocks, against another fish's box (getEntitiesOfClass with inflate(8, 8, 8)).
bool inSchoolBox(const Mob& self, const Mob& other, double grow) {
    const double sw = self.width / 2.0 + grow, ow = other.width / 2.0;
    return other.x - ow < self.x + sw && other.x + ow > self.x - sw && other.y < self.y + self.height + grow && other.y + other.height > self.y - grow &&
           other.z - ow < self.z + sw && other.z + ow > self.z - sw;
}

// AbstractSchoolingFish.isFollower: it has a leader, and the leader is alive. Null for a fish that leads or has none.
Mob* schoolLeaderOf(MobActs& a, const Mob& m) {
    if (m.schoolLeader == 0) return nullptr;
    Mob* leader = a.mobs.find(m.schoolLeader);
    return leader != nullptr && !leader->dead() ? leader : nullptr;
}

// AbstractSchoolingFish.canBeFollowed: it has followers, and its school is not full yet.
bool canBeFollowed(const Mob& m) { return m.schoolSize > 1 && m.schoolSize < maxSchoolSize(m.species->id); }

// FollowFlockLeaderGoal.nextStartTick: Goal.reducedTickDelay (200 + nextInt(200) % 20, halved up) ticks before the next look for a school.
int schoolDelay(MobActs& a) {
    const int ticks = 200 + a.randomInt(200) % 20;
    return (ticks + 1) / 2;
}

// AbstractSchoolingFish.tick: a school that has no other fish within eight blocks (looked at one tick in 200) is a school of one again.
void schoolCheck(MobActs& a) {
    Mob& m = a.m;
    if (m.schoolSize <= 1 || a.randomInt(200) != 1) return;
    const std::string_view id = m.species->id;
    int neighbours = 0;
    for (const Mob& other : a.mobs.mobs()) {
        if (!other.dead() && std::string_view(other.species->id) == id && inSchoolBox(m, other, 8.0)) ++neighbours;
    }
    if (neighbours <= 1) m.schoolSize = 1;
}

// AbstractSchoolingFish.startFollowing / stopFollowing: the fish joins a leader's school, or leaves it (the leader's count goes down).
void schoolStop(MobActs& a, Mob& m) {
    if (m.schoolLeader != 0) {
        if (Mob* leader = a.mobs.find(m.schoolLeader)) --leader->schoolSize;
    }
    m.schoolLeader = 0;
    m.schoolRunning = false;
}

// FollowFlockLeaderGoal.canUse: a fish with followers leads; a fish with a leader follows; otherwise, when its wait is over, it gathers the fish of
// its kind within eight blocks that are free to join (the first with room leads, or the fish itself when none has). True when it is a follower now.
bool schoolCanUse(MobActs& a) {
    Mob& m = a.m;
    if (m.schoolSize > 1) return false;
    if (schoolLeaderOf(a, m) != nullptr) return true;
    if (m.schoolNextStart < 0) m.schoolNextStart = schoolDelay(a);  // (the game rolls it when the fish spawns)
    if (m.schoolNextStart > 0) {
        --m.schoolNextStart;
        return false;
    }
    m.schoolNextStart = schoolDelay(a);
    const std::string_view id = m.species->id;
    // The predicate: canBeFollowed() || !isFollower(); the fish itself is in the box, and is not a follower yet.
    std::vector<Mob*> near;
    for (Mob& other : a.mobs.mobs()) {
        if (other.dead() || std::string_view(other.species->id) != id || !inSchoolBox(m, other, 8.0)) continue;
        if (canBeFollowed(other) || schoolLeaderOf(a, other) == nullptr) near.push_back(&other);
    }
    Mob* leader = &m;  // DataFixUtils.orElse: the first fish with room, else this one
    for (Mob* fish : near) {
        if (canBeFollowed(*fish)) {
            leader = fish;
            break;
        }
    }
    // addFollowers: the non-followers, limited to the room the school has (counted before the leader is taken out), each one starts following.
    const int room = maxSchoolSize(id) - leader->schoolSize;
    int taken = 0;
    for (Mob* fish : near) {
        if (schoolLeaderOf(a, *fish) != nullptr) continue;
        if (taken >= room) break;
        ++taken;
        if (fish == leader) continue;
        fish->schoolLeader = leader->id;
        ++leader->schoolSize;
    }
    return schoolLeaderOf(a, m) != nullptr;
}

// FollowFlockLeaderGoal for one tick: it stops when it can no longer follow (no leader, or the leader is more than 11 blocks off), and starts when
// canUse holds; a running goal swims to its leader. A panicking fish (PanicGoal, priority 0, holds the movement) leaves its school first. True while
// the fish follows, so the random swim waits.
bool schoolGoal(MobActs& a) {
    Mob& m = a.m;
    if (m.panic > 0) {
        if (m.schoolRunning) schoolStop(a, m);
        return false;
    }
    if (m.schoolRunning) {  // canContinueToUse: a follower within 121 (eleven blocks) of its leader
        const Mob* leader = schoolLeaderOf(a, m);
        const bool inRange = leader != nullptr && (leader->x - m.x) * (leader->x - m.x) + (leader->y - m.y) * (leader->y - m.y) + (leader->z - m.z) * (leader->z - m.z) <= 121.0;
        if (!inRange) schoolStop(a, m);
    }
    if (!m.schoolRunning && schoolCanUse(a)) {
        m.schoolRunning = true;
        m.schoolRecalc = 0;  // start(): the first path is made this tick
    }
    if (!m.schoolRunning) return false;
    // tick(): the path to the leader is made every five ticks (adjustedTickDelay(10)); the steering below follows the leader each tick.
    if (--m.schoolRecalc <= 0) m.schoolRecalc = 5;
    if (Mob* leader = schoolLeaderOf(a, m)) swimTo(a, leader->x, leader->y, leader->z, swimSpeed(m.species->id));  // PathNavigation.moveTo(leader, 1.0)
    return true;
}

void swimmer(MobActs& a) {
    Mob& m = a.m;
    const std::string_view id = m.species->id;
    if (isSchoolingFish(id)) schoolCheck(a);  // (AbstractSchoolingFish.tick runs out of the water too)
    if (id == "axolotl") return axolotl(a);
    if (id == "frog") return frog(a);
    if (id == "guardian" || id == "elder_guardian") return guardian(a);
    if (m.inWater && (id == "nautilus" || id == "zombie_nautilus")) return nautilus(a);
    // Tadpole.aiStep: its age runs on unless a golden dandelion has locked it (AgeableMob.isAgeLocked).
    if (id == "tadpole" && !m.ageLocked && ++m.stateTicks >= 24000) {  // Tadpole.ageUp: a frog after twenty minutes
        a.mobs.queueSpawn("frog", m.x, m.y, m.z);
        a.sound("entity.tadpole.grow_up", 0.15f, 1.0f);
        m.health = 0.0f;
        m.deathTime = 100;
        return;
    }
    if (!m.inWater) {
        beached(a);
        return;
    }
    if (id == "dolphin") return dolphin(a);
    // Pufferfish.playerTouch: puffed up as a player comes near, and touching it hurts and poisons.
    if (id == "pufferfish") {
        if (m.attackCooldown > 0) --m.attackCooldown;
        const bool near = a.in.playerTargetable && a.in.difficulty > 0 && a.distSq < 9.0;
        if (near && m.variant == 0) a.sound("entity.puffer_fish.blow_up", 1.0f, 1.0f);
        m.variant = near ? 2 : 0;
        if (near && a.distSq < 1.2 && m.attackCooldown <= 0) {
            m.attackCooldown = 20;
            const bool blocked = a.shielded();
            a.hurtPlayer(3.0f, 0.2f);
            if (!blocked) a.effectPlayer("poison", 120, 0);
            a.sound("entity.puffer_fish.sting", 1.0f, 1.0f);
        }
    }
    if (m.hurtTime == 9 && (id == "squid" || id == "glow_squid")) a.mobs.emitAround(m, id == "squid" ? "squid_ink" : "glow_squid_ink", 20);
    if (isSchoolingFish(id) && schoolGoal(a)) return;  // (a follower does not random swim: AbstractSchoolingFish.canRandomSwim)
    swimAround(a, swimSpeed(id));
}

}  // namespace

// ---- Warden ------------------------------------------------------------------------------------------------------------------------------------------
// The game's numbers: WardenAi (EMERGE 134 ticks, DIGGING 100, ROAR 84, SNIFFING 84, DIGGING_COOLDOWN 1200), AngerManagement (MAX_ANGER 150, and its
// anger falls a point every 20 ticks), SonicBoom (60 ticks, the blow at 34, then a cooldown of 40; 200 after a roar) and Warden.hurtServer (100).
namespace {
constexpr int kWardenDigCooldown = 1200;  // WardenAi.DIGGING_COOLDOWN
constexpr int kWardenEmergeTicks = 134;   // WardenAi.EMERGE_DURATION: Mth.ceil(133.6)
constexpr int kWardenDigTicks = 100;      // WardenAi.DIGGING_DURATION
constexpr int kWardenRoarTicks = 84;      // WardenAi.ROAR_DURATION
constexpr int kWardenSniffTicks = 84;     // WardenAi.SNIFFING_DURATION: Mth.ceil(83.2)
constexpr int kWardenMaxAnger = 150;      // AngerManagement.MAX_ANGER
constexpr int kWardenAgitated = 40;       // AngerLevel.AGITATED
constexpr int kWardenAngry = 80;          // AngerLevel.ANGRY
constexpr int kWardenBoomTicks = 60;      // SonicBoom.DURATION
constexpr int kWardenBoomHit = 34;        // SonicBoom.TICKS_BEFORE_PLAYING_SOUND: the blow lands when the charge's sound plays

// Warden.isDiggingOrEmerging: no blow lands on it, and it does not feel a vibration
bool wardenBusy(const Mob& m) { return m.warden.pose == WardenMind::Pose::Emerging || m.warden.pose == WardenMind::Pose::Digging; }

// The pose, and the keyed animation that goes with it (Warden.onSyncedDataUpdated starts it, the behaviour's stop ends it)
void setWardenPose(Mob& m, WardenMind::Pose pose, int length) {
    WardenMind& w = m.warden;
    switch (w.pose) {
        case WardenMind::Pose::Emerging: m.animStart[kAnimWardenEmerge] = kAnimNotStarted; break;
        case WardenMind::Pose::Digging: m.animStart[kAnimWardenDig] = kAnimNotStarted; break;
        case WardenMind::Pose::Roaring: m.animStart[kAnimWardenRoar] = kAnimNotStarted; break;
        case WardenMind::Pose::Sniffing: m.animStart[kAnimWardenSniff] = kAnimNotStarted; break;
        case WardenMind::Pose::Standing: break;
    }
    w.pose = pose;
    w.poseAge = 0;
    w.poseLength = length;
    switch (pose) {
        case WardenMind::Pose::Emerging: m.animStart[kAnimWardenEmerge] = m.age; break;
        case WardenMind::Pose::Digging: m.animStart[kAnimWardenDig] = m.age; break;
        case WardenMind::Pose::Roaring: m.animStart[kAnimWardenRoar] = m.age; break;
        case WardenMind::Pose::Sniffing: m.animStart[kAnimWardenSniff] = m.age; break;
        case WardenMind::Pose::Standing: break;
    }
}

bool hasSuspect(const WardenMind& w, int id) {
    for (const WardenMind::Suspect& s : w.suspects) {
        if (s.id == id) return true;
    }
    return false;
}

int angerOf(const WardenMind& w, int id) {
    for (const WardenMind::Suspect& s : w.suspects) {
        if (s.id == id) return s.anger;
    }
    return 0;
}

// AngerManagement.getActiveAnger: the anger of the target while it fights, else of the angriest suspect
int activeAnger(const WardenMind& w) {
    if (w.attacking) return angerOf(w, 0);
    int best = 0;
    for (const WardenMind::Suspect& s : w.suspects) best = std::max(best, s.anger);
    return best;
}

// Warden.getEntityAngryAt: the player, while it is angry at them
bool angryAtPlayer(const WardenMind& w) { return activeAnger(w) >= kWardenAngry && hasSuspect(w, 0); }

// WardenAi.setDigCooldown: the clock starts again, where it is running
void restartDigCooldown(WardenMind& w) {
    if (w.digCooldown > 0) w.digCooldown = kWardenDigCooldown;
}

// AngerManagement.increaseAnger (up to 150) and Warden.increaseAngerAt for the player, who must be one it can target. The listening sound is
// played unless it roars.
void angerAt(Mob& m, int amount, bool playSound, bool canTarget, std::vector<WardenSound>& sounds) {
    if (!canTarget) return;
    WardenMind& w = m.warden;
    restartDigCooldown(w);
    bool found = false;
    for (WardenMind::Suspect& s : w.suspects) {
        if (s.id == 0) {
            s.anger = std::min(kWardenMaxAnger, s.anger + amount);
            found = true;
        }
    }
    if (!found) w.suspects.push_back({0, std::min(kWardenMaxAnger, amount)});
    if (playSound && w.pose != WardenMind::Pose::Roaring) {
        sounds.push_back({activeAnger(w) >= kWardenAgitated ? "entity.warden.listening_angry" : "entity.warden.listening", 10.0f});
    }
}

// Warden.setDisturbanceLocation: a place it can go and look at for five seconds, unless it is angry or fighting
void setDisturbance(Mob& m, int x, int y, int z) {
    WardenMind& w = m.warden;
    if (w.attacking || angryAtPlayer(w)) return;
    restartDigCooldown(w);
    w.sniffCooldown = 100;
    w.disturbance = 100;
    w.disturbanceAt = {x, y, z};
}

// Warden.setAttackTarget: the roar (if any) is over, and the player is the one it fights; the next sonic boom is 200 ticks off
void setAttack(WardenMind& w) {
    w.roarTarget = false;
    w.attacking = true;
    w.sonicCooldown = 200;
}

// Warden in FIGHT (WardenAi.initFightActivity): it looks at the player, booms at them from fifteen blocks across and twenty up (SonicBoom), walks after
// them and strikes when it is close (MeleeAttack, and each blow puts the next sonic boom 40 ticks off: SonicBoom.setCooldown in doHurtTarget).
void wardenFights(MobActs& a) {
    Mob& m = a.m;
    WardenMind& w = m.warden;
    a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
    const bool inBoomReach = a.dx * a.dx + a.dz * a.dz < 225.0 && std::abs(a.dy) < 20.0;  // closerThan(target, 15, 20)
    if (w.sonicAge >= 0) {
        ++w.sonicAge;
        if (w.sonicAge == kWardenBoomHit && a.in.playerTargetable && inBoomReach) {
            // The beam: particles along the line from its chest to the player's eyes, the sound, then 10 (not scaled by the difficulty) and the knock back
            const double sx = m.x, sy = m.y + 1.6, sz = m.z;  // (the WARDEN_CHEST attachment, 1.6 up)
            const double tx = a.in.player[0], ty = a.in.playerEyeY, tz = a.in.player[2];
            const double lx = tx - sx, ly = ty - sy, lz = tz - sz;
            const double length = std::sqrt(lx * lx + ly * ly + lz * lz);
            if (length > 1.0e-6) {
                const int steps = static_cast<int>(std::floor(length)) + 7;
                for (int i = 1; i < steps; ++i) {
                    const double f = static_cast<double>(i) / length;
                    a.particle("sonic_boom", sx + lx * f, sy + ly * f, sz + lz * f);
                }
            }
            a.sound("entity.warden.sonic_boom", 3.0f, 1.0f);
            a.hurtPlayerAsIs(10.0f, 2.5f);  // (the push of 2.5 across; Falcon's knockback has no upward part)
        }
        if (w.sonicAge >= kWardenBoomTicks) {  // SonicBoom.stop
            w.sonicAge = -1;
            w.sonicCooldown = 40;
            m.animStart[kAnimWardenSonicBoom] = kAnimNotStarted;
        }
    } else if (w.sonicCooldown <= 0 && a.in.playerTargetable && inBoomReach) {
        // SonicBoom.start: the charge begins (entity event 62), and no melee while it lasts (ATTACK_COOLING_DOWN)
        w.sonicAge = 0;
        w.attackCooling = kWardenBoomTicks;
        m.animStart[kAnimWardenSonicBoom] = m.age;
        a.sound("entity.warden.sonic_charge", 3.0f, 1.0f);
    }
    if (w.attackCooling <= 0) {
        bool attack = false;
        const bool melee = a.meleeGoal(a.in.player[0], a.in.player[1], a.in.player[2], a.in.playerEyeY, static_cast<double>(a.in.playerWidth),
                                       static_cast<double>(a.in.playerHeight), 0, a.canSeePlayer(), false, 1.2f, attack);
        if (!melee) a.walkToEntity(a.in.player[0], a.in.player[1], a.in.player[2], 1.2f);
        if (attack) {
            a.resetAttackCooldown();
            a.hurtPlayer(m.species->attack, 1.5f);  // (Warden.doHurtTarget: ATTACK_DAMAGE 30, scaled by the difficulty like any mob's blow)
            w.sonicCooldown = 40;
            m.animStart[kAnimWardenAttack] = m.age;  // (entity event 4)
            a.sound("entity.warden.attack_impact", 10.0f, 1.0f);
        }
    }
}

// The warden's brain (Warden.customServerAiStep, WardenAi's activities in their order: emerge, dig, roar, fight, investigate, sniff, idle).
void wardenBrain(MobActs& a) {
    Mob& m = a.m;
    WardenMind& w = m.warden;
    const bool canTarget = a.in.playerTargetable;
    std::vector<WardenSound> sounds;
    // Warden.customServerAiStep: the darkness, every six seconds, for the survival players within twenty blocks (applyDarknessAround: 260 ticks). The
    // player is given it only with none, or with 199 ticks or fewer left (MobEffectUtil.addEffectToPlayersAround's endsWithin(199)).
    const bool darknessDue = a.in.playerDarknessLeft < 0 || a.in.playerDarknessLeft <= 199;
    if ((m.age + m.id) % 120 == 0 && canTarget && a.distSq < 400.0 && darknessDue) a.effectPlayer("darkness", 260, 0);
    // AngerManagement.tick, every 20 ticks: a suspect that cannot be targeted is forgotten; the others lose a point of anger each (a suspect at one
    // or less is forgotten)
    if (m.age % 20 == 0) {
        if (!canTarget) w.suspects.clear();
        std::erase_if(w.suspects, [](const WardenMind::Suspect& s) { return s.anger <= 1; });
        for (WardenMind::Suspect& s : w.suspects) --s.anger;
    }
    // The memories that run out. The dig clock is held while it fights (DIG_COOLDOWN_SETTER), and a warden that is kept (persistent) never digs.
    const auto countDown = [](int& ticks) {
        if (ticks > 0) --ticks;
    };
    countDown(w.vibrationCooldown);
    countDown(w.sniffCooldown);
    countDown(w.sonicCooldown);
    countDown(w.attackCooling);
    countDown(w.recentProjectile);
    countDown(w.disturbance);
    if (w.digCooldown > 0) {
        if (w.attacking || m.persistent) {
            w.digCooldown = kWardenDigCooldown;
        } else {
            --w.digCooldown;
        }
    }
    // SetRoarTarget (idle, investigate and sniff): an angry warden with the player in reach roars at them first
    if (!w.roarTarget && !w.attacking && canTarget && angryAtPlayer(w)) w.roarTarget = true;
    m.target = w.attacking ? 1 : 0;

    if (w.pose != WardenMind::Pose::Standing) ++w.poseAge;
    // Warden.clientDiggingParticles (EMERGING and DIGGING, for the first 4.5 seconds of the pose, each tick): 30 bits of the block under it, thrown
    // from within 0.7 blocks either way of its middle.
    if ((w.pose == WardenMind::Pose::Emerging || w.pose == WardenMind::Pose::Digging) && w.poseAge * 50 < 4500 && a.mobs.host().blockParticle) {
        const Block under = blockUnder(a);
        for (int i = 0; i < 30; ++i) {
            const double x = m.x + (-0.7 + 1.4 * static_cast<double>(a.random()));
            const double z = m.z + (-0.7 + 1.4 * static_cast<double>(a.random()));
            a.mobs.host().blockParticle(under, x, m.y, z, 0.0, 0.0, 0.0);
        }
    }
    switch (w.pose) {
        case WardenMind::Pose::Emerging:
            if (w.poseAge >= w.poseLength) setWardenPose(m, WardenMind::Pose::Standing, 0);
            return;
        case WardenMind::Pose::Digging:
            // Digging.stop: it is removed from the world (the death is not one: nothing drops)
            if (w.poseAge >= w.poseLength) {
                m.health = 0.0f;
                m.deathTime = 100;
            }
            return;
        case WardenMind::Pose::Roaring:
            if (w.poseAge == 25) a.sound("entity.warden.roar", 3.0f, 1.0f);  // Roar.tick: the roar sounds 25 ticks in, once
            a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
            if (w.poseAge >= w.poseLength) {
                setWardenPose(m, WardenMind::Pose::Standing, 0);
                if (w.roarTarget) setAttack(w);  // Roar.stop: the target it roared at is the one it fights
            }
            return;
        case WardenMind::Pose::Sniffing: {
            if (!w.roarTarget && w.poseAge < w.poseLength) return;
            // Sniffing.stop (also when a roar cuts it short): a player who is within six blocks across and twenty up is angered, and the place it
            // sniffed is the one it goes to look at
            setWardenPose(m, WardenMind::Pose::Standing, 0);
            if (canTarget) {
                if (a.dx * a.dx + a.dz * a.dz < 36.0 && std::abs(a.dy) < 20.0) angerAt(m, 35, true, canTarget, sounds);
                if (w.disturbance == 0) {
                    setDisturbance(m, static_cast<int>(std::floor(a.in.player[0])), static_cast<int>(std::floor(a.in.player[1])),
                                   static_cast<int>(std::floor(a.in.player[2])));
                }
            }
            for (const WardenSound& s : sounds) a.sound(s.event, s.volume, 1.0f);
            sounds.clear();
            break;
        }
        case WardenMind::Pose::Standing:
            break;
    }

    // Roar (ROAR): the roar begins, and angers the player 20 more (Roar.start)
    if (w.roarTarget && !w.attacking) {
        setWardenPose(m, WardenMind::Pose::Roaring, kWardenRoarTicks);
        angerAt(m, 20, false, canTarget, sounds);
        a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
        return;
    }
    // Dig (DIG, before anything else once the clock has run out): on the ground it digs for five seconds and is gone; in water it is gone at once
    if (w.digCooldown <= 0 && !w.roarTarget && !w.attacking && (m.onGround || m.inWater)) {
        if (m.onGround) {
            setWardenPose(m, WardenMind::Pose::Digging, kWardenDigTicks);
            a.sound("entity.warden.dig", 5.0f, 1.0f);
        } else {
            a.sound("entity.warden.agitated", 5.0f, 1.0f);  // Digging.start: it cannot dig in a liquid
            m.health = 0.0f;
            m.deathTime = 100;
        }
        return;
    }
    // Fight (FIGHT): it stops when the player is not angry enough or cannot be targeted (StopAttackingIfTargetInvalid, onTargetInvalid)
    if (w.attacking) {
        if (canTarget && activeAnger(w) >= kWardenAngry) {
            wardenFights(a);
            return;
        }
        if (!canTarget) std::erase_if(w.suspects, [](const WardenMind::Suspect& s) { return s.id == 0; });
        restartDigCooldown(w);
        w.attacking = false;
        return;
    }
    // Investigate (INVESTIGATE): it walks to within two blocks of the place it was disturbed at, at 0.7 (GoToTargetLocation)
    if (w.disturbance > 0) {
        const double tx = static_cast<double>(w.disturbanceAt[0]) + 0.5, tz = static_cast<double>(w.disturbanceAt[2]) + 0.5;
        const double px = tx - m.x, pz = tz - m.z;
        if (px * px + pz * pz > 4.0) {
            a.walkTo(tx, static_cast<double>(w.disturbanceAt[1]), tz, 0.7f);
        } else {
            a.stop();
        }
        return;
    }
    // TryToSniff (idle): a player within sixteen blocks, once the sniff cooldown is over, makes it sniff for 84 ticks
    if (w.sniffCooldown <= 0 && canTarget && a.distSq < 256.0) {
        w.sniffCooldown = 100 + a.randomInt(101);  // UniformInt.of(100, 200)
        setWardenPose(m, WardenMind::Pose::Sniffing, kWardenSniffTicks);
        a.sound("entity.warden.sniff", 5.0f, 1.0f);  // Sniffing.start
        return;
    }
    // Idle (RunOne of RandomStroll, weight two, and DoNothing for 30 to 60 ticks, weight one)
    if (m.stateTicks > 0) {
        --m.stateTicks;
        a.stop();
        return;
    }
    if (a.randomInt(3) == 0) {
        m.stateTicks = 30 + a.randomInt(31);
        a.stop();
    } else {
        a.wander();
    }
}

// A vibration the warden hears (VibrationUser.canReceiveVibration and onReceiveVibration): the tendrils click and twitch, the cooldown starts (40
// ticks), and whoever made it is angered. `byPlayer` the player made it, `byProjectile` a projectile of theirs did (its owner), and `player` their feet.
void wardenHearsNow(Mob& m, double x, double y, double z, bool byPlayer, bool byProjectile, bool canTarget, const std::array<double, 3>& player,
                    std::vector<WardenSound>& sounds) {
    WardenMind& w = m.warden;
    if (m.dead() || wardenBusy(m) || w.vibrationCooldown > 0) return;
    if (byPlayer && !canTarget) return;  // (a living source must be one it can target)
    w.vibrationCooldown = 40;
    m.tendril = 10;  // (entity event 61: the tendrils twitch)
    sounds.push_back({"entity.warden.tendril_clicks", 5.0f});
    int sx = static_cast<int>(std::floor(x)), sy = static_cast<int>(std::floor(y)), sz = static_cast<int>(std::floor(z));  // the place it suspects
    if (byProjectile) {
        const double dx = player[0] - m.x, dy = player[1] - m.y, dz = player[2] - m.z;
        if (dx * dx + dy * dy + dz * dz < 900.0) {  // (closerThan(projectileOwner, 30))
            if (w.recentProjectile > 0) {
                if (canTarget) {
                    sx = static_cast<int>(std::floor(player[0]));
                    sy = static_cast<int>(std::floor(player[1]));
                    sz = static_cast<int>(std::floor(player[2]));
                }
                angerAt(m, 35, true, canTarget, sounds);
            } else {
                angerAt(m, 10, true, canTarget, sounds);  // (PROJECTILE_ANGER)
            }
        }
        w.recentProjectile = 100;
    } else if (byPlayer) {
        angerAt(m, 35, true, canTarget, sounds);
    }
    // A sound that does not come from what is angry at it is investigated: when the player is not its top suspect, or made the sound or shot the
    // projectile itself (setDisturbanceLocation)
    if (activeAnger(w) < kWardenAngry) {
        const bool topIsPlayer = canTarget && hasSuspect(w, 0);
        if (byProjectile || !topIsPlayer || byPlayer) setDisturbance(m, sx, sy, sz);
    }
}

}  // namespace

// Warden.finalizeSpawn's emerge (the pose EMERGING, 134 ticks): nothing else happens meanwhile.
void wardenEmerge(Mob& m) { setWardenPose(m, WardenMind::Pose::Emerging, kWardenEmergeTicks); }

// Warden.isInvulnerableTo: no blow lands while it digs or emerges.
bool wardenInvulnerable(const Mob& m) { return wardenBusy(m); }

// AngerManagement.getActiveAnger of the warden now (the heart beats by it, and its ambient sound follows it).
int wardenActiveAnger(const Mob& m) { return activeAnger(m.warden); }

// Warden.getAmbientSound: its sound follows its anger, and it is silent while it roars, digs or emerges.
std::string wardenAmbient(const Mob& m) {
    if (m.warden.pose == WardenMind::Pose::Roaring || wardenBusy(m)) return "";
    const int anger = activeAnger(m.warden);
    if (anger >= kWardenAngry) return "entity.warden.angry";
    if (anger >= kWardenAgitated) return "entity.warden.agitated";
    return "entity.warden.ambient";
}

// Warden.hurtServer: a blow from the player angers it by 100, and a player within five blocks (or a blow struck by hand) is the one it fights.
void wardenHurt(Mob& m, bool byPlayer, bool close, bool canTarget) {
    if (wardenBusy(m) || !byPlayer) return;
    std::vector<WardenSound> none;
    angerAt(m, 100, false, canTarget, none);
    if (canTarget && close && !m.warden.attacking) setAttack(m.warden);
}

void wardenHears(Mob& m, double x, double y, double z, bool byPlayer, bool byProjectile, bool canTarget, const std::array<double, 3>& player,
                 std::vector<WardenSound>& sounds) {
    wardenHearsNow(m, x, y, z, byPlayer, byProjectile, canTarget, player, sounds);
}

// Parrot.MOB_SOUND_MAP: the creature kinds a parrot copies, and the sound it makes for each (PARROT_IMITATE_<KIND>; a cave spider copies the spider,
// and a happy ghast's is EMPTY, so it is "" here). A kind not in the map gives the parrot's own ambient.
namespace {
struct ParrotMimic {
    const char* kind;
    const char* sound;
};
constexpr ParrotMimic kParrotMimics[] = {
    {"blaze", "entity.parrot.imitate.blaze"},
    {"bogged", "entity.parrot.imitate.bogged"},
    {"breeze", "entity.parrot.imitate.breeze"},
    {"camel_husk", "entity.parrot.imitate.camel_husk"},
    {"cave_spider", "entity.parrot.imitate.spider"},
    {"creaking", "entity.parrot.imitate.creaking"},
    {"creeper", "entity.parrot.imitate.creeper"},
    {"drowned", "entity.parrot.imitate.drowned"},
    {"elder_guardian", "entity.parrot.imitate.elder_guardian"},
    {"ender_dragon", "entity.parrot.imitate.ender_dragon"},
    {"endermite", "entity.parrot.imitate.endermite"},
    {"evoker", "entity.parrot.imitate.evoker"},
    {"ghast", "entity.parrot.imitate.ghast"},
    {"happy_ghast", ""},
    {"guardian", "entity.parrot.imitate.guardian"},
    {"hoglin", "entity.parrot.imitate.hoglin"},
    {"husk", "entity.parrot.imitate.husk"},
    {"illusioner", "entity.parrot.imitate.illusioner"},
    {"magma_cube", "entity.parrot.imitate.magma_cube"},
    {"parched", "entity.parrot.imitate.parched"},
    {"phantom", "entity.parrot.imitate.phantom"},
    {"piglin", "entity.parrot.imitate.piglin"},
    {"piglin_brute", "entity.parrot.imitate.piglin_brute"},
    {"pillager", "entity.parrot.imitate.pillager"},
    {"ravager", "entity.parrot.imitate.ravager"},
    {"shulker", "entity.parrot.imitate.shulker"},
    {"silverfish", "entity.parrot.imitate.silverfish"},
    {"skeleton", "entity.parrot.imitate.skeleton"},
    {"slime", "entity.parrot.imitate.slime"},
    {"spider", "entity.parrot.imitate.spider"},
    {"stray", "entity.parrot.imitate.stray"},
    {"vex", "entity.parrot.imitate.vex"},
    {"vindicator", "entity.parrot.imitate.vindicator"},
    {"warden", "entity.parrot.imitate.warden"},
    {"witch", "entity.parrot.imitate.witch"},
    {"wither", "entity.parrot.imitate.wither"},
    {"wither_skeleton", "entity.parrot.imitate.wither_skeleton"},
    {"zoglin", "entity.parrot.imitate.zoglin"},
    {"zombie", "entity.parrot.imitate.zombie"},
    {"zombie_horse", "entity.parrot.imitate.zombie_horse"},
    {"zombie_nautilus", "entity.parrot.imitate.zombie_nautilus"},
    {"zombie_villager", "entity.parrot.imitate.zombie_villager"},
};
}  // namespace

int parrotMimicCount() { return static_cast<int>(std::size(kParrotMimics)); }

std::string parrotMimicSound(int index) { return kParrotMimics[static_cast<std::size_t>(index)].sound; }

std::string parrotMimicOf(std::string_view species) {
    for (const ParrotMimic& mimic : kParrotMimics) {
        if (species == mimic.kind) return mimic.sound;
    }
    return "entity.parrot.ambient";  // (Parrot.getImitatedSound's default: PARROT_AMBIENT)
}

bool tickSpecialBrain(MobActs& a) {
    if (std::string_view(a.m.species->id) == "warden") {
        wardenBrain(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "creaking") {
        creaking(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "phantom") {
        phantom(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "bee") {
        bee(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "witch") {
        witch(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "breeze") {
        breeze(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "allay") {
        allay(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "bat") {
        bat(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "parrot") parrotImitate(a);  // (a parrot still has its ordinary brain after this)
    if (std::string_view(a.m.species->id) == "sniffer") return sniffer(a);
    if (std::string_view(a.m.species->id) == "goat") return goat(a);
    if (std::string_view(a.m.species->id) == "silverfish") return silverfish(a);
    if (std::string_view(a.m.species->id) == "rabbit") return rabbitRaid(a);  // (otherwise it strolls as before: the hops are in Mobs' physics)
    if (std::string_view(a.m.species->id) == "armadillo") return armadillo(a);
    if (std::string_view(a.m.species->id) == "camel") return camel(a);
    if (const std::string_view id = a.m.species->id; id == "ravager" || id == "zoglin") {
        brute(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "wither") {
        wither(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "vex") {
        vex(a);
        return true;
    }
    if (std::string_view(a.m.species->id) == "shulker") {
        shulker(a);
        return true;
    }
    if ((a.m.species->traits & kMobCube) != 0) {
        cube(a);
        return true;
    }
    if ((a.m.species->traits & kMobSwims) != 0) {
        swimmer(a);
        return true;
    }
    return false;
}

}  // namespace falcon
