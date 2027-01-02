#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/components.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/projectile_rules.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

// GameSession: the player's own ranged weapons and the shield. A drawn bow shoots an arrow (BowItem.releaseUsing), a crossbow fires
// what it was wound up with (CrossbowItem.performShooting), a trident is thrown or launches its thrower (TridentItem.releaseUsing), and
// a raised shield answers a blow from the front (Player.isDamageSourceBlocked). The arrow itself is one of the world's own shots
// (Mobs::shoot with the player as its owner, drawn and flown by world/mob.cpp), so it hits mobs by the same rules a blow by hand does;
// the trident is the client's own projectile, like the bobber and a thrown bottle, and lives beside them.

namespace falcon {

using namespace session;

namespace {

// The face of the block at (bx, by, bz) that a projectile at (x, y, z) lies against: whichever axis it is furthest out on, in the Face order
// world/redstone.cpp uses (east, west, up, down, south, north).
int faceToward(int bx, int by, int bz, double x, double y, double z) {
    const double dx = x - (static_cast<double>(bx) + 0.5);
    const double dy = y - (static_cast<double>(by) + 0.5);
    const double dz = z - (static_cast<double>(bz) + 0.5);
    const double ax = std::fabs(dx), ay = std::fabs(dy), az = std::fabs(dz);
    if (ax >= ay && ax >= az) return dx < 0.0 ? 1 : 0;  // (west of it is its west face)
    if (ay >= az) return dy < 0.0 ? 3 : 2;
    return dz < 0.0 ? 5 : 4;
}

}  // namespace

// ItemStack.getEnchantments over the data of this world: what the bow or crossbow in the hand adds to its shot. It is the one place the
// enchantment side has to be filled in: power is the bow's `minecraft:damage` effect (EnchantmentDef::damage, added to the arrow's own
// damage: 1 point, and half again a level), punch is `minecraft:knockback` (one a level, read as it is), and flame, infinity,
// multishot, piercing and quick charge are read by their ids. An item with no enchantments, or a world whose files have none, adds
// nothing.
GameSession::ArrowHooks GameSession::arrowHooks(const ItemStack& weapon) {
    ArrowHooks hooks;
    if (weapon.isEmpty() || weapon.enchantments.empty()) return hooks;
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr) return hooks;
    // (a bow's only damage effect is power; a victim is not named, so the unconditional ones all count)
    hooks.damageBonus = enchantmentAttackBonus(weapon, std::string_view(), *registry);
    hooks.knockback = enchantmentEffectValue(weapon, "minecraft:knockback", *registry);  // punch: the level itself (punch.json adds 1 a level; AbstractArrow.doKnockback's f)
    hooks.pierce = enchantmentLevel(weapon, "minecraft:piercing");
    hooks.multishot = enchantmentLevel(weapon, "minecraft:multishot");
    hooks.quickCharge = enchantmentLevel(weapon, "minecraft:quick_charge");
    hooks.flame = enchantmentLevel(weapon, "minecraft:flame") > 0;
    hooks.infinity = enchantmentLevel(weapon, "minecraft:infinity") > 0;
    return hooks;
}

// Player.getProjectile (through Inventory): one arrow out of the first slot of the 36 that holds any, used up unless the shot is free —
// creative mode hands one out without taking it, and so does an infinity bow (EnchantmentHelper's INFINITY check).
// `taken` is left the arrow that was found (empty when the free shot needed none). Infinity spares only the plain arrow
// (EnchantmentHelper.processAmmoUse): a tipped or spectral one is used up.
bool GameSession::takeArrow(bool freeShot, ItemStack& taken) {
    taken = ItemStack();
    for (int i = -1; i < Inventory::kMainSize; ++i) {
        ItemStack& stack = i < 0 ? inventory_.offhand() : inventory_.item(i);  // (ProjectileWeaponItem.getHeldProjectile: the off hand first)
        if (stack.isEmpty()) continue;
        const std::string& name = stack.type().name;
        if (name != "arrow" && name != "spectral_arrow" && name != "tipped_arrow") continue;
        taken = stack.copyWithCount(1);
        if (!creative() && !(freeShot && name == "arrow")) {
            stack.shrink(1);
            if (stack.isEmpty()) stack = ItemStack();
        }
        return true;
    }
    return freeShot || creative();
}

