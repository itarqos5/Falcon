// The experience orbs (world/xp_orb.hpp): the game's value ladder and the split of a drop into orbs, the pull towards the player, the merge
// rule, and a drop of experience in a flat world that falls, settles, joins up and is taken by a player standing there.
#include "test_logic.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/xp_orb.hpp"

#include <array>
#include <cstdio>
#include <memory>
#include <vector>

using namespace falcon;

namespace {

// Chunks -1..1 of stone with the ground at y = -1 and air above (an orb settles on the cells at y = 0).
Level flatWorld(Block stone) {
    Level level;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(stone);  // y -64 to -1
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

// A player standing at the origin: their box (0.6 wide, 1.8 high) and the middle of their eyes.
XpOrbTarget playerAtOrigin() {
    XpOrbTarget target;
    target.present = true;
    target.reach = xpOrbReach({-0.3, 0.0, -0.3, 0.3, 1.8, 0.3});
    target.eyes = {0.0, 0.81, 0.0};
    return target;
}

}  // namespace

void testXpOrbs() {
    // ExperienceOrb.getExperienceValue: the largest rung of the ladder that is not above the amount.
    LCHECK(xpOrbValue(1) == 1);
    LCHECK(xpOrbValue(2) == 1);
    LCHECK(xpOrbValue(3) == 3);
    LCHECK(xpOrbValue(6) == 3);
    LCHECK(xpOrbValue(7) == 7);
    LCHECK(xpOrbValue(16) == 7);
    LCHECK(xpOrbValue(17) == 17);
    LCHECK(xpOrbValue(36) == 17);
    LCHECK(xpOrbValue(37) == 37);
    LCHECK(xpOrbValue(2476) == 1237);
    LCHECK(xpOrbValue(2477) == 2477);
    LCHECK(xpOrbValue(1000000) == 2477);
    LCHECK(xpOrbValue(0) == 1 && xpOrbValue(-5) == 1);  // (the bottom of the ladder: anything over nothing is one orb of one point)

    // ExperienceOrb.award's split: a kill of five points is three orbs, of 3, 1 and 1, and what the orbs are worth is always what was dropped.
    const std::vector<int> five = xpOrbSplit(5);
    LCHECK(five.size() == 3 && five[0] == 3 && five[1] == 1 && five[2] == 1);
    LCHECK(xpOrbSplit(0).empty() && xpOrbSplit(-4).empty());
    LCHECK(xpOrbSplit(1) == std::vector<int>{1});
    LCHECK(xpOrbSplit(2477) == std::vector<int>{2477});
    for (const int amount : {1, 2, 3, 4, 5, 7, 12, 40, 149, 1000, 5000}) {
        int sum = 0;
        const std::vector<int> values = xpOrbSplit(amount);
        for (const int value : values) {
            LCHECK(value == xpOrbValue(value));  // (each is a rung)
            LCHECK(value > 0);
            sum += value;
        }
        LCHECK(sum == amount);
        LCHECK(values.size() <= static_cast<std::size_t>(amount));  // (never more orbs than points)
    }
    // A big drop takes the largest rung again and again: 5000 is two orbs of 2477, then 37, 7, 1 and 1.
    LCHECK((xpOrbSplit(5000) == std::vector<int>{2477, 2477, 37, 7, 1, 1}));
    LCHECK(xpOrbSplit(3000) == std::vector<int>({2477, 307, 149, 37, 17, 7, 3, 3}));

    // ExperienceOrb.tick's pull: nothing beyond eight blocks, and towards the middle of the eyes otherwise, strongest at the player.
    const std::array<double, 3> eyes = {0.0, 1.0, 0.0};
    const std::array<double, 3> reach = xpOrbAttraction({8.0, 1.0, 0.0}, eyes);
    const std::array<double, 3> beyond = xpOrbAttraction({9.0, 1.0, 0.0}, eyes);
    const std::array<double, 3> same = xpOrbAttraction({0.0, 1.0, 0.0}, eyes);
    LCHECK(reach[0] == 0.0 && reach[1] == 0.0 && reach[2] == 0.0);
    LCHECK(beyond[0] == 0.0 && beyond[1] == 0.0 && beyond[2] == 0.0);
    LCHECK(same[0] == 0.0 && same[1] == 0.0 && same[2] == 0.0);
    const std::array<double, 3> half = xpOrbAttraction({0.5, 1.0, 0.0}, eyes);
    // e = 1 - 0.5 / 8 = 0.9375, so e * e * 0.1 = 0.0879 of a block a tick, back towards the player.
    LCHECK(half[0] < -0.087 && half[0] > -0.089 && half[1] == 0.0 && half[2] == 0.0);
    const std::array<double, 3> six = xpOrbAttraction({6.0, 1.0, 0.0}, eyes);
    LCHECK(six[0] > half[0] && six[0] < 0.0);  // (weaker the further away it is)
    const std::array<double, 3> below = xpOrbAttraction({0.0, -1.0, 0.0}, eyes);
    LCHECK(below[1] > 0.0);  // (pulled upwards towards the eyes)

    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);

