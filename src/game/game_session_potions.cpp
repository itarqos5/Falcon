#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/projectile_rules.hpp"

#include <algorithm>
#include <cmath>

// GameSession: potions. A brewed potion carries its effects in the bottle (ItemStack::potion, from the game's potion types in
// world/potions.hpp), so a sip of one applies them; a splash potion is not drunk but thrown (SplashPotionItem.use), and what it
// breaks on turns it into the effects for whoever stood within four blocks of it (ThrownPotion.splash).

namespace falcon {

using namespace session;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPotionHalf = 0.125;  // the bottle's own box (ThrownPotion is a quarter of a block across)

// AbstractThrownPotion.onHit: how far a body's box is from the bottle's box where it broke. The body's box is grown by ProjectileUtil.computeMargin
// (up to 0.3 once the bottle has flown a while), and the distance is AABB.distanceToSqr(AABB) taken as a root: per axis, the gap between the two
// boxes, squared and added up. Touching boxes give 0.
double splashGap(double x, double y, double z, int age, const Aabb& body) {
    const double margin = std::clamp(static_cast<double>(age - 2) / 20.0, 0.0, 0.3);
    const double at[3] = {x, y, z};
    double sq = 0.0;
    for (int axis = 0; axis < 3; ++axis) {
        const double lo = body.min(axis) - margin, hi = body.max(axis) + margin;
        const double gap = std::max({lo - (at[axis] + kPotionHalf), at[axis] - kPotionHalf - hi, 0.0});
        sq += gap * gap;
    }
    return std::sqrt(sq);
}

// getDefaultGravity: ThrowableProjectile 0.03 (snowball, egg, pearl), AbstractThrownPotion 0.05, ThrownExperienceBottle 0.07; a wind charge flies level.
double gravityOf(const std::string& throwable) {
    if (throwable.empty()) return 0.05;
    if (throwable == "experience_bottle") return 0.07;
    return throwable == "wind_charge" ? 0.0 : 0.03;
}
constexpr double kPotionDrag = 0.99;      // Projectile.tick: 1% of the flight is lost a tick, 20% under water
constexpr double kPotionWaterDrag = 0.8;
constexpr int kPotionMaxAge = 2400;  // two minutes in the air with nothing hit: it breaks where it is

double radians(float degrees) { return static_cast<double>(degrees) * kPi / 180.0; }

}  // namespace

// LivingEntity.addEffect for each effect the bottle holds. A sip is at full length (PotionContents.forEachEffect); a splash gives each
// body a share of it by how close it stood, and the instant ones are applied at that share too (InstantHealthMobEffect's four points a
// level, InstantDamageMobEffect's six, SaturationMobEffect's point of food, all times the share: applyInstantenousEffect).
void GameSession::applyPotionEffects(const PotionContents& contents, double distance) {
    const float scale = splashScale(distance);
    if (scale <= 0.0f) return;
    if (distance <= 0.0) falcon::log::line("drank a potion of %s: %zu effect(s)\n", contents.type.c_str(), contents.effects.size());  // (a test aid)
    for (const MobEffectSpec& spec : contents.effects) {
        if (spec.probability < 1.0f && randomFloat() >= spec.probability) continue;
        if (distance <= 0.0) {  // a sip: the whole of it
            addEffect(spec.id, spec.duration, spec.amplifier, spec.showIcon);
            continue;
        }
        const int amplifier = std::min(spec.amplifier, 10);
        if (spec.id == "instant_health" || spec.id == "instant_damage" || spec.id == "saturation") {
            if (remote_ || dead_) continue;
            if (spec.id == "instant_health") {
                vitals_.health = std::min(vitals_.maxHealth, vitals_.health + static_cast<float>(4 << amplifier) * scale);
            } else if (spec.id == "instant_damage") {
                hurt(static_cast<float>(6 << amplifier) * scale, false, true, DamageKind::Generic, "magic");
            } else {
                vitals_.food = std::min(20, vitals_.food + static_cast<int>(static_cast<float>(amplifier + 1) * scale));
                vitals_.saturation = std::min(static_cast<float>(vitals_.food), vitals_.saturation + static_cast<float>(amplifier + 1) * scale);
            }
            continue;
        }
        // An effect too short to notice is not given at all (ThrownPotion.splash only adds one with more than 20 ticks left).
        const int ticks = splashDuration(spec.duration, distance);
        if (ticks > 0) addEffect(spec.id, ticks, spec.amplifier, spec.showIcon);
    }
}

