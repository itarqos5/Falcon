#include "falcon/game/game_session.hpp"
#include "falcon/world/biome_tags.hpp"
#include "falcon/world/cauldron.hpp"
#include "falcon/util/log.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/cauldron.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/mod_content_apply.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/powder_snow.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <thread>

#include <GLFW/glfw3.h>

// GameSession: the player's body, health, sounds and what happens to the player every tick.

namespace falcon {

// Camera.tick and AbstractClientPlayer.getFieldOfViewModifier: flying is 10% wider, and the speed against the walking speed (sprinting is +30%) widens it by half of the
// difference; the option scales it all, and what is shown follows it by half the distance every tick.
void GameSession::tickFovModifier() {
    float target = 1.0f;
    if (usingSpyglass_) {
        target = 0.1f;
    } else if (zoomKeyHeld_) {
        target = zoomFactor_;  // (the wheel moves it while the key is held, so the view follows the next tick)
    } else {
        if (player_.flying) target *= 1.1f;
        const float speed = player_.sprinting ? 1.3f : 1.0f;  // (the movement speed against the walking speed of 0.1)
        target *= (speed + 1.0f) / 2.0f;
        const float scale = static_cast<float>(services_.options.fovEffectScale);
        target = 1.0f + (target - 1.0f) * scale;
    }
    fovModifierO_ = fovModifier_;
    fovModifier_ = std::clamp(fovModifier_ + (target - fovModifier_) * 0.5f, 0.1f, 1.5f);
}

int GameSession::skyDarken() const {
    if (dimension_ != 0) return 0;
    const double ticks = static_cast<double>(dayTime_);
    float level = 15.0f - (timeline_ ? timeline_->sky(ticks) : daycycle::sky(ticks)).darkSteps;
    // WeatherAttributes: rain, then thunder, each pulls the sky light towards 4 by its own share (Level.getThunderLevel is thunder times rain).
    const float thunder = weather_.thunderLevel * weather_.rainLevel, rain = weather_.rainLevel - thunder;
    if (rain > 0.0f) level += rain * 0.3125f * (4.0f - level);
    if (thunder > 0.0f) level += thunder * 0.52734375f * (4.0f - level);
    return static_cast<int>(15.0f - level);
}

// LivingEntity.startSleeping at the head of a bed: the body goes an eighth above the bed's top and both halves are marked as taken.
void GameSession::beginSleep(int x, int y, int z) {
    const Block bed = renderer_.level().block(x, y, z);
    const bool straw = registry_->type(bed).name == "straw_bed";
    int dx = 0, dz = 0;
    float facingYaw = 0.0f;
    bedFacing(registry_->get(bed, "facing"), dx, dz, facingYaw);
    sleeping_ = true;
    sleepCounter_ = 0;
    sleepBed_ = {x, y, z};
    addStat(straw ? "custom/sleep_in_straw_bed" : "custom/sleep_in_bed");  // (AbstractBedBlock.getSleptInBedStatType)
    setBlock(x, y, z, registry_->with(bed, "occupied", "true"));
    const Block foot = renderer_.level().block(x - dx, y, z - dz);
    if (registry_->type(foot).name == registry_->type(bed).name) setBlock(x - dx, y, z - dz, registry_->with(foot, "occupied", "true"));
    if (ridingLocalBoat()) dismountLocalBoat();
    if (ridingLocalMinecart()) dismountLocalMinecart();
    if (ridingMobId_ >= 0) dismountMob();
    player_.setPosition(x + 0.5, y + (straw ? 0.25 : 0.5625) + 0.125, z + 0.5);  // (getSleepHeight: a straw bed lies lower)
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    player_.fallFlying = false;
    player_.flying = false;
    player_.sneaking = false;
    player_.setSleeping(true);
}

// LivingEntity.stopSleeping with Player.stopSleepInBed: the bed is free again, a straw bed falls apart, and the player stands up beside it
// looking back at it. A forced wake (hurt, the bed gone) has no fade out.
void GameSession::wakeUp(bool forceful) {
    if (!sleeping_) return;
    sleeping_ = false;
    sleepCounter_ = forceful ? 0 : 100;
    player_.setSleeping(false);
    const auto [x, y, z] = sleepBed_;
    const Block bed = renderer_.level().block(x, y, z);
    const std::string name = registry_->type(bed).name;
    if (!name.ends_with("_bed")) return;
    int dx = 0, dz = 0;
    float facingYaw = 0.0f;
    bedFacing(registry_->get(bed, "facing"), dx, dz, facingYaw);
    const Block foot = renderer_.level().block(x - dx, y, z - dz);
    const bool whole = registry_->type(foot).name == name;
    if (name == "straw_bed") {  // (BedRule.destroyOnLeave)
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        playWorldSound("block.straw_bed.break_leave", SoundSource::Blocks, 1.0f, 1.0f, &where);
        setBlock(x, y, z, Block::Air);
        if (whole) setBlock(x - dx, y, z - dz, Block::Air);
    } else {
        setBlock(x, y, z, registry_->with(bed, "occupied", "false"));
        if (whole) setBlock(x - dx, y, z - dz, registry_->with(foot, "occupied", "false"));
    }
    const std::array<double, 3> at = bedStandUpPosition(x, y, z, dx, dz, player_.yaw);
    const float look = static_cast<float>(std::atan2(z + 0.5 - at[2], x + 0.5 - at[0]) * 180.0 / 3.14159265358979323846) - 90.0f;
    player_.setPosition(at[0], at[1], at[2]);
    player_.yaw = player_.yawO = look;
    player_.pitch = player_.pitchO = 0.0f;
}

void GameSession::leaveBed() {
    if (!sleeping_) return;
    if (remote_) remote_->sendStopSleeping();  // (the server wakes the player and says so)
    else wakeUp(false);
}

// A tick of lying in bed, and of the dark lifting afterwards (Player.tick, ServerLevel's sleeping players).
void GameSession::tickSleep() {
    if (!sleeping_) {
        if (sleepCounter_ > 0 && ++sleepCounter_ >= 110) sleepCounter_ = 0;
        return;
    }
    sleepCounter_ = std::min(100, sleepCounter_ + 1);
    player_.tickLyingDown();
    if (remote_) return;
    const auto [x, y, z] = sleepBed_;
    if (!registry_->type(renderer_.level().block(x, y, z)).name.ends_with("_bed")) {  // (LivingEntity.checkBedExists)
        wakeUp(true);
    } else if (dimension_ != 0 || skyDarken() < 4) {  // (it is day: nobody can sleep any longer)
        wakeUp(false);
    } else if (sleepCounter_ >= 100 && std::atoi(gameRuleValue("players_sleeping_percentage").c_str()) <= 100) {
        // SleepStatus: more than 100 % of the players can never be in bed, so that rule keeps the night.
        if (gameRuleOn("advance_time")) setDayTime((dayTime() / 24000 + 1) * 24000);  // (ClockTimeMarkers.WAKE_UP_FROM_SLEEP)
        wakeUp(false);
        wokeAfterLongSleep_ = true;
        if (gameRuleOn("advance_weather") && weather_.raining) {  // (ServerLevel.resetWeatherCycle)
            weather_.raining = weather_.thundering = false;
            weather_.rainTime = weather_.thunderTime = 0;
        }
    }
}

// BlockState.getFellFromLocation for a climbable: the FellFromLocation id that names it in the death message (the ladder, vines, the two vines of the
// nether, scaffolding, and any other climbable such as a trapdoor over a ladder).
static std::string fellFromClimbable(std::string_view block) {
    if (block == "ladder") return "ladder";
    if (block == "vine") return "vines";
    if (block == "weeping_vines" || block == "weeping_vines_plant") return "weeping_vines";
    if (block == "twisting_vines" || block == "twisting_vines_plant") return "twisting_vines";
    if (block == "scaffolding") return "scaffolding";
    return "other_climbable";
}

void GameSession::tickPlayer(double seconds, bool steering) {
    // /tick rate: how many ticks a second the world runs at (the game's own fixed 20 until the command says otherwise).
    const double tickSeconds = 1.0 / std::max(1.0, tickRate_);
    tickAccumulator_ += std::max(seconds, 0.0);
    int due = static_cast<int>(tickAccumulator_ / tickSeconds);
    tickAccumulator_ -= due * tickSeconds;
    partialTick_ = std::clamp(tickAccumulator_ / tickSeconds, 0.0, 1.0);
    if (tickFrozen_) {
        // /tick freeze: nothing of the world moves until /tick step runs the ticks it is told to. The real time that went by is dropped,
        // so unfreezing does not let a frozen minute play out at once.
        tickAccumulator_ = 0.0;
        partialTick_ = 0.0;
        due = std::min(tickSteps_, kMaxTicksPerFrame);
        tickSteps_ -= due;
    }
    if (due == 0) return;
    // A menu that does not stop the game (the inventory) takes the keys: no walking, no jumping, but the world goes on.
    const PlayerInput input = steering ? sampleInput() : PlayerInput{};
    if (steering && services_.options.toggleSprint && !input.forward) sprintLatched_ = false;  // stopping ends a toggled sprint
    // The game's own catch-up limit, on a server too: see kMaxTicksPerFrame (the server resets its one-position-a-tick count on
    // client_tick_end, which goes out after every tick here).
    for (int i = 0; i < std::min(due, kMaxTicksPerFrame); ++i) {
        if (remote_) remote_->releaseActions();  // (what the clicks and keys since the last tick sent: before this tick's movement)
        // ItemInHandRenderer.tick belongs to the game tick: its two heights are drawn between on that tick's partialTick_. A second accumulator of its own
        // (tickHud) fell out of step on a server, which ticks the player while the world loads, and the hand then jumped back and forth whenever it moved.
        hand_.tick(inventory_.selectedItem(), inventory_.offhand(), player_.yaw, player_.pitch);
        tickTutorial(input);  // (Minecraft.tick: the tutorial's look, the player's keys, then its own tick)
        playerAgeTicks_ += 1.0;
        tickMovingBlocks();
        if (activationTicks_ > 0) --activationTicks_;
        tickChestLids();
        if (dead_) ++deathTime_;  // (LivingEntity.tickDeath: the fall-over runs while the death screen is up)
        for (int slot = 0; slot < inventory_.size(); ++slot) {
            ItemStack& stack = inventory_.item(slot);
            if (stack.popTime > 0) --stack.popTime;
        }
        if (spectateId_ >= 0) {  // /spectate: the camera rides on the mob, as SpectatorCamera's follow does
            const Mob* watched = mobSim_ ? mobSim_->find(spectateId_) : nullptr;
            if (watched == nullptr || watched->dead()) {
                spectateId_ = -1;
            } else {
                player_.setPosition(watched->x, watched->eyeY() - Player::kEyeHeight, watched->z);
                player_.vx = player_.vy = player_.vz = 0.0;
            }
        }
        if (remote_) {  // set_camera on a server: the view is on another entity (a spectator's), and the player's view goes with it
            if (const net::RemotePlayer* watched = remote_->cameraTarget()) {
                player_.setPosition(watched->x, watched->y, watched->z);
                player_.vx = player_.vy = player_.vz = 0.0;
            }
        }
        tickSleep();  // (a sleeper lies still while the clock and the world go on)
        bool jumpedThisTick = false;
        if (!pinnedPose_ && !sleeping_) {  // (a pinned camera, for screenshots, freezes the player; the world goes on)
            const double vx = player_.vx, vy = player_.vy, vz = player_.vz;  // (what it was going at, for a splash)
            if (ridingLocalBoat() && input.shift) dismountLocalBoat();
            if (ridingLocalMinecart() && input.shift) dismountLocalMinecart();
            BoatInput boatKeys;
            boatKeys.left = input.left;
            boatKeys.right = input.right;
            boatKeys.up = input.forward;
            boatKeys.down = input.backward;
            handsBusy_ = false;
            tickLocalBoats(boatKeys, steering);
            player_.solidBoxes.clear();
            for (const LocalBoat& boat : localBoats_) {
                if (boat.id != ridingBoatId_ && std::abs(boat.body.x - player_.x) < 8.0 && std::abs(boat.body.z - player_.z) < 8.0) player_.solidBoxes.push_back(boat.body.boundingBox());
            }
            tickLocalMinecarts();
            if (ridingLocalBoat()) {
                LocalBoat* local = localBoat(ridingBoatId_);
                player_.xo = player_.x;
                player_.yo = player_.y;
                player_.zo = player_.z;
                player_.yawO = player_.yaw;
                player_.pitchO = player_.pitch;
                player_.vx = player_.vy = player_.vz = 0.0;
                player_.fallDistance = 0.0;
                if (local != nullptr) {
                    const bool raft = local->type.size() >= 5 && local->type.compare(local->type.size() - 5, 5, "_raft") == 0;
                    const int index = static_cast<int>(local->mobs.size());
                    const std::array<double, 3> seat = local->body.seat(raft, index, index + 1, local->chest != nullptr);
                    // The seat itself, without Player.setPosition: that one also moves the "where the player was a tick ago" to the
                    // seat, which left the camera stepping to the boat's new place every tick instead of easing along (Entity.setPos
                    // does not touch it; the game sets the old position in baseTick).
                    player_.x = seat[0];
                    player_.y = seat[1];
                    player_.z = seat[2];
                    player_.yaw += local->body.deltaRotation;  // (AbstractBoat.positionRider: the rider turns with the boat)
                    clampRiderYaw(local->body.yaw);
                    player_.onGround = local->body.onGround;
                    player_.horizontalCollision = local->body.horizontalCollision;
                }
                player_.usingItem = false;
            } else if (ridingLocalMinecart()) {
                // Entity.positionRider on a cart: the rider goes where the cart does, and is left to look where they like (a cart turns
                // nobody, unlike a boat).
                LocalMinecart* local = localMinecart(ridingMinecartId_);
                player_.xo = player_.x;
                player_.yo = player_.y;
                player_.zo = player_.z;
                player_.yawO = player_.yaw;
                player_.pitchO = player_.pitch;
                player_.vx = player_.vy = player_.vz = 0.0;
                player_.fallDistance = 0.0;
                if (local != nullptr) {
                    const std::array<double, 3> seat = local->body.seat();
                    player_.x = seat[0];
                    player_.y = seat[1];
                    player_.z = seat[2];
                    player_.onGround = local->body.onGround;
                    player_.horizontalCollision = local->body.horizontalCollision;
                }
                player_.usingItem = false;
            } else if (ridingMobId_ >= 0) {
                tickRidingMob(input);
            } else if (riding()) {
                tickRiding(input);
            } else {
                if (ridingEntity_ >= 0 || boat_) leaveVehicle();
                tickUsingItem();
                // (a couched spear does not slow its holder: use_effects speed_multiplier 1, can_sprint)
                player_.usingItem = usingItem_ && !inventory_.item(usedSlot_).type().name.ends_with("_spear");
                player_.gliderEquipped = gliderUsable();
                // What the worn armour adds to the body this tick. The data files are only opened when something worn is enchanted; the
                // attributes are put back to what they were without one every tick, so taking a piece off takes its effect away.
                ItemStack& feet = inventory_.item(Inventory::kFeet);
                ItemStack& legs = inventory_.item(Inventory::kLegs);
                const bool wornEnchanted = !feet.enchantments.empty() || !legs.enchantments.empty() ||
                                           !inventory_.item(Inventory::kChest).enchantments.empty() || !inventory_.item(Inventory::kHead).enchantments.empty();
                const EnchantmentRegistry* wornRegistry = wornEnchanted ? enchantments() : nullptr;
                const auto wornAttribute = [wornRegistry](const ItemStack& piece, const char* name, float base) {
                    return wornRegistry == nullptr ? base : enchantmentAttribute(piece, name, base, *wornRegistry);
                };
                {
                    // Player.getAttributeValue: the block the feet stand on (Entity.getBlockSpeedFactor asks the same one).
                    const int footX = static_cast<int>(std::floor(player_.x)), footZ = static_cast<int>(std::floor(player_.z));
                    const int footY = static_cast<int>(std::floor(player_.y - 0.1));
                    const std::string& under = registry_->type(renderer_.level().block(footX, footY, footZ)).name;
                    // Soul speed answers #minecraft:soul_speed_blocks (soul sand and soul soil in 26.3).
                    const bool onSoul = !player_.inWater && !player_.flying && (under == "soul_sand" || under == "soul_soil");
                    // The movement_speed attribute: the base, then the enchantment's own value on it (ADD_VALUE), then speed and slowness
                    // (applyEffectAttributes' modifiers, in the same order).
                    // LivingEntity.tryAddFrost: a body that has some cold and stands on a block gets a transient ADD_VALUE of -0.05 times its percent frozen
                    // (Entity.getPercentFrozen: the ticks over 140, at most 1), so it is added to the base before the multipliers below.
                    const double frost = player_.freezeTime > 0 && under != "air" ? -0.05 * static_cast<double>(std::min(player_.freezeTime, powdersnow::kFreezeTicks)) / powdersnow::kFreezeTicks : 0.0;
                    double movement = modifiedAttribute("movement_speed", baseAttributes_.movementSpeed + frost + (onSoul ? static_cast<double>(wornAttribute(feet, "movement_speed", 0.0f)) : 0.0));
                    if (const int speed = effectAmplifier("speed"); speed >= 0) movement *= 1.0 + 0.2 * (speed + 1);
                    if (const int slow = effectAmplifier("slowness"); slow >= 0) movement *= 1.0 - 0.15 * (slow + 1);
                    player_.attributes.movementSpeed = movement;
                    // Soul speed's movement_efficiency of 1 takes soul sand's own speed factor away (Player::blockSpeedFactor).
                    player_.attributes.movementEfficiency = modifiedAttribute("movement_efficiency", baseAttributes_.movementEfficiency + (onSoul ? static_cast<double>(wornAttribute(feet, "movement_efficiency", 0.0f)) : 0.0));
                    // Swift sneak (sneaking_speed, its base 0.3) and depth strider (water_movement_efficiency).
                    player_.attributes.sneakingSpeed = modifiedAttribute("sneaking_speed", static_cast<double>(wornAttribute(legs, "sneaking_speed", static_cast<float>(baseAttributes_.sneakingSpeed))));
                    // (the attribute's own range is 0..1: depth strider I to III is a third, two thirds, all of it)
                    player_.attributes.waterMovementEfficiency = std::clamp(modifiedAttribute("water_movement_efficiency", static_cast<double>(wornAttribute(feet, "water_movement_efficiency", static_cast<float>(baseAttributes_.waterMovementEfficiency)))), 0.0, 1.0);
                    // The ones nothing but /attribute changes.
                    player_.attributes.stepHeight = modifiedAttribute("step_height", baseAttributes_.stepHeight);
                    player_.attributes.gravity = modifiedAttribute("gravity", baseAttributes_.gravity);
                    player_.attributes.fallDamageMultiplier = modifiedAttribute("fall_damage_multiplier", baseAttributes_.fallDamageMultiplier);
                    player_.attributes.airDragModifier = modifiedAttribute("air_drag_modifier", baseAttributes_.airDragModifier);
                    player_.attributes.frictionModifier = modifiedAttribute("friction_modifier", baseAttributes_.frictionModifier);
                    player_.attributes.bounciness = modifiedAttribute("bounciness", baseAttributes_.bounciness);
                    if (wornRegistry != nullptr) {  // (nothing enchanted is worn: no wear and no ice)
                        // Soul speed wears the boots a point now and then while it carries the player (a chance of 0.04 a level a tick).
                        const int soulSpeed = enchantmentLevel(feet, "minecraft:soul_speed");
                        if (onSoul && soulSpeed > 0 && player_.onGround && feet.isDamageable() && (player_.vx * player_.vx + player_.vz * player_.vz) > 1.0e-4 &&
                            randomFloat() < 0.04f * static_cast<float>(soulSpeed)) {
                            if (!wearSkipped(feet)) ++feet.damage;
                            if (feet.damage >= feet.maxDamage()) feet = ItemStack();
                        }
                        // soul_speed.json's tick (periodic_tick 5, walking on #soul_speed_blocks on the ground): one soul particle rises from
                        // inside the body's box, drifting back against the walk (movement_scale -0.2), and a third of the time the escape sound.
                        if (soulSpeed > 0 && onSoul && player_.onGround && !player_.flying && (player_.vx * player_.vx + player_.vz * player_.vz) > 1.0e-10 &&
                            static_cast<long long>(playerAgeTicks_) % 5 == 0) {
                            const double spread = 0.3;  // (the player's box is 0.6 wide)
                            particles_.spawnNamed("soul", player_.x + (randomFloat() * 2.0 - 1.0) * spread, player_.y + 0.1,
                                                  player_.z + (randomFloat() * 2.0 - 1.0) * spread, player_.vx * -0.2, 0.1, player_.vz * -0.2);
                            if (randomFloat() < 0.35f) playWorldSound("particle.soul_escape", SoundSource::Players, 0.6f, 0.6f + 0.4f * randomFloat());
                        }
                        // Frost walker (minecraft:location_changed's replace_disk): the surface water around the feet turns to frosted ice,
                        // in a disc of the data's radius, where the cell above the water is air. It acts as the player moves, not standing.
                        if (player_.onGround && !player_.spectator && (player_.x != player_.xo || player_.z != player_.zo)) {
                            if (const std::optional<FrostWalker> frost = enchantmentFrostWalker(feet, *wornRegistry); frost.has_value()) {
                                if (const auto ice = registry_->find(frost->block.empty() ? "frosted_ice" : frost->block)) {
                                    const int radius = std::clamp(static_cast<int>(std::lround(frost->radius)), 0, 16);
                                    const int by = static_cast<int>(std::floor(player_.y)) - 1;  // (the block the offset [0,-1,0] names)
                                    for (int dz = -radius; dz <= radius; ++dz) {
                                        for (int dx = -radius; dx <= radius; ++dx) {
                                            if (dx * dx + dz * dz > radius * radius) continue;  // (a disc, not the square)
                                            const int x = footX + dx, z = footZ + dz;
                                            const Block water = renderer_.level().block(x, by, z);
                                            if (registry_->type(water).name != "water" || registry_->state(water).fluidLevel != 0) continue;  // (only a source freezes)
                                            if (!registry_->isAir(renderer_.level().block(x, by + 1, z))) continue;
                                            setBlock(x, by, z, *ice);  // (through the world, so that it starts to melt)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                const bool wasOnGround = player_.onGround;
                const double fallBefore = player_.fallDistance;
                const Aabb spinBefore = player_.boundingBox();
                player_.tick(input, renderer_.level());
                if (!remote_ && spinTicks_ > 0) tickAutoSpin(spinBefore, player_.boundingBox());  // (a riptide spin: LivingEntity.baseTick)
                // Entity.move's bounce: GameEvent.BOUNCE where the player is (frequency 2), which a sculk sensor hears, and a warden too (its tag has bounce).
                if (player_.bounced && !remote_) {
                    if (redstone_) redstone_->vibrate(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)), vibration::bounce);
                    if (mobSim_) mobSim_->hearVibration(player_.x, player_.y, player_.z, true, survivalBars(), false);
                    // Entity.move calls bounceOn on the block that made the bounce (the one under the feet, as getBlockPosBelowThatAffectsMyMovement
                    // has it); ShelfMushroomBlock.bounceOn plays its bounce there, where the block is.
                    const int bx = static_cast<int>(std::floor(player_.x)), by = static_cast<int>(std::floor(player_.y - 0.500001)), bz = static_cast<int>(std::floor(player_.z));
                    if (registry_->type(renderer_.level().block(bx, by, bz)).name == "shelf_mushroom") {
                        const std::array<double, 3> at = {bx + 0.5, by + 0.5, bz + 0.5};
                        playWorldSound("block.shelf_mushroom.bounce", SoundSource::Blocks, 1.0f, 1.0f, &at);
                    }
                }
                // HoneyBlock.showParticles: `count` bits of the honey block's picture at the feet, with no speed. The game sends the client the event 54 when
                // an entity lands on honey (HoneyBlock.fallOn: ten bits) and the event 53 now and then as it slides down (maybeDoSlideEffects: five).
                const auto honeyBits = [this](int count) {
                    const auto honey = registry_->find("honey_block");
                    if (!honey) return;
                    const int layer = static_cast<int>(models_.render(*honey).particleLayer);
                    for (int n = 0; n < count; ++n) particles_.spawnTerrainBit(player_.x, player_.y, player_.z, 0.0, 0.0, 0.0, layer, 0xFFFFFFu);
                };
                if (!wasOnGround && player_.onGround && !remote_) {  // (the block under the feet: floor(y - 0.500001), as a mob's)
                    const Block under = renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.500001)), static_cast<int>(std::floor(player_.z)));
                    if (const auto honey = registry_->find("honey_block"); honey && under == *honey) {
                        honeyBits(10);
                        // HoneyBlock.fallOn: the slide sound plays first, for any landing that had a fall behind it (Entity.checkFallDamage calls fallOn
                        // when fallDistance is above 0), whether or not the fall hurts.
                        if (fallBefore > 0.0) playWorldSound("block.honey_block.slide", SoundSource::Players, 1.0f, 1.0f);
                    }
                }
                // HoneyBlock.maybeDoSlideAchievement: a player who slides down honey is told every twenty ticks.
                // ServerPlayer.trackStartFallingPosition and resetFallDistance: a fall begins where the fall distance first counts, and when it is
                // forgotten (a landing, or water) with the health still above 0, FallFromHeightTrigger hears where it began and ended.
                if (player_.fallDistance > 0.0 && !fallStarted_) {
                    fallStarted_ = true;
                    fallStartY_ = player_.y;
                    // ServerPlayer.trackStartFallingPosition: when a fall begins at or above the blast that pushed the player, FallAfterExplosionTrigger
                    // hears of it (the distance is how far the player is above the impact, as the game's call site can see it); then the blast is forgotten.
                    if (explosionImpactSet_ && explosionImpactY_ <= player_.y) {
                        advancementEvent("fall_after_explosion", explosionCause_, {}, {}, {}, {}, {}, -1, std::fabs(player_.y - explosionImpactY_));
                    }
                    explosionImpactSet_ = false;
                    explosionCause_.clear();
                } else if (player_.fallDistance <= 0.0 && fallStarted_) {
                    fallStarted_ = false;
                    if (advancementTree_ && vitals_.health > 0.0f) {
                        advancementTree_->fell(advancements_, fallStartY_, player_.y, std::fabs(player_.y - fallStartY_), [this](const AdvancementDef& d) {
                            advancements_.erase(d.id);
                            grantAdvancement(d.id);
                        });
                    }
                }
                // LevitationTrigger: a player who rises (or falls) fifty blocks from where the levitation began is told once.
                if (hasEffect("levitation")) {
                    if (!levitating_) {
                        levitating_ = true;
                        levitationTold_ = false;
                        levitationStartY_ = player_.y;
                    } else if (!levitationTold_ && std::fabs(player_.y - levitationStartY_) >= 50.0) {
                        levitationTold_ = true;
                        advancementEvent("levitation", {}, {}, {}, {}, {}, {}, -1, std::fabs(player_.y - levitationStartY_));
                    }
                } else {
                    levitating_ = false;
                }
                if (player_.slidingDown) {
                    player_.slidingDown = false;
                    // HoneyBlock.maybeDoSlideEffects: a living entity hears the slide one tick in five (its own roll), and the slide's particles are a second roll
                    // of one in five (the server's event 53).
                    if (randomInt(5) == 0) playWorldSound("block.honey_block.slide", SoundSource::Players, 1.0f, 1.0f);
                    if (randomInt(5) == 0) honeyBits(5);
                    if (gameTime_ % 20 == 0) advancementEvent("slide_down_block", {}, {}, "honey_block");
                }
                // LivingEntity: on a climbable the player is on, that block is remembered; landing forgets it (checkFallDamage).
                if (player_.onGround) {
                    fellFrom_.clear();
                } else if (player_.onClimbable()) {
                    fellFrom_ = fellFromClimbable(registry_->type(player_.inBlockState()).name);
                }
                tickGroundParticles(fallBefore, wasOnGround);
                tickCatalystPulses();
                // PowderSnowBlock.entityInside: an entity that moves sideways through powder snow has a half chance a tick of a snowflake
                // from the block's top, scattered by a twelfth of a block in each horizontal direction and rising a twentieth a tick.
                if (player_.insidePowderSnow && !remote_ && (player_.vx != 0.0 || player_.vz != 0.0) && randomInt(2) == 1) {
                    const double scatterX = (randomFloat() * 2.0 - 1.0) / 12.0, scatterZ = (randomFloat() * 2.0 - 1.0) / 12.0;
                    particles_.spawnNamed("snowflake", player_.x, std::floor(player_.y) + 1.0, player_.z, scatterX, 0.05, scatterZ);
                }
                if (physics_ && !remote_ && player_.onGround && !player_.spectator) {
                    // (A block that rose under the feet: Block.pushEntitiesUp.)
                    if (physics_->playerStands(player_.x, player_.y, player_.z, wasOnGround ? 0.0 : fallBefore)) player_.y = std::ceil(player_.y);
                }
                jumpedThisTick = input.jump && wasOnGround && !player_.onGround && player_.vy > 0.0;
                tickGlide();
                sendRemoteTick(input);
            }
            tickFovModifier();
            waterVisionTicks_ = nextWaterVisionTicks(waterVisionTicks_, player_.isUnderWater(), info_.gameType == 3);  // the eyes get used to the water
            if (ready_ && !dead_) {
                footsteps(input.shift);
                if (const int damage = player_.takeFallDamage(); damage > 0 && survivalBars() && !remote_) fallDamage(damage);  // (on a server it says how much it hurt)
                if (player_.lastFallSound != 0) {  // PowderSnowBlock.fallOn: the player's own small or big fall sound, and no damage
                    playWorldSound(player_.lastFallSound == 1 ? "entity.player.small_fall" : "entity.player.big_fall", SoundSource::Players, 1.0f, 1.0f);
                    player_.lastFallSound = 0;
                }
                if (player_.inWater && !wasInWater_) {
                    splash(vx, vy, vz);
                    spawnSplashParticles(vx, vy, vz);
                }
                wasInWater_ = player_.inWater;
                tickBody();
                tickStatistics(jumpedThisTick);
            }
        }
        for (ItemPickup& pickup : pickups_) pickup.tick(pickupTarget(pickup.target).value_or(pickup.pos));
        std::erase_if(pickups_, [](const ItemPickup& pickup) { return pickup.age >= ItemPickup::kLifetime; });
        if (ready_ && !pinnedPose_ && !sleeping_) pickUpItems();
        tickHealth();
        // Player.baseTick: the attack cooldown ticks up every tick, whatever the player is doing and whoever is around. Falcon used to
        // count it in tickMobs, which a server's world never runs, so on a server the attack indicator never filled.
        ++sinceAttack_;
        // Player.turtleHelmetTick: a turtle shell worn above water gives ten seconds of water breathing to dive with.
        if (!remote_ && !dead_ && !player_.isUnderWater()) {
            const ItemStack& helmet = inventory_.item(Inventory::kHead);
            if (!helmet.isEmpty() && helmet.type().name == "turtle_helmet") addEffect("water_breathing", 200, 0, true, false);
        }
        tickAir();
        tickBurning();
        tickContact();
        tickFreezing();
        tickOreStep();
        tickBubbleColumn();
        tickEffects();
        if (ready_ && !remote_) itemEntities_.tick(renderer_.level(), [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); });  // (on a server the items are the server's: pumpRemote puts them there)
        if (ready_ && !remote_) tickEntityPortals();  // (an item in a portal goes to the other dimension, as Entity.handleInsidePortals sends it)
        if (ready_ && !remote_) tickVehiclePortals();  // (a boat or a cart in a portal goes to the other dimension, as the items do)
        if (ready_ && !remote_) tickMobPortals();  // (a mob in a portal goes to the other dimension too, with its cooldown saved)
        if (ready_ && !remote_) tickProjectilePortals();  // (a thrown thing or an arrow in a portal goes to the other dimension too)
        if (ready_) tickDisplays();  // (a display is the client's own: a server's display entities come with its entities, and mods spawn theirs here)
        if (ready_ && !remote_) tickModEntities();  // (the entities a mod summoned: theirs to move, the world's to stop and to hurt)
        if (ready_ && !remote_) tickXpOrbs();
        if (ready_ && !remote_) tickTime();
        if (ready_ && remote_) tickRemoteTime();
        if (ready_ && !remote_) tickWeather();
        if (ready_ && remote_) tickRainSplashes();  // (the rain of a server is the server's to start and stop; its splashes and its sound are the client's)
        if (ready_ && !remote_) tickMobs();
        if (ready_ && !remote_) seatBoatMobs();
        if (ridingMobId_ >= 0) seatOnMob();
        if (horseMenuMobId_ >= 0) tickHorseMenu();
        if (ready_ && !remote_) tickPortal();
        if (ready_ && !remote_) tickBells();  // (a bell that was rung swings, and resonates if a raider hears it: BellBlockEntity.serverTick)
        if (ready_ && remote_) tickRemoteBellSwings();
        if (ready_ && !remote_) tickDragonFight();
        // The water that flows: its updates that are due this tick.
        if (!remote_) tickFluids();
        if (ready_ && physics_) {
            physics_->setDifficulty(difficulty_);
            physics_->setBedrockBurns(dimension_ == 2);
            physics_->tick();
        }
        if (ready_ && redstone_) redstone_->tick();
        if (ready_ && !remote_) tickLocalHangings();
        if (ready_ && !remote_) tickFishing();
        if (ready_ && !remote_) tickStands();
        if (ready_ && !remote_) tickPotions();
        if (ready_ && !remote_) tickPotionClouds();
        if (ready_ && !remote_) pickUpArrows();
        if (ready_ && !remote_) tickRockets();
        if (ready_ && !remote_) tickPlayerTridents();  // (the tridents the player has thrown: their flight and their return)
        if (ready_) tickContainers();
        if (ready_) tickHoppers();
        if (ready_) tickConduits();
        tickRespawnAnchor();
        if (ready_ && !remote_ && mobSim_) {
            for (const MobDeath& death : mobSim_->takeDeaths()) {
                wasm::ModAsk asked;
                asked.id = death.id;
                asked.entity = death.species;
                asked.x = static_cast<int>(std::floor(death.x));
                asked.y = static_cast<int>(std::floor(death.y));
                asked.z = static_cast<int>(std::floor(death.z));
                (void)askMods(wasm::kEventMobDeath, asked);
            }
        }
        if (ready_ && !remote_) tickSpawners();
        if (ready_) tickTrials();
        if (ready_) tickRaid();
        if (ready_) tickSculk();
        if (ready_) tickBees();
        if (ready_) tickGeysers();
        if (ready_) tickGolems();
        if (ready_ && !remote_) tickCreakingHearts();
        if (ready_ && !remote_) tickEndGateways();
        if (ready_) tickBeacons();  // every 80 ticks a beacon hands its powers to whoever stands in its reach
        if (ready_ && !remote_) tickCrafters();  // the six ticks a crafter shows while it crafts (its pulse is redstone's)
        if (ready_) tickMaps();  // every tick, the map in a hand fills in from what the player has explored
        // The particles, twenty times a second like the world they are in (ParticleEngine.tick): they fly, fall onto the blocks below them and go out. On a
        // server too: what bursts there are the server's to ask for, but the particles themselves are the client's own. The emitters put this tick's particles
        // in first, so that everything in the pool has moved the same number of times.
        if (ready_) {
            tickAmbientParticles();
            tickRemoteThrownTrails();
            emitters_.tick(particles_);
            particles_.tick(&renderer_.level());
            // DripstoneFallAndLandParticle.postMoveUpdate: a dripstone drip that lands plays its sound where it came down.
            for (const auto& sound : particles_.takeSounds()) {
                const std::array<double, 3> at = {sound.x, sound.y, sound.z};
                playWorldSound(sound.event, SoundSource::Blocks, sound.volume, sound.pitch, &at);
            }
        }
        if (ready_) tickMods();
        // the end-of-tick packet goes out at the end of the tick, after the level has ticked, not with
        // the movement (which is sent before the level ticks). It is not held back until the world has
        // loaded, as the movement is.
        if (remote_ && remote_->inPlay()) remote_->sendTickEnd();
    }
    // Entity.onBelowWorld: under the void line it hurts, 4 at a time and half a second apart, a creative player too; only a spectator goes on down.
    if (!pinnedPose_ && player_.y < static_cast<double>(kMinY) - 64.0 && info_.gameType != 3) {
        hurt(4.0f, false, true, DamageKind::OutOfWorld);  // (minecraft:out_of_world: no protection answers it)
    }
}

// The mobs of a singleplayer world: what they need to know of the player and the day, then a tick of all of them.
// The water and the lava that flow: the updates that are due this tick, and then what the blocks they changed do to their neighbours (lava meeting water sets, water in the Nether boils).
void GameSession::tickFluids() {
    const auto set = [this](int bx, int by, int bz, Block b) {
        const Block old = renderer_.level().block(bx, by, bz);
        if (!renderer_.setBlock(bx, by, bz, b)) return false;
        if (mobSim_ && old != b) mobSim_->blockUpdated(bx, by, bz, old, b);  // (flowing water/lava changes collision shapes: navigators re-plan)
        fluidTouched_.push_back({bx, by, bz});
        return true;
    };
    fluids_.tick(renderer_.level(), set);
    lavaFluids_.tick(renderer_.level(), set);
    for (std::size_t i = 0; i < fluidTouched_.size() && i < 256; ++i) fluidReact(fluidTouched_[i][0], fluidTouched_[i][1], fluidTouched_[i][2]);
    fluidTouched_.clear();
}

// ServerChunkCache.tickSpawningChunk: every tick, each loaded chunk that is a spawn candidate (within eight chunks of a player, and the player less
// than 128 blocks from the chunk's middle, as ChunkMap.collectSpawningChunks asks; a spectator does not count) is lived in one tick more.
void GameSession::tickInhabitedTime() {
    if (info_.gameType == 3) return;
    const int pcx = chunkOf(static_cast<int>(std::floor(player_.x))), pcz = chunkOf(static_cast<int>(std::floor(player_.z)));
    InhabitedTimes& times = inhabited_[static_cast<std::size_t>(dimension_)];
    for (int dz = -8; dz <= 8; ++dz) {
        for (int dx = -8; dx <= 8; ++dx) {
            const ChunkPos pos{pcx + dx, pcz + dz};
            if (renderer_.level().chunk(pos) == nullptr) continue;
            const double mx = pos.x * 16.0 + 8.0 - player_.x, mz = pos.z * 16.0 + 8.0 - player_.z;
            if (mx * mx + mz * mz < 16384.0) ++times[pos];
        }
    }
}

void GameSession::tickMobs() {
    if (!mobSim_) return;
    tickInhabitedTime();
    MobTick in;
    in.playerHolds = {inventory_.selectedItem().item, inventory_.offhand().item};
    if (const auto bone = itemRegistry().find("bone")) in.boneItem = *bone;
    in.level = &renderer_.level();
    in.tags = blockTags_.get();
    in.player = {player_.x, player_.y, player_.z};
    in.playerEyeY = player_.eyeY();
    in.playerYaw = player_.yaw;
    in.playerPitch = player_.pitch;
    in.playerTargetable = !dead_ && (info_.gameType == 0 || info_.gameType == 2);
    in.playerSleeping = sleeping_;
    // LandOnOwnersShoulderGoal and Player.setEntityOnShoulder: a parrot settles only on a player who is not flying, in water or in powder snow, and stands
    // on the ground. Player.handleShoulderEntities puts the parrots down on a fall past half a block, in water, flying, asleep or in powder snow.
    in.playerShoulderOk = !player_.flying && !player_.inWater && !player_.insidePowderSnow && player_.onGround;
    in.swampHut = [this](int x, int z, std::array<int, 8>& out) {  // (CatSpawner.spawnInHut and SwampHutPiece.spawnCat find the hut by its pieces)
        const Structures* structures = dims_[static_cast<std::size_t>(dimension_)].structures;
        return structures != nullptr && structures->swampHutNear(x, z, out);
    };
    in.playerLeavesShoulders = player_.fallDistance > 0.5 || player_.inWater || player_.flying || sleeping_ || player_.insidePowderSnow;
    in.playerHasHero = hasEffect("hero_of_the_village");
    in.playerBed = {sleepBed_[0] + 0.5, sleepBed_[1] + 1.0, sleepBed_[2] + 0.5};
    in.playerWokeLongSleep = wokeAfterLongSleep_;
    wokeAfterLongSleep_ = false;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& piece = inventory_.item(slot);
        in.playerWearsGold = in.playerWearsGold || (!piece.isEmpty() && piece.type().name.starts_with("golden_"));
    }
    // LivingEntity.PLAYER_NOT_WEARING_DISGUISE_ITEM: the helmet is not in the gaze_disguise_equipment tag (the carved pumpkin)
    const ItemStack& helmet = inventory_.item(Inventory::kHead);
    if (itemTags_ != nullptr && !helmet.isEmpty()) {
        const std::vector<std::uint16_t>& disguises = itemTags_->items("minecraft:gaze_disguise_equipment");
        in.playerWearsGazeDisguise = std::binary_search(disguises.begin(), disguises.end(), itemId(helmet.item));
    }
    // Player.getVisibilityPercent, the invisible part: 0.7 times the armour's cover (LivingEntity.getArmorCoverPercentage: the worn pieces of the four, at
    // least a tenth), so the mobs notice an invisible player from a shorter distance. Only the invisibility effect changes it.
    in.playerVisibility = 1.0;
    if (hasEffect("invisibility")) {
        int worn = 0;
        for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
            if (!inventory_.item(slot).isEmpty()) ++worn;
        }
        in.playerVisibility = 0.7 * std::max(0.1, worn / 4.0);
    }
    in.difficulty = difficulty_;
    in.dayTime = dayTime_;
    in.gameTime = gameTime_;
    in.dimension = dimension_;
    in.inhabited = &inhabited_[static_cast<std::size_t>(dimension_)];
    if (dimension_ == 2) in.dragonPerch = {0.5, static_cast<double>(exitPortalY_ >= 0 ? exitPortalY_ + 4 : 68), 0.5};  // (the block above the pillar of the exit podium)
    in.darkSteps = dimension_ != 0 ? 0.0f : (timeline_ ? timeline_->sky(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_))).darkSteps;
    in.spawnMobs = gameRuleOn("spawn_mobs");
    in.spawnMonsters = gameRuleOn("spawn_monsters");
    in.mobGriefing = gameRuleOn("mob_griefing");
    in.maxEntityCramming = std::atoi(gameRuleValue("max_entity_cramming").c_str());
    in.universalAnger = gameRuleOn("universal_anger");
    in.spawnPhantoms = gameRuleOn("spawn_phantoms");
    in.playerAlive = !dead_;
    in.playerSpectating = info_.gameType == 3;
    in.playerTimeSinceRest = static_cast<int>(stats_["custom/time_since_rest"]);
    in.spawnWanderingTraders = gameRuleOn("spawn_wandering_traders");
    in.spawnPatrols = gameRuleOn("spawn_patrols");
    in.renderDistance = renderDistance();
    in.simulationDistance = std::clamp(services_.options.simulationDistance, kMinRenderDistance, kMaxRenderDistance);  // (the server keeps mobs alive far out, but only ticks the ones in simulation distance)
    in.trades = tradeData_.get();
    if (!spawnTablesRead_) {  // (the biomes' spawn lists, read once)
        spawnTablesRead_ = true;
        spawnTables_ = SpawnTables::load(dataRoot_ / "data" / "minecraft" / "worldgen" / "biome");
    }
    in.spawns = spawnTables_.get();
    in.biomeAt = [this](int x, int y, int z, std::string& name) { return modWorld().biomeAt(x, y, z, name); };
    // (the structures whose pieces hold the cell: a monster spawns by the structure's own list, mob_spawn.cpp spawnList)
    in.dataRoot = dataRoot_.string();
    in.structuresAt = [this](int x, int y, int z) {
        std::vector<std::string> names;
        if (const Structures* structures = dims_[static_cast<std::size_t>(dimension_)].structures; structures != nullptr) {
            for (const Structures::StructureHit& hit : structures->structuresAt(x, y, z)) names.push_back(hit.structure);
        }
        return names;
    };
    in.rainsAt = [this](int x, int y, int z) { return rainsAt(x, y, z); };
    // The biome at a cell is a member of a biome tag the game's files name (without_zombie_sieges, without_wandering_trader_spawns): the tags are read
    // from the data folder once, and kept for the folder's life.
    in.biomeInTag = [this](int x, int y, int z, std::string_view tag) {
        std::string name;
        if (!modWorld().biomeAt(x, y, z, name)) return false;
        static std::map<std::filesystem::path, BiomeTags> cache;
        auto found = cache.find(dataRoot_);
        if (found == cache.end()) found = cache.emplace(dataRoot_, BiomeTags(dataRoot_)).first;
        return found->second.contains(tag, name);
    };
    in.thundering = weather_.thundering;  // (Level.isThundering: a fox wakes for it and seeks cover)
    in.playerSneaking = player_.sneaking;  // (Entity.isDiscrete: a sleeping fox stays asleep for a sneaking player)
    in.playerSprinting = player_.sprinting;  // (Armadillo.isScaredBy: a sprinting player is a danger to it)
    // Witch.performRangedAttack reads the target's health and effects to choose its potion, and its motion to aim
    in.playerHealth = vitals_.health;
    in.playerSlowed = hasEffect("slowness");
    in.playerPoisoned = hasEffect("poison");
    in.playerWeakened = hasEffect("weakness");
    in.playerVx = player_.vx;
    in.playerVz = player_.vz;
    in.playerDarknessLeft = -1;  // (the darkness a warden gave: its ticks left, which decide whether it is given again)
    for (const ActiveEffect& effect : activeEffects()) {
        if (effect.id == "darkness") in.playerDarknessLeft = effect.duration;
    }
    in.foods = animalFoods_.get();  // what an animal eats (Animal.isFood, from the game's item tags)
    in.enchantments = loadedEnchantments();  // (the offers that come enchanted are all of a level past the first: no data is read here)
    in.isChunkVisible = [this](int cx, int cz) { return renderer_.isChunkVisible(cx, cz); };
    in.isChunkRendered = [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); };
    // A jukebox plays while a record is in it (its has_record state, which useJukebox and the hoppers set together with the storage's slot).
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage && storage->kind == StorageKind::Jukebox && !storage->items.item(0).isEmpty()) in.playingJukeboxes.push_back(pos);
    }
    mobSim_->tick(in);
    // GlowSquid.aiStep: every tick a glow squid puts one glow particle out of its box, from a random point in the box's middle 60% across
    // and anywhere up its height (Entity.getRandomX(0.6), getRandomY, getRandomZ); the particle is at rest.
    if (!remote_) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.species == nullptr || std::string_view(m.species->id) != "glow_squid") continue;
            const double half = static_cast<double>(m.width) * 0.5 * 0.6;
            const double gx = m.x + (static_cast<double>(randomFloat()) * 2.0 - 1.0) * half;
            const double gy = m.y + static_cast<double>(randomFloat()) * static_cast<double>(m.height);
            const double gz = m.z + (static_cast<double>(randomFloat()) * 2.0 - 1.0) * half;
            particles_.spawnNamed("glow", gx, gy, gz, 0.0, 0.0, 0.0);
        }
    }
    mobSim_->pickUpItems(itemEntities_.items());  // (what a mob that may pick loot up takes off the ground: Mob.aiStep's item scan)
    static const bool log = std::getenv("FALCON_MOB_LOG") != nullptr;  // (a test aid: what every mob does, once a second)
    if (log && gameTime_ % 20 == 0) {
        for (const Mob& m : mobSim_->mobs()) {
            std::printf("[mob] t=%lld %s #%d at %.1f %.1f %.1f hp %.1f %s%s%s path=%zu/%zu speed=%.2f fuse=%d age=%d love=%d%s%s\n", gameTime_, m.species->id, m.id, m.x, m.y, m.z,
                        static_cast<double>(m.health), m.onGround ? "ground " : "air ", m.target != 0 ? "TARGET " : "", m.dead() ? "DEAD " : "", m.pathIndex, m.path.size(),
                        static_cast<double>(m.moveSpeed), m.fuse, m.growingAge, m.love, m.baby() ? "BABY " : "", m.tamed ? "TAMED " : "");
            // What it wears and holds, and the armour that kit adds up to (the number hurt() takes the blow down by).
            const MobArmor armor = mobArmorOf(m.equipment);
            if (!m.equipment[kMobHand].isEmpty() || armor.points > 0.0f) {
                std::printf("[mob]   holds %s, wears %s %s %s %s: %d armour, %.1f toughness, %s\n", m.equipment[kMobHand].isEmpty() ? "-" : m.equipment[kMobHand].type().name.c_str(),
                            m.equipment[kMobHead].isEmpty() ? "-" : m.equipment[kMobHead].type().name.c_str(), m.equipment[kMobChest].isEmpty() ? "-" : m.equipment[kMobChest].type().name.c_str(),
                            m.equipment[kMobLegs].isEmpty() ? "-" : m.equipment[kMobLegs].type().name.c_str(), m.equipment[kMobFeet].isEmpty() ? "-" : m.equipment[kMobFeet].type().name.c_str(),
                            static_cast<int>(armor.points), static_cast<double>(armor.toughness), m.canPickUpLoot ? "picks loot up" : "takes nothing up");
            }
        }
        std::printf("[mob] player %.1f %.1f %.1f health %.1f\n", player_.x, player_.y, player_.z, static_cast<double>(vitals_.health));
    }
}