    // A drop of five points: the ladder makes 3, 1 and 1 of it, and the second orb of one joins the first that was just put down (award's
    // tryMergeToExisting takes an orb that holds one), so the world gets two orbs: one of three, and one that stands for two.
    XpOrbs orbs;
    LCHECK(orbs.award(0, 0.5, 3.0, 0.5) == 0 && orbs.orbs().empty());
    LCHECK(orbs.award(5, 0.5, 3.0, 0.5) == 3);  // (three rungs were dealt with)
    LCHECK(orbs.orbs().size() == 2);
    {
        int countOfThree = 0, countOfOne = 0;
        for (const XpOrb& orb : orbs.orbs()) {
            if (orb.value == 3) countOfThree = orb.count;
            if (orb.value == 1) countOfOne = orb.count;
        }
        LCHECK(countOfThree == 1 && countOfOne == 2);
        int points = 0;
        for (const XpOrb& orb : orbs.orbs()) points += orb.points();
        LCHECK(points == 5);
    }
    // ExperienceOrb.tryMergeToExisting: three more points at the same place join the orb of three that is lying there, which holds one,
    // instead of a new orb being put down.
    LCHECK(orbs.award(3, 0.6, 3.0, 0.5) == 1);
    LCHECK(orbs.orbs().size() == 2);
    {
        int points = 0;
        for (const XpOrb& orb : orbs.orbs()) points += orb.points();
        LCHECK(points == 8);  // (five and three, as two orbs)
    }
    // Nothing pulls them and nothing takes them: they fall to the ground and lie there.
    XpOrbTarget nobody;
    for (int t = 0; t < 100; ++t) orbs.tick(level, nobody);
    LCHECK(!orbs.orbs().empty());
    {
        int points = 0;
        for (const XpOrb& orb : orbs.orbs()) {
            points += orb.points();
            LCHECK(orb.y <= 0.1 && orb.y >= -0.01);  // (settled on the stone of y = -1, whose top is y = 0; a small bounce may be in the air)
            LCHECK(orb.age == 100);
        }
        LCHECK(points == 8);  // (nothing was lost)
    }
    LCHECK(orbs.orbs().size() == 2);
    {
        int countOfThree = 0, countOfOne = 0;
        for (const XpOrb& orb : orbs.orbs()) {
            if (orb.value == 3) countOfThree = orb.count;
            if (orb.value == 1) countOfOne = orb.count;
        }
        LCHECK(countOfThree == 2 && countOfOne == 2);
    }
    // ExperienceOrb's merge as the orbs age: two of one value lying on each other become one that stands for both, and the older orb's age
    // is the one kept. Orbs of another value are left alone, as are orbs that are not yet a second old.
    {
        XpOrbs heap;
        heap.spawn(1, 0.5, 0.0, 0.5, 0.0, 0.0, 0.0);
        heap.spawn(1, 0.7, 0.0, 0.5, 0.0, 0.0, 0.0);
        heap.spawn(3, 0.5, 0.0, 0.5, 0.0, 0.0, 0.0);
        heap.tick(level, nobody);
        LCHECK(heap.orbs().size() == 3);  // (too young to join: kMergeAgeTicks)
        for (int t = 0; t < 80; ++t) heap.tick(level, nobody);
        LCHECK(heap.orbs().size() == 2);
        int ones = 0;
        for (const XpOrb& orb : heap.orbs()) {
            if (orb.value == 1) ones = orb.count;
        }
        LCHECK(ones == 2);
        int points = 0;
        for (const XpOrb& orb : heap.orbs()) points += orb.points();
        LCHECK(points == 5);
    }
    // The merge rule itself: orbs of one value within half a block either way, never one above the other or of another value.
    {
        XpOrb a, b;
        a.value = b.value = 7;
        a.x = 10.0; a.y = 0.0; a.z = 10.0;
        b.x = 10.2; b.y = 0.0; b.z = 10.0;
        LCHECK(XpOrbs::canMerge(a, b));
        b.value = 3;
        LCHECK(!XpOrbs::canMerge(a, b));  // (another value)
        b.value = 7;
        b.x = 12.0;
        LCHECK(!XpOrbs::canMerge(a, b));  // (too far)
        b.x = 10.0;
        b.y = 5.0;
        LCHECK(!XpOrbs::canMerge(a, b));  // (one above the other)
    }

