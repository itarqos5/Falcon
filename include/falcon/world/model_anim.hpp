#pragma once

// The keyed animations a mob's model plays (the game's AnimationState objects on the entity). The mob records the tick each one started on, in
// its slot here, where the game starts the state (an entity event, a pose change, a behaviour); the renderer plays the definition of the slot
// (render/mob_anim.cpp, the tables in render/mob_animation_tables.hpp) from that tick on. kAnimNotStarted: the state is stopped.

#include <array>
#include <climits>
#include <cstddef>

namespace falcon {

enum ModelAnim : std::size_t {
    kAnimWardenAttack,     // Warden: the melee blow (entity event 4 in Warden.doHurtTarget)
    kAnimWardenSonicBoom,  // Warden: the sonic boom (entity event 62)
    kAnimWardenDig,        // Warden: the pose DIGGING
    kAnimWardenEmerge,     // Warden: the pose EMERGING
    kAnimWardenRoar,       // Warden: the pose ROARING
    kAnimWardenSniff,      // Warden: the pose SNIFFING
    kAnimFrogJump,         // Frog: the pose LONG_JUMPING (LongJumpMidJump: from the jump until it lands)
    kAnimFrogTongue,       // Frog: the pose USING_TONGUE (ShootTongue: from the catch, about ten ticks)
    kAnimFrogCroak,        // Frog: the pose CROAKING (no Falcon frog croaks yet, so it stays stopped)
    kAnimFrogSwimIdle,     // Frog: swimIdleAnimationState, running while in water and not walking
    kAnimSnifferDig,       // Sniffer: the state DIGGING (Sniffer.onSyncedDataUpdated), from the moment it noses the ground to its seed
    kAnimSnifferSniff,     // Sniffer: the state SNIFFING (longSniffAnimation), from the start of its sniff (40 to 80 ticks)
    kAnimSnifferRise,      // Sniffer: the state RISING (standUpAnimation), from the end of a dig until it is up (40 ticks)
    kAnimSnifferHappy,     // Sniffer: the state FEELING_HAPPY (happyAnimation), for 40 to 100 ticks
    kAnimSnifferScent,     // Sniffer: the state SCENTING (sniffSniffAnimation), for 40 to 80 ticks
    kAnimCamelSit,         // Camel: sitAnimationState, the sit down (CAMEL_SIT, 40 ticks), from the moment it starts to lie down
    kAnimCamelSitPose,     // Camel: sitPoseAnimationState, held while it sits (CAMEL_SIT_POSE), from the end of the sit down
    kAnimCamelStandUp,     // Camel: sitUpAnimationState, getting up (CAMEL_STANDUP, 52 ticks)
    kAnimCreakingAttack,        // Creaking: attackAnimationState, 15 ticks from its strike (Creaking.doHurtTarget, entity event 4)
    kAnimCreakingInvulnerable,  // Creaking: invulnerabilityAnimationState, 8 ticks from a blow it takes while heart-bound (entity event 66)
    kAnimBatRest,  // Bat: restAnimationState, the hanging wings, while it rests (Bat.FLAG_RESTING)
    kAnimBatFly,   // Bat: flyAnimationState, the beating wings, while it flies
    kAnimBreezeIdle,   // Breeze: idle, always running from its first tick (Breeze.tick: idle.startIfStopped)
    kAnimBreezeShoot,  // Breeze: the pose SHOOTING, for the wind charge (from its charge until the pose ends, 20 ticks)
    kAnimBreezeJump,   // Breeze: the pose LONG_JUMPING, from the leap until it lands
    kAnimBreezeInhale, // Breeze: the pose INHALING, the leap's ten ticks of drawing breath before it (Breeze.onSyncedDataUpdated)
    kAnimBreezeSlide,     // Breeze: the pose SLIDING, from the slide's start until the pose leaves it (slide.startIfStopped)
    kAnimBreezeSlideBack, // Breeze: slideBack, started each time a slide ends (Breeze.tick), so it plays after the slide
    kAnimArmadilloRollUp,   // Armadillo: rollUpAnimationState, from the roll up (ROLLING) until it is scared (ArmadilloModel.setupAnim)
    kAnimArmadilloRollOut,  // Armadillo: rollOutAnimationState, while it unrolls (UNROLLING)
    kAnimArmadilloPeek,     // Armadillo: peekAnimationState, while it is scared, and again at each peek (entity event 64)
    kAnimRabbitHop,   // Rabbit: hopAnimationState, while it hops (Rabbit.setupAnimationStates: while its jump ticks run, the hop's fifteen)
    kAnimRabbitIdle,  // Rabbit: idleHeadTiltAnimationState, from its idle countdown running out until its next hop
    kAnimCamelDash,   // Camel: dashAnimationState, while it dashes (Camel.setupAnimationStates: animateWhen(isDashing))
    kAnimCamelIdle,   // Camel: idleAnimationState, the fidget, started each time its idle countdown runs out (80 to 119 ticks)
    // A baby axolotl (BabyAxolotlModel): each of these is one of the seven states of Axolotl.tickBabyAnimations, and only the chosen one runs.
    kAnimAxolotlSwim,                  // swimAnimationState: moving in water and not on the ground
    kAnimAxolotlWalk,                  // walkAnimationState: moving on the ground, out of water
    kAnimAxolotlWalkUnderwater,        // walkUnderWaterAnimationState: moving on the ground in water, or otherwise not in the two above
    kAnimAxolotlIdleUnderwater,        // idleUnderWaterAnimationState: still, in water and not on the ground
    kAnimAxolotlIdleFloorUnderwater,   // idleUnderWaterOnGroundAnimationState: still, in water on the ground
    kAnimAxolotlIdleFloor,             // idleOnGroundAnimationState: still, out of water
    kAnimAxolotlPlayDead,              // playDeadAnimationState: playing dead (stateTicks, 200 ticks after a blow in water)
    // CopperGolem's four motions at a chest (interactionGetItem, ...NoItem, drop, ...NoDrop states).
    kAnimGolemGet,
    kAnimGolemNoGet,
    kAnimGolemDrop,
    kAnimGolemNoDrop,
    kModelAnimCount
};

inline constexpr int kAnimNotStarted = INT_MIN;  // AnimationState's startTick when it is stopped

using ModelAnimStarts = std::array<int, kModelAnimCount>;

// Every state stopped: what a new mob, and a pose that nothing set, start with.
[[nodiscard]] inline ModelAnimStarts noModelAnims() {
    ModelAnimStarts starts{};
    starts.fill(kAnimNotStarted);
    return starts;
}

}  // namespace falcon