// Projectile.shootFromRotation, for an arrow of the player's: from the eye, along the look (`yawOffsetDegrees` aside for a multishot),
// scattered a triangle of the inaccuracy on each axis, then brought to `speed` blocks a tick. The shot goes into the world's own list as
// the player's (a negative owner id), which is what makes it hit mobs, and the enchantments it carries beyond its damage (punch,
// piercing, flame, a critical full draw) are filled into the shot itself.
void GameSession::shootArrowFromPlayer(const ItemStack& arrow, double speed, float baseDamage, float inaccuracy, const ArrowHooks& hooks, bool crit,
                                       float yawOffsetDegrees, bool crossbow) {
    if (mobSim_ == nullptr) return;
    const std::array<double, 3> look = Look{player_.yaw + yawOffsetDegrees, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    double dir[3] = {look[0], look[1], look[2]};
    for (double& d : dir) d += static_cast<double>(randomFloat() - randomFloat()) * projectiles::kSpreadPerInaccuracy * static_cast<double>(inaccuracy);
    const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (length <= 1.0e-6) return;
    const double scale = speed / length;
    // The arrow leaves a little below the eye (AbstractArrow's own spawn: the eye less 0.1, so the crosshair is not inside the arrow's
    // first step).
    mobSim_->shoot(Projectile::Kind::Arrow, eye[0], eye[1] - 0.1, eye[2], dir[0] * scale, dir[1] * scale, dir[2] * scale, baseDamage,
                   projectiles::kPlayerOwner);
    if (mobSim_->projectiles().empty()) return;
    Projectile& shot = mobSim_->projectiles().back();  // (Mobs::shoot pushes it on)
    shot.shotX = player_.x;
    shot.shotZ = player_.z;
    shot.knockback = hooks.knockback;
    shot.pierce = hooks.pierce;
    shot.flame = hooks.flame;
    shot.crit = crit;
    shot.fromCrossbow = crossbow;  // (killed_by_arrow: fired_from_weapon)
    shot.spectral = !arrow.isEmpty() && arrow.type().name == "spectral_arrow";
    shot.effects = arrowHitEffects(arrow);
}

// BowItem.releaseUsing: the arrow leaves at the power the draw reached (3 blocks a tick for a full draw, and nothing under a tenth of
// one), and a full draw is a critical arrow. One arrow is used up (unless the bow has infinity, or the player is creative) and the bow
// wears a point. False when nothing was shot, and then the bow is not worn either.
bool GameSession::fireBow(ItemStack& bow, bool offhand) {
    (void)offhand;
    if (remote_ || mobSim_ == nullptr || bow.isEmpty() || bow.type().name != "bow") return false;
    const ArrowHooks hooks = arrowHooks(bow);
    const float power = projectiles::bowPower(useDuration_ - useTicksLeft_);
    if (power < projectiles::kBowMinPower) return false;
    ItemStack arrow;
    if (!takeArrow(hooks.infinity, arrow)) return false;
    const bool crit = power >= 1.0f;  // (BowItem.releaseUsing: `if (f == 1.0F) arrow.setCritArrow(true)`)
    shootArrowFromPlayer(arrow, projectiles::bowArrowSpeed(power), projectiles::kArrowBaseDamage + hooks.damageBonus,
                         static_cast<float>(projectiles::kArrowInaccuracy), hooks, crit);
    // AbstractArrow.Pickup: only an arrow that was really used up can be had back.
    if (!creative() && !(hooks.infinity && !arrow.isEmpty() && arrow.type().name == "arrow") && !mobSim_->projectiles().empty()) {
        mobSim_->projectiles().back().pickup = arrow;
    }
    playWorldSound("entity.arrow.shoot", SoundSource::Players, 1.0f, 1.0f / (randomFloat() * 0.4f + 1.2f) + power * 0.5f);  // (BowItem.releaseUsing: the random pitch, then the power)
    addStat("used/bow");  // BowItem.releaseUsing: Stats.ITEM_USED for the bow, once an arrow was shot
    if (!creative()) {  // (not in creative, which uses nothing up)
        const int wear = wearSkipped(bow) ? 0 : 1;
        if (wear > 0 && bow.isDamageable()) {
            bow.damage += wear;
            if (bow.damage >= bow.maxDamage()) {  // worn out: it breaks, with its sound
                breakItem(bow.type());  // worn out
                bow = ItemStack();
            }
        }
    }
    return true;
}

// CrossbowItem.onUseTick: the wind-up is over and an arrow goes into the crossbow itself (the stack keeps it: `charged`, the game's
// loaded_projectiles component). It is used up like an arrow nocked by hand, and the crossbow is ready to fire.
bool GameSession::loadCrossbow(ItemStack& crossbow) {
    if (remote_ || crossbow.isEmpty() || crossbow.type().name != "crossbow" || crossbow.charged) return false;
    ItemStack arrow;
    // CrossbowItem.getSupportedHeldProjectiles: a rocket in the off hand is loaded instead of an arrow.
    if (ItemStack& off = inventory_.offhand(); !off.isEmpty() && off.type().name == "firework_rocket") {
        arrow = off.copyWithCount(1);
        crossbow.contents = {arrow};  // (the rocket itself: what it bursts into)
        if (!creative()) {
            off.shrink(1);
            if (off.isEmpty()) off = ItemStack();
        }
    } else if (!takeArrow(false, arrow)) {
        return false;
    }
    crossbow.charged = true;
    crossbow.loadedItem = arrow.item;
    crossbow.loadedPotion = arrow.potion.isEmpty() ? potionFromComponents(arrow.components) : arrow.potion.type;
    // (CrossbowItem.onUseTick: the end sound at volume 1 with a random pitch, 1 / (r * 0.5 + 1) + 0.2)
    playWorldSound("item.crossbow.loading_end", SoundSource::Players, 1.0f, 1.0f / (randomFloat() * 0.5f + 1.0f) + 0.2f);
    return true;
}

// CrossbowItem.performShooting: what the crossbow holds leaves at 3.15 blocks a tick — multishot's two extra arrows ten degrees to either
// side — and the crossbow is empty again. It wears a point (not in creative), and if it has none left it breaks. False when it had
// nothing loaded.
bool GameSession::fireCrossbow(ItemStack& crossbow, bool offhand) {
    (void)offhand;
    if (remote_ || mobSim_ == nullptr || crossbow.isEmpty() || !crossbow.charged) return false;
    advancementEvent("shot_crossbow", {}, "crossbow");
    addStat("used/crossbow");  // CrossbowItem.performShooting: Stats.ITEM_USED for the crossbow that shot
    const ArrowHooks hooks = arrowHooks(crossbow);
    const int arrows = hooks.multishot > 0 ? 3 : 1;
    ItemStack arrow(crossbow.loadedItem, crossbow.loadedItem == Item::Air ? 0 : 1);
    arrow.potion = makePotionContents(crossbow.loadedPotion);
    const bool rocket = !arrow.isEmpty() && arrow.type().name == "firework_rocket";
    if (rocket && !crossbow.contents.empty()) arrow = crossbow.contents.front();
    for (int i = 0; i < arrows; ++i) {
        const float aside = i == 0 ? 0.0f : (i == 1 ? projectiles::kMultishotAngle : -projectiles::kMultishotAngle);
        if (rocket) {  // (a rocket leaves at 1.6 blocks a tick, scattered like any crossbow shot: Projectile.shoot with the uncertainty of 1)
            const std::array<double, 3> look = Look{player_.yaw + aside, player_.pitch}.forward();
            const std::array<double, 3> eye = player_.eyePosition(partialTick_);
            double dir[3] = {look[0], look[1], look[2]};
            for (double& d : dir) d += static_cast<double>(randomFloat() - randomFloat()) * projectiles::kSpreadPerInaccuracy * projectiles::kArrowInaccuracy;
            const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            if (length > 1.0e-6) {
                for (double& d : dir) d *= 1.6 / length;
            }
            launchRocket(arrow, {eye[0], eye[1] - 0.15, eye[2]}, {dir[0], dir[1], dir[2]}, true);
        } else {
            shootArrowFromPlayer(arrow, projectiles::kCrossbowArrowSpeed, projectiles::kArrowBaseDamage + hooks.damageBonus,
                                 static_cast<float>(projectiles::kArrowInaccuracy), hooks, /*crit=*/false, aside, /*crossbow=*/true);
            if (i == 0 && !creative() && !mobSim_->projectiles().empty()) mobSim_->projectiles().back().pickup = arrow;  // (multishot's extras are not real)
        }
        // CrossbowItem.shootProjectile: every projectile plays the shoot sound at its own pitch. The first is at 1.0; the others are
        // random, the odd-numbered ones higher (CrossbowItem.getRandomShotPitch).
        const float shotPitch = i == 0 ? 1.0f : 1.0f / (randomFloat() * 0.5f + 1.8f) + ((i & 1) == 1 ? 0.63f : 0.43f);
        playWorldSound("item.crossbow.shoot", SoundSource::Players, 1.0f, shotPitch);
        // ProjectileWeaponItem.shoot: each projectile wears the crossbow on its own (a rocket three times as much, CrossbowItem.getDurabilityUse),
        // and the loop stops the moment the crossbow is worn out.
        if (!creative() && crossbow.isDamageable()) {
            // hurtAndBreak(3) for a rocket: each of its points is a roll of unbreaking of its own.
            int points = 0;
            for (int p = rocket ? 3 : 1; p > 0; --p) points += wearSkipped(crossbow) ? 0 : 1;
            crossbow.damage += points;
            if (points > 0 && crossbow.damage >= crossbow.maxDamage()) {
                breakItem(crossbow.type());  // worn out
                crossbow = ItemStack();
                break;
            }
        }
    }
    crossbow.charged = false;
    crossbow.loadedItem = Item::Air;
    crossbow.loadedPotion.clear();
    crossbow.contents.clear();
    return true;
}

// TridentItem.releaseUsing: ten ticks of wind-up or nothing. A riptide trident (only in water or rain) launches its thrower along the
// look; any other leaves the hand as a ThrownTrident. The trident is gone from the hand (not in creative).
bool GameSession::releaseTrident(ItemStack& trident, bool offhand, int useTicks) {
    (void)offhand;
    if (remote_ || trident.isEmpty() || trident.type().name != "trident") return false;
    if (useTicks < projectiles::kTridentMinUseTicks) return false;
    // TridentItem.use: a trident whose next point of wear would break it cannot be used at all.
    if (!creative() && trident.maxDamage() > 0 && trident.damage + 1 >= trident.maxDamage()) return false;
    const int riptide = trident.enchantments.empty() ? 0 : enchantmentLevel(trident, "minecraft:riptide");
    // LivingEntity.isInWaterOrRain: the body in water, or the rain falling on the block it stands in.
    const bool wet = player_.inWater || rainsAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
    if (riptide > 0) {
        if (!wet) return false;  // (TridentItem.use refuses a riptide trident outside water and rain)
        addStat("used/trident");  // TridentItem.releaseUsing: Stats.ITEM_USED for the trident, spinning or thrown
        const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
        const double speed = projectiles::riptideSpeed(riptide);
        player_.vx += look[0] * speed;
        player_.vy += look[1] * speed;
        player_.vz += look[2] * speed;
        // TridentItem.releaseUsing: a thrower on the ground is moved 1.2 blocks up with collision (Player.move SELF), not given a velocity.
        if (player_.onGround) player_.moveSelf(Player::Vec3{0.0, projectiles::kRiptideLift, 0.0});
        player_.fallDistance = 0.0;
        // TridentItem.releaseUsing: player.startAutoSpinAttack(20, 8.0F, stack) once the push is given.
        spinTicks_ = 20;
        spinDamage_ = 8.0f;
        playWorldSound("item.trident.riptide_" + std::to_string(std::clamp(riptide, 1, 3)), SoundSource::Players, 1.0f, 1.0f);
        log::line("trident: riptide %d launched the player at %.2f blocks a tick\n", riptide, speed);  // (a test aid)
    } else {
        const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
        const std::array<double, 3> eye = player_.eyePosition(partialTick_);
        addStat("used/trident");  // TridentItem.releaseUsing: Stats.ITEM_USED for the trident, spinning or thrown
        // TridentItem.releaseUsing: a thrown trident wears a point before it leaves (hurtWithoutBreaking), and that wear goes with it.
        wearTool(trident, 1);
        LocalTrident shot;
        shot.stack = trident.copyWithCount(1);  // (the trident itself: its wear and its enchantments come back with it)
        shot.dimension = dimension_;
        shot.free = creative();
        shot.x = eye[0];
        shot.y = eye[1] - 0.1;
        shot.z = eye[2];
        shot.xo = shot.x;
        shot.yo = shot.y;
        shot.zo = shot.z;
        // ThrownTrident.shootFromRotation: the look, brought to 2.5 blocks a tick, with the scatter a thrown weapon has.
        double dir[3] = {look[0], look[1], look[2]};
        for (double& d : dir) d += static_cast<double>(randomFloat() - randomFloat()) * projectiles::kSpreadPerInaccuracy;
        const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (length > 1.0e-6) {
            for (double& d : dir) d *= projectiles::kTridentSpeed / length;
        }
        shot.vx = dir[0];
        shot.vy = dir[1];
        shot.vz = dir[2];
        tridents_.push_back(std::move(shot));
        playWorldSound("item.trident.throw", SoundSource::Players, 1.0f, 1.0f);
        if (!creative()) {  // the trident leaves the hand (a stack of one, which is all a trident is)
            trident.shrink(1);
            if (trident.isEmpty()) trident = ItemStack();
        }
        return true;
    }
    wearTool(trident, 1);  // (a riptide trident stays in the hand and wears)
    return true;
}

// LivingEntity.baseTick's auto spin: the count goes down each tick, and the body's box over the tick (before and after its move) is
// searched for a living body. The first one found takes a blow of the spin's damage (Player.doAutoAttackOnTouch -> attack), and the
// spin ends there with the body's velocity turned back at a fifth of its speed. No body, but a wall in the way: the spin ends.
// checkAutoSpinAttack. (The spin's visuals are the renderer's; its blow's wear and sweep are not made here.)
void GameSession::tickAutoSpin(const Aabb& before, const Aabb& after) {
    if (spinTicks_ <= 0) return;
    --spinTicks_;
    const Aabb swept{std::min(before.minX, after.minX), std::min(before.minY, after.minY), std::min(before.minZ, after.minZ),
                     std::max(before.maxX, after.maxX), std::max(before.maxY, after.maxY), std::max(before.maxZ, after.maxZ)};
    int victim = -1;
    if (mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && m.box().intersects(swept)) {
                victim = m.id;
                break;
            }
        }
    }
    if (victim >= 0) {
        const Mob* target = mobSim_->find(victim);
        const std::string species = target != nullptr && target->species != nullptr ? target->species->id : std::string();
        const MeleeResult blow = blowDamage(true, species, spinDamage_);
        if (!blow.skipped) {
            mobSim_->hurt(victim, blow.damage, player_.x, player_.z, 0.4f, true, false, killerLooting());
            sinceAttack_ = 0;  // Player.attack ends with resetAttackStrengthTicker
        }
        spinTicks_ = 0;
        player_.vx *= -0.2;
        player_.vy *= -0.2;
        player_.vz *= -0.2;
    } else if (player_.horizontalCollision) {
        spinTicks_ = 0;
    }
    if (spinTicks_ <= 0) spinDamage_ = 0.0f;
}