    // A player standing where they lie: the orbs fly over and are taken, one every two ticks (Player.takeXpDelay).
    const XpOrbTarget player = playerAtOrigin();
    int collected = 0, points = 0;
    const auto collect = [&collected, &points](int given, const XpOrb&) {
        ++collected;
        points += given;
    };
    orbs.tick(level, player, nullptr, collect);
    LCHECK(collected == 1);
    LCHECK(orbs.takeXpDelay() == XpOrb::kPickupDelayTicks);
    LCHECK(orbs.orbs().size() == 1);  // (the second one waits)
    for (int t = 0; t < 40 && !orbs.orbs().empty(); ++t) orbs.tick(level, player, nullptr, collect);
    LCHECK(collected == 2);
    LCHECK(points == 8);
    LCHECK(orbs.orbs().empty());
    orbs.tick(level, player, nullptr, collect);
    orbs.tick(level, player, nullptr, collect);
    LCHECK(orbs.takeXpDelay() == 0);  // (once nothing has been taken for two ticks)

    // An orb thrown some way off falls and slides, and is pulled to the player from eight blocks away but not from further.
    XpOrbs far;
    far.spawn(1, 30.5, 3.0, 0.5, 0.0, 0.0, 0.0);
    for (int t = 0; t < 200; ++t) far.tick(level, player);
    LCHECK(far.orbs().size() == 1);  // (nothing came for it)
    LCHECK(far.orbs()[0].y <= 0.1 && far.orbs()[0].age == 200);
    XpOrbs near;
    near.spawn(1, 5.5, 0.0, 0.5, 0.0, 0.0, 0.0);
    int taken = 0;
    for (int t = 0; t < 200 && !near.orbs().empty(); ++t) near.tick(level, player, nullptr, [&taken](int, const XpOrb&) { ++taken; });
    LCHECK(taken == 1 && near.orbs().empty());

    // ExperienceOrb.LIFETIME: what lies there for five minutes is gone, and a save keeps what has not run out.
    {
        XpOrbs old;
        old.spawn(7, 30.5, 0.0, 0.5, 0.0, 0.0, 0.0);
        for (int t = 0; t < XpOrb::kLifetimeTicks; ++t) old.tick(level, nobody);
        LCHECK(old.orbs().empty());
        XpOrbs kept;
        kept.award(3, 0.5, 0.0, 0.5);
        kept.orbs()[0].age = 100;
        std::vector<XpOrb> moved = kept.orbs();
        XpOrbs restored;
        restored.setOrbs(moved);
        LCHECK(restored.orbs().size() == 1 && restored.orbs()[0].value == 3 && restored.orbs()[0].age == 100);
        // (a new orb after a load gets a number of its own above the ones the save brought back)
        restored.spawn(1, 0.5, 0.0, 0.5, 0.0, 0.0, 0.0);
        LCHECK(restored.orbs().size() == 2 && restored.orbs()[1].id > restored.orbs()[0].id);
    }
}