// A mob's blow lands on the player: the damage, the knock back from where it came, and the tilt of the view towards it (LivingEntity.hurt, knockback and hurtDir).
// What did the damage decides which protection answers it: a shot the mobs have in the air right where the blow came from is a projectile (its
// arrow, or a blaze's small fireball: fire), anything else is the plain kind. Thorns then answers a melee blow in kind.
void GameSession::mobHitsPlayer(float amount, double fromX, double fromZ, float knockback) {
    DamageKind kind = DamageKind::Generic;
    const char* cause = "mob";
    const Mob* source = nullptr;  // whose blow or shot it is, for the death message
    if (mobSim_) {
        for (const Projectile& shot : mobSim_->projectiles()) {
            if (std::abs(shot.x - fromX) > 2.0 || std::abs(shot.z - fromZ) > 2.0) continue;
            kind = shot.kind == Projectile::Kind::Arrow || shot.kind == Projectile::Kind::ShulkerBullet || shot.kind == Projectile::Kind::WindCharge || shot.kind == Projectile::Kind::WitherSkull || shot.kind == Projectile::Kind::Spit || shot.kind == Projectile::Kind::Trident ? DamageKind::Projectile : shot.kind == Projectile::Kind::Fangs ? DamageKind::Generic : DamageKind::Fire;
            cause = shot.kind == Projectile::Kind::Trident ? "trident" : shot.kind == Projectile::Kind::Spit ? "mob" : shot.kind == Projectile::Kind::Arrow ? "arrow" : shot.kind == Projectile::Kind::ShulkerBullet || shot.kind == Projectile::Kind::WindCharge ? "mob" : shot.kind == Projectile::Kind::Fangs ? "indirectMagic" : shot.kind == Projectile::Kind::WitherSkull ? "witherSkull" : "fireball";
            if (shot.ownerId > 0) source = mobSim_->find(shot.ownerId);
            break;
        }
        if (kind == DamageKind::Generic) {
            double reach = 4.0;
            for (const Mob& m : mobSim_->mobs()) {
                const bool blasted = m.species != nullptr && (m.species->traits & kMobCreeper) != 0 && (m.fuse >= 30 || (m.dead() && m.deathTime >= 100));
                if (m.dead() && !blasted) continue;
                const double distance = std::hypot(m.x - fromX, m.z - fromZ);
                if (distance > reach) continue;
                reach = distance;
                source = &m;
                if (blasted) {
                    kind = DamageKind::Explosion;
                    cause = "explosion";
                }
            }
        }
    }
    // Player.isDamageSourceBlocked: a raised shield answers a blow from the half of the world the player looks at (a projectile with
    // piercing would go through it, and nothing a mob does bypasses a shield). What the shield takes it wears (Player.hurtCurrentlyUsedShield:
    // a point, and one more for every whole point of a blow of three or more), the attacker is pushed back half a block
    // (LivingEntity.blockUsingShield), and an axe blow takes the shield out of the fight for five seconds (Player.disableShield).
    if (blockingWithShield() && projectiles::shieldCovers(fromX, fromZ, player_.x, player_.z, player_.yaw)) {
        playWorldSound("item.shield.block", SoundSource::Players, 1.0f, 0.8f + 0.4f * randomFloat());
        ItemStack& shield = inventory_.item(usedSlot_);
        const int wear = projectiles::shieldWear(amount);
        stats_["custom/damage_blocked_by_shield"] += static_cast<std::int64_t>(std::lround(amount * 10.0f));
        addStat("used/" + shield.type().name);  // BlocksAttacks.hurtBlockingItem: Stats.ITEM_USED for the shield on every blow it takes
        for (int i = 0; i < wear && shield.isDamageable(); ++i) {
            if (!wearSkipped(shield)) ++shield.damage;
        }
        if (shield.isDamageable() && shield.damage >= shield.maxDamage()) {
            shield = ItemStack();
            playWorldSound("item.shield.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
            stopUsingItem();
        }
        bool axe = false;
        if (mobSim_ != nullptr) {
            Mob* attacker = nullptr;
            double nearest = 4.0;  // (a melee blow comes from within reach)
            for (Mob& m : mobSim_->mobs()) {
                if (m.dead()) continue;
                const double distance = std::hypot(m.x - fromX, m.z - fromZ);
                if (distance > nearest) continue;
                nearest = distance;
                attacker = &m;
            }
            if (attacker != nullptr) {
                mobSim_->push(attacker->id, 0.5f, player_.x - attacker->x, player_.z - attacker->z);  // (away from the shield)
                const std::string& inHand = attacker->equipment[kMobHand].isEmpty() ? std::string() : attacker->equipment[kMobHand].type().name;
                axe = inHand.size() > 4 && inHand.compare(inHand.size() - 4, 4, "_axe") == 0;
            }
        }
        if (axe) disableShield();
        return;  // (the blow does not reach the player: no damage, no knockback)
    }
    if (source != nullptr && std::string_view(cause) == "mob" && std::string_view(source->species->id) == "bee") cause = "sting";  // (DamageTypes.STING)
    if (source != nullptr) {
        attackerName_ = services_.language.get("entity.minecraft." + std::string(source->species->id));
        attackerSpecies_ = source->species->id;
        // DamageSource.getLocalizedDeathMessage: only a named item in the main hand is told.
        attackerItem_ = source->equipment[kMobHand].customName.empty() ? std::string() : itemDisplayName(source->equipment[kMobHand], services_.language);
        attackerTick_ = gameTime_;
    }
    if (!hurt(amount, false, false, kind, source != nullptr ? cause : "generic")) return;
    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->playerHurt(amount);  // (Falcon's own mods: kEventPlayerHurt, in hundredths of a heart)
    const double dx = fromX - player_.x, dz = fromZ - player_.z;
    const double length = std::sqrt(dx * dx + dz * dz);
    // LivingEntity.knockback: the blow's strength less the knockback resistance worn (a tenth a piece of netherite).
    float resisted = 0.0f;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& worn = inventory_.item(slot);
        if (!worn.isEmpty() && worn.type().armorSlot != EquipSlot::None) resisted += worn.type().knockbackResistance;
    }
    knockback *= 1.0f - std::clamp(resisted, 0.0f, 1.0f);
    if (length > 1.0e-4 && knockback > 0.0f) {
        player_.vx = player_.vx / 2.0 - dx / length * static_cast<double>(knockback);
        player_.vz = player_.vz / 2.0 - dz / length * static_cast<double>(knockback);
        if (player_.onGround) player_.vy = std::min(0.4, player_.vy / 2.0 + static_cast<double>(knockback));
        hurtDirection_ = static_cast<float>(std::atan2(dz, dx) * 180.0 / 3.14159265358979 - static_cast<double>(player_.yaw));
    }
    // Thorns (minecraft:post_attack, `enchanted: victim`, `affected: attacker`): a piece of armour worn gives the blow back, for the
    // data's chance (0.15 + 0.15 a level), the data's damage and the price of its own wear. The attacker is the mob nearest where the blow
    // came from; an arrow's shooter is not there, so a shot is not answered (the arrow itself, which the game hurts, is not a mob here).
    if (kind != DamageKind::Generic || !mobSim_ || dead_) return;
    int attackerId = -1;
    std::array<double, 3> attackerAt{};
    double nearest = 4.0;  // (a melee blow comes from within reach)
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead()) continue;
        const double distance = std::hypot(m.x - fromX, m.z - fromZ);
        if (distance > nearest) continue;
        nearest = distance;
        attackerId = m.id;
        attackerAt = {m.x, m.y, m.z};
    }
    if (attackerId < 0) return;
    // (nothing enchanted is worn: the data files are not read for nothing)
    const EnchantmentRegistry* registry = nullptr;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        if (!inventory_.item(slot).enchantments.empty()) {
            registry = enchantments();
            break;
        }
    }
    if (registry == nullptr) return;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        ItemStack& piece = inventory_.item(slot);
        if (piece.isEmpty() || piece.enchantments.empty()) continue;
        const std::optional<ThornsReply> thorns = enchantmentThorns(piece, *registry);
        if (!thorns || randomFloat() >= thorns->chance) continue;
        const float damage = thorns->minDamage + randomFloat() * (thorns->maxDamage - thorns->minDamage);
        mobSim_->hurt(attackerId, damage, player_.x, player_.z, 0.0f, false);  // (not the player's own blow: no kill credit)
        // LivingEntity.playSecondaryHurtSound: the one that takes thorns hears enchant.thorns.hit where it stands, at volume and pitch 1;
        // its source is hostile for a mob (players for a player).
        playWorldSound("enchant.thorns.hit", SoundSource::Hostile, 1.0f, 1.0f, &attackerAt);
        for (int i = 0; i < thorns->itemDamage && piece.isDamageable(); ++i) {
            if (!wearSkipped(piece)) ++piece.damage;  // (unbreaking still saves what it saves)
        }
        if (piece.isDamageable() && piece.damage >= piece.maxDamage()) piece = ItemStack();
    }
}

