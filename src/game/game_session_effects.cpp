#include "falcon/game/game_session.hpp"
#include "falcon/world/potions.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/effect_rules.hpp"

#include <algorithm>
#include <cmath>

// GameSession: the status effects on the player. Eating a golden apple or drinking a potion gives them (the consumable component's on_consume_effects, read into the
// item's data), a hand-made one can be given with --effect, and each tick they count down and do what they do.
//
// Done: speed, slowness and jump boost (the movement attributes), strength (the attack damage), haste and mining fatigue (the dig speed), regeneration, poison,
// wither, hunger, absorption, instant health, instant damage, saturation, resistance, fire resistance, water breathing (drowning), health boost (the hearts),
// levitation and slow falling (the fall, in Player::travelInAir), dolphin's grace (water movement), night vision, blindness and darkness (the light and the fog),
// invisibility (the body in third person) and luck (the loot tables' weights).
// Kept and shown with an icon but doing nothing yet: nausea, glowing, conduit power, hero of the village, breath of the nautilus, bad omen, trial omen, raid omen,
// infested, oozing, weaving, wind charged, weakness and the rest of the game's 40.

namespace falcon {

// LivingEntity.addEffect and the effect classes: the effects whose whole work happens when they are given rather than while they run.
namespace {

constexpr int kMaxAmplifier = 4;  // (the intervals halve with the level, so anything past IV makes the game's own arithmetic useless)

bool isInstant(const std::string& id) {
    return id == "instant_health" || id == "instant_damage" || id == "saturation";
}

}  // namespace

void GameSession::addEffect(const std::string& id, int durationTicks, int amplifier, bool showIcon, bool ambient) {
    if (id.empty()) return;
    amplifier = std::clamp(amplifier, 0, 255);
    // The three that happen at once: InstantHealthMobEffect heals 4 << amplifier, InstantDamageMobEffect hurts for 6 << amplifier (through armor, as magic damage),
    // and SaturationMobEffect fills the player up by a point of food and a point of saturation per level.
    if (isInstant(id)) {
        if (!remote_ && !dead_) {
            if (id == "instant_health") vitals_.health = std::min(vitals_.maxHealth, vitals_.health + static_cast<float>(4 << std::min(amplifier, 10)));
            else if (id == "instant_damage") hurt(static_cast<float>(6 << std::min(amplifier, 10)), true);
            else {
                vitals_.food = std::min(20, vitals_.food + amplifier + 1);
                vitals_.saturation = std::min(static_cast<float>(vitals_.food), vitals_.saturation + static_cast<float>(amplifier + 1));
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

int GameSession::effectAmplifier(const std::string& id) const {
    for (const ActiveEffect& e : effects_) {
        if (e.id == id) return e.amplifier;
    }
    return -1;
}

// The attributes an effect changes, worked out from the player's own each time one comes or goes (LivingEntity.onEffectUpdated recomputes the modifiers).
// Movement speed is multiplied: +20% a level of Speed, -15% a level of Slowness (the game's own multiply_total modifiers); Jump Boost adds 0.1 a level.
// Dolphin's Grace is WATER_MOVEMENT_EFFICIENCY set to 1 (the "effect.dolphins_grace" modifier, ADD_VALUE), which is what lets a swimmer keep their speed
// under water; Health Boost is MAX_HEALTH +4 a level, so the hearts go up and, when it ends, the game takes off whatever was above the new maximum.
// Levitation and slow falling are not attributes: the session hands them to the body, which does the falling.
void GameSession::applyEffectAttributes() {
    const int speed = effectAmplifier("speed");
    const int slow = effectAmplifier("slowness");
    const int jump = effectAmplifier("jump_boost");
    double movement = baseMovementSpeed_;
    if (speed >= 0) movement *= 1.0 + 0.2 * (speed + 1);
    if (slow >= 0) movement *= 1.0 - 0.15 * (slow + 1);
    player_.attributes.movementSpeed = movement;
    player_.attributes.jumpStrength = baseJumpStrength_ + (jump >= 0 ? 0.1 * (jump + 1) : 0.0);
    player_.attributes.waterMovementEfficiency = hasEffect("dolphins_grace") ? 1.0 : 0.0;
    player_.slowFalling = hasEffect("slow_falling");
    player_.levitation = effectAmplifier("levitation");
    vitals_.maxHealth = effectMaxHealth(effectAmplifier("health_boost"));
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

// The luck the loot tables roll with (LootPoolEntryContainer.getWeight): 1 a level of Luck, 0 without it.
float GameSession::lootLuck() const {
    return effectLuck(effectAmplifier("luck"));
}

// The effects' own tick, once a game tick. The intervals are the game's: regeneration heals a point every 50 ticks (halved a level), poison hurts a point every 25
// without ever finishing the player off, wither a point every 40 (which can), and hunger adds a little exhaustion every tick.
void GameSession::tickEffects() {
    if (effects_.empty()) return;
    ++effectTicks_;
    if (!dead_) {
        const ActiveEffect& shown = effects_[static_cast<std::size_t>(randomInt(static_cast<int>(effects_.size())))];
        effectSwirl(player_.x, player_.y, player_.z, 0.6, 1.8, static_cast<std::uint32_t>(mobEffectColor(shown.id)), hasEffect("invisibility"), shown.ambient);
    }
    bool changed = false;
    for (auto it = effects_.begin(); it != effects_.end();) {
        const std::string id = it->id;
        const int amplifier = std::min(it->amplifier, kMaxAmplifier);
        if (!remote_ && !dead_) {
            if (id == "regeneration") {
                if (effectTicks_ % (50 >> amplifier) == 0 && vitals_.health < vitals_.maxHealth) vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
            } else if (id == "poison") {
                if (effectTicks_ % (25 >> amplifier) == 0 && vitals_.health > 1.0f) hurt(1.0f, true, true);
            } else if (id == "wither") {
                if (effectTicks_ % (40 >> amplifier) == 0) hurt(1.0f, true, true);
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

}  // namespace falcon
