#include "mob_anim.hpp"

#include "falcon/render/mob_animation_tables.hpp"
#include "keyframe_animation.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace falcon {

namespace {

// AnimationState.ifStarted: a keyed animation of the model plays from the tick its slot started on, and not at all while the slot is stopped.
void playKeyed(const anim::Definition& definition, const MobPose& pose, ModelAnim slot, EntityPart& model) {
    anim::State state;
    state.startTick = pose.animStart[slot];
    anim::apply(definition, state, static_cast<float>(pose.ageTicks), 1.0f, model);
}

}  // namespace

void animateMobModel(const std::string& type, EntityPart& model, const MobPose& pose) {
    const float age = static_cast<float>(pose.ageTicks);
    const auto turn = [&](const std::string& name, std::size_t axis, float radians) {
        if (EntityPart* part = model.find(name)) part->rotation[axis] += radians;
    };
    if (type == "squid" || type == "glow_squid") {  // SquidModel.setupAnim: the tentacles open and close together
        const float angle = std::abs(std::sin(age * 0.1f)) * 0.8f;
        for (int i = 0; i < 8; ++i) turn("tentacle" + std::to_string(i), 0, angle);
    } else if (type == "dolphin") {  // DolphinModel: the tail beats as it goes
        if (pose.walkSpeed > 0.05f) {
            turn("tail", 0, -0.1f - 0.1f * std::cos(age));
            turn("tail_fin", 0, -0.2f * std::cos(age));
        }
    } else if (type == "frog") {  // FrogModel.setupAnim: the jump, croak and tongue states, the walk (swimming, or on land), then the idle while it floats
        playKeyed(anim::frog::FROG_JUMP(), pose, kAnimFrogJump, model);
        playKeyed(anim::frog::FROG_CROAK(), pose, kAnimFrogCroak, model);
        playKeyed(anim::frog::FROG_TONGUE(), pose, kAnimFrogTongue, model);
        if (pose.swimming) anim::applyWalk(anim::frog::FROG_SWIM(), pose.walkPosition, pose.walkSpeed, 1.0f, 2.5f, model);
        else anim::applyWalk(anim::frog::FROG_WALK(), pose.walkPosition, pose.walkSpeed, 1.5f, 2.5f, model);
        playKeyed(anim::frog::FROG_IDLE_WATER(), pose, kAnimFrogSwimIdle, model);
        // FrogModel: croakingBody.visible = croakAnimationState.isStarted(), so the throat is not drawn until a croak
        if (EntityPart* body = model.find("body")) {
            std::erase_if(body->children, [&pose](const EntityPart& part) { return part.name == "croaking_body" && pose.animStart[kAnimFrogCroak] == kAnimNotStarted; });
        }
    } else if (type == "axolotl" && pose.baby) {  // BabyAxolotlModel.setupAnim: the floor walk (at 15 and 30) while its walk runs, then the one state that plays
        // (the swim, the walks, the idles and the play dead). The underwater walk uses the floor walk's keyed animation, as the model's walk state does.
        if (pose.animStart[kAnimAxolotlWalk] != kAnimNotStarted) anim::applyWalk(anim::baby_axolotl::AXOLOTL_WALK_FLOOR(), pose.walkPosition, pose.walkSpeed, 15.0f, 30.0f, model);
        playKeyed(anim::baby_axolotl::BABY_AXOLOTL_SWIM(), pose, kAnimAxolotlSwim, model);
        playKeyed(anim::baby_axolotl::WALK_FLOOR_UNDERWATER(), pose, kAnimAxolotlWalk, model);
        playKeyed(anim::baby_axolotl::WALK_FLOOR_UNDERWATER(), pose, kAnimAxolotlWalkUnderwater, model);
        playKeyed(anim::baby_axolotl::IDLE_UNDERWATER(), pose, kAnimAxolotlIdleUnderwater, model);
        playKeyed(anim::baby_axolotl::IDLE_FLOOR_UNDERWATER(), pose, kAnimAxolotlIdleFloorUnderwater, model);
        playKeyed(anim::baby_axolotl::BABY_AXOLOTL_IDLE_FLOOR(), pose, kAnimAxolotlIdleFloor, model);
        playKeyed(anim::baby_axolotl::BABY_AXOLOTL_PLAY_DEAD(), pose, kAnimAxolotlPlayDead, model);
    } else if (type == "axolotl") {  // AxolotlModel: the tail sways and the legs paddle
        turn("tail", 1, 0.25f * std::sin(age * 0.2f));
        const float swing = std::cos(pose.walkPosition * 0.6662f) * pose.walkSpeed;
        turn("right_hind_leg", 0, swing);
        turn("left_front_leg", 0, swing);
        turn("left_hind_leg", 0, -swing);
        turn("right_front_leg", 0, -swing);
    } else if (type == "guardian" || type == "elder_guardian") {  // GuardianModel: the three parts of the tail swing
        const float swing = std::sin(age * 0.3f) * 0.2f;
        turn("tail0", 1, swing);
        turn("tail1", 1, swing);
        turn("tail2", 1, swing);
    } else if (type == "shulker") {  // ShulkerModel.setupAnim: the lid's pivot rises and falls with the peek (16 plus 8 times the sine, and a wobble
        // once it is fully open), and the lid turns from a peek of 0.3 on, by the fourth power of the sine's distance from -1
        const float bs = (0.5f + pose.action) * 3.1415927f;
        const float extra = bs > 3.1415927f ? std::sin(age * 0.1f) * 0.7f : 0.0f;
        if (EntityPart* lid = model.find("lid")) {
            lid->offset[1] = 16.0f + std::sin(bs) * 8.0f + extra;
            const float q = -1.0f + std::sin(bs);
            lid->rotation[1] = pose.action > 0.3f ? q * q * q * q * 3.1415927f * 0.125f : 0.0f;
        }
    } else if (type == "vex") {  // VexModel: the wings beat
        const float flap = std::cos(age * 1.2f) * 0.35f;
        turn("right_wing", 1, flap);
        turn("left_wing", 1, -flap);
    } else if (type == "wither") {  // WitherBossModel: the middle head looks, the other two nod
        turn("center_head", 1, pose.headYaw * 0.017453293f);
        turn("center_head", 0, pose.headPitch * 0.017453293f);
        turn("left_head", 0, std::sin(age * 0.05f) * 0.2f);
        turn("right_head", 0, std::cos(age * 0.05f) * 0.2f);
    } else if (type == "camel" || type == "camel_husk") {  // CamelModel.setupAnim (BabyCamelModel's tables for a calf): the walk (at 2 and 2.5), then the
        // sit down, the sitting pose, getting up, the fidget and the dash, each from its own start tick
        const bool baby = pose.baby;
        anim::applyWalk(baby ? anim::camel_baby::CAMEL_BABY_WALK() : anim::camel::CAMEL_WALK(), pose.walkPosition, pose.walkSpeed, 2.0f, 2.5f, model);
        playKeyed(baby ? anim::camel_baby::CAMEL_BABY_SIT() : anim::camel::CAMEL_SIT(), pose, kAnimCamelSit, model);
        playKeyed(baby ? anim::camel_baby::CAMEL_BABY_SIT_POSE() : anim::camel::CAMEL_SIT_POSE(), pose, kAnimCamelSitPose, model);
        playKeyed(baby ? anim::camel_baby::CAMEL_BABY_STANDUP() : anim::camel::CAMEL_STANDUP(), pose, kAnimCamelStandUp, model);
        playKeyed(baby ? anim::camel_baby::CAMEL_BABY_IDLE() : anim::camel::CAMEL_IDLE(), pose, kAnimCamelIdle, model);
        playKeyed(baby ? anim::camel_baby::CAMEL_BABY_DASH() : anim::camel::CAMEL_DASH(), pose, kAnimCamelDash, model);
    } else if (type == "creaking") {  // CreakingModel.setupAnim: the walk while it can move (not while a player watches it), then the attack and the flinch
        if (pose.action == 0.0f) anim::applyWalk(anim::creaking::CREAKING_WALK(), pose.walkPosition, pose.walkSpeed, 1.0f, 1.0f, model);
        playKeyed(anim::creaking::CREAKING_ATTACK(), pose, kAnimCreakingAttack, model);
        playKeyed(anim::creaking::CREAKING_INVULNERABLE(), pose, kAnimCreakingInvulnerable, model);
    } else if (type == "rabbit") {  // RabbitModel.setupAnim: the head looks where the rabbit looks, unless its idle head tilt is playing; then the hop and the tilt
        const bool tilting = pose.animStart[kAnimRabbitIdle] != kAnimNotStarted;
        if (!tilting) {
            if (EntityPart* head = model.find("head")) {
                head->rotation[0] = pose.headPitch * 0.017453293f;
                head->rotation[1] = pose.headYaw * 0.017453293f;
            }
        }
        playKeyed(pose.baby ? anim::baby_rabbit::HOP() : anim::rabbit::HOP(), pose, kAnimRabbitHop, model);
        playKeyed(pose.baby ? anim::baby_rabbit::IDLE_HEAD_TILT() : anim::rabbit::IDLE_HEAD_TILT(), pose, kAnimRabbitIdle, model);
    } else if (type == "armadillo") {  // ArmadilloModel.setupAnim: rolled up only the ball shows; out of it the walk (16.5 and 2.5), then the roll out,
        // roll up and peek keyed animations, each from the tick its state started on (the baby's own)
        const bool rolled = pose.action > 0.5f;
        std::erase_if(model.children, [rolled](const EntityPart& part) { return rolled ? part.name != "cube" : part.name == "cube"; });
        if (!rolled) {
            anim::applyWalk(pose.baby ? anim::baby_armadillo::ARMADILLO_BABY_WALK() : anim::armadillo::ARMADILLO_WALK(), pose.walkPosition, pose.walkSpeed, 16.5f, 2.5f, model);
        }
        playKeyed(pose.baby ? anim::baby_armadillo::ARMADILLO_BABY_ROLL_OUT() : anim::armadillo::ARMADILLO_ROLL_OUT(), pose, kAnimArmadilloRollOut, model);
        playKeyed(pose.baby ? anim::baby_armadillo::ARMADILLO_BABY_ROLL_UP() : anim::armadillo::ARMADILLO_ROLL_UP(), pose, kAnimArmadilloRollUp, model);
        playKeyed(pose.baby ? anim::baby_armadillo::ARMADILLO_BABY_PEEK() : anim::armadillo::ARMADILLO_PEEK(), pose, kAnimArmadilloPeek, model);
    } else if (type == "copper_golem") {  // CopperGolemModel.setupAnim: the walk (at 2 and 2.5), the one with an item while it carries, and the motions at a chest.
        anim::applyWalk(pose.carrying ? anim::copper_golem::COPPER_GOLEM_WALK_ITEM() : anim::copper_golem::COPPER_GOLEM_WALK(), pose.walkPosition, pose.walkSpeed, 2.0f, 2.5f, model);
        playKeyed(anim::copper_golem::COPPER_GOLEM_CHEST_INTERACTION_NOITEM_GET(), pose, kAnimGolemGet, model);
        playKeyed(anim::copper_golem::COPPER_GOLEM_CHEST_INTERACTION_NOITEM_NOGET(), pose, kAnimGolemNoGet, model);
        playKeyed(anim::copper_golem::COPPER_GOLEM_CHEST_INTERACTION_ITEM_DROP(), pose, kAnimGolemDrop, model);
        playKeyed(anim::copper_golem::COPPER_GOLEM_CHEST_INTERACTION_ITEM_NODROP(), pose, kAnimGolemNoDrop, model);
    } else if (type == "fox" && pose.baby) {  // BabyFoxModel.setWalkingPose: the baby walk is added to the legs the walk has already swung
        anim::applyWalk(anim::fox_baby::FOX_BABY_WALK(), pose.walkPosition, pose.walkSpeed, 1.0f, 2.5f, model);
    } else if (type == "sniffer") {  // SnifferModel.setupAnim: the walk (SNIFFER_WALK, at 9 and 100), then the dig while it roots about for a seed
        anim::applyWalk(anim::sniffer::SNIFFER_WALK(), pose.walkPosition, pose.walkSpeed, 9.0f, 100.0f, model);
        playKeyed(anim::sniffer::SNIFFER_DIG(), pose, kAnimSnifferDig, model);
        playKeyed(anim::sniffer::SNIFFER_LONGSNIFF(), pose, kAnimSnifferSniff, model);
        playKeyed(anim::sniffer::SNIFFER_STAND_UP(), pose, kAnimSnifferRise, model);
        playKeyed(anim::sniffer::SNIFFER_HAPPY(), pose, kAnimSnifferHappy, model);
        playKeyed(anim::sniffer::SNIFFER_SNIFFSNIFF(), pose, kAnimSnifferScent, model);
    } else if (type == "allay") {  // AllayModel.setupAnim: the wings beat with the walk, the body leans as it flies, the arms hang and bob while it hovers,
        // and a dancing allay (to a jukebox) tilts its head and rocks its root to the beat. Not modelled: the holding of an item (its arms raise) and
        // the spin of a dance, which need the allay's own timers, so the arms stay down and the root does not turn.
        const float deg = 0.017453293f;
        const float speed = pose.walkSpeed, pos = pose.walkPosition;
        const float flapAmount = std::cos(age * 20.0f * deg + pos) * 3.1415927f * 0.15f + speed;
        const float idleBobSpeed = age * 9.0f * deg;
        const float flying = std::min(speed / 0.3f, 1.0f);
        const float idleBob = 1.0f - flying;
        if (pose.dancing) {
            const float danceSpeed = age * 8.0f * deg + speed;
            const float danceFrequency = std::cos(danceSpeed) * 16.0f * deg;
            if (EntityPart* root = model.find("root")) root->rotation[2] = danceFrequency;
            if (EntityPart* head = model.find("head")) {
                head->rotation[0] = 0.0f;
                head->rotation[1] = std::cos(danceSpeed) * 30.0f * deg;
                head->rotation[2] = std::cos(danceSpeed) * 14.0f * deg;
            }
        }
        if (EntityPart* wing = model.find("right_wing")) {
            wing->rotation[0] = 0.43633232f * (1.0f - flying);
            wing->rotation[1] = -0.78539816f + flapAmount;
        }
        if (EntityPart* wing = model.find("left_wing")) {
            wing->rotation[0] = 0.43633232f * (1.0f - flying);
            wing->rotation[1] = 0.78539816f - flapAmount;
        }
        if (EntityPart* body = model.find("body")) body->rotation[0] = flying * 0.78539816f;
        if (EntityPart* root = model.find("root")) root->offset[1] += std::cos(idleBobSpeed) * 0.25f * idleBob;
        // holdingItemFactor: the arms raise while it holds an item (Allay.holdingItemAnimationTicks climbs to 5 over five ticks; the step here is
        // taken at once, as the item is in the hand, since the allay's own timer is not kept). Not holding: 0, the arms as before.
        const float holding = pose.mainHand.empty() ? 0.0f : 1.0f;
        // (the arms' sway while it hovers: a fixed drop of 25 degrees, and the bob of 13.5 degrees either way, out and in; the bob fades as the arms go up)
        const float armIdleBobAmount = 0.43633232f - std::cos(idleBobSpeed + 4.71238898f) * 3.1415927f * 0.075f * idleBob * (1.0f - holding);
        // Mth.lerp(flying, -PI / 3, -1.134464): how far up the arms come when it flies, and the holding factor scales it
        const float armFlyingRotX = holding * (-1.0471976f + flying * (-1.134464f + 1.0471976f));
        if (EntityPart* arm = model.find("left_arm")) {
            arm->rotation[0] = armFlyingRotX;
            arm->rotation[1] = -0.27925268f * holding;
            arm->rotation[2] = -armIdleBobAmount;
        }
        if (EntityPart* arm = model.find("right_arm")) {
            arm->rotation[0] = armFlyingRotX;
            arm->rotation[1] = 0.27925268f * holding;
            arm->rotation[2] = armIdleBobAmount;
        }
    } else if (type == "nautilus" || type == "zombie_nautilus") {  // NautilusModel.setupAnim: the body leans with the head, at most 10 degrees either way
        // (applyBodyRotation), and the swim cycle runs on the walk with the age added (walk + age / 5, the amount + 0.2, at 2 and 3)
        if (EntityPart* body = model.find("body")) {
            body->rotation[1] = std::clamp(pose.headYaw, -10.0f, 10.0f) * 0.017453293f;
            body->rotation[0] = std::clamp(pose.headPitch, -10.0f, 10.0f) * 0.017453293f;
        }
        anim::applyWalk(anim::nautilus::SWIMMING(), pose.walkPosition + age / 5.0f, pose.walkSpeed + 0.2f, 2.0f, 3.0f, model);
    } else if (type == "bat") {  // BatModel.setupAnim: the flying wings, and the resting ones while it hangs (one of the two plays at a time)
        playKeyed(anim::bat::BAT_FLYING(), pose, kAnimBatFly, model);
        playKeyed(anim::bat::BAT_RESTING(), pose, kAnimBatRest, model);
    } else if (type == "breeze") {  // BreezeModel: the rods turn about it (the wind is a layer of its own)
        std::erase_if(model.children, [](const EntityPart& part) { return part.name == "wind_body"; });
        // BreezeModel.setupAnim: the idle turns the rods, and the shoot, the leap (jump) and the rest play over it from their own starts
        playKeyed(anim::breeze::IDLE(), pose, kAnimBreezeIdle, model);
        playKeyed(anim::breeze::SHOOT(), pose, kAnimBreezeShoot, model);
        playKeyed(anim::breeze::SLIDE(), pose, kAnimBreezeSlide, model);
        playKeyed(anim::breeze::SLIDE_BACK(), pose, kAnimBreezeSlideBack, model);
        playKeyed(anim::breeze::INHALE(), pose, kAnimBreezeInhale, model);
        playKeyed(anim::breeze::JUMP(), pose, kAnimBreezeJump, model);
    } else if (type == "tadpole") {  // TadpoleModel: the tail wags
        turn("tail", 1, -0.25f * std::sin(age * 0.3f));
    } else if (type == "warden") {  // WardenModel.setupAnim (the idle sway, the walk and the tendrils; the keyed attack, roar, dig and emerge are not drawn)
        // animateHeadLookTarget: the head looks where the warden does. These are set, not added to, as the humanoid's arms and legs were above.
        if (EntityPart* head = model.find("head")) {
            head->rotation[0] = pose.headPitch * 0.017453293f;
            head->rotation[1] = pose.headYaw * 0.017453293f;
        }
        // WardenModel.animateWalk: the body and head rock with the stride, at most 0.35 (the speed is 3 times its own, up to 0.5).
        const float speedModifier = std::min(0.5f, 3.0f * pose.walkSpeed);
        const float adjustedPos = pose.walkPosition * 0.8662f;
        const float speedModifierWithMin = std::min(0.35f, speedModifier);
        const float cosPos = std::cos(adjustedPos), sinPos = std::sin(adjustedPos);
        if (EntityPart* head = model.find("head")) {
            head->rotation[2] += 0.3f * sinPos * speedModifier;
            head->rotation[0] += 1.2f * std::cos(adjustedPos + 1.5707964f) * speedModifierWithMin;
        }
        if (EntityPart* body = model.find("body")) {
            body->rotation[2] = 0.1f * sinPos * speedModifier;
            body->rotation[0] = 1.0f * cosPos * speedModifierWithMin;
        }
        if (EntityPart* leg = model.find("left_leg")) leg->rotation[0] = 1.0f * cosPos * speedModifier;
        if (EntityPart* leg = model.find("right_leg")) leg->rotation[0] = std::cos(adjustedPos + 3.14159265f) * speedModifier;
        // resetArmPoses: the arms are back at their sockets, swinging with the stride, and no roll.
        if (EntityPart* arm = model.find("left_arm")) { arm->rotation = {-0.8f * cosPos * speedModifier, 0.0f, 0.0f}; }
        if (EntityPart* arm = model.find("right_arm")) { arm->rotation = {-0.8f * sinPos * speedModifier, 0.0f, 0.0f}; }
        // animateIdlePose: the head and the body sway slowly even standing still.
        const float scaledAge = age * 0.1f;
        if (EntityPart* head = model.find("head")) {
            head->rotation[2] += 0.06f * std::cos(scaledAge);
            head->rotation[0] += 0.06f * std::sin(scaledAge);
        }
        if (EntityPart* body = model.find("body")) {
            body->rotation[2] += 0.025f * std::sin(scaledAge);
            body->rotation[0] += 0.025f * std::cos(scaledAge);
        }
        // animateTendrils: the tendrils flap in turn with the tendril animation (Warden.getTendrilAnimation, 0..1), opposite ways.
        const float tendrilX = pose.tendril * (std::cos(age * 2.25f) * 3.14159265f * 0.1f);
        if (EntityPart* tendril = model.find("left_tendril")) tendril->rotation[0] = tendrilX;
        if (EntityPart* tendril = model.find("right_tendril")) tendril->rotation[0] = -tendrilX;
        // WardenModel.setupAnim's keyed animations, in its order, each from its own start tick (a stopped one plays nothing)
        playKeyed(anim::warden::WARDEN_ATTACK(), pose, kAnimWardenAttack, model);
        playKeyed(anim::warden::WARDEN_SONIC_BOOM(), pose, kAnimWardenSonicBoom, model);
        playKeyed(anim::warden::WARDEN_DIG(), pose, kAnimWardenDig, model);
        playKeyed(anim::warden::WARDEN_EMERGE(), pose, kAnimWardenEmerge, model);
        playKeyed(anim::warden::WARDEN_ROAR(), pose, kAnimWardenRoar, model);
        playKeyed(anim::warden::WARDEN_SNIFF(), pose, kAnimWardenSniff, model);
    } else if (type == "wolf") {  // WolfRenderState.getBodyRollAngle, as WolfModel.shakeOffWater and AdultWolfModel.shakeOffWater roll the parts: the body
        // shakes from the back, the upper body and the tail from their own offsets (a baby has only the body's roll, and its head's is not drawn here)
        const auto roll = [&pose](float offset) {
            const float progress = std::clamp((pose.shakeAnim + offset) / 1.8f, 0.0f, 1.0f);
            return std::sin(progress * 3.14159265f) * std::sin(progress * 3.14159265f * 11.0f) * 0.15f * 3.14159265f;
        };
        if (EntityPart* body = model.find("body")) body->rotation[2] = roll(-0.16f);
        if (!pose.baby) {
            if (EntityPart* head = model.find("real_head")) head->rotation[2] = pose.headRoll + roll(0.0f);  // (and the tilt as it begs)
            if (EntityPart* upper = model.find("upper_body")) upper->rotation[2] = roll(-0.08f);
            if (EntityPart* tail = model.find("real_tail")) tail->rotation[2] = roll(-0.2f);
        }
    }
}

}  // namespace falcon