void GameSession::tickTime() {
    ++gameTime_;
    tickFunctions();
    if (timeFrozen_ || timePaused_ || !gameRuleOn("advance_time")) return;
    timeFraction_ += timeRate_;
    const long long whole = static_cast<long long>(timeFraction_);
    dayTime_ += whole;
    timeFraction_ -= static_cast<double>(whole);
}

// The day of a world a server runs: the server sends where its clock stands (once a second, and on every change), and between two of those the day is
// advanced here at the rate the server's clock runs at, so the sky moves every tick instead of once a second. The game rules are the server's, so only
// what the server said is asked (timePaused_ is /time pause and a server clock that stands still, which set_time says with a rate of zero).
void GameSession::tickRemoteTime() {
    ++gameTime_;
    if (timePaused_) return;
    timeFraction_ += timeRate_;
    const long long whole = static_cast<long long>(timeFraction_);
    dayTime_ += whole;
    timeFraction_ -= static_cast<double>(whole);
}

void GameSession::tickHud(double seconds) {
    hudTickAccumulator_ += std::max(seconds, 0.0);
    const int due = static_cast<int>(hudTickAccumulator_ / kTickSeconds);
    hudTickAccumulator_ -= due * kTickSeconds;
    for (int i = 0; i < std::min(due, kMaxTicksPerFrame); ++i) {
        highlight_.tick(inventory_.selectedItem(), services_.options.notificationDisplayTime);
        chat_.tick();  // ages chat messages for the fade
        // Hud.extractCameraOverlays: scopeScale moves half way to 1.125 each tick while the spyglass is up, and is 0.5 otherwise.
        scopeScale_ = usingSpyglass_ ? scopeScale_ + (1.125f - scopeScale_) * 0.5f : 0.5f;
    }
}