// BottleItem.use: a glass bottle dipped in a water source becomes a bottle of water (a potion stack that holds "water", which is what a
// brewing recipe starts from). In creative the glass bottle stays and the water bottle is put in the inventory, as the game's
// ItemUtils.createFilledResult does.
bool GameSession::fillBottle(ItemStack& stack, bool offhand) {
    (void)offhand;
    if (remote_ || stack.isEmpty() || stack.type().name != "glass_bottle") return false;
    // BottleItem.use, first: a dragon's breath cloud within two blocks of the player fills the bottle with its breath, not with water. The cloud
    // is the dragon's (its owner is an EnderDragon: a perched dragon's flame too) and its radius drops by half a block. The cloud's box is its
    // radius across and half a block high, from its foot up; the player's box is grown by two blocks, as BottleItem's inflate(2.0) does.
    const Aabb me = player_.boundingBox();
    for (PotionCloud& cloud : clouds_) {
        if (!cloud.dragonBreath && !cloud.flame) continue;
        const double r = static_cast<double>(cloud.radius);
        if (me.minX - 2.0 > cloud.x + r || me.maxX + 2.0 < cloud.x - r || me.minY - 2.0 > cloud.y + 0.5 || me.maxY + 2.0 < cloud.y ||
            me.minZ - 2.0 > cloud.z + r || me.maxZ + 2.0 < cloud.z - r) {
            continue;
        }
        const auto breath = itemRegistry().find("dragon_breath");
        if (!breath) return false;
        cloud.radius -= 0.5f;  // (AreaEffectCloud.setRadius(getRadius() - 0.5))
        ItemStack bottle(*breath, 1);
        const std::array<double, 3> at = {player_.x, player_.y, player_.z};
        addStat("used/glass_bottle");  // BottleItem.turnBottleIntoItem: Stats.ITEM_USED for the bottle
        playWorldSound("item.bottle.fill_dragonbreath", SoundSource::Neutral, 1.0f, 1.0f, &at);  // (the player's place, as level.playSound(null, player))
        if (creative()) {
            if (!inventory_.add(bottle)) dropFromPlayer(bottle);
            return true;
        }
        stack.shrink(1);
        if (stack.isEmpty()) {
            stack = std::move(bottle);
        } else if (!inventory_.add(bottle)) {
            dropFromPlayer(bottle);
        }
        return true;
    }
    const Level& world = renderer_.level();
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    // BottleItem on a cauldron: one of its levels of water goes into the bottle (CauldronInteraction's own WATER entry, through
    // AbstractCauldronBlock.useItemOn, which comes before the water a bottle is otherwise dipped in).
    if (useCauldron(eye, look, offhand)) {
        addStat("used/glass_bottle");  // CauldronInteractions: a bottle dipped in a cauldron is Stats.ITEM_USED, as one dipped in a source is
        return true;
    }
    // The first water source along the look, five blocks out (BottleItem looks at the fluid it is dipped in; the same reach as a bucket).
    std::array<int, 3> found = {-1, -1, -1};
    std::array<int, 3> previous = {static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2]))};
    for (double t = 0.0; t <= kReach; t += 0.02) {
        const std::array<int, 3> cell = {static_cast<int>(std::floor(eye[0] + look[0] * t)), static_cast<int>(std::floor(eye[1] + look[1] * t)),
                                         static_cast<int>(std::floor(eye[2] + look[2] * t))};
        if (cell == previous) continue;
        if (cell[1] < kMinY || cell[1] >= kMaxY) break;
        const Block block = world.block(cell[0], cell[1], cell[2]);
        if (registry_->isAir(block)) {
            previous = cell;
            continue;
        }
        const StateInfo& info = registry_->state(block);
        if (!info.has(kStateLiquid)) break;  // a solid block is where the look stops
        if (info.has(kStateWater) && info.fluidLevel == 0) {  // (a source: flowing water cannot be dipped in)
            found = cell;
            break;
        }
        previous = cell;
    }
    if (found[0] < 0) return false;
    const auto bottle = itemRegistry().find("potion");
    if (!bottle) return false;
    ItemStack water(*bottle, 1);
    water.potion = makePotionContents("water");
    water.tintColor = water.potion.color;
    const std::array<double, 3> where = {found[0] + 0.5, found[1] + 0.5, found[2] + 0.5};
    addStat("used/glass_bottle");  // BottleItem.turnBottleIntoItem: Stats.ITEM_USED for the bottle
    playWorldSound("item.bottle.fill", SoundSource::Players, 1.0f, 1.0f, &where);
    if (creative()) {
        if (!inventory_.add(water)) dropFromPlayer(water);
        return true;
    }
    stack.shrink(1);
    if (stack.isEmpty()) {
        stack = std::move(water);  // (the glass bottle becomes the bottle of water)
    } else if (!inventory_.add(water)) {
        dropFromPlayer(water);
    }
    return true;
}