// ThrowableItemProjectile.use (SnowballItem, EggItem, EnderpearlItem, WindChargeItem): the throwable leaves the eye along the look at
// 1.5 blocks a tick, with the scatter of a thrown thing, and is used up (not in creative). The flight is the one game_session_potions.cpp
// gives a thrown bottle; what each breaks into is breakThrowable there.
bool GameSession::throwThrowable(ItemStack& stack, bool offhand) {
    (void)offhand;
    if (remote_ || stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    if (name != "snowball" && name != "egg" && name != "ender_pearl" && name != "wind_charge" && name != "ender_eye" &&
        name != "experience_bottle" && name != "brown_egg" && name != "blue_egg") {
        return false;
    }
    if (coolingDown(name)) return false;
    // (the use_cooldown components of the pearl, a second, and the wind charge, half of one)
    if (name == "ender_pearl") startCooldown(name, 20);
    if (name == "wind_charge") startCooldown(name, 10);
    const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    LocalPotion shot;
    shot.throwable = name;
    shot.item = stack.item;
    shot.dimension = dimension_;
    shot.x = eye[0] + look[0] * 0.3;
    shot.y = eye[1] - 0.1;
    shot.z = eye[2] + look[2] * 0.3;
    shot.xo = shot.x;
    shot.yo = shot.y;
    shot.zo = shot.z;
    if (name != "ender_eye") {
        const bool bottle = name == "experience_bottle";  // (ExperienceBottleItem: twenty degrees above the look, and slower)
        // Projectile.spawnProjectileFromRotation: the whole direction is worked out from the yaw and the pitch less twenty degrees.
        const std::array<double, 3> aim = bottle ? Look{player_.yaw, player_.pitch - 20.0f}.forward() : look;
        double dir[3] = {aim[0], aim[1], aim[2]};
        for (double& d : dir) d += static_cast<double>(randomFloat() - randomFloat()) * 0.0172275;  // (Projectile.shoot's triangle)
        const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (length > 1.0e-6) {
            for (double& d : dir) d *= (bottle ? 0.7 : 1.5) / length;
        }
        shot.vx = dir[0];
        shot.vy = dir[1];
        shot.vz = dir[2];
    }
    playWorldSound(name == "ender_eye" ? "entity.ender_eye.launch" : name == "ender_pearl" ? "entity.ender_pearl.throw" : name.ends_with("egg") ? "entity.egg.throw" : name == "experience_bottle" ? "entity.experience_bottle.throw" :
                   name == "wind_charge" ? "entity.wind_charge.throw" : "entity.snowball.throw",
                   name == "ender_eye" ? SoundSource::Neutral : SoundSource::Players, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f) + 0.1f);
    // SnowballItem, EggItem, EnderpearlItem, ExperienceBottleItem and WindChargeItem each award Stats.ITEM_USED for the throw. The eye of
    // ender (EnderEyeItem) awards it further down, only when it finds a stronghold to fly to.
    if (name != "ender_eye") addStat("used/" + name);
    if (name == "ender_eye") {
        int sx = 0, sz = 0;
        const Structures* structures = dims_[static_cast<std::size_t>(dimension_)].structures;
        if (structures != nullptr && structures->nearestStronghold(static_cast<int>(std::floor(shot.x)), static_cast<int>(std::floor(shot.z)), &sx, &sz)) {
            addStat("used/ender_eye");  // EnderEyeItem.use: Stats.ITEM_USED, only once the eye has a stronghold to fly to
            // EyeOfEnder.signalTo: keep the target within twelve blocks when the
            // stronghold is far away, and start with zero velocity. The vanilla
            // entity accelerates from this target on its first tick.
            const double tx = sx + 0.5, tz = sz + 0.5;
            const double dx = tx - shot.x, dz = tz - shot.z;
            const double horizontal = std::sqrt(dx * dx + dz * dz);
            if (horizontal > 12.0) {
                shot.targetX = shot.x + dx / horizontal * 12.0;
                shot.targetY = shot.y + 8.0;
                shot.targetZ = shot.z + dz / horizontal * 12.0;
            } else {
                shot.targetX = tx;
                shot.targetY = shot.y;
                shot.targetZ = tz;
            }
            shot.hasTarget = true;
            shot.surviveAfterDeath = randomFloat() < 0.8f;
        } else {
            shot.hasTarget = false;
        }
    }
    potions_.push_back(std::move(shot));
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

// ThrownEnderpearl: the pearl takes its thrower to where it broke, at the price of five points of damage (DamageTypes.ENDER_PEARL,
// which armour does answer), and the sound of a teleport. The server does the same for its own pearls.
void GameSession::teleportToPearl(const LocalPotion& pearl) {
    if (remote_ || dead_) return;
    player_.setPosition(pearl.x, pearl.y, pearl.z);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
    if (!pearl.throughGateway) liftOutOfBlocks();  // (a pearl that broke in a wall: the body is put outside it, as Entity.teleportTo's own search does. A gateway's
    // far end is already on open ground, and its chunks are not there to search.)
    playWorldSound("entity.player.teleport", SoundSource::Players, 1.0f, 1.0f);
    hurt(projectiles::kPearlDamage, false, true, DamageKind::Generic, "fall");  // (DamageTypes.ENDER_PEARL's message id; it bypasses armor)
    log::line("ender pearl: the player is at %.2f %.2f %.2f\n", player_.x, player_.y, player_.z);  // (a test aid)
    if (pearl.throughGateway) holdForLoading();  // (the far end of a gateway is a thousand blocks away: its chunks are not there yet)
}

// LivingEntity.isBlocking: the use state is a shield, and no axe has just taken it out. On a server the shield is the server's; the client
// only shows it raised.
bool GameSession::blockingWithShield() const {
    if (remote_ || !usingItem_ || shieldDisabled_ > 0) return false;
    const ItemStack& held = inventory_.item(usedSlot_);
    // LivingEntity.getItemBlockingWith: the shield only counts once its block_delay_seconds (0.25, five ticks) of raising are over.
    constexpr int kShieldBlockDelayTicks = 5;
    return !held.isEmpty() && held.type().name == "shield" && useDuration_ - useTicksLeft_ >= kShieldBlockDelayTicks;
}

// Player.disableShield: an axe blow takes the shield out for five seconds. It comes down at once and cannot be raised until they are over,
// and the sound is the one of a shield breaking.
void GameSession::disableShield() {
    shieldDisabled_ = projectiles::kShieldDisableTicks;
    startCooldown("shield", projectiles::kShieldDisableTicks);
    if (usingItem_ && !inventory_.item(usedSlot_).isEmpty() && inventory_.item(usedSlot_).type().name == "shield") stopUsingItem();
    playWorldSound("item.shield.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
    log::line("shield: an axe took it out for %d ticks\n", projectiles::kShieldDisableTicks);  // (a test aid)
}

// AbstractArrow.playerTouch: an arrow lying in a block (its seven ticks of shaking over) goes back into the inventory of the player
// whose box, a block wider and half a block taller, meets it.
void GameSession::pickUpArrows() {
    if (mobSim_ == nullptr || dead_ || info_.gameType == 3) return;
    const Aabb body = player_.boundingBox();
    for (Projectile& shot : mobSim_->projectiles()) {
        if (shot.kind != Projectile::Kind::Arrow || shot.stuck <= 7 || shot.pickup.isEmpty()) continue;
        if (shot.x < body.minX - 1.0 || shot.x > body.maxX + 1.0 || shot.y < body.minY - 0.5 || shot.y > body.maxY + 0.5 || shot.z < body.minZ - 1.0 ||
            shot.z > body.maxZ + 1.0) {
            continue;
        }
        ItemStack got = shot.pickup;
        if (!inventory_.add(got)) continue;  // (no room: it stays where it is)
        shot.pickup = ItemStack();
        shot.age = 100000;  // (gone at the mobs' next tick)
        playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, (randomFloat() - randomFloat()) * 1.4f + 2.0f);
    }
}

int GameSession::rocketLifeTicks(const ItemStack& stack) {
    return 10 * (1 + projectiles::rocketFlightDuration(stack.components)) + static_cast<int>(randomFloat() * 6.0f) + static_cast<int>(randomFloat() * 7.0f);
}

void GameSession::launchRocket(const ItemStack& stack, const std::array<double, 3>& at, const std::array<double, 3>& velocity, bool shot) {
    LocalRocket rocket;
    rocket.stack = stack.copyWithCount(1);
    rocket.x = rocket.xo = at[0];
    rocket.y = rocket.yo = at[1];
    rocket.z = rocket.zo = at[2];
    rocket.vx = velocity[0];
    rocket.vy = velocity[1];
    rocket.vz = velocity[2];
    rocket.life = rocketLifeTicks(stack);
    rocket.shot = shot;
    rocket.dimension = dimension_;
    rockets_.push_back(std::move(rocket));
    playWorldSound("entity.firework_rocket.launch", SoundSource::Ambient, 3.0f, 1.0f, &at);
}

// FireworkRocketEntity.tick: a rocket set off from a block speeds up sideways by a sixteenth or so and climbs 0.04 a tick faster; it
// leaves sparks behind and goes when its life is over, or in the block it flies into. (With no stars there is no burst.)
// (the burst is explodeRocket)
void GameSession::tickRockets() {
    for (LocalRocket& r : rockets_) {
        if (r.dimension != dimension_) {
            r.age = r.life + 1;
            continue;
        }
        if (!r.shot) {
            r.vx *= 1.15;
            r.vz *= 1.15;
            r.vy += 0.04;
        }
        r.xo = r.x;
        r.yo = r.y;
        r.zo = r.z;
        r.x += r.vx;
        r.y += r.vy;
        r.z += r.vz;
        ++r.age;
        const int bx = static_cast<int>(std::floor(r.x)), by = static_cast<int>(std::floor(r.y)), bz = static_cast<int>(std::floor(r.z));
        if (by >= kMinY && by < kMaxY && registry_->state(renderer_.level().block(bx, by, bz)).has(kStateFullCollision)) r.age = r.life + 1;
        if (r.shot && mobSim_) {  // FireworkRocketEntity.onHitEntity: a shot rocket goes off on the body it meets
            for (const Mob& m : mobSim_->mobs()) {
                if (!m.dead() && m.box().intersects(Aabb{r.x - 0.125, r.y - 0.125, r.z - 0.125, r.x + 0.125, r.y + 0.125, r.z + 0.125})) r.age = r.life + 1;
            }
        }
        if (r.age % 2 == 0) {
            particles_.spawnNamed("end_rod", r.x, r.y, r.z, (static_cast<double>(randomFloat()) - 0.5) * 0.05, -r.vy * 0.5, (static_cast<double>(randomFloat()) - 0.5) * 0.05);
        }
    }
    for (const LocalRocket& r : rockets_) {
        if (r.age > r.life && r.dimension == dimension_) explodeRocket(r.stack, r.x, r.y, r.z, r.vx, r.vy, r.vz);
    }
    std::erase_if(rockets_, [](const LocalRocket& r) { return r.age > r.life; });
}

// FireworkRocketEntity.explode and FireworkParticles.Starter: each star throws a shell of sparks in its colours with the sound of its
// size, and what is within five blocks is hurt, five points and two more a star, less with distance.
void GameSession::explodeRocket(const ItemStack& stack, double x, double y, double z, double vx, double vy, double vz) {
    const std::vector<std::string_view> stars = compoundsOf(compoundField(componentValue(stack.components, "fireworks"), "explosions"));
    if (stars.empty()) return;
    const std::array<double, 3> at = {x, y, z};
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const bool far = std::hypot(eye[0] - x, eye[1] - y, eye[2] - z) >= 16.0;
    // What each star puts out when the starter reaches it: its shape, its size and its colours (the first of them is the flash).
    struct FireworkStar {
        std::string shape;
        bool large;
        std::vector<std::array<float, 3>> colours;
        bool trail, twinkle;
        std::vector<std::array<float, 3>> fades;  // what the sparks fade to (FireworkExplosion.fadeColors); empty: no fade
    };
    // The colours of a star's list ("[I;123,456]"), one RGB triple each.
    const auto coloursOf = [](std::string_view field) {
        std::vector<std::array<float, 3>> out;
        std::string_view list = field;
        if (const std::size_t semicolon = list.find(';'); semicolon != std::string_view::npos) list.remove_prefix(semicolon);
        for (std::size_t i = 1; i < list.size(); ++i) {
            const long value = std::strtol(std::string(list.substr(i)).c_str(), nullptr, 10);
            out.push_back({static_cast<float>((value >> 16) & 255) / 255.0f, static_cast<float>((value >> 8) & 255) / 255.0f, static_cast<float>(value & 255) / 255.0f});
            const std::size_t comma = list.find(',', i);
            if (comma == std::string_view::npos) break;
            i = comma;
        }
        return out;
    };
    std::vector<FireworkStar> plan;
    for (const std::string_view star : stars) {
        const bool large = compoundField(star, "shape").find("large_ball") != std::string_view::npos;
        std::vector<std::array<float, 3>> colours = coloursOf(compoundField(star, "colors"));
        if (colours.empty()) colours.push_back({1.0f, 1.0f, 1.0f});
        const auto flag = [&](const char* key) { return compoundField(star, key).starts_with("1") || compoundField(star, key) == "true"; };
        // The shape is made on the star's own step of the starter (below), two ticks after the one before it.
        plan.push_back(FireworkStar{std::string(compoundField(star, "shape")), large, colours, flag("has_trail"), flag("has_twinkle"), coloursOf(compoundField(star, "fade_colors"))});
        std::string sound = large ? "entity.firework_rocket.large_blast" : "entity.firework_rocket.blast";
        if (far) sound += "_far";
        playWorldSound(sound, SoundSource::Ambient, 20.0f, 0.95f + randomFloat() * 0.1f, &at);
        if (compoundField(star, "has_twinkle").starts_with("1") || compoundField(star, "has_twinkle") == "true") {
            playWorldSound(far ? "entity.firework_rocket.twinkle_far" : "entity.firework_rocket.twinkle", SoundSource::Ambient, 20.0f, 0.9f + randomFloat() * 0.15f, &at);
        }
    }
    // FireworkParticles.Starter: a star every two ticks, the first on the first tick, and the starter is over at two ticks a star less one. A star flashes
    // its first colour where it goes off and puts out its shape. Each spark keeps the star's trail, twinkle and fade (FireworkParticles.createParticle).
    const int lifetime = 2 * static_cast<int>(plan.size()) - 1;
    particles_.addTimed([this, plan = std::move(plan), lifetime, x, y, z, vx, vy, vz](int age) {
        if (age % 2 == 0 && age / 2 < static_cast<int>(plan.size())) {
            const FireworkStar& star = plan[static_cast<std::size_t>(age / 2)];
            // FireworkParticles.Starter: the FLASH particle, a ColorParticleOption of the star's first colour.
            ParticleOptions flash;
            flash.colour = star.colours.front();
            particles_.spawnWithOptions("flash", x, y, z, 0.0, 0.0, 0.0, flash);
            // FireworkParticles.SparkParticle: a SimpleAnimatedParticle, three quarters of the 0.1 quad (0.075), gravity 0.1 (0.004 a tick squared off vy),
            // friction 0.91, full bright (SimpleAnimatedParticle.getLightCoords), 48 to 59 ticks, alpha 0.99 that fades after half its life.
            // FireworkParticles.createParticle: the star's trail and twinkle, and the fade to a colour of its fade list (picked at random, as the colour is).
            const auto spawnSpark = [this, x, y, z, &star](const std::array<float, 3>& colour, double sx, double sy, double sz) {
                ParticleBurst spark;
                spark.name = "firework";
                spark.x = x;
                spark.y = y;
                spark.z = z;
                spark.vx = sx;
                spark.vy = sy;
                spark.vz = sz;
                spark.lifetime = static_cast<float>(48 + randomInt(12)) / 20.0f;  // (SparkProvider: 48 + nextInt(12) ticks)
                spark.size = 0.075f;
                spark.gravity = 0.004f;
                spark.drag = 0.91f;
                spark.fullBright = true;
                spark.colour = colour;
                spark.alpha = 0.99f;
                spark.alphaCurve = Particle::Curve::LateFade;  // (SimpleAnimatedParticle.tick: 1 - (age - lifetime / 2) / lifetime past half its life)
                spark.trail = star.trail;
                spark.twinkle = star.twinkle;
                if (!star.fades.empty()) {
                    spark.hasFade = true;
                    spark.fadeColour = star.fades[static_cast<std::size_t>(randomFloat() * static_cast<float>(star.fades.size())) % star.fades.size()];
                }
                particles_.spawn(spark);
            };
            const auto pickColour = [this, &star]() -> std::array<float, 3> {
                return star.colours[static_cast<std::size_t>(randomFloat() * static_cast<float>(star.colours.size())) % star.colours.size()];
            };
            if (star.shape == "star" || star.shape == "creeper") {
                // The outline of the shape: its vertices (the game also fills the edges between them). The star's table is its right half, so it is mirrored.
                static constexpr std::array<std::array<double, 2>, 6> kStar = {{{0.0, 1.0}, {0.3455, 0.309}, {0.9511, 0.309}, {0.3795918367346939, -0.12653061224489795},
                                                                               {0.6122448979591837, -0.8040816326530612}, {0.0, -0.35918367346938773}}};
                static constexpr std::array<std::array<double, 2>, 12> kCreeper = {{{0.0, 0.2}, {0.2, 0.2}, {0.2, 0.6}, {0.6, 0.6}, {0.6, 0.2}, {0.2, 0.2},
                                                                                   {0.2, 0.0}, {0.4, 0.0}, {0.4, -0.6}, {0.2, -0.6}, {0.2, -0.4}, {0.0, -0.4}}};
                const bool isStar = star.shape == "star";
                const auto outline = [&](double px, double py) {
                    spawnSpark(pickColour(), px * 0.5, py * 0.5, 0.0);
                    if (isStar && px != 0.0) spawnSpark(pickColour(), -px * 0.5, py * 0.5, 0.0);
                };
                if (isStar) {
                    for (const auto& p : kStar) outline(p[0], p[1]);
                } else {
                    for (const auto& p : kCreeper) outline(p[0], p[1]);
                }
            } else if (star.shape == "burst") {
                // FireworkParticles.createParticleBurst: 70 sparks that keep most of the rocket's motion, spread sideways by gaussians.
                for (int n = 0; n < 70; ++n) {
                    const double spreadX = gaussian() * 0.05 + gaussian() * 0.15, spreadZ = gaussian() * 0.05 + gaussian() * 0.15;
                    spawnSpark(pickColour(), vx * 0.5 + spreadX, vy * 0.5 + randomFloat() * 0.5, vz * 0.5 + spreadZ);
                }
            } else {
                // The small ball (radius 2, speed 0.25) and the large one (radius 4, speed 0.5): the shell of a cube of sparks, as they were.
                const int radius = star.large ? 4 : 2;
                const double speed = star.large ? 0.5 : 0.25;
                for (int i = -radius; i <= radius; ++i) {
                    for (int j = -radius; j <= radius; ++j) {
                        for (int k = -radius; k <= radius; ++k) {
                            if (std::abs(i) != radius && std::abs(j) != radius && std::abs(k) != radius) continue;  // (the shell only)
                            const double dx = j + (randomFloat() - randomFloat()) * 0.5, dy = i + (randomFloat() - randomFloat()) * 0.5, dz = k + (randomFloat() - randomFloat()) * 0.5;
                            const double length = std::max(1.0e-6, std::sqrt(dx * dx + dy * dy + dz * dz) / speed + gaussian() * 0.05);
                            spawnSpark(pickColour(), dx / length, dy / length, dz / length);
                        }
                    }
                }
            }
        }
        return age < lifetime;
    });
    const float damage = 5.0f + 2.0f * static_cast<float>(stars.size());
    const auto scaled = [&](double distance) { return damage * static_cast<float>(std::sqrt((5.0 - distance) / 5.0)); };
    // FireworkRocketEntity.dealExplosionDamage: a target counts within five blocks of the rocket to its feet (Entity.distanceTo), and only
    // where the rocket can see it: a ray to its feet or to the middle of its body (getY(0.5)) must reach it past the blocks
    // (ClipContext.Block.COLLIDER).
    const Level& world = renderer_.level();
    const auto rayClear = [&](double tx, double ty, double tz) {
        const double dx = tx - x, dy = ty - y, dz = tz - z;
        const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len < 1.0e-6) return true;
        return !raycastBlocks(world, {x, y, z}, {dx / len, dy / len, dz / len}, len - 0.01).has_value();
    };
    const double playerDistance = std::hypot(player_.x - x, player_.y - y, player_.z - z);
    if (playerDistance <= 5.0 && (rayClear(player_.x, player_.y, player_.z) || rayClear(player_.x, player_.y + 0.9, player_.z))) {
        hurt(scaled(playerDistance), false, false, DamageKind::Explosion, "fireworks");
    }
    if (mobSim_) {
        for (Mob& m : mobSim_->mobs()) {
            if (m.dead()) continue;
            const Aabb box = m.box();
            const double d = std::hypot(m.x - x, m.y - y, m.z - z);
            const double middle = m.y + (box.maxY - box.minY) * 0.5;
            if (d > 5.0 || !(rayClear(m.x, m.y, m.z) || rayClear(m.x, middle, m.z))) continue;
            mobSim_->hurt(m.id, scaled(d), x, z, 0.4f, true, false, killerLooting());
        }
    }
}