// Player.drop. Thrown from the hand: out of the face, in the direction of the look, with a little spread. Scattered (what is lost at death): up and
// out in any direction.
void GameSession::dropFromPlayer(const ItemStack& stack, bool scatter) {
    if (stack.isEmpty()) return;
    ++droppedCount_;
    double vx, vy, vz;
    if (scatter) {
        const float f = randomFloat() * 0.5f, g = randomFloat() * 6.2831855f;
        vx = -std::sin(g) * f;
        vy = 0.2;
        vz = std::cos(g) * f;
    } else {
        const float degrees = 0.017453292f;
        const float sp = std::sin(player_.pitch * degrees), cp = std::cos(player_.pitch * degrees);
        const float sy = std::sin(player_.yaw * degrees), cy = std::cos(player_.yaw * degrees);
        const float k = randomFloat() * 6.2831855f, l = 0.02f * randomFloat();
        vx = static_cast<double>(-sy * cp * 0.3f) + std::cos(k) * l;
        vy = static_cast<double>(-sp * 0.3f + 0.1f + (randomFloat() - randomFloat()) * 0.1f);
        vz = static_cast<double>(cy * cp * 0.3f) + std::sin(k) * l;
    }
    // (Player.drop: the stack is thrown by this player, scattered or not.)
    itemEntities_.spawn(stack, player_.x, player_.eyeY() - 0.3, player_.z, vx, vy, vz, 40, randomFloat() * 6.2831855f).thrower = ItemEntity::Thrower::Player;
}

