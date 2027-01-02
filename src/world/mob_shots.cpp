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

void Mobs::shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId, int warmup) {
    Projectile p;
    p.kind = kind;
    p.id = nextId_++;
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.vx = vx;
    p.vy = vy;
    p.vz = vz;
    p.damage = damage;
    p.ownerId = ownerId;
    p.warmup = warmup;
    shots_.push_back(p);
}

// Whether a flying shot has just got into somebody: the player, or (for those that can meet one) a creature that is not its shooter. Looked at every step
// of its way, so a fast one cannot pass from one side of a body to the other between two ticks.
bool Mobs::shotArrived(const Projectile& p, const MobTick& in) {
    const auto inPlayer = [&](double x, double y, double z) {
        const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.2;
        return std::abs(x - in.player[0]) < hw && std::abs(z - in.player[2]) < hw && y > in.player[1] - 0.2 && y < in.player[1] + static_cast<double>(in.playerHeight) + 0.2;
    };
    if (in.playerTargetable && p.ownerId >= 0 && inPlayer(p.x, p.y, p.z) && !inPlayer(p.xo, p.yo, p.zo)) return true;
    const bool snowball = p.kind == Projectile::Kind::Snowball;
    const bool meetsCreatures = p.kind == Projectile::Kind::Arrow || (p.ownerId <= 0 && (snowball || p.kind == Projectile::Kind::SmallFireball ||
                                p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::DragonFireball));
    if (!meetsCreatures) return false;
    const Aabb now{p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25};
    const Aabb before{p.xo - 0.25, p.yo - 0.25, p.zo - 0.25, p.xo + 0.25, p.yo + 0.25, p.zo + 0.25};
    for (const Mob& m : mobs_) {
        if (m.dead() || m.id == p.ownerId || (snowball && m.species->kind != MobKind::Hostile)) continue;
        if (shotMeets(m, now) && !shotMeets(m, before) && std::find(p.pierced.begin(), p.pierced.end(), m.id) == p.pierced.end()) return true;
    }
    return false;
}