// SplashPotionItem.use: a splash (or lingering) potion is thrown out of the eye at half a block a tick, twenty degrees up
// (ThrownPotion's shootFromRotation), with the little scatter a throw has; the bottle is used up (not in creative).
bool GameSession::throwPotion(ItemStack& stack, bool offhand) {
    (void)offhand;
    if (remote_ || stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    if (name != "splash_potion" && name != "lingering_potion") return false;
    const PotionContents contents = potionOfStack(stack);
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    LocalPotion potion;
    potion.contents = contents;
    potion.item = stack.item;
    potion.dimension = dimension_;
    potion.x = eye[0] + look[0] * 0.3;
    potion.y = eye[1] - 0.1;
    potion.z = eye[2] + look[2] * 0.3;
    potion.xo = potion.x;
    potion.yo = potion.y;
    potion.zo = potion.z;
    // shootFromRotation(player, pitch, yaw, -20, 0.5, 1): the way the player looks, twenty degrees up, normalised, scattered by a
    // triangle of a hundredth either way, then scaled to half a block a tick.
    const double yaw = radians(player_.yaw), pitch = radians(player_.pitch - 20.0f);
    double dir[3] = {-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (length > 0.0) {
        for (double& d : dir) d /= length;
    }
    for (double& d : dir) d = (d + static_cast<double>(randomFloat() - randomFloat()) * 0.0172275) * 0.5;
    potion.vx = dir[0];
    potion.vy = dir[1];
    potion.vz = dir[2];
    potions_.push_back(std::move(potion));
    playWorldSound("entity.splash_potion.throw", SoundSource::Players, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f) + 0.1f);
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

// One game tick of every bottle in the air (Projectile.tick with ThrowableProjectile's fall): it steps, breaks on what it runs into —
// a block, a mob, or the floor of the world — and is slowed and falls the rest of the time.
void GameSession::tickPotions() {
    if (potions_.empty()) return;
    for (auto it = potions_.begin(); it != potions_.end();) {
        LocalPotion& p = *it;
        if (p.dimension != dimension_) {  // (a bottle left behind in another dimension is gone with the world it was in)
            it = potions_.erase(it);
            continue;
        }
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        ++p.age;
        const int blockX = static_cast<int>(std::floor(p.x)), blockZ = static_cast<int>(std::floor(p.z));
        if (p.throwable == "ender_eye") {
            // EyeOfEnder.tick from vanilla 26.3: move first, then gently
            // adjust horizontal speed toward the signal target and choose the
            // vertical direction from the target height.
            const double nx = p.x + p.vx, ny = p.y + p.vy, nz = p.z + p.vz;
            if (p.hasTarget) {
                const double dx = p.targetX - nx, dz = p.targetZ - nz;
                const double horizontal = std::sqrt(dx * dx + dz * dz);
                if (horizontal > 1.0e-9) {
                    const double oldHorizontal = std::sqrt(p.vx * p.vx + p.vz * p.vz);
                    double wantedSpeed = oldHorizontal + (horizontal - oldHorizontal) * 0.0025;
                    double movementY = p.vy;
                    if (horizontal < 1.0) {
                        wantedSpeed *= 0.8;
                        movementY *= 0.8;
                    }
                    const double wantedMovementY = ny - p.vy < p.targetY ? 1.0 : -1.0;
                    p.vx = dx / horizontal * wantedSpeed;
                    p.vz = dz / horizontal * wantedSpeed;
                    p.vy = movementY + (wantedMovementY - movementY) * 0.015;
                }
            }
            p.x = nx;
            p.y = ny;
            p.z = nz;
            if (particles_.hasSprites("portal")) {
                eyeTrail(nx, ny, nz, p.vx, p.vy, p.vz);
            }
            if (p.age > 80) {
                breakThrowable(p);
                it = potions_.erase(it);
                continue;
            }
            ++it;
            continue;
        }
        if (!renderer_.level().isLoaded(blockX, blockZ)) {  // (a bottle that flew into a chunk that is not there waits where it is)
            ++it;
            continue;
        }
        // The tick's flight in short steps, stopping outside what it meets: one long step ends inside the ground or past a wall, and a
        // wind charge that bursts inside the ground pushes nobody (the crouching thrower's did: their eye is lower).
        bool hit = false;
        const Level& world = renderer_.level();
        const int steps = std::max(1, static_cast<int>(std::ceil(std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz) / 0.1)));
        for (int step = 0; step < steps && !hit; ++step) {
        const double nextX = p.x + p.vx / steps, nextY = p.y + p.vy / steps, nextZ = p.z + p.vz / steps;
        const Aabb box = {nextX - kPotionHalf, nextY - kPotionHalf, nextZ - kPotionHalf, nextX + kPotionHalf, nextY + kPotionHalf, nextZ + kPotionHalf};
        for (int cy = static_cast<int>(std::floor(box.minY)); cy <= static_cast<int>(std::floor(box.maxY)) && !hit; ++cy) {
            for (int cx = static_cast<int>(std::floor(box.minX)); cx <= static_cast<int>(std::floor(box.maxX)) && !hit; ++cx) {
                for (int cz = static_cast<int>(std::floor(box.minZ)); cz <= static_cast<int>(std::floor(box.maxZ)) && !hit; ++cz) {
                    if (cy < kMinY) {
                        hit = true;  // the floor of the world
                        break;
                    }
                    const Block block = world.block(cx, cy, cz);
                    // Water is what every thrown thing flies through: ProjectileUtil.getHitResultOnMoveVector (ThrowableProjectile.tick) clips with
                    // ClipContext.Fluid.NONE, so the water is not a thing the flight meets. That covers a bottle, a snowball, an egg and a pearl
                    // (ThrowableItemProjectile), and a wind charge (AbstractWindCharge is an AbstractHurtingProjectile).
                    if (registry_->isAir(block) || FluidSimulator::waterAt(block).water) continue;
                    const VoxelShape shape = collisionShapes().shape(block);
                    if (!shape.empty() && shape.intersects(box, cx, cy, cz)) hit = true;
                }
            }
        }
        // EndGatewayBlock.entityInside: a pearl goes through a gateway that is not cooling down - the way one is used, since a body does not fit between
        // its bedrock. The pearl comes out over the ground at the far end and breaks there, taking its thrower with it.
        if (!hit && dimension_ == 2 && p.throwable == "ender_pearl" && enterGatewayWithPearl(p, box)) {
            hit = true;
            break;
        }
        if (!hit && mobSim_) {
            for (const Mob& m : mobSim_->mobs()) {
                if (!m.dead() && box.intersects(m.box())) {
                    hit = true;
                    break;
                }
            }
        }
        if (!hit) p.x = nextX, p.y = nextY, p.z = nextZ;
        }
        const int bx = static_cast<int>(std::floor(p.x)), by = static_cast<int>(std::floor(p.y)), bz = static_cast<int>(std::floor(p.z));
        const bool water = by >= kMinY && by < kMaxY && FluidSimulator::waterAt(world.block(bx, by, bz)).water;
        // A wind charge keeps its speed: AbstractWindCharge.getInertia and getLiquidInertia are 1.0, and its acceleration power is 0
        // (AbstractHurtingProjectile.applyInertia), so it neither slows in the air nor in water.
        const double drag = p.throwable == "wind_charge" ? 1.0 : water ? kPotionWaterDrag : kPotionDrag;
        p.vx *= drag;
        p.vz *= drag;
        p.vy = p.vy * drag - gravityOf(p.throwable);
        // AbstractWindCharge.tick: a wind charge that is thirty blocks above the top of the world bursts there. It has no two-minute limit
        // (only a thrown bottle, snowball or pearl is given one here).
        if (!hit && p.throwable == "wind_charge" && std::floor(p.y) > kMaxY - 1 + 30) hit = true;
        if (hit || (p.age > kPotionMaxAge && p.throwable != "wind_charge")) {
            if (hit) {
                if (p.throwable.empty()) splashPotion(p);
                else breakThrowable(p);
            }
            it = potions_.erase(it);
            continue;
        }
        ++it;
    }
}

bool GameSession::enterGatewayWithPearl(LocalPotion& pearl, const Aabb& box) {
    if (remote_) return false;
    for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX)); ++x) {
        for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY)); ++y) {
            for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ)); ++z) {
                const Block block = renderer_.level().block(x, y, z);
                if (registry_->isAir(block) || registry_->type(block).name != "end_gateway") continue;
                BlockStorage& gateway = storages_.ensure({x, y, z}, StorageKind::EndGateway);
                std::array<double, 3> destination{};
                if (gateway.gatewayCooldown > 0 || !endGatewayDestination(x, y, z, destination)) continue;
                gateway.gatewayCooldown = 40;
                pearl.x = destination[0];
                pearl.y = destination[1];
                pearl.z = destination[2];
                pearl.throughGateway = true;
                return true;
            }
        }
    }
    return false;
}