// The thrown tridents of this computer (ThrownTrident): the flight, what they meet, and then either loyalty's return or the trident left
// lying where it stopped as the item it is. The rules are the arrow's: the look's speed 2.5 a tick, 1% of the flight and 0.05 a tick of
// gravity lost, two half steps so a fast throw does not jump through a wall, and eight points of damage plus impaling against the aquatic.
void GameSession::tickPlayerTridents() {
    if (tridents_.empty()) return;
    const double half = 0.25;  // (a trident is narrower than a block: its box is this much either way)
    const Level& world = renderer_.level();
    for (auto it = tridents_.begin(); it != tridents_.end();) {
        LocalTrident& t = *it;
        if (t.dimension != dimension_) {  // (left behind in a dimension the player has gone from: it goes with that world)
            it = tridents_.erase(it);
            continue;
        }
        t.xo = t.x;
        t.yo = t.y;
        t.zo = t.z;
        ++t.age;
        if (t.returning) {
            // ThrownTrident.tick: through everything, towards the eye of the one who threw it, pulled harder the more loyalty it has.
            const int loyalty = enchantmentLevel(t.stack, "minecraft:loyalty");
            const std::array<double, 3> eye = player_.eyePosition(partialTick_);
            const double dx = eye[0] - t.x, dy = eye[1] - t.y, dz = eye[2] - t.z;
            const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (length < 1.5 && !dead_) {
                if (!t.free) {
                    playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, (randomFloat() - randomFloat()) * 1.4f + 2.0f);
                    inventory_.placeItemBack(std::move(t.stack), [this](const ItemStack& s) { dropFromPlayer(s); });
                }
                it = tridents_.erase(it);
                continue;
            }
            if (dead_) {  // (nobody to come back to: it drops as the item it is)
                if (!t.free) itemEntities_.spawn(t.stack, t.x, t.y, t.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f).age = -32768;
                it = tridents_.erase(it);
                continue;
            }
            const double pull = 0.05 * loyalty / std::max(length, 1.0e-6);
            t.y += dy * 0.015 * loyalty;
            t.vx = t.vx * 0.95 + dx * pull;
            t.vy = t.vy * 0.95 + dy * pull;
            t.vz = t.vz * 0.95 + dz * pull;
            t.x += t.vx;
            t.y += t.vy;
            t.z += t.vz;
            ++it;
            continue;
        }
        // A loyal trident that stuck in a block waits in it before it turns back: ThrownTrident.tick only sets dealtDamage once it has been in
        // the ground for over four ticks (a trident that hit a mob turns back at once). The return sound plays as the return starts.
        if (t.stuck > 0) {
            if (++t.stuck > 5) {
                playWorldSound("item.trident.return", SoundSource::Players, 1.0f, 1.0f);
                t.returning = true;
            }
            ++it;
            continue;
        }
        const int blockX = static_cast<int>(std::floor(t.x)), blockZ = static_cast<int>(std::floor(t.z));
        if (!world.isLoaded(blockX, blockZ)) {  // (a trident that flew into a chunk that is not there waits where it is)
            ++it;
            continue;
        }
        bool hitBlock = false;
        int hitBlockX = 0, hitBlockY = 0, hitBlockZ = 0;
        for (int step = 0; step < 2 && !hitBlock; ++step) {
            t.x += t.vx / 2.0;
            t.y += t.vy / 2.0;
            t.z += t.vz / 2.0;
            const int bx = static_cast<int>(std::floor(t.x)), by = static_cast<int>(std::floor(t.y)), bz = static_cast<int>(std::floor(t.z));
            if (by < kMinY) {
                hitBlock = true;
            } else {
                const Block block = world.block(bx, by, bz);
                if (!registry_->isAir(block) && !FluidSimulator::waterAt(block).water) {
                    const VoxelShape shape = collisionShapes().shape(block);
                    if (!shape.empty() && shape.intersects(Aabb{t.x - half, t.y - half, t.z - half, t.x + half, t.y + half, t.z + half}, bx, by, bz)) hitBlock = true;
                }
            }
            if (hitBlock) {
                hitBlockX = bx;
                hitBlockY = by;
                hitBlockZ = bz;
                t.x -= t.vx / 2.0;
                t.y -= t.vy / 2.0;
                t.z -= t.vz / 2.0;
            }
        }
        bool hitMob = false;
        if (!hitBlock && mobSim_) {
            for (Mob& m : mobSim_->mobs()) {
                if (m.dead() || !m.box().intersects(Aabb{t.x - half, t.y - half, t.z - half, t.x + half, t.y + half, t.z + half})) continue;
                // ThrownTrident.onHitEntity: eight points (ThrownTrident's own base damage) plus what impaling gives against the aquatic.
                float amount = projectiles::kTridentBaseDamage;
                if (!t.stack.enchantments.empty()) {
                    if (const EnchantmentRegistry* registry = enchantments()) {
                        amount += enchantmentAttackBonus(t.stack, m.species != nullptr ? m.species->id : std::string(), *registry);
                    }
                }
                const int victimId = m.id;
                if (mobSim_->hurt(victimId, amount, t.x - t.vx, t.z - t.vz, 0.5f, true, false, killerLooting())) {
                    advancementEvent("player_hurt_entity", "trident", "", "", "", "", "", 0, amount);  // (A Throwaway Joke)
                }
                // ThrownTrident: the player's trident that leaves the mob dead is a kill (Mob.awardKillScore through LivingEntity.die): the kill
                // statistics and player_killed_entity, as a blow or an arrow gives.
                if (const Mob* killed = mobSim_->find(victimId); killed != nullptr && killed->dead() && killed->species != nullptr) {
                    const std::string species(killed->species->id);
                    ++stats_["custom/mob_kills"];
                    ++stats_["killed/" + species];
                    advancementEvent("player_killed_entity", species, {}, {}, {}, {}, {}, -1, -1.0, killed->captain ? std::set<std::string>{"ominous_banner_head"} : std::set<std::string>());
                }
                hitMob = true;
                playWorldSound("item.trident.hit", SoundSource::Players, 1.0f, 1.0f);
                break;
            }
        }
        if (hitBlock || hitMob) {
            if (hitBlock) {
                playWorldSound("item.trident.hit_ground", SoundSource::Players, 1.0f, 1.0f);
                shatterPot(hitBlockX, hitBlockY, hitBlockZ);
                // SpeleothemBlock.onProjectileHit (a thrown trident faster than 0.6 breaks a pointed dripstone) and ChorusFlowerBlock.onProjectileHit
                // (any impact projectile breaks a chorus flower off): destroyBlock(pos, true) under projectiles_can_break_blocks, so the block drops.
                {
                    const Block struck = world.block(hitBlockX, hitBlockY, hitBlockZ);
                    const std::string& struckName = registry_->type(struck).name;
                    const double speed = std::sqrt(t.vx * t.vx + t.vy * t.vy + t.vz * t.vz);
                    if (gameRuleOn("projectiles_can_break_blocks") && ((struckName == "pointed_dripstone" && speed > 0.6) || struckName == "chorus_flower")) {
                        if (gameRuleOn("block_drops")) {
                            const Item item = itemRegistry().itemOfBlock(registry_->state(struck).block);
                            if (item != Item::Air) itemEntities_.spawn(ItemStack(item, 1), hitBlockX + 0.5, hitBlockY + 0.5, hitBlockZ + 0.5, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
                        }
                        setBlock(hitBlockX, hitBlockY, hitBlockZ, Block::Air);
                    }
                }
                // TargetBlock.onProjectileHit: a trident is not an arrow, so it lights the block up for eight ticks.
                if (redstone_ != nullptr && registry_->type(world.block(hitBlockX, hitBlockY, hitBlockZ)).name == "target") {
                    redstone_->projectileHit(hitBlockX, hitBlockY, hitBlockZ, t.x, t.y, t.z,
                                             faceToward(hitBlockX, hitBlockY, hitBlockZ, t.x, t.y, t.z), /*arrow=*/false);
                    // TargetBlock.onProjectileHit awards target_hit to the player whose projectile it was; a thrown trident is always the player's.
                    addStat("custom/target_hit");
                }
            }
            // minecraft:post_attack's channeling: a bolt comes down where the trident struck, if a storm is over the place (the game
            // asks it of both what it hit and the block it stuck in).
            // Both need the sky: a mob that sees it, or a lightning rod that does (channeling.json's hit_block).
            const int hitX = static_cast<int>(std::floor(t.x)), hitY = static_cast<int>(std::floor(t.y)), hitZ = static_cast<int>(std::floor(t.z));
            const auto seesSky = [&](int x, int y, int z) {
                int sky = 15, light = 0;
                renderer_.lightAt(x, y, z, sky, light);
                return sky >= 15;
            };
            const bool struck = hitMob ? seesSky(hitX, hitY, hitZ)
                                       : registry_->type(world.block(hitBlockX, hitBlockY, hitBlockZ)).name.ends_with("lightning_rod") && seesSky(hitBlockX, hitBlockY + 1, hitBlockZ);
            if (struck && weatherState().thundering && !t.stack.enchantments.empty() && enchantmentLevel(t.stack, "minecraft:channeling") > 0) {
                strikeLightning(static_cast<int>(std::floor(t.x)), static_cast<int>(std::floor(t.y)), static_cast<int>(std::floor(t.z)), /*channeled=*/true);
                // channeling.json's play_sound after its summon_entity: item.trident.thunder at volume 5, where the bolt came down (PlaySoundEffect).
                const std::array<double, 3> strikeAt = {t.x, t.y, t.z};
                playWorldSound("item.trident.thunder", SoundSource::Neutral, 5.0f, 1.0f, &strikeAt);
            }
            const int loyalty = t.stack.enchantments.empty() ? 0 : enchantmentLevel(t.stack, "minecraft:loyalty");
            t.vx = t.vy = t.vz = 0.0;
            if (loyalty > 0) {  // ThrownTrident's loyalty: it turns round and flies back (from a mob at once; from a block after a few ticks, above)
                if (hitMob) {
                    playWorldSound("item.trident.return", SoundSource::Players, 1.0f, 1.0f);
                    t.returning = true;
                } else {
                    t.stuck = 1;
                }
                ++it;
                continue;
            }
            // Without loyalty the trident lies where it stopped until it is picked up: as the item it is (its wear and enchantments go
            // with it), and despawns as an arrow does (ThrownTrident.tickDespawn only spares a Loyalty one).
            if (!t.free) itemEntities_.spawn(t.stack, t.x, t.y, t.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f).age = ItemEntity::kLifetimeTicks - 1200;  // (an arrow in the ground: a minute, AbstractArrow.tickDespawn)
            it = tridents_.erase(it);
            continue;
        }
        // Projectile.tick: a little of the flight lost a tick, and the fall (in water the drag is far more).
        const int bx = static_cast<int>(std::floor(t.x)), by = static_cast<int>(std::floor(t.y)), bz = static_cast<int>(std::floor(t.z));
        const bool wet = by >= kMinY && by < kMaxY && FluidSimulator::waterAt(world.block(bx, by, bz)).water;
        const double drag = wet ? 0.6 : 0.99;
        t.vx *= drag;
        t.vz *= drag;
        t.vy = t.vy * drag - 0.05;
        if (t.age > 600) {  // (a throw that met nothing for half a minute: it lies where it is)
            if (!t.free) itemEntities_.spawn(t.stack, t.x, t.y, t.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f).age = ItemEntity::kLifetimeTicks - 1200;  // (an arrow in the ground: a minute, AbstractArrow.tickDespawn)
            it = tridents_.erase(it);
            continue;
        }
        ++it;
    }
}

