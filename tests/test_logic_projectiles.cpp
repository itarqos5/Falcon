// The numbers of the player's own weapons and of the shield (world/projectile_rules.hpp): the bow's power curve and what its arrow leaves
// at, the damage it does, the crossbow's wind-up and the trident's throw and riptide, the arc a raised shield covers and what the block
// costs it, and the numbers a thrown pearl and a thrown snowball are. No world and no game data: every one of them is the game's own
// arithmetic, named after the class it comes from.

#include "test_logic.hpp"

#include "falcon/world/projectile_rules.hpp"

#include <cmath>

using namespace falcon::projectiles;

void testProjectileRules() {
    // BowItem.getPowerForTime: half the draw time gives 5/12 of the power, twenty ticks all of it, and no more than that however long the
    // string is held.
    LCHECK(bowPower(0) == 0.0f);
    LCHECK(std::abs(bowPower(10) - 1.25f / 3.0f) < 1.0e-6f);
    LCHECK(std::abs(bowPower(5) - 0.1875f) < 1.0e-6f);
    LCHECK(bowPower(20) == 1.0f);
    LCHECK(bowPower(40) == 1.0f);
    LCHECK(bowPower(-3) == 0.0f);  // (a clamped negative charge)
    // BowItem.releaseUsing: three blocks a tick at a full draw, and nothing at all under a tenth of one.
    LCHECK(bowArrowSpeed(1.0f) == 3.0);
    LCHECK(bowArrowSpeed(0.5f) == 1.5);
    LCHECK(bowArrowSpeed(0.0f) == 0.0);
    LCHECK(1.0f > kBowMinPower);  // (a full draw is always a shot)

    // AbstractArrow.onHitEntity: the base damage times the speed it still has, rounded up. A full-draw arrow of a plain bow is six points;
    // one of a power II bow (base 2 + 1) nine.
    LCHECK(arrowDamage(3.0, kArrowBaseDamage) == 6.0f);
    LCHECK(arrowDamage(3.15, kArrowBaseDamage) == 7.0f);  // (a crossbow's bolt: ceil(6.3))
    LCHECK(arrowDamage(3.0, kArrowBaseDamage + 1.0f) == 9.0f);
    LCHECK(arrowDamage(0.5, kArrowBaseDamage) == 1.0f);

    // CrossbowItem.getChargeDuration: 25 ticks (1.25 s), five less a level of quick charge, never under five.
    LCHECK(crossbowChargeTicks(0) == 25);
    LCHECK(crossbowChargeTicks(1) == 20);
    LCHECK(crossbowChargeTicks(2) == 15);
    LCHECK(crossbowChargeTicks(3) == 10);
    LCHECK(crossbowChargeTicks(4) == 5);
    LCHECK(crossbowChargeTicks(9) == kCrossbowMinChargeTicks);

    // TridentItem.releaseUsing: ten ticks of wind-up at least, and riptide's 1.5 blocks a tick, 0.75 more a level above the first.
    LCHECK(kTridentMinUseTicks == 10);
    LCHECK(riptideSpeed(0) == 1.5);
    LCHECK(riptideSpeed(1) == 1.5);
    LCHECK(riptideSpeed(2) == 2.25);
    LCHECK(riptideSpeed(3) == 3.0);

    // Player.isDamageSourceBlocked. The player stands at (0, 0) looking south (+z, yaw 0), which is the game's yaw 0.
    LCHECK(shieldCovers(0.0, 5.0, 0.0, 0.0, 0.0f));    // in front: blocked
    LCHECK(shieldCovers(1.0, 3.0, 0.0, 0.0, 0.0f));    // a little to the left, still in front: blocked
    LCHECK(!shieldCovers(0.0, -5.0, 0.0, 0.0, 0.0f));  // from behind: not blocked
    LCHECK(!shieldCovers(5.0, 0.0, 0.0, 0.0, 0.0f));   // square to the side (90 degrees): not blocked
    LCHECK(shieldCovers(-5.0, 0.0, 0.0, 0.0, 90.0f));  // looking west (-x), a blow from there is in front
    LCHECK(!shieldCovers(-5.0, 0.0, 0.0, 0.0, 270.0f));  // looking east, the same blow is behind
    LCHECK(!shieldCovers(0.0, 5.0, 0.0, 0.0, 0.0f, /*bypassesShield=*/true));  // (the void and starving are not blocked)
    LCHECK(!shieldCovers(0.0, 5.0, 0.0, 0.0, 0.0f, false, /*piercingArrow=*/true));  // (a piercing arrow goes through)
    LCHECK(shieldCovers(0.0, 5.0, 3.0, 3.0, 0.0f));    // measured from where the player stands, not from the origin

    // Player.hurtCurrentlyUsedShield: a blow of three or more wears the shield a point, and one more for each whole point of it.
    LCHECK(shieldWear(2.9f) == 0);
    LCHECK(shieldWear(3.0f) == 4);
    LCHECK(shieldWear(6.5f) == 7);
    LCHECK(shieldWear(12.0f) == 13);
    LCHECK(kShieldDisableTicks == 100);  // (an axe's five seconds)

    // ThrownEnderpearl and the throwables.
    LCHECK(kPearlDamage == 5.0f);
    LCHECK(kThrowableHurt == 3.0f);
    LCHECK(kSpreadPerInaccuracy == 0.0075);
    LCHECK(kCrossbowArrowSpeed == 3.15);
    LCHECK(kTridentSpeed == 2.5);
    LCHECK(kTridentBaseDamage == 8.0f);
    LCHECK(kMultishotAngle == 10.0f);
    LCHECK(kPlayerOwner < 0);  // (the id a shot of the player's own carries: no mob has a negative one)
}