// The creatures within four blocks of a splash, each by how close it stood.
void GameSession::splashMobs(const PotionContents& contents, double x, double y, double z, int age) {
    if (mobSim_ == nullptr || contents.effects.empty()) return;
    std::vector<std::pair<int, double>> near;  // (the ids first: a potion of harming takes some out of the list)
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead()) continue;
        const double distance = splashGap(x, y, z, age, m.box());
        if (distance < kSplashRadius) near.emplace_back(m.id, distance);
    }
    for (const auto& [id, distance] : near) {
        for (const MobEffectSpec& spec : contents.effects) mobSim_->addEffect(id, spec.id, splashDuration(spec.duration, distance), spec.amplifier, splashScale(distance));
        // A potion of harming that leaves the creature dead is the player's kill (ThrownPotion's owner is the killer): the kill statistics and
        // player_killed_entity, as a blow gives them.
        if (const Mob* killed = mobSim_->find(id); killed != nullptr && killed->dead() && killed->species != nullptr) {
            const std::string species(killed->species->id);
            ++stats_["custom/mob_kills"];
            ++stats_["killed/" + species];
            advancementEvent("player_killed_entity", species);
        }
    }
}

// AreaEffectCloud's defaults (radius 3) with no potion in it: it shrinks over the 600 ticks its radius is worked out for (tickPotionClouds).
void GameSession::summonAreaEffectCloud(double x, double y, double z) {
    clouds_.push_back({PotionContents{}, x, y, z, 3.0f, 0, dimension_, {}});
}