// ShulkerBullet.selectNextMoveDirection: the bullet picks the way it flies next, on the block grid, towards the player's block (the block of their
// feet, with their height half again up). Two blocks or more from that block's centre, it takes a free neighbour on an axis that leads it nearer,
// other than the axis it came along (avoidAxis, -1 for none); with none, a random free one (Direction.getRandom, five tries). Close to the target it
// flies straight at it. The steering velocity is 0.15 a tick towards the next point, kept for 10 to 50 ticks (flightSteps).
void shulkerBulletSelect(const Level& level, Projectile& p, const MobTick& in, int avoidAxis, const std::function<int(int)>& roll) {
    // Direction.values(): down, up, north, south, west, east
    static constexpr int kSteps[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    const int tx = fl(in.player[0]), tz = fl(in.player[2]);
    const double yOffset = static_cast<double>(in.playerHeight) * 0.5;
    const int ty = fl(in.player[1] + yOffset);
    double targetX = tx + 0.5, targetY = ty + yOffset, targetZ = tz + 0.5;
    int step = -1;  // the direction it takes (-1: none, when it is close to the target)
    const double cx = tx + 0.5 - p.x, cy = ty + 0.5 - p.y, cz = tz + 0.5 - p.z;
    if (cx * cx + cy * cy + cz * cz >= 4.0) {  // (BlockPos.closerToCenterThan two blocks)
        const int cur[3] = {fl(p.x), fl(p.y), fl(p.z)};
        const auto empty = [&](int dir) { return level.block(cur[0] + kSteps[dir][0], cur[1] + kSteps[dir][1], cur[2] + kSteps[dir][2]) == Block::Air; };
        std::vector<int> options;
        if (avoidAxis != 0) {
            if (cur[0] < tx && empty(5)) options.push_back(5);
            else if (cur[0] > tx && empty(4)) options.push_back(4);
        }
        if (avoidAxis != 1) {
            if (cur[1] < ty && empty(1)) options.push_back(1);
            else if (cur[1] > ty && empty(0)) options.push_back(0);
        }
        if (avoidAxis != 2) {
            if (cur[2] < tz && empty(3)) options.push_back(3);
            else if (cur[2] > tz && empty(2)) options.push_back(2);
        }
        step = roll(6);
        if (options.empty()) {
            for (int attempts = 5; !empty(step) && attempts > 0; --attempts) step = roll(6);
        } else {
            step = options[static_cast<std::size_t>(roll(static_cast<int>(options.size())))];
        }
        targetX = p.x + kSteps[step][0];
        targetY = p.y + kSteps[step][1];
        targetZ = p.z + kSteps[step][2];
    }
    p.shulkerStep = step < 0 ? std::array<int, 3>{0, 0, 0} : std::array<int, 3>{kSteps[step][0], kSteps[step][1], kSteps[step][2]};
    const double xa = targetX - p.x, ya = targetY - p.y, za = targetZ - p.z;
    const double distance = std::sqrt(xa * xa + ya * ya + za * za);
    if (distance == 0.0) {
        p.shulkerDelta = {0.0, 0.0, 0.0};
    } else {
        p.shulkerDelta = {xa / distance * 0.15, ya / distance * 0.15, za / distance * 0.15};
    }
    p.shulkerSteps = 10 + roll(5) * 10;
}

void Mobs::tickShots(const MobTick& in) {
    const Level& level = *in.level;
    const std::function<int(int)> roll = [this](int bound) { return randomInt(bound); };
    for (Projectile& p : shots_) {
        const int pcx = chunkOf(fl(p.x));
        const int pcz = chunkOf(fl(p.z));
        if (in.isChunkRendered && !in.isChunkRendered(pcx, pcz)) {
            p.age = 10000;
            continue;
        }
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        ++p.age;
        if (p.kind == Projectile::Kind::Fangs) {
            // EvokerFangs.tick: it stands where it was raised, bites eight ticks after coming up, and is gone twelve ticks after that. The bite is a
            // box of its own against the player's, six damage scaled by the difficulty (EvokerFangs.damage), and a shout.
            if (p.age == p.warmup + 8) {
                if (mobLogEnabled()) falcon::log::line("mob: a fang bites at %.2f %.2f %.2f\n", p.x, p.y, p.z);
                const double half = 0.5 + static_cast<double>(in.playerWidth) / 2.0;
                if (in.playerTargetable && std::abs(p.x - in.player[0]) < half && std::abs(p.z - in.player[2]) < half && in.player[1] < p.y + 1.5 &&
                    in.player[1] + static_cast<double>(in.playerHeight) > p.y) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x, p.z, 0.5f);
                    if (host_.sound) host_.sound("entity.evoker_fangs.attack", p.x, p.y + 0.2, p.z, 1.0f, 1.0f, true);
                }
            }
            if (p.age > p.warmup + 20) p.age = 100000;
            continue;
        }
        if (p.kind == Projectile::Kind::ShulkerBullet) {
            // ShulkerBullet.tick: while its target lives it steers its velocity towards its way (the delta, grown by 2.5% and kept within one) at a fifth
            // of the difference each tick; with none it falls (gravity 0.04). A hit is four damage and ten seconds of Levitation, and a block destroys it.
            if (!p.shulkerAimed) {  // (the constructor's selectNextMoveDirection, with the shulker's own attach axis unknown: none avoided)
                p.shulkerAimed = true;
                shulkerBulletSelect(level, p, in, -1, roll);
            }
            const bool alive = in.playerTargetable;
            if (alive) {
                for (double& d : p.shulkerDelta) d = std::clamp(d * 1.025, -1.0, 1.0);
                p.vx += (p.shulkerDelta[0] - p.vx) * 0.2;
                p.vy += (p.shulkerDelta[1] - p.vy) * 0.2;
                p.vz += (p.shulkerDelta[2] - p.vz) * 0.2;
            } else {
                p.vy -= 0.04;
            }
            p.x += p.vx;
            p.y += p.vy;
            p.z += p.vz;
            const double tx = in.player[0] - p.x, ty = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - p.y, tz = in.player[2] - p.z;
            const double length = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
            if (in.playerTargetable && length < 0.8) {
                const bool blocked = host_.shieldBlocks && host_.shieldBlocks(p.x - p.vx, p.z - p.vz);
                if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
                if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                if (host_.effectPlayer && !blocked) host_.effectPlayer("levitation", 200, 0);
                if (host_.sound) host_.sound("entity.shulker_bullet.hit", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (mobBlocks(level.block(fl(p.x), fl(p.y), fl(p.z)))) {
                if (host_.sound) host_.sound("entity.shulker_bullet.hit", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (alive) {
                // The server's grid steering (ShulkerBullet.tick, after the move): a step that runs out picks the next way, as does a step into a
                // cell with a solid floor, or one that leaves the target's block line on its axis.
                if (p.shulkerSteps > 0 && --p.shulkerSteps == 0) {
                    const int axis = p.shulkerStep[0] != 0 ? 0 : p.shulkerStep[1] != 0 ? 1 : p.shulkerStep[2] != 0 ? 2 : -1;
                    shulkerBulletSelect(level, p, in, axis, roll);
                }
                const int cur[3] = {fl(p.x), fl(p.y), fl(p.z)};
                if (p.shulkerStep[0] != 0 || p.shulkerStep[1] != 0 || p.shulkerStep[2] != 0) {
                    const int axis = p.shulkerStep[0] != 0 ? 0 : p.shulkerStep[1] != 0 ? 1 : 2;
                    const int next[3] = {cur[0] + p.shulkerStep[0], cur[1] + p.shulkerStep[1], cur[2] + p.shulkerStep[2]};
                    // (Level.loadedAndEntityCanStandOn: the block under the next cell is solid)
                    if (mobBlocks(level.block(next[0], next[1] - 1, next[2]))) {
                        shulkerBulletSelect(level, p, in, axis, roll);
                    } else {
                        const int feet[3] = {fl(in.player[0]), fl(in.player[1]), fl(in.player[2])};
                        if (cur[axis] == feet[axis]) shulkerBulletSelect(level, p, in, axis, roll);
                    }
                }
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Arrow && p.stuck > 0) {
            ++p.stuck;
            // AbstractArrow.shouldFall / startFalling: the block it was in has gone, so it drops with a little of a push.
            if (mobBlocks(level.block(p.inBlock[0], p.inBlock[1], p.inBlock[2]))) continue;
            p.stuck = 0;
            p.age = 0;
            p.vx = static_cast<double>(random()) * 0.2 - 0.1;
            p.vz = static_cast<double>(random()) * 0.2 - 0.1;
        }
        // AbstractHurtingProjectile.tick: a fireball or a skull gathers speed, a tenth of a block a tick more along its way, of which 0.95 is kept (0.8 in water).
        if (p.kind == Projectile::Kind::SmallFireball || p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::DragonFireball ||
            p.kind == Projectile::Kind::WitherSkull) {
            if (const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz); speed > 1.0e-7) {
                const double inertia = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater) ? 0.8 : 0.95;
                const double gain = (speed + 0.1) * inertia / speed;
                p.vx *= gain, p.vy *= gain, p.vz *= gain;
            }
        }
        // Short steps, so a fast arrow does not jump through a wall or a body, and one that hits stops there rather than a block or two past it.
        bool hitBlock = false;
        int hitX = 0, hitY = 0, hitZ = 0;  // (the block, once one is met: the arrow is left just outside it)
        const int steps = std::max(1, static_cast<int>(std::ceil(std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz) / 0.1)));
        for (int step = 0; step < steps && !hitBlock; ++step) {
            const double nextX = p.x + p.vx / steps, nextY = p.y + p.vy / steps, nextZ = p.z + p.vz / steps;
            if (mobBlocks(level.block(fl(nextX), fl(nextY), fl(nextZ)))) {
                hitBlock = true;
                hitX = fl(nextX);
                hitY = fl(nextY);
                hitZ = fl(nextZ);
            } else {
                p.x = nextX, p.y = nextY, p.z = nextZ;
                if (shotArrived(p, in)) break;
            }
        }
        // TargetBlock.onProjectileHit: the block it came to, the face it struck (it was flying along the axis of that face), and the point of
        // the hit -- the arrow's own, just short of the block again, which is the point TargetBlock reads its strength from.
        // A projectile that lands on a block is a game event (GameEvent.PROJECTILE_LAND, from the shot's owner): the wardens near by hear it, and
        // the player's own shot angers them at the player.
        if (hitBlock) hearVibration(hitX + 0.5, hitY + 0.5, hitZ + 0.5, false, playerSurvives_, p.ownerId == projectiles::kPlayerOwner);
        if (hitBlock && host_.projectileHitBlock) {
            const double ax = std::fabs(p.vx), ay = std::fabs(p.vy), az = std::fabs(p.vz);
            const int face = ax >= ay && ax >= az ? (p.vx > 0.0 ? 1 : 0) : ay >= az ? (p.vy > 0.0 ? 3 : 2) : (p.vz > 0.0 ? 5 : 4);
            host_.projectileHitBlock(hitX, hitY, hitZ, face, p.x, p.y, p.z, p.kind == Projectile::Kind::Arrow, p.flame, p);
        }
        if (p.kind == Projectile::Kind::WindCharge) {
            // AbstractWindCharge.onHitEntity: a creature it meets, other than the one that sent it, takes one point from the wind charge (the
            // windCharge source, with a knockback of 0.4), and the charge bursts there. A deflected one is the player's blow, and the kill it makes is
            // the player's, with the breeze_wind_charge as its direct entity (the blowback advancement).
            const Aabb point{p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25};
            bool metCreature = false;
            // Breeze.isInvulnerableTo: a breeze takes no harm from another breeze, and a breeze's charge is one (the source's entity is its owner).
            // The charge still bursts on it, with no blow and no push.
            bool ownerIsBreeze = false;
            for (const Mob& o : mobs_) {
                if (o.id == p.ownerId) ownerIsBreeze = std::string_view(o.species->id) == "breeze";
            }
            for (Mob& m : mobs_) {
                if (m.dead() || m.id == p.ownerId || !shotMeets(m, point)) continue;
                const bool invulnerable = ownerIsBreeze && std::string_view(m.species->id) == "breeze";
                const bool landed = !invulnerable && hurt(m.id, 1.0f, p.x - p.vx, p.z - p.vz, 0.4f, /*byPlayer=*/p.ownerId < 0);
                if (landed && m.dead() && p.ownerId < 0 && host_.playerProjectileKill) {
                    const double reach = std::hypot(m.x - in.player[0], m.z - in.player[2]);  // (the player's position at the kill)
                    host_.playerProjectileKill(std::string(m.species->id), "breeze_wind_charge", reach);
                }
                metCreature = true;
                break;
            }
            // BreezeWindCharge: a point of damage and a hard shove; it bursts on whatever it meets. The player's own charge, once turned back, never
            // meets the player who turned it (Projectile.canHitEntity: not the owner).
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.3;
            const bool met = p.ownerId != projectiles::kPlayerOwner && in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.5 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.3;
            if (met && host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 1.2f);
            if (met || hitBlock || metCreature) {
                if (host_.particle) host_.particle("gust_emitter_small", p.x, p.y, p.z, 1.0, 0.0, 0.0);
                if (host_.sound) host_.sound("entity.breeze.wind_burst", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Potion) {
            // ThrownSplashPotion: it breaks on a block or a body, and a player within four blocks of it gets what it holds.
            const double dx = in.player[0] - p.x, dy = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - p.y, dz = in.player[2] - p.z;
            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (hitBlock || distance < 0.8 || p.age > 100) {
                if (in.playerTargetable && distance < 4.0 && host_.arrowEffects) host_.arrowEffects(p.effects);
                if (host_.sound) host_.sound("entity.splash_potion.break", p.x, p.y, p.z, 1.0f, 1.0f, true);
                if (host_.particle) host_.particle("splash", p.x, p.y, p.z, 0.0, 0.0, 0.0);
                p.age = 100000;
            }
            p.vx *= 0.99;
            p.vy = p.vy * 0.99 - 0.05;
            p.vz *= 0.99;
            continue;
        }
        if (p.kind == Projectile::Kind::Spit) {
            // LlamaSpit: a point of damage on what it meets, a heavy fall, and it is seen as the specks it leaves.
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.25;
            const bool met = in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.25 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.25;
            if (met && host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
            if (host_.particle) host_.particle("poof", p.x, p.y, p.z, 0.0, 0.0, 0.0);
            if (met || hitBlock || p.age > 100) p.age = 100000;
            // LlamaSpit.tick: a spit that is in water is discarded, before it moves on (isInWater). Falcon looks at the cell it is in.
            else if (blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater)) p.age = 100000;
            p.vx *= 0.99;
            p.vy = p.vy * 0.99 - 0.06;
            p.vz *= 0.99;
            continue;
        }
        if (p.kind == Projectile::Kind::Trident) {
            // ThrownTrident from a mob: eight points to what it meets, and it stands where it lands (nobody may pick it up).
            if (p.stuck > 0) {
                ++p.stuck;
                continue;
            }
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.25;
            const bool met = in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.25 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.25;
            if (met) {
                if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.3f);
                if (host_.sound) host_.sound("item.trident.hit", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (hitBlock) {
                p.stuck = 1;
                p.inBlock = {hitX, hitY, hitZ};
                p.vx = p.vy = p.vz = 0.0;
                if (host_.sound) host_.sound("item.trident.hit_ground", p.x, p.y, p.z, 1.0f, 1.0f, true);
            } else {
                p.vx *= 0.99;
                p.vy = p.vy * 0.99 - 0.05;
                p.vz *= 0.99;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Snowball) {
            // Snowball.onHitEntity: a push for any monster, three damage for a blaze, and it breaks on what it meets.
            bool met = false;
            for (const Mob& m : mobs_) {
                if (m.dead() || m.species->kind != MobKind::Hostile || !m.box().intersects({p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25})) continue;
                const int id = m.id;
                if (std::string_view(m.species->id) == "blaze") hurt(id, p.damage, p.x - p.vx, p.z - p.vz, 0.4f, false);
                else push(id, 0.4f, -p.vx, -p.vz);
                met = true;
                break;
            }
            if (met || hitBlock || p.age > 100) {
                if (host_.particle) host_.particle("item_snowball", p.x, p.y, p.z, 0.0, 0.0, 0.0);
                p.age = 100000;
            }
            p.vx *= 0.99;
            p.vy = p.vy * 0.99 - 0.03;
            p.vz *= 0.99;
            continue;
        }
        if (p.kind == Projectile::Kind::WitherSkull) {
            // WitherSkull.onHit: eight damage and Wither II, and a small blast where it lands.
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.3;
            const bool met = in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.3 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.3;
            if (met) {
                const bool blocked = host_.shieldBlocks && host_.shieldBlocks(p.x - p.vx, p.z - p.vz);
                if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.3f);
                if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                if (host_.effectPlayer && !blocked && in.difficulty >= 2) host_.effectPlayer("wither", in.difficulty >= 3 ? 800 : 200, 1);
            }
            if (met || hitBlock) {
                if (host_.explode && in.mobGriefing) host_.explode(p.x, p.y, p.z, 1.0f);
                p.age = 100000;
            }
            continue;
        }
        // The player's own arrow (projectiles::kPlayerOwner, a negative id): what it meets is a mob, and the blow counts as the player's
        // (Mobs::hurt's byPlayer, so a kill drops its loot and pays its experience exactly as a blow by hand does). A piercing arrow goes
        // through the body and on to the next.
        // (nobody's shot -- owner 0, a dispenser's -- meets creatures as well, and the kill is not the player's)
        // EnderMan.hurtServer: a projectile never reaches it; it is somewhere else before the arrow gets there.
        if (in.level != nullptr) {
            const Aabb dodge{p.x - 1.0, p.y - 1.0, p.z - 1.0, p.x + 1.0, p.y + 1.0, p.z + 1.0};
            for (Mob& m : mobs_) {
                if (m.dead() || m.id == p.ownerId || (m.species->traits & kMobTeleports) == 0 || !dodge.intersects(m.box())) continue;
                dodgeShot(*this, m, in);
            }
        }
        const bool mobArrow = p.ownerId > 0 && p.kind == Projectile::Kind::Arrow;  // (a skeleton's arrow meets whatever stands in its way)
        if (p.ownerId <= 0 || mobArrow) {
            const Aabb point{p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25};
            bool blast = false;  // a large fireball goes off where it met a creature (LargeFireball.onHit, which runs for an entity hit too)
            for (Mob& m : mobs_) {
                if (m.dead() || m.id == p.ownerId || !shotMeets(m, point) || std::find(p.pierced.begin(), p.pierced.end(), m.id) != p.pierced.end()) continue;
                if (m.dragonState && p.kind == Projectile::Kind::Arrow && dragonSits(m.dragonPhase)) {  // (AbstractDragonSittingPhase.onHurt: it burns the arrow and takes nothing)
                    p.flame = true;
                    p.vx *= -0.1;
                    p.vy *= -0.1;
                    p.vz *= -0.1;
                    break;
                }
                // Breeze.deflection: every projectile but its own wind charge bounces off the breeze (the deflects_projectiles tag is the breeze
                // alone), the way ProjectileDeflection.REVERSE sends it: its motion is multiplied by -0.5.
                if (p.kind != Projectile::Kind::WindCharge && std::string_view(m.species->id) == "breeze") {
                    p.vx *= -0.5;
                    p.vy *= -0.5;
                    p.vz *= -0.5;
                    if (host_.sound) host_.sound("entity.breeze.deflect", p.x, p.y, p.z, 1.0f, 1.0f, true);
                    break;
                }
                // AbstractArrow.onHitEntity: the damage is the arrow's own base damage times the speed it still has, and a critical arrow
                // (a full draw) gains a random part of half of it again.
                const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                if (p.crit) amount += static_cast<float>(randomInt(static_cast<int>(amount) / 2 + 2));
                const bool fireball = p.kind == Projectile::Kind::SmallFireball;
                const bool dragonFire = p.kind == Projectile::Kind::DragonFireball;  // (its blow is the fireball's own damage, and it sets nothing alight)
                // (LargeFireball.onHitEntity: a flat six, too, whatever speed it has gathered on the way)
                if (fireball || dragonFire || p.kind == Projectile::Kind::LargeFireball) amount = p.damage;
                // LivingEntity.hurt's own 0.4 knockback, then AbstractArrow.doKnockback's punch once the hit counted: a push along the arrow's horizontal
                // motion of level * 0.6 * (1 - knockback resistance), and a lift of 0.1. It goes straight into the velocity (Entity.push), not through LivingEntity.knockback.
                m.killedByFireball = p.kind == Projectile::Kind::LargeFireball && p.ownerId < 0;
                // The blow as the death's tables see it: a mob's arrow is its shooter's (attacker: skeleton), and the projectile is the direct attacker.
                const Mob* shooter = p.ownerId > 0 ? find(p.ownerId) : nullptr;
                m.killAttacker = shooter != nullptr ? std::string(shooter->species->id) : std::string();
                m.killDirect = p.kind == Projectile::Kind::Arrow ? "arrow" : (p.kind == Projectile::Kind::SmallFireball || p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::DragonFireball) ? "fireball" : "projectile";
                const bool landed = hurt(m.id, amount, p.x - p.vx, p.z - p.vz, 0.4f, /*byPlayer=*/p.ownerId < 0);
                m.killAttacker.clear();
                m.killDirect.clear();
                if (landed && m.dead() && p.ownerId < 0 && p.kind == Projectile::Kind::Arrow) {
                    // (a piercing arrow keeps every body it has killed: KilledByArrowTrigger gets that whole list)
                    p.killed.push_back(std::string(m.species->id));
                    const double reach = std::hypot(m.x - in.player[0], m.z - in.player[2]);  // (the player's position at the kill: the origin of a distance)
                    if (host_.arrowKill) host_.arrowKill(std::string(m.species->id), p.fromCrossbow, p.killed, reach);
                }
                if (landed && m.dead() && p.ownerId < 0 && (p.kind == Projectile::Kind::SmallFireball || p.kind == Projectile::Kind::LargeFireball) && host_.playerProjectileKill) {
                    // (a fireball the player threw, or sent back, that leaves the mob dead is the player's kill, as an arrow is)
                    const double reach = std::hypot(m.x - in.player[0], m.z - in.player[2]);
                    host_.playerProjectileKill(std::string(m.species->id), p.kind == Projectile::Kind::LargeFireball ? "fireball" : "small_fireball", reach);
                }
                if (landed && p.ownerId < 0 && p.kind == Projectile::Kind::Arrow && host_.playerArrowHurt) host_.playerArrowHurt(amount, p.spectral);
                // SpectralArrow.doPostHurtEffects: a spectral arrow that hurt a living thing gives it the glowing effect for its 200 ticks (the outline).
                if (landed && p.spectral && !m.dead()) addEffect(m.id, "glowing", 200, 0);
                m.killedByFireball = false;
                if (landed && p.knockback > 0.0f) {
                    const double horizontal = std::sqrt(p.vx * p.vx + p.vz * p.vz);
                    const double resist = 1.0 - static_cast<double>(meleeKnockbackResistance(m.species->id));
                    if (horizontal > 0.0 && resist > 0.0) {
                        const double scale = static_cast<double>(p.knockback) * 0.6 * resist / horizontal;
                        m.vx += p.vx * scale;
                        m.vy += 0.1;
                        m.vz += p.vz * scale;
                    }
                }
                if (p.flame || fireball) m.burn = std::max(m.burn, 100);
                if (dragonFire && host_.dragonBreath) host_.dragonBreath(p.x, p.y, p.z);  // (flame: four seconds alight, as fire aspect's own)
                for (const MobEffectSpec& spec : p.effects) addEffect(m.id, spec.id, spec.duration, spec.amplifier);
                // AbstractArrow.onHitEntity: an arrow plays its own soundEvent (ARROW_HIT, or CROSSBOW_HIT for a crossbow's arrow) where it hits
                // anything; ARROW_HIT_PLAYER is only the player's own packet, so a mob gets the arrow's sound, not that one.
                const char* hitSound = p.kind != Projectile::Kind::Arrow ? "entity.arrow.hit_player" : p.fromCrossbow ? "item.crossbow.hit" : "entity.arrow.hit";
                if (host_.sound) host_.sound(hitSound, p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
                if (p.pierce > 0) {
                    --p.pierce;
                    p.pierced.push_back(m.id);
                    continue;  // (through it, to the next body)
                }
                p.age = 100000;  // (gone)
                blast = p.kind == Projectile::Kind::LargeFireball;
                break;
            }
            // (after the list of creatures is done: a blast kills and moves them)
            if (blast && host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
            if (p.age > 600) continue;
        }
        // The player: the arrow's point within the box (a little larger than it).
        if (in.playerTargetable && p.ownerId >= 0) {
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.2;
            if (std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.2 && p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.2) {
                const bool blocked = host_.shieldBlocks && host_.shieldBlocks(p.x - p.vx, p.z - p.vz);
                if (p.kind == Projectile::Kind::Arrow) {
                    const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                    const float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(amount, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    // AbstractArrow.onHitEntity: an arrow that hurt the living thing stays in it, unless it pierces (a blocked one did not hurt).
                    if (!blocked && p.pierce <= 0 && host_.arrowStuckInPlayer) host_.arrowStuckInPlayer();
                    p.age = 100000;  // (gone)
                    if (host_.arrowEffects && !blocked && !p.effects.empty()) host_.arrowEffects(p.effects);
                    if (host_.sound) host_.sound("entity.arrow.hit_player", in.player[0], in.player[1], in.player[2], 1.0f, 1.0f, true);
                } else if (p.kind == Projectile::Kind::DragonFireball) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    if (host_.dragonBreath) host_.dragonBreath(p.x, p.y, p.z);
                    p.age = 100000;
                } else if (p.kind == Projectile::Kind::SmallFireball) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    if (host_.burnPlayer && !blocked) host_.burnPlayer(100);
                    p.age = 100000;
                } else if (p.kind == Projectile::Kind::LargeFireball) {
                    // LargeFireball.onHitEntity: a blow of the fireball's own six, then LargeFireball.onHit's blast of its power where it met the
                    // player (the explosion is made here, not at the end of the loop, because this path ends the shot's turn with a continue).
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
                    p.age = 100000;
                } else {
                    hitBlock = true;  // a ghast's fireball goes off on the player
                }
                continue;
            }
        }
        if (hitBlock) {
            if (p.kind == Projectile::Kind::Arrow) {
                p.stuck = 1;
                p.inBlock = {hitX, hitY, hitZ};
                p.flight = {p.vx, p.vy, p.vz};
                p.vx = p.vy = p.vz = 0.0;
                p.xo = p.x, p.yo = p.y, p.zo = p.z;
                // An arrow that stays in a block presses a wooden button there (ButtonBlock.entityInside), whoever shot it.
                if (host_.arrowInBlock) host_.arrowInBlock(hitX, hitY, hitZ);
                if (host_.sound) host_.sound("entity.arrow.hit", p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
            } else if (p.kind == Projectile::Kind::LargeFireball) {
                if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
                p.age = 100000;
            } else if (p.kind == Projectile::Kind::DragonFireball) {
                if (host_.dragonBreath) host_.dragonBreath(p.x, p.y, p.z);  // (DragonFireball.onHit: no blast, only the cloud)
                p.age = 100000;
            } else {
                // SmallFireball.onHitBlock: a fire in the cell it came from (a creature's only where creatures may change the world).
                if (host_.lightFire && (p.ownerId <= 0 || in.mobGriefing)) host_.lightFire(fl(p.x), fl(p.y), fl(p.z));
                p.age = 100000;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Arrow) {
            const bool wet = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater);
            const double drag = wet ? 0.6 : 0.99;
            p.vx *= drag;
            p.vy = p.vy * drag - 0.05;
            p.vz *= drag;
        }
    }
    shots_.erase(std::remove_if(shots_.begin(), shots_.end(),
                                [](const Projectile& p) { return p.age >= 10000 || (p.stuck == 0 && p.age > 600) || p.stuck > 1200; }),
                 shots_.end());
}

// ---------------------------------------------------------------------------------------------------------------

}  // namespace falcon