void GameSession::playWorldSound(const std::string& event, SoundSource source, float volume, float pitch, const std::array<double, 3>* at) {
    noteSubtitle(event, volume, at);  // (its caption, before the fade: the game hears a sound whether or not it is loud enough to reach)
    if (at != nullptr) {  // fades linearly with the distance from the head: gone at 16 blocks (more for a louder sound)
        const auto head = player_.eye();
        const double dx = (*at)[0] - head[0], dy = (*at)[1] - head[1], dz = (*at)[2] - head[2];
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const double range = 16.0 * std::max(1.0f, volume);
        if (distance >= range) return;
        volume *= static_cast<float>(1.0 - std::max(0.0, distance - 1.0) / (range - 1.0));
    }
    pitch = std::clamp(pitch, 0.5f, 2.0f);
    static const bool log = std::getenv("FALCON_SOUND_LOG") != nullptr;  // (for tests, which run muted: what would have been heard)
    if (log) falcon::log::line("sound %s volume %.2f pitch %.2f\n", event.c_str(), static_cast<double>(volume), static_cast<double>(pitch));
    services_.sounds.play(event, source, volume, pitch);
}

void GameSession::playBlockSound(Block block, const char* kind, SoundMix mix, SoundSource source, const std::array<double, 3>* at) {
    const BlockType& type = registry_->type(block);
    if (type.sound.empty()) return;
    std::string event = blockKindEvent(type.name, type.sound, kind);  // (the game's own event for this kind, where it is not the set's)
    // A decorated pot's break depends on its state: a cracked one shatters (gameplay-facts per state: cracked=true has shatter, false has break).
    if (type.name == "decorated_pot" && std::string_view(kind) == "break" && registry_->get(block, "cracked") == "true") event = "block.decorated_pot.shatter";
    if (event.empty()) return;  // (a block whose SoundType plays nothing for this kind)
    playWorldSound(event, source, mix.volume, mix.pitch, at);
}

// Entity.applyMovementEmissionAndPlaySound for the player. Nothing sounds while flying or while sneaking on the ground (Player.getMovementEmission);
// otherwise the walked distance runs the clock, and a step is due when it passes the next mark: on a block (not air), with the feet on the ground
// (or edging along while sneaking), not swimming. In water the step is a swimming sound and a muffled step.
void GameSession::footsteps(bool sneakKey) {
    if (player_.flying || player_.spectator) return;
    const double dx = player_.x - player_.xo, dz = player_.z - player_.zo;
    stepClock_.add(std::hypot(dx, dz));
    if (!stepClock_.due()) return;
    const int bx = static_cast<int>(std::floor(player_.x)), by = static_cast<int>(std::floor(player_.y - 0.2)), bz = static_cast<int>(std::floor(player_.z));
    const Block under = renderer_.level().block(bx, by, bz);
    if (registry_->isAir(under)) return;  // (the clock keeps running: the first step on the ground that is met sounds at once)
    const BlockType& type = registry_->type(under);
    const bool onFoot = (player_.onGround || (player_.sneaking && player_.y == player_.yo)) && !player_.isSwimming();
    if (onFoot && sneakKey) {
        // Entity.isSteppingCarefully: a step taken while sneaking is silent, and its game event is refused by a sculk sensor that would have taken it
        // (VibrationSystem.isValidVibration), which tells the player (Criteria AVOID_VIBRATION). The step clock still runs, as the walk distance does.
        stepClock_.played();
        if (!remote_ && redstone_ && redstone_->vibrationListened(bx, by, bz, vibration::step)) advancementEvent("avoid_vibration");
        return;
    }
    if (onFoot) {
        stepClock_.played();
        // A foot on a block is a game event of its own (Entity.walkOnBlock → GameEvent.STEP), which a sculk sensor hears and a warden does.
        if (redstone_) redstone_->vibrate(bx, by, bz, vibration::step);
        if (mobSim_) mobSim_->hearVibration(bx + 0.5, by + 0.5, bz + 0.5, true, survivalBars(), false);  // (the player's own step: a warden hears it)
        if (player_.inWater) {  // WaterSwimSound, then the muffled step
            const float volume = std::min(1.0f, std::sqrt(static_cast<float>(player_.vx * player_.vx * 0.2 + player_.vy * player_.vy + player_.vz * player_.vz * 0.2)) * 0.4f);
            playWorldSound("entity.player.swim", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
            const SoundMix mix = mutedStepMix(type.soundVolume, type.soundPitch);
            playBlockSound(under, "step", mix, SoundSource::Players);
        } else {
            // A thin block on top (snow, a moss carpet) is what the foot lands on, so it sounds instead of the one below.
            Block sounding = under;
            const Block above = renderer_.level().block(bx, by + 1, bz);
            if (!registry_->isAir(above)) {
                const std::string& n = registry_->type(above).name;
                if (n == "snow" || n == "moss_carpet" || n == "pale_moss_carpet") sounding = above;
            }
            const BlockType& stepType = registry_->type(sounding);
            playBlockSound(sounding, "step", stepMix(stepType.soundVolume, stepType.soundPitch), SoundSource::Players);
        }
    } else if (player_.inWater) {
        stepClock_.played();
        const float volume = std::min(1.0f, std::sqrt(static_cast<float>(player_.vx * player_.vx * 0.2 + player_.vy * player_.vy + player_.vz * player_.vz * 0.2)) * 0.4f);
        playWorldSound("entity.player.swim", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
    }
}

// The harder it came down, the louder the splash (and the bigger one from 1.25 blocks a tick).
void GameSession::splash(double vx, double vy, double vz) {
    const float volume = std::min(1.0f, std::sqrt(static_cast<float>(vx * vx * 0.2 + vy * vy + vz * vz * 0.2)) * 0.2f);
    playWorldSound(volume < 0.25f ? "entity.player.splash" : "entity.player.splash.high_speed", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
}

// The cry for the size of the fall, the block's fall sound, then the hurt itself.
void GameSession::fallDamage(int damage) {
    if (!gameRuleOn("fall_damage")) return;
    playWorldSound(fallDamageEvent(damage), SoundSource::Players, 1.0f, 1.0f);
    const Block under = renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)));
    if (!registry_->isAir(under)) {
        const BlockType& type = registry_->type(under);
        playBlockSound(under, "fall", fallMix(type.soundVolume, type.soundPitch), SoundSource::Players);
    }
    hurt(static_cast<float>(damage), false, true, DamageKind::Fall, player_.lastFallStalagmite ? "stalagmite" : nullptr);
}

float GameSession::armorPoints() {
    float total = 0.0f;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty() && stack.type().armorSlot != EquipSlot::None) total += stack.type().armor;
    }
    return total;
}

float GameSession::armorToughness() {
    float total = 0.0f;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty() && stack.type().armorSlot != EquipSlot::None) total += stack.type().armorToughness;
    }
    return total;
}

bool GameSession::hurt(float amount, bool bypassCooldown, bool bypassArmor, DamageKind kind, const char* cause) {
    // Creative and spectator players cannot be hurt, except that the void and /kill take a creative one (the damage types that bypass invulnerability).
    const bool creativeVoid = kind == DamageKind::OutOfWorld && info_.gameType == 1 && !remote_;
    if ((!survivalBars() && !creativeVoid) || dead_ || amount <= 0.0f) return false;
    {  // Falcon's own mods may stop the blow or change it, before armour and the rest have their say
        wasm::ModAsk asked;
        asked.amount = amount;
        asked.detail = cause != nullptr ? cause : "";
        if (!askMods(wasm::kEventPlayerHurting, asked)) return false;
        amount = asked.amount;
        if (amount <= 0.0f) return false;
    }
    if (sleeping_ && !remote_) wakeUp(true);  // (LivingEntity.hurtServer: a blow gets a sleeper out of bed)
    if (!remote_ && mobSim_) mobSim_->hurtShoulders(gameTime_, player_.x, player_.y, player_.z);  // (Player.hurtServer: removeEntitiesOnShoulder)
    // LivingEntity.hurtServer: a damage type with the is_fire tag does nothing to a body with Fire Resistance (a fireball's hit too, not only
    // the burning and the lava).
    if (kind == DamageKind::Fire && hasEffect("fire_resistance")) return false;
    // Player.hurtServer: a damage type with scaling "always" (explosion, bad_respawn_point) is worked out for the difficulty before the armour:
    // peaceful none, easy half and one more point at most, hard half as much again. (The types that scale only when a mob caused them are
    // the mobs' own hits.)
    if (kind == DamageKind::Explosion && (cause == nullptr || std::string_view(cause) == "explosion" || std::string_view(cause) == "badRespawnPoint" || std::string_view(cause) == "explosion.player")) {
        if (difficulty_ == 0) return false;
        if (difficulty_ == 1) amount = std::min(amount / 2.0f + 1.0f, amount);
        if (difficulty_ == 3) amount = amount * 3.0f / 2.0f;
    }
    // LivingEntity.hurtServer, DamageTypeTags.DAMAGES_HELMET (falling_anvil, falling_stalactite): a helmet worn takes the blow first (hurtHelmet,
    // the wear for the damage before it is cut) and the blow is cut by a quarter. The armor then takes its wear as usual.
    if (cause != nullptr && (std::string_view(cause) == "anvil" || std::string_view(cause) == "fallingStalactite")) {
        ItemStack& helmet = inventory_.item(Inventory::kHead);
        if (!helmet.isEmpty() && helmet.isDamageable()) {
            wearTool(helmet, std::max(1, static_cast<int>(amount / 4.0f)));
            amount *= 0.75f;
        }
    }
    // LivingEntity.actuallyHurt: the armor, Resistance and Protection take their share of a blow that gets past the invulnerability. They work
    // on the part of the blow that is new (damage - lastHurt), and the armor wears only for that part.
    const auto reduceBlow = [&](float blow) {
        if (!bypassArmor && blow > 0.0f) {
            // LivingEntity.hurtArmor, before the armor soaks the hit: every worn piece loses max(1, damage / 4) durability, and netherite does not
            // burn in fire (its damage_resistant component).
            const int wear = std::max(1, static_cast<int>(blow / 4.0f));
            for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
                ItemStack& piece = inventory_.item(slot);
                if (piece.isEmpty() || !piece.isDamageable()) continue;
                if (kind == DamageKind::Fire && piece.type().name.starts_with("netherite_")) continue;
                wearTool(piece, wear);
            }
            // CombatRules.getDamageAfterAbsorb: armor takes up to four fifths of a hit (more of a small one), toughness helps against big ones
            const float armor = armorPoints();
            if (armor > 0.0f) {
                const float f = 2.0f + armorToughness() / 4.0f;
                const float g = std::clamp(armor - blow / f, armor * 0.2f, 20.0f);
                blow *= 1.0f - g / 25.0f;
            }
        }
        // LivingEntity.getDamageAfterMagicAbsorb: a type with the bypasses_effects tag (starving) or bypasses_resistance tag (the void) takes no
        // Resistance off the hit.
        const bool bypassesEffects = cause != nullptr && std::string_view(cause) == "starve";
        const bool bypassesResistance = kind == DamageKind::OutOfWorld;
        if (const int resistance = effectAmplifier("resistance"); resistance >= 0 && !bypassesEffects && !bypassesResistance) {
            // ResistanceMobEffect: the hit is cut by a fifth a level (level IV takes everything).
            const float beforeResistance = blow;
            blow *= std::max(0.0f, 1.0f - 0.2f * static_cast<float>(std::min(resistance, 4) + 1));
            // The part it cut is the player's damage_resisted, in tenths of a point.
            if (beforeResistance - blow > 0.0f) stats_["custom/damage_resisted"] += static_cast<std::int64_t>(std::lround((beforeResistance - blow) * 10.0f));
        }
        // CombatRules.getDamageAfterMagicAbsorb with what the armor is enchanted with (EnchantmentHelper.getDamageProtection): a point of
        // protection takes 4 % off, and no more than 20 points are ever counted.
        if (const EnchantmentRegistry* registry = enchantments_.get(); registry != nullptr) {
            bool enchanted = false;
            for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) enchanted = enchanted || !inventory_.item(slot).enchantments.empty();
            if (enchanted) {
                const int points = std::min(20, enchantmentProtection(wornArmor(), kind, *registry));
                if (points > 0) blow *= static_cast<float>(25 - points) / 25.0f;
            }
        }
        return blow;
    };
    // LivingEntity.hurtServer: in the half second after a hit (damageCooldownTime > 10) only a blow stronger than the last one counts, and it is
    // judged on the blow as it came, before the armor takes its share. A turned-away blow wears no armor and does nothing.
    const bool cooldownHit = !bypassCooldown && invulnerableTime_ > 10;
    if (cooldownHit && amount <= lastHurt_) return false;
    float applied = reduceBlow(cooldownHit ? amount - lastHurt_ : amount);
    lastHurt_ = amount;
    if (!cooldownHit) {
        invulnerableTime_ = 20;
        hurtTime_ = 10;
        hurtDirection_ = randomFloat() < 0.5f ? 0.0f : 180.0f;  // (a hit with no attacker tilts the view to a random side)
        // Player.getHurtSound: drowning, burning, freezing and berry thorns each have a cry of their own.
        const std::string_view from = cause != nullptr ? std::string_view(cause) : std::string_view();
        const char* cry = from == "drown" ? "entity.player.hurt_drown"
                          : from == "freeze" ? "entity.player.hurt_freeze"
                          : from == "sweetBerryBush" ? "entity.player.hurt_sweet_berry_bush"
                          : kind == DamageKind::Fire ? "entity.player.hurt_on_fire"
                                                     : "entity.player.hurt";
        if (vitals_.health - applied > 0.0f) playWorldSound(cry, SoundSource::Players, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
    }
    stats_["custom/damage_taken"] += static_cast<std::int64_t>(std::lround(applied * 10.0f));
    // (the damage type's exhaustion: 0.1 for most; falls, the void, starving and cramming have none, cramming.json says 0.0)
    const bool cramming = cause != nullptr && std::string_view(cause) == "cramming";
    if (!bypassArmor && !bypassCooldown && !cramming) causeExhaustion(0.1f);
    // LivingEntity.actuallyHurt: the yellow hearts an absorption effect gave are spent before the player's own health, and the damage that outlives them goes on.
    if (absorption_ > 0.0f) {
        const float absorbed = std::min(absorption_, applied);
        absorption_ -= absorbed;
        stats_["custom/damage_absorbed"] += static_cast<std::int64_t>(std::lround(absorbed * 10.0f));
        applied -= absorbed;
        if (applied <= 0.0f) return true;
    }
    vitals_.health = std::max(0.0f, vitals_.health - applied);
    // InfestedMobEffect.onMobHurt on the player: a tenth of the blows bring silverfish out beside them (Mobs::bodyHurt).
    if (mobSim_ && !remote_) {
        std::vector<std::string> ids;
        for (const ActiveEffect& e : effects_) ids.push_back(e.id);
        mobSim_->bodyHurt(player_.x, player_.y, player_.z, ids);
    }
    if (cause != nullptr) {
        hurtCause_ = cause;
    } else {
        hurtCause_ = kind == DamageKind::Fire ? "inFire" : kind == DamageKind::Explosion ? "explosion" : kind == DamageKind::Fall ? "fall"
                   : kind == DamageKind::OutOfWorld ? "outOfWorld" : "generic";
    }
    if (vitals_.health <= 0.0f && !useTotem()) die();
    return true;
}