// DragonFireball.onHit: the breath cloud is made where the fireball went off, moved to the nearest living thing within four blocks of it (and
// closer than four). It starts at radius 3 and grows to 7 over its 600 ticks, and hurts what is in it with instant damage of level II.
// (Its own particle and sound are not drawn yet.)
void GameSession::dragonFireballBreath(double x, double y, double z) {
    double cx = x, cy = y, cz = z, nearest = 16.0;
    const auto consider = [&](double ex, double ey, double ez) {
        if (std::abs(ex - x) > 4.0 || std::abs(ey - y) > 2.0 || std::abs(ez - z) > 4.0) return;
        const double d = (ex - x) * (ex - x) + (ey - y) * (ey - y) + (ez - z) * (ez - z);
        if (d >= nearest) return;
        nearest = d;
        cx = ex;
        cy = ey;
        cz = ez;
    };
    if (!dead_) consider(player_.x, player_.y, player_.z);
    if (mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead()) consider(m.x, m.y, m.z);
        }
    }
    PotionContents breath;
    breath.effects.push_back(MobEffectSpec{"instant_damage", 1, 1});  // (MobEffectInstance(INSTANT_DAMAGE, 1, 1): one tick of it, level II)
    clouds_.push_back({breath, cx, cy, cz, 3.0f, 0, dimension_, {}, 4.0f / 600.0f, true, 620});  // (its 20-tick wait and its 600-tick duration)
    // LevelEvent.PARTICLES_DRAGON_FIREBALL_SPLASH (2006), made from the block the fireball went off in (BlockPos, so whole-block origin): 200 breath
    // particles, each at a random angle and a random distance out to 4, thrown up 0.01 to 0.51. The distance is the PowerParticleOption's power
    // (DragonBreathParticle.Provider: Particle.setPower), which scales the speed the particle starts with. (The game's sound is not played here.)
    levelEventParticles(2006, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)), 1);
}

// AreaEffectCloud.serverTick: it waits half a second, then shrinks over thirty, giving whoever stands in it the whole of each timed effect
// (a copy of the instance, not a share: the 26.3 bytecode has no division) and half of an instant effect, once a second, losing half a block of
// radius each time it does.
void GameSession::tickPotionClouds() {
    for (PotionCloud& cloud : clouds_) {
        if (cloud.dimension != dimension_) continue;
        ++cloud.age;
        // AreaEffectCloud.waitTime: 20 ticks by default (a dragon's breath, the perched dragon's flame, a /summon), 10 for a thrown lingering potion's
        // cloud (ThrownLingeringPotion) and a creeper's. While it waits it puts its particles out small and still and gives no effect.
        const bool potionCloud = !cloud.dragonBreath && !cloud.flame && !cloud.contents.effects.empty();
        const bool waiting = cloud.age < (potionCloud ? 10 : 20);
        // AreaEffectCloud.serverTick: the radius is only worked on once the wait is over (it returns first while isWaiting), so the cloud holds its
        // radius for the whole wait.
        if (!waiting) cloud.radius += cloud.radiusPerTick;
        const std::uint32_t colour = cloud.contents.color;
        const std::array<float, 3> rgb = {static_cast<float>((colour >> 16) & 0xFFu) / 255.0f, static_cast<float>((colour >> 8) & 0xFFu) / 255.0f,
                                          static_cast<float>(colour & 0xFFu) / 255.0f};
        const int count = waiting ? 2 : static_cast<int>(std::ceil(3.14159265f * cloud.radius * cloud.radius));
        // AreaEffectCloud.clientTick: while it waits, half of the ticks put nothing out, and what comes out stands still (a potion's in white, half the
        // time, and a dragon's as breath); once it is out, the particles drift (0.5 - nextDouble) * 0.15 a tick across and 0.01 up.
        if (!waiting || randomFloat() < 0.5f) {
            for (int i = 0; i < count; ++i) {
                const float angle = randomFloat() * 6.2831855f, out = std::sqrt(randomFloat()) * (waiting ? 0.2f : cloud.radius);
                const double px = cloud.x + std::cos(angle) * out, pz = cloud.z + std::sin(angle) * out;
                const double vx = waiting ? 0.0 : (0.5 - static_cast<double>(randomFloat())) * 0.15;
                const double vy = waiting ? 0.0 : 0.01;
                const double vz = waiting ? 0.0 : (0.5 - static_cast<double>(randomFloat())) * 0.15;
                if (cloud.dragonBreath) {
                    particles_.spawnNamed("dragon_breath", px, cloud.y, pz, vx, vy, vz);
                    continue;
                }
                // ENTITY_EFFECT while waiting is white half the time (AreaEffectCloud.DEFAULT_PARTICLE, colour -1).
                if (waiting && randomFloat() < 0.5f) {
                    particles_.spawnTinted("entity_effect", px, cloud.y, pz, vx, vy, vz, {1.0f, 1.0f, 1.0f});
                } else {
                    particles_.spawnTinted("entity_effect", px, cloud.y, pz, vx, vy, vz, rgb);
                }
            }
        }
        if (waiting || cloud.age % 5 != 0) continue;
        // AreaEffectCloud.serverTick: a body is in it when its box meets the cloud's box (the radius across, and 0.5 high from the cloud's own
        // height up: AreaEffectCloud's dimensions) and its centre is within the radius.
        const auto inside = [&](const Aabb& box, double x, double z) {
            const double dx = x - cloud.x, dz = z - cloud.z;
            return dx * dx + dz * dz <= static_cast<double>(cloud.radius) * cloud.radius && box.minY < cloud.y + 0.5 && box.maxY > cloud.y;
        };
        const auto ready = [&](int who) {
            const auto it = cloud.nextAt.find(who);
            return it == cloud.nextAt.end() || cloud.age >= it->second;
        };
        const auto used = [&](int who) {
            cloud.nextAt[who] = cloud.age + 20;
            cloud.radius -= 0.5f;
        };
        if (!dead_ && ready(-1) && inside(player_.boundingBox(), player_.x, player_.z)) {
            for (const MobEffectSpec& spec : cloud.contents.effects) {
                if (spec.id == "instant_health") {
                    vitals_.health = std::min(vitals_.maxHealth, vitals_.health + static_cast<float>(4 << spec.amplifier) * 0.5f);
                } else if (spec.id == "instant_damage") {
                    hurt(static_cast<float>(6 << spec.amplifier) * 0.5f, false, true, DamageKind::Generic, "magic");
                } else {
                    addEffect(spec.id, spec.duration, spec.amplifier, spec.showIcon);
                }
            }
            used(-1);
        }
        if (mobSim_ == nullptr) continue;
        std::vector<int> standing;
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && ready(m.id) && inside(m.box(), m.x, m.z)) standing.push_back(m.id);
        }
        for (const int id : standing) {
            for (const MobEffectSpec& spec : cloud.contents.effects) mobSim_->addEffect(id, spec.id, spec.duration, spec.amplifier, 0.5f);
            used(id);
            // A lingering potion's cloud that leaves a creature dead is the player's kill, as a splash is; the dragon's breath is not the player's.
            if (!cloud.flame) {
                if (const Mob* killed = mobSim_->find(id); killed != nullptr && killed->dead() && killed->species != nullptr) {
                    const std::string species(killed->species->id);
                    ++stats_["custom/mob_kills"];
                    ++stats_["killed/" + species];
                    advancementEvent("player_killed_entity", species);
                }
            }
        }
    }
    std::erase_if(clouds_, [](const PotionCloud& c) { return c.age >= c.life || c.radius < 0.5f; });
}

