#include "falcon/game/game_session.hpp"
#include "falcon/world/potions.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/effect_rules.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

// GameSession: the status effects on the player. Eating a golden apple or drinking a potion gives them (the consumable component's on_consume_effects, read into the
// item's data), a hand-made one can be given with --effect, and each tick they count down and do what they do.
//
// Done: speed, slowness and jump boost (the movement attributes), strength and weakness (the attack damage), haste and mining fatigue (the dig speed), regeneration, poison,
// wither, hunger, absorption, instant health, instant damage, saturation, resistance, fire resistance, water breathing (drowning), health boost (the hearts),
// levitation and slow falling (the fall, in Player::travelInAir), dolphin's grace (water movement), night vision, blindness and darkness (the light and the fog),
// invisibility (the body in third person) and luck (the loot tables' weights).
// Kept and shown with an icon but doing nothing yet: nausea, glowing, conduit power, hero of the village, breath of the nautilus, bad omen, trial omen, raid omen,
// infested, oozing, weaving, wind charged and the rest of the game's 40.

namespace falcon {

// LivingEntity.addEffect and the effect classes: the effects whose whole work happens when they are given rather than while they run.
namespace {

// MobEffect.shouldApplyEffectTickThisTick: a tick comes when the effect's remaining duration divides by its interval, and the interval halves with each
// level (from level VI it is 0, and the tick comes every time).
bool effectTickDue(int remaining, int interval, int amplifier) {
    const int every = amplifier >= 31 ? 0 : (interval >> amplifier);
    return every <= 0 || remaining % every == 0;
}

bool isInstant(const std::string& id) {
    return id == "instant_health" || id == "instant_damage" || id == "saturation";
}

}  // namespace

void GameSession::addEffect(const std::string& id, int durationTicks, int amplifier, bool showIcon, bool ambient) {
    if (id.empty()) return;
    amplifier = std::clamp(amplifier, 0, 255);
    // The three that happen at once: InstantHealthMobEffect heals 4 << amplifier, InstantDamageMobEffect hurts for 6 << amplifier (through armor, as magic damage),
    // and SaturationMobEffect fills the player up by a point of food and two points of saturation per level (FoodData.eat with the level as nutrition and a modifier of 1, which FoodConstants.saturationByModifier doubles).
    if (isInstant(id)) {
        if (!remote_ && !dead_) {
            if (id == "instant_health") vitals_.health = std::min(vitals_.maxHealth, vitals_.health + static_cast<float>(4 << std::min(amplifier, 10)));
            else if (id == "instant_damage") hurt(static_cast<float>(6 << std::min(amplifier, 10)), false, true, DamageKind::Generic, "magic");
            else {
                vitals_.food = std::min(20, vitals_.food + amplifier + 1);
                vitals_.saturation = std::min(static_cast<float>(vitals_.food), vitals_.saturation + 2.0f * static_cast<float>(amplifier + 1));
            }
        }
        return;
    }
    // Absorption is an attribute the game puts on the player (MAX_ABSORPTION and ABSORPTION): four hearts a level, taken off before the health.
    if (id == "absorption") absorption_ = std::max(absorption_, static_cast<float>(4 * (amplifier + 1)));
    if (dead_) return;  // (a dead player keeps no effects)
    const auto it = std::find_if(effects_.begin(), effects_.end(), [&](const ActiveEffect& e) { return e.id == id; });
    if (it != effects_.end()) {
        // MobEffectInstance.update: a longer one replaces what is left; at the same length only a stronger one does.
        if (durationTicks > it->duration || (durationTicks == it->duration && amplifier > it->amplifier)) {
            it->duration = durationTicks;
            it->amplifier = amplifier;
            it->showIcon = showIcon;
            it->ambient = ambient;
        }
    } else {
        effects_.push_back(ActiveEffect{id, durationTicks, amplifier, showIcon, ambient});
        // LivingEntity.onEffectAdded -> MobEffect.onEffectAdded: an omen has a sound of its own when it is newly given (withSoundOnAdded, at the
        // player's place, full volume). An effect that is only lengthened or strengthened makes none (onEffectUpdated).
        if (id == "bad_omen" || id == "raid_omen" || id == "trial_omen") playWorldSound("event.mob_effect." + id, SoundSource::Players, 1.0f, 1.0f);
    }
    applyEffectAttributes();
}

void GameSession::removeEffect(const std::string& id) {
    if (id == "absorption") absorption_ = 0.0f;
    const auto removed = std::erase_if(effects_, [&](const ActiveEffect& e) { return e.id == id; });
    if (removed > 0) applyEffectAttributes();
}

bool GameSession::hasEffect(const std::string& id) const {
    return std::any_of(effects_.begin(), effects_.end(), [&](const ActiveEffect& e) { return e.id == id; });
}

// Axolotl.onStopAttacking (the player's blow killed the target) and Axolotl.applySupportingEffects: Regeneration I for 100 ticks, or for the rest of a
// running one plus 100 (up to 2400) when it has 2399 or fewer left, and Mining Fatigue is taken away. Only axolotls within twenty blocks count
// (the game's inflated box; the distance here is checked per axolotl, not by the box).
void GameSession::axolotlSupport(int preyId) {
    if (remote_ || dead_ || !mobSim_) return;
    for (const Mob& body : mobSim_->mobs()) {
        if (body.preyId != preyId || std::string_view(body.species->id) != "axolotl") continue;
        if (std::abs(player_.x - body.x) > 20.0 || std::abs(player_.y - body.y) > 20.0 || std::abs(player_.z - body.z) > 20.0) continue;
        int previous = 0;
        bool running = false;
        for (const ActiveEffect& e : activeEffects()) {
            if (e.id == "regeneration") {
                running = true;
                previous = e.duration;
            }
        }
        if (!running || previous <= 2399) addEffect("regeneration", std::min(2400, 100 + previous), 0);
        removeEffect("mining_fatigue");
        // ServerPlayer.onEffectAdded: EffectsChangedTrigger with the axolotl as the source of the effect (Kill an Axolotl Target).
        advancementEvent("effects_changed", "axolotl");
    }
}

int GameSession::effectAmplifier(const std::string& id) const {
    for (const ActiveEffect& e : effects_) {
        if (e.id == id) return e.amplifier;
    }
    return -1;
}

// The attributes an effect changes, worked out from the player's own each time one comes or goes (LivingEntity.onEffectUpdated recomputes the modifiers).
// Movement speed is multiplied: +20% a level of Speed, -15% a level of Slowness (the game's own multiply_total modifiers); Jump Boost adds 0.1 a level to the jump and a block a level to the safe fall distance.
// Dolphin's Grace sets the swimmer's slow factor to 0.96 in the water (LivingEntity.travelInWater; the effect has no attribute), which is what lets a swimmer keep
// their speed under water; Health Boost is MAX_HEALTH +4 a level, so the hearts go up and, when it ends, the game takes off whatever was above the new maximum.
// Levitation and slow falling are not attributes: the session hands them to the body, which does the falling.
double GameSession::modifiedAttribute(std::string_view attribute, double value) const {
    double added = 0.0, ofBase = 0.0, total = 1.0;
    for (const AttributeModifier& modifier : attributeModifiers_) {
        if (modifier.attribute != attribute) continue;
        if (modifier.operation == 0) added += modifier.amount;
        else if (modifier.operation == 1) ofBase += modifier.amount;
        else total *= 1.0 + modifier.amount;
    }
    return (value + added) * (1.0 + ofBase) * total;
}

void GameSession::applyEffectAttributes() {
    const int speed = effectAmplifier("speed");
    const int slow = effectAmplifier("slowness");
    const int jump = effectAmplifier("jump_boost");
    double movement = modifiedAttribute("movement_speed", baseAttributes_.movementSpeed);
    if (speed >= 0) movement *= 1.0 + 0.2 * (speed + 1);
    if (slow >= 0) movement *= 1.0 - 0.15 * (slow + 1);
    player_.attributes.movementSpeed = movement;
    player_.attributes.jumpStrength = modifiedAttribute("jump_strength", baseAttributes_.jumpStrength + (jump >= 0 ? 0.1 * (jump + 1) : 0.0));
    // SAFE_FALL_DISTANCE: the player starts at 3 blocks and jump boost adds one a level (the effect's ADD_VALUE, scaled by its level).
    player_.attributes.safeFallDistance = modifiedAttribute("safe_fall_distance", baseAttributes_.safeFallDistance + (jump >= 0 ? static_cast<double>(jump + 1) : 0.0));
    player_.dolphinsGrace = hasEffect("dolphins_grace");
    player_.slowFalling = hasEffect("slow_falling");
    player_.weaving = hasEffect("weaving");  // WebBlock.entityInside checks the weaving effect on a living body
    player_.levitation = effectAmplifier("levitation");
    // (on a server the maximum is the server's attribute, which has the health boost in it: update_attributes)
    if (!remote_) vitals_.maxHealth = effectMaxHealth(effectAmplifier("health_boost"));
    vitals_.health = std::min(vitals_.health, vitals_.maxHealth);
}

// Player.getDigSpeed's two effects: haste 1 + 0.2 a level, then mining fatigue's own table. MiningRules does the multiplying, so that it stays a question of
// the tool and the block and never has to know who is digging.
float GameSession::digSpeedMultiplier() const {
    return effectDigSpeedMultiplier(effectAmplifier("haste"), effectAmplifier("mining_fatigue"));
}

// The Brightness option with the two effects that change it: night vision pushes it to its maximum (NightVisionMobEffect, which is how the game makes the light
// map stop being dark at all), blindness takes it away. Darkness is not here: it dims the light and pulls the fog in (effectLightScale, see renderWorld).
float GameSession::effectiveGamma() const {
    if (hasEffect("night_vision")) return 1.0f;
    if (hasEffect("blindness")) return 0.0f;
    return static_cast<float>(services_.options.gamma);
}

// How much of its light the world keeps: 1 with nothing running, less under blindness and darkness (the game's "darken world" of LightTexture). A simplification:
// the game darkens the light map and its screen effects separately, and the pulsing of the Warden's darkness is not modelled.
float GameSession::effectLightScale() const {
    float scale = 1.0f;
    if (hasEffect("blindness")) scale = std::min(scale, 0.35f);
    if (hasEffect("darkness")) scale = std::min(scale, 0.5f);
    return scale;
}

// The luck the loot tables roll with (LootPoolEntryContainer.getWeight): 1 a level of Luck, less a level of Unluck (LUCK -1 a level), 0 without either.
float GameSession::lootLuck() const {
    return effectLuck(effectAmplifier("luck")) - effectLuck(effectAmplifier("unluck"));
}

// The effects' own tick, once a game tick. The intervals are the game's: regeneration heals a point every 50 ticks (halved a level), poison hurts a point every 25
// without ever finishing the player off, wither a point every 40 (which can), and hunger adds a little exhaustion every tick.
void GameSession::tickEffects() {
    // MobEffectInstance.BlendState.tick for nausea: it comes in over 150 ticks and goes out over 20, and it counts as running only while more than 60
    // ticks are left (MobEffect.setBlendDuration(150, 20, 60)). With no nausea the state is gone, so the factor is 0.
    nauseaBlendO_ = nauseaBlend_;
    const auto nausea = std::find_if(effects_.begin(), effects_.end(), [](const ActiveEffect& e) { return e.id == "nausea"; });
    if (nausea == effects_.end()) {
        nauseaBlend_ = 0.0f;
    } else {
        const float target = nausea->duration > 60 ? 1.0f : 0.0f;
        if (nauseaBlend_ != target) {
            const float step = 1.0f / (target > 0.0f ? 150.0f : 20.0f);
            nauseaBlend_ += std::clamp(target - nauseaBlend_, -step, step);
        }
    }
    // LocalPlayer.handlePortalTransitionEffect: the warp turns 20 degrees a tick for a portal, 7 for nausea, a mix of the two for both.
    const float warp = portalOverlay_ + nauseaBlend_;
    spinSpeed_ = warp > 0.0f ? (portalOverlay_ * 20.0f + nauseaBlend_ * 7.0f) / warp : 0.0f;
    spinTime_ += spinSpeed_;
    if (effects_.empty()) return;
    if (!dead_) {
        const ActiveEffect& shown = effects_[static_cast<std::size_t>(randomInt(static_cast<int>(effects_.size())))];
        effectSwirl(player_.x, player_.y, player_.z, 0.6, 1.8, static_cast<std::uint32_t>(mobEffectColor(shown.id)), hasEffect("invisibility"), shown.ambient, shown.id);
    }
    bool changed = false;
    for (auto it = effects_.begin(); it != effects_.end();) {
        const std::string id = it->id;
        const int amplifier = it->amplifier;
        if (!remote_ && !dead_) {
            if (id == "regeneration") {
                if (effectTickDue(it->duration, 50, amplifier) && vitals_.health < vitals_.maxHealth) vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
            } else if (id == "poison") {
                if (effectTickDue(it->duration, 25, amplifier) && vitals_.health > 1.0f) hurt(1.0f, false, true, DamageKind::Generic, "magic");  // (poison: magic, no cooldown bypass)
            } else if (id == "wither") {
                if (effectTickDue(it->duration, 40, amplifier)) hurt(1.0f, false, true, DamageKind::Generic, "wither");
            } else if (id == "hunger") {
                causeExhaustion(0.005f * static_cast<float>(amplifier + 1));
            }
        }
        if (--it->duration <= 0) {
            if (id == "absorption") absorption_ = 0.0f;
            it = effects_.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) applyEffectAttributes();
}

// What a mouthful of food or a sip of a potion does beside filling the player up: the effects its consumable component lists, each with the chance the data gives
// it (golden apples are certain, a pufferfish's poison is not).
void GameSession::consumeEffectsOf(const ItemType& type) {
    if (type.consumeEffects.empty()) return;
    for (const MobEffectSpec& spec : type.consumeEffects) {
        if (spec.probability < 1.0f && randomFloat() >= spec.probability) continue;
        addEffect(spec.id, spec.duration, spec.amplifier, spec.showIcon);
    }
}

// MobEffect.isBeneficial: MobEffectCategory.BENEFICIAL, read from where MobEffects registers each of the game's 40 effects (the category is not in the exported data,
// it is code-side). The neutral ones (glowing, bad omen, trial omen, raid omen) are not beneficial, so the HUD puts them in the second column, as the game does.
bool GameSession::isBeneficialEffect(const std::string& id) {
    return id == "speed" || id == "haste" || id == "strength" || id == "instant_health" || id == "jump_boost" || id == "regeneration" ||
           id == "resistance" || id == "fire_resistance" || id == "water_breathing" || id == "invisibility" || id == "night_vision" ||
           id == "health_boost" || id == "absorption" || id == "saturation" || id == "luck" || id == "slow_falling" || id == "conduit_power" ||
           id == "dolphins_grace" || id == "hero_of_the_village" || id == "breath_of_the_nautilus";
}

// Hud.extractCameraOverlays and extractConfusionOverlay: while nausea is coming on (and no portal's purple is over the screen), the screen is washed green
// with a picture of the effect, and the picture swells from twice to once the screen's size as the strength grows. The option "screen effects" scales it
// down (a setting of 1 shows none of it). The game adds the picture to the screen (RenderPipelines.GUI_NAUSEA_OVERLAY is additive); Falcon's GUI blit
// is alpha blended, so the picture stands in for the wash rather than adding to it.
void GameSession::drawNauseaOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    const float portal = portalOverlay(static_cast<float>(partialTick_));
    if (portal > 0.0f || guiWidth <= 0 || guiHeight <= 0) return;
    const float screenScale = static_cast<float>(services_.options.screenEffectScale);
    const float strength = nauseaBlend(static_cast<float>(partialTick_)) * (1.0f - screenScale);
    if (strength <= 0.0f || !resources_.readBytes(TextureManager::locationOf("misc/nausea.png"))) return;
    const Texture2D& nausea = g.textures().get("misc/nausea.png");
    // The game's colour: 0.2, 0.4 and 0.2 of the strength (ARGB.colorFromFloat, alpha 1).
    const auto channel = [strength](float part) { return static_cast<std::uint32_t>(std::clamp(part * strength, 0.0f, 1.0f) * 255.0f + 0.5f); };
    const std::uint32_t color = 0xFF000000u | (channel(0.2f) << 16) | (channel(0.4f) << 8) | channel(0.2f);
    // The picture grows about the middle: scale 2 at a strength of 0, 1 at a strength of 1 (Mth.lerp(strength, 2, 1)).
    const float size = 2.0f - strength;
    const float centreX = static_cast<float>(guiWidth) / 2.0f, centreY = static_cast<float>(guiHeight) / 2.0f;
    g.pushPose();
    g.pose().translate(centreX, centreY);
    g.pose().scale(size);
    g.pose().translate(-centreX, -centreY);
    g.blit(nausea, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, nausea.width(), nausea.height(), nausea.width(), nausea.height(), color);
    g.popPose();
}

}  // namespace falcon