// LivingEntity.checkTotemDeathProtection: a totem of undying in either hand is spent instead of the life. The player is left at one
// point of health with the totem's three effects (its death_protection component) and nothing else. The void is past saving.
bool GameSession::useTotem() {
    if (remote_ || player_.y < static_cast<double>(kMinY - 64)) return false;
    for (ItemStack* held : {&inventory_.selectedItem(), &inventory_.offhand()}) {
        if (held->isEmpty() || held->type().name != "totem_of_undying") continue;
        activationItem_ = held->copyWithCount(1);
        activationTicks_ = 40;
        activationOffX_ = randomFloat() * 2.0f - 1.0f;
        activationOffY_ = randomFloat() * 2.0f - 1.0f;
        held->shrink(1);
        advancementEvent("used_totem", {}, "totem_of_undying");
        addStat("used/totem_of_undying");  // LivingEntity.checkTotemDeathProtection: Stats.ITEM_USED for the totem, next to USED_TOTEM
        if (held->isEmpty()) *held = ItemStack();
        vitals_.health = 1.0f;
        while (!effects_.empty()) removeEffect(std::string(effects_.front().id));
        // (LivingEntity.checkTotemDeathProtection puts no fire out: a burning player keeps burning, fire resistance keeps it harmless)
        addEffect("regeneration", 900, 1);
        addEffect("absorption", 100, 1);
        addEffect("fire_resistance", 800, 0);
        // LivingEntity's entity event 35 (ClientPacketListener, case 35): a TrackingEmitter of 30 ticks on the player, whose box is 0.6 wide and 1.8
        // tall (1.5 crouched). Each tick it tries 16 points in a cube of side two, keeps those inside the unit sphere, and puts a TOTEM_OF_UNDYING bit
        // out there with the offset as its speed (0.2 up added). Its constructor's tick is the first of the thirty.
        const auto totemRound = [this] {
            for (int i = 0; i < 16; ++i) {
                const double xa = randomFloat() * 2.0 - 1.0, ya = randomFloat() * 2.0 - 1.0, za = randomFloat() * 2.0 - 1.0;
                if (xa * xa + ya * ya + za * za > 1.0) continue;
                const double height = player_.sneaking ? 1.5 : 1.8;
                particles_.spawnWithOptions("totem_of_undying", player_.x + 0.6 * xa / 4.0, player_.y + height * (0.5 + ya / 4.0), player_.z + 0.6 * za / 4.0,
                                            xa, ya + 0.2, za, ParticleOptions());
            }
        };
        totemRound();
        particles_.addTimed([totemRound](int age) {
            totemRound();
            return age < 28;
        });
        playWorldSound("item.totem.use", SoundSource::Players, 1.0f, 1.0f);
        return true;
    }
    return false;
}

// The statistics and the advancements, once a tick (Player.checkMovementStatistics and the counters of ServerStatsCounter): the time, then how far the player went this tick and
// by what means, in centimetres, and every second the advancements are checked against what the player has.
void GameSession::tickStatistics(bool jumped) {
    ++stats_["custom/play_time"];
    if (player_.sneaking) ++stats_["custom/sneak_time"];
    ++stats_["custom/total_world_time"];
    ++stats_["custom/time_since_death"];
    if (sleeping_) stats_["custom/time_since_rest"] = 0;
    else ++stats_["custom/time_since_rest"];
    if (jumped) {
        ++stats_["custom/jump"];
        causeExhaustion(player_.sprinting ? 0.2f : 0.05f);  // Player.jumpFromGround
    }
    const std::array<double, 3> now = {player_.x, player_.y, player_.z};
    if (statPositionKnown_ && ridingMobId_ >= 0 && mobSim_ && [&] { const Mob* m = mobSim_->find(ridingMobId_); return m != nullptr && std::string_view(m->species->id) == "happy_ghast"; }()) {
        const double travelled = std::hypot(now[0] - statPosition_[0], now[1] - statPosition_[1], now[2] - statPosition_[2]);
        if (travelled < 10.0) stats_["custom/happy_ghast_one_cm"] += std::llround(travelled * 100.0);
    }
    // ServerPlayer.checkRidingStatistics: a vehicle that is an AbstractNautilus (the ones Falcon rides are the ids ending in "nautilus").
    if (statPositionKnown_ && ridingMobId_ >= 0 && mobSim_ && [&] { const Mob* m = mobSim_->find(ridingMobId_); return m != nullptr && std::string_view(m->species->id).ends_with("nautilus"); }()) {
        const double travelled = std::hypot(now[0] - statPosition_[0], now[1] - statPosition_[1], now[2] - statPosition_[2]);
        if (travelled < 10.0) stats_["custom/nautilus_one_cm"] += std::llround(travelled * 100.0);
    }
    if (statPositionKnown_ && ridingMobId_ >= 0 && mobSim_ && [&] { const Mob* m = mobSim_->find(ridingMobId_); return m != nullptr && (std::string_view(m->species->id) == "horse" || std::string_view(m->species->id) == "donkey" || std::string_view(m->species->id) == "mule"); }()) {
        const double travelled = std::hypot(now[0] - statPosition_[0], now[1] - statPosition_[1], now[2] - statPosition_[2]);
        if (travelled < 10.0) stats_["custom/horse_one_cm"] += std::llround(travelled * 100.0);
    }
    if (statPositionKnown_ && ridingMobId_ >= 0 && mobSim_ && [&] { const Mob* m = mobSim_->find(ridingMobId_); return m != nullptr && std::string_view(m->species->id) == "strider"; }()) {
        const double travelled = std::hypot(now[0] - statPosition_[0], now[1] - statPosition_[1], now[2] - statPosition_[2]);
        if (travelled < 10.0) stats_["custom/strider_one_cm"] += std::llround(travelled * 100.0);
    }
    if (statPositionKnown_ && ridingMobId_ >= 0 && mobSim_ && [&] { const Mob* m = mobSim_->find(ridingMobId_); return m != nullptr && std::string_view(m->species->id) == "pig"; }()) {
        const double travelled = std::hypot(now[0] - statPosition_[0], now[1] - statPosition_[1], now[2] - statPosition_[2]);
        if (travelled < 10.0) stats_["custom/pig_one_cm"] += std::llround(travelled * 100.0);
    }
    if (statPositionKnown_ && ridingLocalMinecart()) {
        const double travelled = std::hypot(now[0] - statPosition_[0], now[1] - statPosition_[1], now[2] - statPosition_[2]);
        if (travelled < 10.0) stats_["custom/minecart_one_cm"] += std::llround(travelled * 100.0);
    }
    if (statPositionKnown_ && ridingLocalBoat()) {
        const double travelled = std::hypot(now[0] - statPosition_[0], now[1] - statPosition_[1], now[2] - statPosition_[2]);
        if (travelled < 10.0) stats_["custom/boat_one_cm"] += std::llround(travelled * 100.0);
    }
    if (statPositionKnown_ && !riding() && !ridingLocalBoat() && !ridingLocalMinecart() && ridingMobId_ < 0) {
        const double dx = now[0] - statPosition_[0], dy = now[1] - statPosition_[1], dz = now[2] - statPosition_[2];
        const double flat = std::hypot(dx, dz);
        if (flat < 10.0 && std::abs(dy) < 10.0) {  // (a jump of more than that is a teleport or a portal, not a walk)
            const auto add = [this](const char* key, double centimetres) {
                const auto cm = static_cast<std::int64_t>(std::lround(centimetres));
                if (cm > 0) stats_[key] += cm;
            };
            // (Player.checkMovementStatistics: 0.01 of exhaustion a block in the water, 0.1 a block sprinting on the ground, none for walking, flying or falling)
            // The game checks swimming first, then the eyes in water, then the body in water (walking on the surface, wading).
            if (player_.isSwimming()) {
                add("custom/swim_one_cm", flat * 100.0);
                causeExhaustion(0.01f * static_cast<float>(flat));
            } else if (player_.isUnderWater()) {
                add("custom/walk_under_water_one_cm", flat * 100.0);
                causeExhaustion(0.01f * static_cast<float>(flat));
            } else if (player_.inWater) {
                add("custom/walk_on_water_one_cm", flat * 100.0);
                causeExhaustion(0.01f * static_cast<float>(flat));
            } else if (player_.onClimbable()) {
                if (dy > 0.0) add("custom/climb_one_cm", dy * 100.0);
            } else if (player_.isFallFlying()) add("custom/aviate_one_cm", std::hypot(flat, dy) * 100.0);
            else if (player_.flying) add("custom/fly_one_cm", flat * 100.0);
            else if (player_.onGround) {
                if (player_.sprinting) {
                    add("custom/sprint_one_cm", flat * 100.0);
                    causeExhaustion(0.1f * static_cast<float>(flat));
                }
                else if (player_.sneaking) add("custom/crouch_one_cm", flat * 100.0);
                else add("custom/walk_one_cm", flat * 100.0);
            }
            if (dy < 0.0 && !player_.onGround && !player_.inWater && !player_.flying) add("custom/fall_one_cm", -dy * 100.0);
        }
    }
    statPosition_ = now;
    statPositionKnown_ = true;
    if (gameTime_ % 20 == 0) checkAdvancements();  // (the recipes are unlocked there too: checkRecipeUnlocks)
}

// Every second: what the player holds and where they are, against the advancements that are not done.
void GameSession::checkAdvancements() {
    if (!advancementTree_ || remote_) return;
    AdvancementContext context;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty()) context.items.insert(stack.type().name);
    }
    context.dimension = dimension_ == 1 ? "the_nether" : dimension_ == 2 ? "the_end" : "overworld";
    context.y = player_.y;
    if (const ItemStack& feet = inventory_.item(Inventory::kFeet); !feet.isEmpty()) context.feet = feet.type().name;
    if (player_.onGround) {  // (Entity.getBlockPosBelowThatAffectsMyMovement: the block half a block under the feet)
        const int bx = static_cast<int>(std::floor(player_.x)), bz = static_cast<int>(std::floor(player_.z));
        const int by = static_cast<int>(std::floor(player_.y - 0.500001));
        context.steppingOn = registry_->type(renderer_.level().block(bx, by, bz)).name;
    }
    for (const ActiveEffect& effect : effects_) context.effects.insert(effect.id);
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        if (!inventory_.item(slot).isEmpty()) ++context.occupiedSlots;
    }
    context.inWater = player_.inWater;
    if (const worldgen::OverworldGenerator* generator = activeGenerator(); generator != nullptr) {  // (Level.getBiome at the feet)
        const std::string_view biome = generator->biomeNameAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
        context.biome = biome.starts_with("minecraft:") ? std::string(biome.substr(10)) : std::string(biome);
    }
    // (LocationPredicate.structure: StructureManager.getStructureWithPieceAt at the feet, the block the player is in)
    if (const Structures* structures = dims_[static_cast<std::size_t>(dimension_)].structures; structures != nullptr) {
        const auto here = structures->structuresAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
        for (const Structures::StructureHit& hit : here) context.structures.insert(hit.structure);
    }
    advancementTree_->evaluate(advancements_, context, [this](const AdvancementDef& d) {
        advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
        grantAdvancement(d.id);
    });
    advancementTree_->evaluateRecipes(advancements_, context);
    checkRecipeUnlocks();
}

// RecipeToast.addOrUpdate (the game's ClientPacketListener.handleRecipeBookAdd, for each entry that asks for a notification): a recipe the player
// did not know before is told of, with its station and its result. Falcon's book works out what is known from the stock (RecipeBook.refresh), so a
// recipe is unlocked the moment the inventory holds one of the things it takes. The first look at a world only learns what is known (the game's login
// packet asks for no notification), and creative or spectator players already have every recipe, so they are told nothing.
void GameSession::checkRecipeUnlocks() {
    if (remote_) return;
    // The known recipes are the ones the game unlocks by advancement (the recipe advancements' rewards.recipes, evaluated in checkAdvancements), and the
    // ones a knowledge book gave (kept in the progress as "recipe:<path>", so they survive a reload).
    std::set<std::string> known = advancementTree_ ? advancementTree_->unlockedRecipes(advancements_) : std::set<std::string>();
    for (const std::string& done : advancements_) {
        if (done.starts_with("recipe:")) known.insert(done.substr(7));
    }
    // A mod's recipe has no recipe advancement to unlock it: the book knows it from the start.
    if (services_.wasmMods != nullptr) {
        const ExtraRecipes mods = modExtraRecipes(services_.wasmMods.get());
        for (const ExtraShapedRecipe& recipe : mods.shaped) known.insert(recipe.id);
        for (const ExtraShapelessRecipe& recipe : mods.shapeless) known.insert(recipe.id);
    }
    const RecipeBook::Stock stock = RecipeBook::stockOf(inventory_);
    if (recipeToastsReady_ && stock == recipeStock_ && known == recipeUnlocks_.state().known) return;
    recipeStock_ = stock;
    const std::set<std::string> before = recipeUnlocks_.state().known;
    recipeUnlocks_.state().known = known;
    recipeUnlocks_.refresh(stock);
    // The recipe book the player opens lists the same recipes (the book's RecipeBookState.known, which the crafting screens bind); a change
    // bumps its revision, so an open book is filled again.
    RecipeBookState& book = recipeBookState();
    book.known = known;
    if (before != known || !recipeToastsReady_) ++book.knownRevision;
    const bool announce = recipeToastsReady_ && !creative() && info_.gameType != 3;
    recipeToastsReady_ = true;
    if (!announce) return;
    const RecipeManager* recipes = recipeManager();
    for (int i = 0; i < recipeUnlocks_.size(); ++i) {
        const RecipeBook::Entry& entry = recipeUnlocks_.recipe(i);
        if (before.count(entry.id) != 0 || recipeUnlocks_.state().known.count(entry.id) == 0) continue;
        // RecipeDisplay.craftingStation: a smithing recipe is made at the smithing table, the others at the crafting table.
        bool smithing = false;
        if (recipes != nullptr) {
            for (const TransmuteRecipe& transmute : recipes->transmute()) {
                if (transmute.id == entry.id) {
                    smithing = true;
                    break;
                }
            }
        }
        const auto station = itemRegistry().find(smithing ? "smithing_table" : "crafting_table");
        advancementToasts_.addRecipe(services_.language.get("recipe.toast.title"), services_.language.get("recipe.toast.description"),
                                     station ? ItemStack(*station, 1) : ItemStack(), entry.result);
        book.highlight.insert(entry.id);  // (ClientRecipeBook.addHighlight: the book marks it new until its page is shown)
    }
}

void GameSession::advancementEvent(const char* trigger,const std::string& entity, const std::string& item, const std::string& block, const std::string& potion, const std::string& recipe, const std::string& lootTable, int value, double distance, const std::set<std::string>& facts) {
    if (!advancementTree_ || remote_) return;
    advancementTree_->happened(advancements_, trigger, entity, item, block, [this](const AdvancementDef& d) {
        advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
        grantAdvancement(d.id);
    }, potion, recipe, lootTable, value, distance, {}, facts);
}