void GameSession::dragonFlame(bool on, double x, double y, double z) {
    std::erase_if(clouds_, [](const PotionCloud& c) { return c.flame; });
    if (!on) return;
    PotionContents breath;
    breath.effects.push_back(MobEffectSpec{"instant_damage", 1, 0});
    PotionCloud cloud{breath, x, y, z, 5.0f, 0, dimension_, {}, 0.0f, true};
    cloud.life = 210;
    cloud.flame = true;
    clouds_.push_back(std::move(cloud));
}

// ThrownSplashPotion.onHitAsWater: fire, campfires and candles around go out, a burning player is put out, and the water stings the
// creatures it hurts.
void GameSession::douseWithWater(double x, double y, double z) {
    const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
    static constexpr int kAround[7][3] = {{0, 0, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, 1, 0}, {0, -1, 0}};
    for (const auto& offset : kAround) {
        const int cx = bx + offset[0], cy = by + offset[1], cz = bz + offset[2];
        const Block block = renderer_.level().block(cx, cy, cz);
        const std::string& name = registry_->type(registry_->state(block).block).name;
        if (name == "fire" || name == "soul_fire") {
            setBlock(cx, cy, cz, Block::Air);
        } else if ((name.ends_with("campfire") || name.ends_with("candle") || name.ends_with("candle_cake")) && registry_->get(block, "lit") == "true") {
            setBlock(cx, cy, cz, registry_->with(block, "lit", "false"));
            const std::array<double, 3> at = {cx + 0.5, cy + 0.5, cz + 0.5};
            playWorldSound("block.fire.extinguish", SoundSource::Blocks, 0.5f, 2.6f, &at);
        }
    }
    // AbstractThrownPotion.affectEntitiesAround: a body whose box meets the box four blocks either way and two up and down of the bottle, and whose
    // feet are less than four blocks from it (the squared distance under 16, Entity.distanceToSqr), is the one it reaches.
    const auto reached = [&](const Aabb& box, double ex, double ey, double ez) {
        if (box.maxX < x - 4.125 || box.minX > x + 4.125 || box.maxY < y - 2.125 || box.minY > y + 2.125 || box.maxZ < z - 4.125 || box.minZ > z + 4.125) return false;
        const double dx = ex - x, dy = ey - y, dz = ez - z;
        return dx * dx + dy * dy + dz * dz < 16.0;
    };
    // Entity.extinguishFire: a body on fire is put out (a creature with the sound of it, playEntityOnFireExtinguishedSound).
    if (reached(player_.boundingBox(), player_.x, player_.y, player_.z)) burnTicks_ = 0;
    if (mobSim_ == nullptr) return;
    std::vector<int> stung;  // (isSensitiveToWater: a blaze, an enderman, a snow golem and a strider)
    for (Mob& m : mobSim_->mobs()) {
        if (m.dead() || m.species == nullptr || !reached(m.box(), m.x, m.y, m.z)) continue;
        const std::string& species = m.species->id;
        if (species == "blaze" || species == "enderman" || species == "snow_golem" || species == "strider") stung.push_back(m.id);
        if (m.burn > 0) {
            m.burn = 0;
            const std::array<double, 3> at = {m.x, m.y, m.z};
            playWorldSound("entity.generic.extinguish_fire", SoundSource::Neutral, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f, &at);
        }
    }
    for (const int id : stung) mobSim_->hurt(id, 1.0f, x, z, 0.0f, true, false, killerLooting());
}

