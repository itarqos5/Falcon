#include "test_logic.hpp"

#include "falcon/game/effect_rules.hpp"

#include <cmath>

// The numbers the status effects work with (game/effect_rules.hpp): the attack damage of strength, the dig speed of haste and mining fatigue, the extra hearts
// of health boost, the fall under slow falling and levitation, and the luck the loot tables roll with. No world and no graphics card: each one is the game's
// own attribute arithmetic or interval.
void testEffectRules() {
    using namespace falcon;

    // MobEffects.DAMAGE_BOOST: +3 ATTACK_DAMAGE a level, none when the effect is not running.
    LCHECK(effectAttackDamageBonus(-1) == 0.0f);
    LCHECK(effectAttackDamageBonus(0) == 3.0f);
    LCHECK(effectAttackDamageBonus(1) == 6.0f);
    LCHECK(effectAttackDamageBonus(2) == 9.0f);

    // Player.getDigSpeed: 1 + 0.2 a level of haste, then the mining fatigue table (0.3, 0.09, 0.0027, 8.1E-4).
    LCHECK(effectDigSpeedMultiplier(-1, -1) == 1.0f);
    LCHECK(std::abs(effectDigSpeedMultiplier(0, -1) - 1.2f) < 1.0e-6f);
    LCHECK(std::abs(effectDigSpeedMultiplier(2, -1) - 1.6f) < 1.0e-6f);
    LCHECK(std::abs(effectDigSpeedMultiplier(-1, 0) - 0.3f) < 1.0e-6f);
    LCHECK(std::abs(effectDigSpeedMultiplier(-1, 1) - 0.09f) < 1.0e-6f);
    LCHECK(std::abs(effectDigSpeedMultiplier(-1, 2) - 0.0027f) < 1.0e-6f);
    LCHECK(std::abs(effectDigSpeedMultiplier(-1, 3) - 8.1e-4f) < 1.0e-9f);
    LCHECK(std::abs(effectDigSpeedMultiplier(-1, 9) - 8.1e-4f) < 1.0e-9f);  // (past level IV the game's table stays at its lowest)
    LCHECK(std::abs(effectDigSpeedMultiplier(0, 0) - 1.2f * 0.3f) < 1.0e-6f);

    // MobEffects.HEALTH_BOOST: 20 + 4 a level, so level I is 24 (twelve hearts) and level II 28.
    LCHECK(effectMaxHealth(-1) == 20.0f);
    LCHECK(effectMaxHealth(0) == 24.0f);
    LCHECK(effectMaxHealth(1) == 28.0f);

    // LivingEntity.getEffectiveGravity: slow falling makes the fall 0.01 a tick, and a gravity that is already smaller stays.
    LCHECK(effectGravity(0.08, false) == 0.08);
    LCHECK(effectGravity(0.08, true) == 0.01);
    LCHECK(effectGravity(0.005, true) == 0.005);

    // LivingEntity.travel: levitation pulls the vertical speed a fifth of the way toward 0.05 * (level + 1) each tick.
    LCHECK(effectLevitationLift(-1) == 0.0);
    LCHECK(effectLevitationLift(0) == 0.05);
    LCHECK(effectLevitationLift(1) == 0.1);
    double vy = 0.0;
    vy += (effectLevitationLift(0) - vy) * 0.2;
    LCHECK(std::abs(vy - 0.01) < 1.0e-9);
    for (int i = 1; i < 80; ++i) vy += (effectLevitationLift(0) - vy) * 0.2;  // it keeps rising to the lift and stays there
    LCHECK(std::abs(vy - 0.05) < 1.0e-6);

    // MobEffects.LUCK and LootPoolEntryContainer.getWeight: 1 luck a level, and luck * quality on the entry's weight.
    LCHECK(effectLuck(-1) == 0.0f);
    LCHECK(effectLuck(0) == 1.0f);
    LCHECK(effectLuck(1) == 2.0f);
    LCHECK(lootEntryWeight(10, 0, 3.0f) == 10);   // quality 0: luck changes nothing
    LCHECK(lootEntryWeight(1, 5, 2.0f) == 11);    // 1 + 2 * 5
    LCHECK(lootEntryWeight(1, 5, 0.0f) == 1);
    LCHECK(lootEntryWeight(0, 1, 0.5f) == 0);     // (it floors: half a point of weight is no weight)
    LCHECK(lootEntryWeight(0, 4, 1.0f) == 4);     // (an entry of weight 0 with quality is only ever picked with luck)
}