void GameSession::die() {
    ++stats_["custom/deaths"];
    // OozingMobEffect.onMobRemoved on the player: slimes come out where they fell (Mobs::bodyDied).
    if (mobSim_ && !remote_) {
        std::vector<std::string> ids;
        for (const ActiveEffect& e : effects_) ids.push_back(e.id);
        mobSim_->bodyDied(player_.x, player_.y, player_.z, Player::kHeight, ids, gameRuleOn("mob_griefing"));
    }
    // LivingEntity.die: the killer's kind is counted as killed_by when the last mob to hit the player is still its credit (100 ticks).
    if (!remote_ && !attackerSpecies_.empty() && gameTime_ - attackerTick_ < 100) {
        addStat("killed_by/" + attackerSpecies_);
        advancementEvent("entity_killed_player", attackerSpecies_);  // (the Adventure tab's root)
    }
    for (auto& entry : objectives_) {  // the "deathCount" criterion counts by itself
        if (entry.second.criteria == "deathCount") ++entry.second.scores[services_.playerName];
    }
    stats_["custom/time_since_death"] = 0;
    stats_["custom/time_since_rest"] = 0;  // (ServerPlayer.die resets TIME_SINCE_REST too: the phantoms' count starts again)
    dead_ = true;
    deathTime_ = 0;
    deathRequested_ = true;
    // NeutralMob.playerDied: with forgive_dead_players the neutral mobs angry at this player forgive it. Under universal_anger they have no one
    // in particular (persistentAngerTarget is null), so nothing is forgiven then.
    if (mobSim_ != nullptr && gameRuleOn("forgive_dead_players") && !gameRuleOn("universal_anger")) mobSim_->forgiveDeadPlayers();
    deathScore_ = experienceScore(vitals_.level, vitals_.progress);  // (before the bar is emptied below)
    composeDeathMessage();
    // ServerPlayer.die: the pearls still in the air go with their thrower.
    if (gameRuleOn("ender_pearls_vanish_on_death")) std::erase_if(potions_, [](const LocalPotion& shot) { return shot.throwable == "ender_pearl"; });
    playWorldSound("entity.player.death", SoundSource::Players, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
    if (remote_) return;  // (on a server what the player carried is dropped by it)
    lastDeath_ = {true, dimension_, static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z))};
    // Player.dropExperience: the levels are left on the ground as orbs — seven points a level, a hundred at most — and the bar goes back to
    // nothing with them (`keep_inventory` keeps both the things carried and the levels).
    if (!gameRuleOn("keep_inventory")) {
        const int points = deathXpPoints(vitals_.level);
        if (points > 0) awardExperienceOrbs(points, player_.x, player_.y + 0.5, player_.z);
        vitals_.level = 0;
        vitals_.progress = 0.0f;
    }
    // Inventory.dropAll: everything the player carried is scattered where they died (unless the game rule keep_inventory is on).
    for (int slot = 0; slot < Inventory::kSize && !gameRuleOn("keep_inventory"); ++slot) {
        ItemStack& stack = inventory_.item(slot);
        if (stack.isEmpty()) continue;
        // Curse of Vanishing (the data's prevent_equipment_drop): the item goes with the player instead of being scattered.
        if (!stack.enchantments.empty()) {
            if (const EnchantmentRegistry* registry = enchantments(); registry != nullptr && enchantmentDestroysOnDeath(stack, *registry)) {
                stack = ItemStack();
                continue;
            }
        }
        dropFromPlayer(stack, true);
        stack = ItemStack();
    }
}

void GameSession::spectateAfterDeath() {
    dead_ = false;
    deathRequested_ = false;
    hurtTime_ = invulnerableTime_ = 0;
    lastHurt_ = 0.0f;
    if (info_.gameType != 3) setGameType(3);
    else {
        player_.canFly = true;
        player_.spectator = true;
        player_.flying = true;
    }
}

void GameSession::respawn() {
    if (info_.hardcore && !remote_) {  // hardcore has no second life: Spectate World is the way on
        spectateAfterDeath();
        return;
    }
    if (remote_) {  // ServerboundClientCommandPacket PERFORM_RESPAWN: the server puts the player back (a position, the health, the inventory) and says so
        remote_->sendRespawn();
        dead_ = false;
        deathTime_ = 0;
        vitals_.health = vitals_.maxHealth;
        hurtTime_ = invulnerableTime_ = 0;
        return;
    }
    dead_ = false;
    deathTime_ = 0;
    vitals_.health = vitals_.maxHealth;
    vitals_.food = 20;
    vitals_.saturation = 5.0f;
    // The player comes back at the spawn, out of whatever they were sitting in (a boat or a cart would otherwise pull them back to it a tick later).
    ridingBoatId_ = -1;
    ridingMinecartId_ = -1;
    if (ridingMobId_ >= 0) dismountMob();
    exhaustion_ = 0.0f;
    airSupply_ = 300;
    player_.freezeTime = 0;  // (the cold of powder snow is the body's: a new life starts warm)
    invulnerableTime_ = hurtTime_ = regenTimer_ = 0;
    playerArrows_ = playerArrowTime_ = 0;  // (a new life has no arrows stuck in it: LivingEntity's arrowCount starts at 0)
    lastHurt_ = 0.0f;
    lastHealthShown_ = displayHealth_ = static_cast<int>(vitals_.maxHealth);
    std::array<double, 3> at = spawn_;
    // PlayerSpawnFinder: at the world's spawn (not one's own) a player lands somewhere within respawn_radius of it, on open ground.
    const int radius = std::atoi(gameRuleValue("respawn_radius").c_str());
    if (!personalSpawn_ && info_.gameType != 2 && radius > 0 && dimension_ == 0) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            const int x = static_cast<int>(std::floor(spawn_[0])) + static_cast<int>(randomFloat() * static_cast<float>(2 * radius + 1)) - radius;
            const int z = static_cast<int>(std::floor(spawn_[2])) + static_cast<int>(randomFloat() * static_cast<float>(2 * radius + 1)) - radius;
            if (!renderer_.level().isLoaded(x, z)) continue;
            int y = std::min(kMaxY - 3, static_cast<int>(spawn_[1]) + 32);
            while (y > kMinY && registry_->isAir(renderer_.level().block(x, y, z))) --y;
            const StateInfo& ground = registry_->state(renderer_.level().block(x, y, z));
            if (!ground.has(kStateFullCollision) || !registry_->isAir(renderer_.level().block(x, y + 2, z))) continue;
            at = {x + 0.5, static_cast<double>(y + 1), z + 0.5};
            break;
        }
    }
    player_.setPosition(at[0], at[1], at[2]);
    if (spawnSet_) player_.yaw = spawnYaw_;
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    player_.lastFallDamage = 0;
    stepClock_ = StepClock();
    anchorSpendPending_ = spawnAnchor_ || (personalSpawn_ && spawnBed_);
    if (dimension_ != spawnDimension_) travelTo(spawnDimension_, spawn_[0], spawn_[1], spawn_[2], false);
}

// With the eyes under water a player who can drown loses a point of air a tick; at -20 the air is reset to 0 and the player takes 2 damage (through armor), and again
// every second after that. Out of the water the air comes back, 4 a tick, up to 300. Respiration is the game's oxygen_bonus attribute: a level of it
// keeps a tick of air with the chance f / (f + 1), one half, two thirds and three quarters for levels I to III (LivingEntity.decreaseAirSupply).
void GameSession::tickAir() {
    constexpr int kMaxAir = 300;
    if (remote_ || dead_) return;
    // (the bubbles of a column are air: LivingEntity.baseTick lets a head inside one breathe)
    const bool inBubbles = registry_->type(renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.eyeY())),
                                                                   static_cast<int>(std::floor(player_.z)))).name == "bubble_column";
    // WaterBreathingMobEffect (and a conduit's power) keeps the breath from running out; the air still comes back out of the water.
    if (player_.isUnderWater() && !inBubbles && survivalBars() && !hasEffect("water_breathing") && !hasEffect("conduit_power")) {
        bool loseAir = !hasEffect("breath_of_the_nautilus");  // (MobEffectUtil.shouldEffectsRefillAirsupply's neighbour: no breath is used)
        const ItemStack& helmet = inventory_.item(Inventory::kHead);
        if (!helmet.isEmpty() && !helmet.enchantments.empty()) {
            if (const EnchantmentRegistry* registry = enchantments(); registry != nullptr && loseAir) {
                const float oxygen = enchantmentAttribute(helmet, "oxygen_bonus", 0.0f, *registry);
                loseAir = oxygen <= 0.0f || randomFloat() >= oxygen / (oxygen + 1.0f);
            }
        }
        if (loseAir && --airSupply_ <= -20) {
            airSupply_ = 0;
            if (gameRuleOn("drowning_damage")) hurt(2.0f, false, true, DamageKind::Generic, "drown");  // (drowning ignores armor)
            spawnDrowningParticles();
        }
    } else if (airSupply_ < kMaxAir) {
        airSupply_ = std::min(airSupply_ + 4, kMaxAir);
    }
}

void GameSession::causeExhaustion(float amount) {
    if (survivalBars() && !dead_ && !remote_) exhaustion_ = std::min(exhaustion_ + amount, 40.0f);  // (FoodData.addExhaustion caps it at 40)
}

// The part of a game tick that is about health: the protection and the tilt run down, then the way food is spent: what the player does tires them (exhaustion: jumping,
// sprinting, swimming, mining, hitting, being hurt), and every 4 of it takes a point of saturation, then of food. A player with a full food bar and some saturation left heals fast (a sixth of
// the saturation, up to a whole heart, every half second, which costs the saturation); one with 18 or more food heals a heart every four seconds; one with none starves, a heart every
// four seconds, down to half a heart on easy and one heart on normal (hard kills).
void GameSession::tickHealth() {
    if (invulnerableTime_ > 0) --invulnerableTime_;
    if (hurtTime_ > 0) --hurtTime_;
    if (shieldDisabled_ > 0) --shieldDisabled_;  // (Player.disableShield's five seconds, which run whether or not a shield is held)
    std::erase_if(cooldowns_, [](auto& entry) { return --entry.second.left <= 0; });  // (ItemCooldowns.tick)
    if (!survivalBars() || dead_ || remote_) return;  // (on a server the health is what it says)
    if (exhaustion_ > 4.0f) {
        exhaustion_ -= 4.0f;
        if (vitals_.saturation > 0.0f) vitals_.saturation = std::max(vitals_.saturation - 1.0f, 0.0f);
        else if (difficulty_ != 0) vitals_.food = std::max(vitals_.food - 1, 0);
    }
    const bool regeneration = gameRuleOn("natural_health_regeneration");
    const bool isHurt = vitals_.health > 0.0f && vitals_.health < vitals_.maxHealth;
    // Player.tickRegeneration, on peaceful: a heart point and a point of saturation a second, and a point of food twice a second.
    if (difficulty_ == 0 && regeneration) {
        const long long age = static_cast<long long>(playerAgeTicks_);
        if (age % 20 == 0) {
            if (isHurt) vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
            if (vitals_.saturation < 20.0f) vitals_.saturation = std::min(20.0f, vitals_.saturation + 1.0f);
        }
        if (age % 10 == 0 && vitals_.food < 20) ++vitals_.food;
    }
    if (regeneration && vitals_.saturation > 0.0f && isHurt && vitals_.food >= 20) {
        if (++regenTimer_ >= 10) {
            const float spent = std::min(vitals_.saturation, 6.0f);
            vitals_.health = std::min(vitals_.maxHealth, vitals_.health + spent / 6.0f);
            exhaustion_ += spent;
            regenTimer_ = 0;
        }
    } else if (regeneration && vitals_.food >= 18 && isHurt) {
        if (++regenTimer_ >= 80) {
            vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
            exhaustion_ += 6.0f;
            regenTimer_ = 0;
        }
    } else if (vitals_.food <= 0) {
        if (++regenTimer_ >= 80) {
            if (vitals_.health > 10.0f || difficulty_ == 3 || (vitals_.health > 1.0f && difficulty_ == 2)) hurt(1.0f, false, true, DamageKind::Generic, "starve");  // (starve: bypasses armor and effects, not the half-second window)
            regenTimer_ = 0;
        }
    } else {
        regenTimer_ = 0;
    }
}

// Fire and lava: standing in a fire burns for 8 seconds (1 damage a second, 2 in soul fire), lava for 15 (4 a second); water puts it out. A
// lava cauldron sets whatever stands in it alight for the same fifteen seconds, without the four points a tick of lava itself
// (LavaCauldronBlock.entityInside calls Entity.lavaHurt, which is the fire and not the lava's own damage). No flames are drawn on the screen yet
// (the burning overlay).
// The four armour pieces as the attributes see them (EntityEquipment: every slot counts, whatever it holds).
static std::vector<ItemStack> wornPieces(const Inventory& inventory) {
    return {inventory.item(Inventory::kHead), inventory.item(Inventory::kChest), inventory.item(Inventory::kLegs), inventory.item(Inventory::kFeet)};
}

// LivingEntity.igniteForTicks: Mth.ceil(ticks * the body's BURNING_TIME attribute). Its base is 1, and fire protection's add_multiplied_base
// takes a fraction off for each level, summed over the pieces worn.
int GameSession::burnTicksFor(int ticks) {
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr) return ticks;
    const float factor = std::max(0.0f, enchantmentAttribute(wornPieces(inventory_), "burning_time", 1.0f, *registry));
    return static_cast<int>(std::ceil(static_cast<float>(ticks) * factor));
}

// LivingEntity.getAttributeValue(EXPLOSION_KNOCKBACK_RESISTANCE) as ServerExplosion uses it: the push is multiplied by one minus that, and the
// attribute is kept in 0..1. Blast protection adds 15 % a level to it for each piece.
double GameSession::explosionKnockbackKeep() {
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr) return 1.0;
    const float resistance = std::clamp(enchantmentAttribute(wornPieces(inventory_), "explosion_knockback_resistance", 0.0f, *registry), 0.0f, 1.0f);
    return 1.0 - static_cast<double>(resistance);
}

void GameSession::tickBurning() {
    if (remote_) {  // on a server the flames come from its word that the player burns (the entity flags), and it does the damage
        burnTicks_ = selfOnFire_ ? 20 : 0;
        return;
    }
    if (!survivalBars() || dead_) {
        burnTicks_ = 0;
        return;
    }
    const Aabb box = player_.boundingBox();
    bool inFire = false, inSoulFire = false, inLavaCauldron = false;
    std::optional<std::array<int, 3>> waterCauldron;  // a filled water or powder snow cauldron the body is in
    for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY - 1.0E-7)); ++y) {
        for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX - 1.0E-7)); ++x) {
            for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ - 1.0E-7)); ++z) {
                const Block cell = renderer_.level().block(x, y, z);
                if (behaviours_) {
                    const int index = registry_->state(cell).block;
                    if (behaviours_->isFire(index)) {
                        inFire = true;
                        inSoulFire = inSoulFire || registry_->type(cell).name == "soul_fire";
                    }
                }
                if (registry_->type(cell).name == "lava_cauldron") inLavaCauldron = true;
                if (registry_->type(cell).name == "water_cauldron" || registry_->type(cell).name == "powder_snow_cauldron") {
                    if (player_.y < y + (6.0 + 3.0 * std::atoi(std::string(registry_->get(cell, "level")).c_str())) / 16.0) waterCauldron = std::array<int, 3>{x, y, z};
                }
            }
        }
    }
    const bool fireDamage = gameRuleOn("fire_damage") && !hasEffect("fire_resistance");  // (FireResistanceMobEffect: fire and lava do not touch the player at all)
    if (player_.isInLava()) {
        burnTicks_ = burnTicksFor(300);
        if (fireDamage) hurt(4.0f, false, false, DamageKind::Fire, "lava");
    } else if (inFire) {
        burnTicks_ = std::max(burnTicks_, burnTicksFor(160));
        if (fireDamage) hurt(inSoulFire ? 2.0f : 1.0f, false, false, DamageKind::Fire);
    } else if (inLavaCauldron) {
        burnTicks_ = std::max(burnTicks_, burnTicksFor(300));
    }
    // LayeredCauldronBlock.entityInside: standing in one puts the flames out and costs a level (powder snow melts to water first).
    if (burnTicks_ > 0 && waterCauldron && physics_) {
        const auto [cx, cy, cz] = *waterCauldron;
        cauldron::Contents held = cauldron::contentsOf(*registry_, renderer_.level().block(cx, cy, cz));
        held.fill = --held.level > 0 ? cauldron::Fill::Water : cauldron::Fill::Empty;
        setBlock(cx, cy, cz, cauldron::stateOf(*registry_, held));
        burnTicks_ = 0;
        playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
    }
    if (burnTicks_ > 0) {
        // Entity.baseTick: rain on the head puts a body out as water does.
        const bool rained = rainsAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(box.maxY)), static_cast<int>(std::floor(player_.z))) &&
                            precipitationAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(box.maxY)), static_cast<int>(std::floor(player_.z))) ==
                                weather::Precipitation::Rain;
        // (Entity.move: checkInsideBlocks sets the fire first, then `if (isInRain()) clearFire()`: rain puts out a body that stands in fire or lava too)
        if (player_.inWater || rained) {
            burnTicks_ = 0;
            playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
        } else {
            if (burnTicks_ % 20 == 0 && fireDamage) hurt(1.0f, false, true, DamageKind::Fire, "onFire");  // (on_fire bypasses armor)
            --burnTicks_;
        }
    }
}