// ThrownPotion.splash: the bottle breaks, and every body in the box four blocks either way and two up and down gets its effects, each
// times how close it stood. Falcon's mobs have no effects of their own (world/mob.hpp), so the player is the body here.
void GameSession::splashPotion(const LocalPotion& potion) {
    const std::array<double, 3> where = {potion.x, potion.y, potion.z};
    playWorldSound("entity.splash_potion.break", SoundSource::Neutral, 1.0f, randomFloat() * 0.1f + 0.9f, &where);
    const std::string& effects = potion.contents.type;
    potionBurst(potion.x, potion.y, potion.z, potion.contents.isEmpty() ? 0x385DC6u : potion.contents.color,
                effects.find("healing") != std::string::npos || effects.find("harming") != std::string::npos);
    if (remote_) return;
    if (potion.contents.type == "water") douseWithWater(potion.x, potion.y, potion.z);
    if (itemRegistry().item(potion.item).name == "lingering_potion" && !potion.contents.effects.empty()) {  // (ThrownLingeringPotion: a cloud instead of a splash)
        clouds_.push_back({potion.contents, potion.x, potion.y, potion.z, 3.0f, 0, dimension_, {}});
        return;
    }
    splashMobs(potion.contents, potion.x, potion.y, potion.z, potion.age);
    if (dead_) return;
    const double distance = splashGap(potion.x, potion.y, potion.z, potion.age, player_.boundingBox());
    if (distance >= kSplashRadius) return;  // (too far: ThrownPotion.splash gives it nothing at all)
    // A body whose box touches the bottle's is still in the splash, at full strength; 0 would read as a sip in applyPotionEffects.
    applyPotionEffects(potion.contents, std::max(distance, 1.0e-6));
    falcon::log::line("a thrown potion of %s broke at %.2f %.2f %.2f, %.1f blocks from the player\n", potion.contents.type.c_str(), potion.x, potion.y, potion.z,
                      distance);  // (a test aid)
}

