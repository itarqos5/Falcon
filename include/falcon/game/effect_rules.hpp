#pragma once

#include <algorithm>
#include <cmath>

namespace falcon {

// The numbers behind the status effects that change what the player can do, kept out of GameSession so that they can be checked without a world
// (tests/test_logic_effects.cpp). Each takes the effect's amplifier -- 0 is level I -- and -1 for "that effect is not running", which is also what
// GameSession::effectAmplifier returns.
//
// The game puts most of them on the player's attributes as modifiers (LivingEntity.onEffectUpdated recomputes those), so they are additions and
// multiplications of the attribute, not of each other.

// MobEffects.DAMAGE_BOOST: ATTACK_DAMAGE +3 a level (the "effect.strength" AttributeModifier, Operation.ADD_VALUE).
inline float effectAttackDamageBonus(int amplifier) {
    return amplifier < 0 ? 0.0f : 3.0f * static_cast<float>(amplifier + 1);
}

// Player.getDigSpeed: haste multiplies the dig speed by 1 + 0.2 a level, then mining fatigue by the game's own table for its level (0.3, 0.09,
// 0.0027, then 8.1E-4). The two run at once only for a tamed wolf and a beacon, but the game multiplies them the same way.
inline float effectDigSpeedMultiplier(int haste, int fatigue) {
    float speed = 1.0f;
    if (haste >= 0) speed *= 1.0f + 0.2f * static_cast<float>(haste + 1);
    switch (fatigue) {
        case 0: speed *= 0.3f; break;
        case 1: speed *= 0.09f; break;
        case 2: speed *= 0.0027f; break;
        default:
            if (fatigue >= 3) speed *= 8.1e-4f;
            break;
    }
    return speed;
}

// MobEffects.HEALTH_BOOST: MAX_HEALTH +4 a level over the player's own 20 (the "effect.health_boost" AttributeModifier, ADD_VALUE).
inline float effectMaxHealth(int amplifier) {
    return 20.0f + (amplifier < 0 ? 0.0f : 4.0f * static_cast<float>(amplifier + 1));
}

// LivingEntity.getEffectiveGravity: while the body is falling under slow falling, gravity is at most a hundredth of the usual (0.01 instead of 0.08).
inline double effectGravity(double gravity, bool slowFalling) {
    return slowFalling ? std::min(gravity, 0.01) : gravity;
}

// LivingEntity.travel: levitation pulls the vertical speed toward this lift a tick, a fifth of the way each tick (0.05 a level; the level I lift is 0.05).
inline double effectLevitationLift(int amplifier) {
    return amplifier < 0 ? 0.0 : 0.05 * static_cast<double>(amplifier + 1);
}

// MobEffects.LUCK: the luck attribute is 1 a level (the "effect.luck" AttributeModifier, ADD_VALUE), and LootPoolEntryContainer.getWeight adds
// luck * the entry's quality to its weight. A running luck effect at level I is a luck of 1; no effect at all is 0.
inline float effectLuck(int amplifier) {
    return amplifier < 0 ? 0.0f : static_cast<float>(amplifier + 1);
}

// The weight one loot pool entry has for a roll: LootPoolEntryContainer.getWeight, which the game works out with the player's luck.
inline int lootEntryWeight(int weight, int quality, float luck) {
    return std::max(static_cast<int>(std::floor(static_cast<float>(weight) + luck * static_cast<float>(quality))), 0);
}

}  // namespace falcon