// Powder snow (world/powder_snow.hpp): Entity.freezeTime. The body in powder snow takes the cold a tick at a time — unless the boots of
// #minecraft:freeze_immune_wearables are on, which also hold the player on top of the block instead of letting them sink — and at 140 ticks it
// is frozen: a point of damage every 40 ticks from then on, while the game rule freeze_damage is on. Out of the snow the cold runs off twice as
// fast as it built. Powder snow also puts a burning player out (PowderSnowBlock.entityInside).
void GameSession::tickFreezing() {
    const ItemStack& feet = inventory_.item(Inventory::kFeet);
    const bool boots = !feet.isEmpty() && powdersnow::freezeImmuneBoots(feet.type().name);
    player_.powderSnowBoots = boots;  // (the collision walk reads it: the block is a floor under those boots)
    if (remote_ || dead_) {
        player_.freezeTime = 0;
        return;
    }
    const Aabb box = player_.boundingBox();
    bool inPowderSnow = false;
    for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY - 1.0E-7)) && !inPowderSnow; ++y) {
        for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX - 1.0E-7)) && !inPowderSnow; ++x) {
            for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ - 1.0E-7)); ++z) {
                if (registry_->type(renderer_.level().block(x, y, z)).name == "powder_snow") {
                    inPowderSnow = true;
                    break;
                }
            }
        }
    }
    if (inPowderSnow && burnTicks_ > 0) {  // the snow puts the fire out
        // PowderSnowBlock.entityInside: and is gone for it, wherever the burning body is in it.
        for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY - 1.0E-7)); ++y) {
            for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX - 1.0E-7)); ++x) {
                for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ - 1.0E-7)); ++z) {
                    if (registry_->type(renderer_.level().block(x, y, z)).name == "powder_snow") setBlock(x, y, z, Block::Air);
                }
            }
        }
        burnTicks_ = 0;
        playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
    }
    // LivingEntity.canFreeze: any piece of leather (#minecraft:freeze_immune_wearables) keeps the cold off, though only the boots walk on the snow.
    bool leather = false;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& worn = inventory_.item(slot);
        leather = leather || (!worn.isEmpty() && worn.type().name.starts_with("leather_"));
    }
    const bool canFreeze = !leather && info_.gameType != 3;  // (a spectator is not in a body that freezes)
    player_.freezeTime = powdersnow::freezeStep(player_.freezeTime, inPowderSnow, canFreeze);
    // FreezingMobEffect.applyEffectTick: LivingEntity.freezeForTicks(TICKS_ADDED = 1) each tick the effect runs, while the body can freeze.
    if (canFreeze && hasEffect("freezing")) player_.freezeTime = std::min(player_.freezeTime + 1, powdersnow::kFreezeTicks);
    if (powdersnow::freezeHurts(player_.freezeTime, gameTime_) && gameRuleOn("freeze_damage") && survivalBars()) hurt(hasEffect("freezing") ? 1.5f : 1.0f, false, true, DamageKind::Generic, "freeze");  // (freeze bypasses armor; FreezingMobEffect.DAMAGE_VALUE is 1.5)
}

std::optional<std::array<double, 3>> GameSession::pickupTarget(int id) const {
    if (!remote_ || id == remote_->selfEntity()) return std::array{player_.x, player_.y + player_.eyeHeight() * 0.5, player_.z};
    const auto* entity = remote_->entity(id);
    if (!entity) return std::nullopt;
    const double eye = entity->pose == 3 || entity->pose == 1 ? 0.4 : (entity->sneaking ? 1.27 : 1.62);
    return std::array{entity->x, entity->y + eye * 0.5, entity->z};
}

void GameSession::startPickup(const ItemEntity& item, int target) {
    if (const auto to = pickupTarget(target)) pickups_.emplace_back(item, target, *to);
    const std::array pos{item.x, item.y, item.z};
    playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, (randomFloat() - randomFloat()) * 1.4f + 2.0f, &pos);
}

// The items the player's box, grown by a block either side and half a block up and down, touches are taken once their delay is over.
void GameSession::pickUpItems() {
    if (info_.gameType == 3 || dead_ || remote_) return;  // (on a server the server takes the items and says what is in the inventory)
    Aabb reach = player_.boundingBox();
    reach = {reach.minX - 1.0, reach.minY - 0.5, reach.minZ - 1.0, reach.maxX + 1.0, reach.maxY + 0.5, reach.maxZ + 1.0};
    for (ItemEntity& e : itemEntities_.items()) {
        if (e.pickupDelay > 0 || e.stack.isEmpty() || !e.box().intersects(reach)) continue;
        ItemStack remaining = e.stack;
        inventory_.add(remaining);
        const int taken = e.stack.count - remaining.count;
        if (taken <= 0) continue;
        stats_["picked_up/" + e.stack.type().name] += taken;
        if (tutorial_) tutorial_->onGetItem(e.stack);  // (the server sends the picked-up stack into the inventory: ClientPacketListener.handleContainerSetSlot)
        // ServerPlayer.onItemPickup: an item an allay threw to its player is counted as thrown_item_picked_up_by_player, with the allay as the thrower.
        if (e.thrower == ItemEntity::Thrower::Allay) advancementEvent("thrown_item_picked_up_by_player", "allay", e.stack.type().name);
        startPickup(e, -1);
        e.stack = std::move(remaining);
    }
}

// The experience orbs of this world (ExperienceOrb.tick): they are pulled to the player within eight blocks and taken on touch, and the points
// of a taken one go through addExperience, the same way a trade or a furnace pays. A server's orbs come with its entities; a dead player's
// experience is left lying where it fell.
void GameSession::tickXpOrbs() {
    XpOrbTarget target;
    if (!dead_ && info_.gameType != 3) {  // (a spectator is not pulled to, and takes nothing)
        target.reach = xpOrbReach(player_.boundingBox());
        target.eyes = {player_.x, player_.y + static_cast<double>(player_.eyeHeight()) / 2.0, player_.z};  // (the middle of the eyes, as ExperienceOrb.tick takes it)
        target.present = true;
    }
    xpOrbs_.tick(renderer_.level(), target, [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); },
                 [this](int points, const XpOrb& taken) {
                     falcon::log::line("xp: collected %d point(s) at %.1f %.1f %.1f\n", points, taken.x, taken.y, taken.z);
                     addExperience(points);
                 });
    if (static const bool orbLog = std::getenv("FALCON_TEST_XP_LOG") != nullptr; orbLog && !xpOrbs_.orbs().empty()) {  // (a test aid)
        static long long ticks = 0;
        if (++ticks % 10 == 0) {
            const XpOrb& o = xpOrbs_.orbs().front();
            falcon::log::line("xp: %zu orb(s); first worth %d at %.4f %.4f %.4f, %s, %.2f blocks from the player, v %.4f %.4f %.4f, target %s\n", xpOrbs_.orbs().size(), o.points(),
                              o.x, o.y, o.z, o.onGround ? "on the ground" : "in the air", std::hypot(o.x - player_.x, o.z - player_.z), o.vx, o.vy, o.vz,
                              target.present ? "present" : "absent");
        }
    }
}

// The walk cycle and where the body faces (LivingEntity.tick and tickHeadTurn): the body turns towards where the player is going, never more than
// 75 degrees away from where the head looks.
void GameSession::wearTestItem() {
    static const char* const name = std::getenv("FALCON_TEST_WEAR");
    static bool done = false;
    if (name == nullptr || done || !ready_) return;
    done = true;
    const auto item = itemRegistry().find(name);
    if (!item || *item == Item::Air) return;
    const ItemStack stack(*item, 1);
    const EquipSlot slot = stack.type().equipSlot;
    const int index = slot == EquipSlot::Head ? Inventory::kHead : slot == EquipSlot::Chest ? Inventory::kChest : slot == EquipSlot::Legs ? Inventory::kLegs : slot == EquipSlot::Feet ? Inventory::kFeet : -1;
    if (index >= 0) inventory_.item(index) = stack;
}

bool GameSession::gliderUsable() {
    const ItemStack& chest = inventory_.item(Inventory::kChest);
    // (Player.canGlide: a glider component on the chest; an elytra wears out, a glider without durability does not)
    return !chest.isEmpty() && chest.isGlider() && (!chest.isDamageable() || chest.damage + 1 < chest.maxDamage());
}

// The glide as the game sees it each tick: every 20 ticks in the air the elytra lose a point (not in creative), a crash into a wall at speed hurts through armor, and a server is
// told when the wings open.
void GameSession::tickGlide() {
    if (player_.gliderDamageDue) {
        player_.gliderDamageDue = false;
        ItemStack& chest = inventory_.item(Inventory::kChest);
        // LivingEntity.updateFallFlying: hurtAndBreak(1, CHEST) for the elytra, so unbreaking may save the point.
        if (!remote_ && !creative() && !chest.isEmpty() && !wearSkipped(chest)) chest.damage += 1;
    }
    if (const int wall = player_.takeFlyIntoWallDamage(); wall > 0 && !remote_ && survivalBars()) {
        playWorldSound(fallDamageEvent(wall), SoundSource::Players, 1.0f, 1.0f);
        hurt(static_cast<float>(wall), false, true, DamageKind::Generic, "flyIntoWall");
    }
}

void GameSession::tickBody() {
    // The wings go toward where they are held (folded, spread by the dive, or tucked in when crouching) by three tenths a tick.
    elytraXO_ = elytraX_;
    elytraYO_ = elytraY_;
    elytraZO_ = elytraZ_;
    {
        float targetX = 0.2617994f, targetZ = -0.2617994f, targetY = 0.0f;
        if (player_.fallFlying) {
            float spread = 1.0f;
            const double length = std::sqrt(player_.vx * player_.vx + player_.vy * player_.vy + player_.vz * player_.vz);
            if (player_.vy < 0.0 && length > 0.0) spread = 1.0f - static_cast<float>(std::pow(-player_.vy / length, 1.5));
            targetX = spread * 0.34906584f + (1.0f - spread) * targetX;
            targetZ = spread * -1.5707964f + (1.0f - spread) * targetZ;
        } else if (player_.sneaking) {
            targetX = 0.6981317f;
            targetZ = -0.7853982f;
            targetY = 0.08726646f;
        }
        elytraX_ += (targetX - elytraX_) * 0.3f;
        elytraY_ += (targetY - elytraY_) * 0.3f;
        elytraZ_ += (targetZ - elytraZ_) * 0.3f;
    }
    cloak_.tick(player_.x, player_.y, player_.z, player_.x - player_.xo, player_.z - player_.zo, player_.onGround && !player_.isSwimming() && !player_.fallFlying);  // (the cape)
    swimAmountOld_ = swimAmount_;  // Player.updateSwimAmount
    swimAmount_ = player_.isVisuallySwimming() ? std::min(1.0f, swimAmount_ + 0.09f) : std::max(0.0f, swimAmount_ - 0.09f);
    const double dx = player_.x - player_.xo, dz = player_.z - player_.zo;
    walkSpeedOld_ = walkSpeed_;
    if (riding() || ridingLocalBoat() || ridingLocalMinecart() || ridingMobId_ >= 0) {  // LivingEntity.calculateEntityAnimation: a passenger's limbs stop
        walkSpeed_ = walkSpeedOld_ = walkPosition_ = 0.0f;
        player_.restBob();
    } else {
        walkSpeed_ += (std::min(static_cast<float>(std::sqrt(dx * dx + dz * dz)) * 4.0f, 1.0f) - walkSpeed_) * 0.4f;
        walkPosition_ += walkSpeed_;
    }
    const auto wrap = [](float degrees) {
        float d = std::fmod(degrees, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    bodyYawOld_ = bodyYaw_;
    float target = bodyYaw_;
    if (dx * dx + dz * dz > 0.0025000002) {
        const float heading = static_cast<float>(std::atan2(dz, dx) * 57.29577951308232) - 90.0f;
        const float away = std::abs(wrap(player_.yaw) - heading);
        target = (95.0f < away && away < 265.0f) ? heading - 180.0f : heading;  // walking backwards faces the other way round
    }
    if (hand_.swingProgress(0.0, hand_.swingOffHand()) > 0.0f) target = player_.yaw;  // an attack or a placed block faces the way the player looks
    bodyYaw_ += wrap(target - bodyYaw_) * 0.3f;
    float diff = std::clamp(wrap(player_.yaw - bodyYaw_), -75.0f, 75.0f);
    bodyYaw_ = player_.yaw - diff;
    if (diff * diff > 2500.0f) bodyYaw_ += diff * 0.2f;
}

bool GameSession::giveItem(const std::string& spec) {
    // "item", "item:count", "item:count:wear", "item:count:wear:RRGGBB" (the colour of dyed leather or of a potion, for a look at it) or
    // "item:count:wear:RRGGBB:potions" (what a bottle holds, as a brewing stand would have made it — "strength", "long_swiftness").
    std::vector<std::string> parts;
    for (std::size_t from = 0;;) {
        const std::size_t colon = spec.find(':', from);
        parts.push_back(spec.substr(from, colon == std::string::npos ? std::string::npos : colon - from));
        if (colon == std::string::npos) break;
        from = colon + 1;
    }
    // "minecraft:stone:5" and "examplemod:ruby:5" start with a namespace: the second part is a name, not a count; join it back.
    if (parts.size() >= 2 && (parts[0] == "minecraft" || parts[1].find_first_not_of("0123456789") != std::string::npos)) {
        parts[1] = parts[0] + ":" + parts[1];
        parts.erase(parts.begin());
    }
    const int count = parts.size() > 1 ? std::max(1, std::atoi(parts[1].c_str())) : 1;
    const int wear = parts.size() > 2 ? std::max(0, std::atoi(parts[2].c_str())) : 0;
    const auto item = itemRegistry().find(parts[0]);
    if (!item || *item == Item::Air) return false;
    ItemStack stack(*item, count);
    stack.damage = std::min(wear, std::max(0, stack.maxDamage() - 1));
    if (parts.size() > 3 && !parts[3].empty()) stack.tintColor = static_cast<int>(std::strtol(parts[3].c_str(), nullptr, 16) & 0xFFFFFF);
    if (parts.size() > 4 && !parts[4].empty()) {  // a bottle: its potion decides the effects, the name and (unless a colour was given) the tint
        stack.potion = makePotionContents(parts[4]);
        if (stack.potion.isEmpty()) falcon::log::line("--give: no potion called '%s'\n", parts[4].c_str());
        else if (parts[3].empty()) stack.tintColor = stack.potion.color;
    }
    const int max = stack.maxStackSize();
    while (!stack.isEmpty()) {  // as many full stacks as it takes
        ItemStack part = stack.split(std::min(stack.count, max));
        if (!inventory_.add(part)) break;
    }
    return true;
}

}  // namespace falcon