// ThrowableItemProjectile.onHit for the four things that are not a bottle. A snowball hurts a blaze for
// three points and nothing else (Snowball.onHitEntity, ThrownEgg.onHitEntity: any other body is pushed, not hurt); an ender pearl takes
// its thrower after it (ThrownEnderpearl.hitEntity); and a wind charge bursts, pushing what stands within 1.2 blocks of it away without
// hurting it (WindCharge's explosion, which breaks no block but triggers wind-charge blocks).
void GameSession::breakThrowable(const LocalPotion& shot) {
    const std::array<double, 3> where = {shot.x, shot.y, shot.z};
    const std::string& kind = shot.throwable;
    if (kind == "ender_pearl") {
        // ThrownEnderpearl: one pearl in twenty brings an endermite with it, and it appears where the thrower *was* (the game
        // creates it at the owner's position before the teleport), and only where the world is spawning monsters at all
        // (ServerLevel.isSpawningMonsters: not on peaceful, and with doMobSpawning on).
        if (!remote_ && !dead_ && mobSim_ != nullptr && difficulty_ > 0 && gameRuleOn("spawn_monsters") &&
            randomFloat() < projectiles::kPearlEndermiteChance) {
            mobSim_->spawn("endermite", player_.x, player_.y, player_.z);  // (not persistent: it despawns like any other)
            log::line("ender pearl: an endermite came with it at %.2f %.2f %.2f\n", player_.x, player_.y, player_.z);  // (a test aid)
        }
        for (int i = 0; i < 32; ++i) particles_.spawnNamed("portal", shot.x, shot.y + randomFloat() * 2.0, shot.z, gaussian(), 0.0, gaussian());  // (ThrownEnderpearl.onHit)
        teleportToPearl(shot);
        return;
    }
    if (kind == "ender_eye") {
        // EyeOfEnder: it breaks with a small burst of purple and drops itself four times in five (the other throw is lost).
        playWorldSound("entity.ender_eye.death", SoundSource::Players, 0.8f, 0.8f + randomFloat() * 0.4f, &where);
        if (!remote_ && !dead_ && shot.surviveAfterDeath) {
            itemEntities_.spawn(ItemStack(shot.item, 1), shot.x, shot.y, shot.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
        }
        if (!shot.surviveAfterDeath) eyeShatter(static_cast<int>(std::floor(shot.x)), static_cast<int>(std::floor(shot.y)), static_cast<int>(std::floor(shot.z)));
        log::line("eye of ender broke at %.2f %.2f %.2f\n", shot.x, shot.y, shot.z);  // (a test aid)
        return;
    }
    if (kind == "wind_charge") {
        // WindCharge.onHit -> level.explode(this, null, AbstractWindCharge.EXPLOSION_DAMAGE_CALCULATOR, pos.x, pos.y, pos.z, 1.2f,
        // false, ExplosionInteraction.TRIGGER, GUST_EMITTER_SMALL, GUST_EMITTER_LARGE, WeightedList.of(), WIND_CHARGE_BURST):
        // ServerExplosion.explode with TRIGGER breaks no block, hurts nobody, triggers wind-charge blocks in shuffled order and pushes
        // bodies and loose items away from the centre (SimpleExplosionDamageCalculator: radius 1.2, knockback multiplier 1.22).
        // ClientPacketListener.handleExplosion: the wind burst sound in Blocks at volume 4.0 with the 0.7..0.9 random pitch, then the
        // particle. ServerExplosion.isSmall() is radius < 2.0f || !interactsWithBlocks, so radius 1.2 is small: the packet carries
        // gust_emitter_small, added at the centre with speed (1, 0, 0).
        if (const EnchantmentRegistry* registry = enchantments(); registry != nullptr && registry_ != nullptr) {
            const TriggerBlast blast = windChargeBlast(*registry_, *registry);
            explosionPushCause_ = "wind_charge";  // (the explosion's source is the wind charge: its push is onExplosionHit with that cause)
            if (physics_ != nullptr) physics_->triggerExplosion(shot.x, shot.y, shot.z, blast);
            explosionPushCause_.clear();
        }
        playWorldSound("entity.wind_charge.wind_burst", SoundSource::Blocks, 4.0f, explosionSoundPitch(randomFloat(), randomFloat()), &where);
        particles_.spawnNamed("gust_emitter_small", shot.x, shot.y, shot.z, 1.0, 0.0, 0.0, true);
        falcon::log::line("a wind charge burst at %.2f %.2f %.2f\n", shot.x, shot.y, shot.z);  // (a test aid)
        return;
    }
    if (kind == "experience_bottle") {  // ThrownExperienceBottle.onHit: the bottle's burst, and three to eleven points in orbs
        playWorldSound("entity.splash_potion.break", SoundSource::Neutral, 1.0f, randomFloat() * 0.1f + 0.9f, &where);
        potionBurst(shot.x, shot.y, shot.z, 0x385DC6u, false);
        if (!remote_) awardExperienceOrbs(3 + static_cast<int>(randomFloat() * 5.0f) + static_cast<int>(randomFloat() * 5.0f), shot.x, shot.y, shot.z);
        return;
    }
    // A snowball or an egg. The game's own rule: three points against a blaze (a snowball only), nothing against any other body, and
    // every body it meets is pushed away from it.
    // (Snowball and ThrownEgg.handleEntityEvent: eight bits of what broke.)
    const int bits = static_cast<int>(models_.layerFor("item/" + kind));
    const bool egg = kind.ends_with("egg");
    // ThrownEgg.onHit: one egg in eight hatches a chick, and one of those in thirty-two hatches four.
    if (egg && !remote_ && mobSim_ != nullptr && randomFloat() < 0.125f) {
        for (int i = randomFloat() < 0.03125f ? 4 : 1; i > 0; --i) {
            if (Mob* chick = mobSim_->spawn("chicken", shot.x, shot.y, shot.z)) {
                chick->growingAge = -24000;
                chick->variant = kind == "brown_egg" ? 1 : kind == "blue_egg" ? 2 : 0;  // (the egg's chicken_variant: warm, cold, temperate)
            }
        }
    }
    for (int i = 0; i < 8; ++i) {
        particles_.spawnItemBit(shot.x, shot.y, shot.z, egg ? (randomFloat() - 0.5) * 0.08 : 0.0, egg ? (randomFloat() - 0.5) * 0.08 : 0.0,
                                egg ? (randomFloat() - 0.5) * 0.08 : 0.0, bits);
    }
    if (mobSim_ == nullptr) return;
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead()) continue;
        const Aabb box = m.box();
        if (shot.x < box.minX - projectiles::kThrowableHalf || shot.x > box.maxX + projectiles::kThrowableHalf || shot.z < box.minZ - projectiles::kThrowableHalf ||
            shot.z > box.maxZ + projectiles::kThrowableHalf || shot.y < box.minY - projectiles::kThrowableHalf || shot.y > box.maxY + projectiles::kThrowableHalf) {
            continue;
        }
        const std::string species = m.species != nullptr ? m.species->id : std::string();
        // Snowball.onHitEntity: three points to a blaze and nothing to anything else (ThrownEgg.onHitEntity hurts for nothing at all).
        if (kind == "snowball" && species == "blaze") {
            mobSim_->hurt(m.id, projectiles::kThrowableHurt, player_.x, player_.z, 0.5f, true, false, killerLooting());
        } else {
            mobSim_->push(m.id, 0.5f, shot.x - m.x, shot.z - m.z);
        }
        falcon::log::line("a %s broke on %s #%d at %.2f %.2f %.2f\n", kind.c_str(), species.c_str(), m.id, shot.x, shot.y, shot.z);  // (a test aid)
        return;  // (ThrowableProjectile hits one body at most)
    }
}

// The things in the air that are the player's: the thrown tridents, and everything that flies as its item's picture.
void GameSession::renderPotions(const std::array<double, 3>& camPos) {
    renderPlayerTridents(camPos);
    renderThrown(camPos);
}

}  // namespace falcon