// The tridents in the air, drawn as the item they are (a ThrownTrident is the trident's own model turning as it flies; here it is the
// item's plate, which is what the hand draws too).
void GameSession::renderPlayerTridents(const std::array<double, 3>& camPos) {
    if (remote_ || (tridents_.empty() && rockets_.empty())) return;
    std::vector<ItemEntity> shown;
    for (const LocalRocket& r : rockets_) {
        if (r.dimension != dimension_) continue;
        ItemEntity e;
        e.stack = r.stack;
        e.x = r.x;
        e.y = r.y;
        e.z = r.z;
        e.xo = r.xo;
        e.yo = r.yo;
        e.zo = r.zo;
        e.age = r.age;
        e.pickupDelay = ItemEntity::kNeverPickUp;
        shown.push_back(std::move(e));
    }
    for (const LocalTrident& t : tridents_) {
        if (t.dimension != dimension_) continue;
        if (!renderer_.isChunkVisible(chunkOf(static_cast<int>(std::floor(t.x))), chunkOf(static_cast<int>(std::floor(t.z))))) continue;
        const double dx = t.x - camPos[0], dz = t.z - camPos[2];
        if (dx * dx + dz * dz > 64.0 * 64.0) continue;
        ItemEntity e;
        e.stack = t.stack;
        e.x = t.x;
        e.y = t.y;
        e.z = t.z;
        e.xo = t.xo;
        e.yo = t.yo;
        e.zo = t.zo;
        e.age = t.age;
        e.pickupDelay = ItemEntity::kNeverPickUp;
        shown.push_back(std::move(e));
    }
    if (!shown.empty()) hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, shown, partialTick_);
}

}  // namespace falcon
