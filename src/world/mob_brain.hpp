#pragma once

// What a species with wits of its own (world/mob_special.cpp) may ask of the shared brain (world/mob.cpp's MobBrain).

#include "falcon/world/mob.hpp"

#include <string>
#include <string_view>

namespace falcon {

struct MobActs {
    Mobs& mobs;
    Mob& m;
    const MobTick& in;
    const Level& level;
    double dx, dy, dz, distSq;  // to the player's feet

    MobActs(Mobs& mobs_, Mob& m_, const MobTick& in_) : mobs(mobs_), m(m_), in(in_), level(*in_.level) {
        dx = in.player[0] - m.x;
        dy = in.player[1] - m.y;
        dz = in.player[2] - m.z;
        distSq = dx * dx + dy * dy + dz * dz;
    }
    MobActs(const MobActs&) = delete;
    MobActs& operator=(const MobActs&) = delete;

    [[nodiscard]] virtual float random() = 0;        // 0..1
    [[nodiscard]] virtual int randomInt(int bound) = 0;  // 0..bound-1
    virtual void walkTo(double tx, double ty, double tz, float speed) = 0;
    // PathNavigation.moveTo(Entity, reachRange, speed) for an entity standing at (tx, ty, tz): a null createPath leaves the current path and
    // speed untouched. True when moveTo(Entity) did — the path is non-null and not done (MeleeAttackGoal adds 15 ticks when it is not).
    // MeleeAttackGoal passes reachRange 0; the plain moveTo(Entity, speed) callers keep 1.
    virtual bool walkToEntity(double tx, double ty, double tz, float speed, int reachRange = 1) = 0;
    // MeleeAttackGoal: one tick of the goal against a living target whose feet are at (tx, ty, tz), eyes at eyeY, hitbox tw by th,
    // `visible` being Sensing.hasLineOfSight, `targetMob` its id (0: the player), `followEvenIfNotSeen` the goal's flag and `speed` its
    // speedModifier. True while the goal runs; `attack` is set on the tick canPerformAttack holds, and the caller then lands its blow
    // and calls resetAttackCooldown().
    virtual bool meleeGoal(double tx, double ty, double tz, double eyeY, double tw, double th, int targetMob, bool visible, bool followEvenIfNotSeen, float speed, bool& attack) = 0;
    virtual void resetAttackCooldown() = 0;
    [[nodiscard]] virtual bool canSeeMob(const Mob& other) const = 0;
    virtual void turnBody(float target, float maxStep) = 0;
    virtual void lookAt(double tx, double ty, double tz) = 0;
    virtual void lookAhead() = 0;
    virtual void stop() = 0;
    virtual void wander() = 0;
    [[nodiscard]] virtual bool canSeePlayer() const = 0;
    // A blow or a shot's worth of damage, as the game gives it on Normal: the difficulty scales it here.
    virtual void hurtPlayer(float amount, float knockback) = 0;
    // A blow the game does without the difficulty's scaling (a warden's sonic boom: target.hurtServer with a flat 10).
    virtual void hurtPlayerAsIs(float amount, float knockback) = 0;
    virtual void effectPlayer(const char* effect, int ticks, int amplifier) = 0;
    [[nodiscard]] virtual bool shielded() const = 0;  // the player's shield is up towards this mob (ask before hurtPlayer)
    virtual void sound(const char* event, float volume, float pitch) = 0;
    virtual void drop(const char* item, int count) = 0;
    // An allay sets what it holds on the top of the note block it likes (AllayAi.throwItem), which is at (bx, by, bz).
    virtual void depositOnBlock(const char* item, int count, int bx, int by, int bz, bool likedNear) = 0;
    virtual void particle(const char* name, double x, double y, double z) = 0;
    virtual bool teleportRandom() = 0;
    virtual bool setBlock(int x, int y, int z, Block b) = 0;
    virtual void barter() = 0;            // a piglin's side of a trade, where it stands
    virtual void catGift() = 0;           // a tamed cat's morning gift, where it lies (Cat.giveMorningGift)
    virtual void heroGift(const std::string& table) = 0;  // a villager's gift to the hero of the village: one roll of that gameplay/hero_of_the_village table
    virtual void explode(float power) = 0;  // where it stands (nothing when mobs may not change the world)

protected:
    ~MobActs() = default;
};

// Parrot.MOB_SOUND_MAP (world/mob_special.cpp): how many creature kinds a parrot can copy, the sound of the kind at an index, and the sound a
// parrot copies of a species (its own ambient when the map has no entry). A happy ghast's copy is "" (EMPTY: nothing is heard).
int parrotMimicCount();
std::string parrotMimicSound(int index);
std::string parrotMimicOf(std::string_view species);

// A sound a warden makes from outside its brain (Mobs::hearVibration, Mobs::summonWarden): played where the warden stands.
struct WardenSound {
    const char* event;
    float volume;
};

// Warden (world/mob_special.cpp). wardenEmerge: it comes up out of the ground (EMERGE). wardenInvulnerable: it digs or emerges, and no blow lands.
// wardenActiveAnger: the anger of the player it targets, else of its angriest suspect (AngerManagement.getActiveAnger). wardenAmbient: the sound it
// makes now ("" while it roars, digs or emerges). wardenHurt: a blow from the player (Warden.hurtServer): `close` is within five blocks.
// wardenHears: a vibration within its reach (VibrationUser.canReceiveVibration, onReceiveVibration): `byPlayer` the player made it, `byProjectile` a
// projectile of theirs did (the player is the owner), `canTarget` the player may be targeted, and (px, py, pz) the player's feet.
void wardenEmerge(Mob& m);
bool wardenInvulnerable(const Mob& m);
int wardenActiveAnger(const Mob& m);
std::string wardenAmbient(const Mob& m);
void wardenHurt(Mob& m, bool byPlayer, bool close, bool canTarget);
void wardenHears(Mob& m, double x, double y, double z, bool byPlayer, bool byProjectile, bool canTarget, const std::array<double, 3>& player, std::vector<WardenSound>& sounds);

// True when the species is one of those here, which has then thought for this tick.
bool tickSpecialBrain(MobActs& a);
// What it does about the creatures round it (world/mob_goals.cpp). True when that took the tick.
bool tickGoals(MobActs& a);
// BreakDoorGoal of a zombie that can break doors (world/mob_goals.cpp). It runs beside the brain, not instead of it: the zombie still walks and strikes.
void breakDoorGoal(MobActs& a);

}  // namespace falcon
