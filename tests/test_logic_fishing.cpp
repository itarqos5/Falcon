#include "test_logic.hpp"

#include "falcon/world/fishing.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <vector>

// The fishing rod's bobber on its own (world/fishing.hpp): how long it waits for a bite (FishingHook.catchingFish and resetTimeUntilLured),
// what counts as open water (FishingHook.calculateOpenWater), and how the game's own timing reads when stepped a tick at a time. No
// world and no graphics card: the bobber is given a flat sheet of water four blocks deep, from the outside.

namespace {

// A world whose blocks 0 up to `depth` hold water, its top at `top` (a source's own height is a little under a whole block, so the game's
// bobber floats with its bottom inside the water's block), and nothing solid in it.
falcon::FishingLevel shallowWater(double top, int depth, bool open = true) {
    falcon::FishingLevel level;
    level.water = [top, depth](double, double y, double, double& surface) {
        const double block = std::floor(y);
        if (block < 0.0 || block >= static_cast<double>(depth)) return false;
        surface = top;
        return true;
    };
    level.blocked = [](double, double, double) { return false; };
    level.openWater = [open](int, int, int) { return open; };
    return level;
}

}  // namespace

void testFishingBobber() {
    using namespace falcon;
    std::mt19937 rng(1234);

    // Mth.nextInt(min, max): both ends are reachable, and nothing outside them ever comes out.
    int low = 1 << 30, high = -1;
    for (int i = 0; i < 4000; ++i) {
        const int wait = fishing::nextInt(rng, fishing::kMinLureTicks, fishing::kMaxLureTicks);
        low = std::min(low, wait);
        high = std::max(high, wait);
    }
    LCHECK(low == fishing::kMinLureTicks);
    LCHECK(high == fishing::kMaxLureTicks);

    // The bobber is cast into the air, falls, and the first tick it is in water starts the float: from then on it waits over it.
    FishingBobber bobber;
    bobber.x = 0.5;
    bobber.y = 8.5;
    bobber.z = 0.5;
    bobber.vx = 0.3;
    const FishingLevel water = shallowWater(3.875, 4);
    bool landed = false;
    for (int i = 0; i < 200 && !landed; ++i) {
        bobber.tick(water, rng);
        landed = bobber.floating();
    }
    LCHECK(landed);
    // It settles on the surface: the float pulls the bobber back up towards it (within a quarter of a block of the water's top).
    for (int i = 0; i < 100; ++i) bobber.tick(water, rng);
    LCHECK(std::abs(bobber.y - 4.0) < 0.75);  // (its middle, with its bottom on the water at 3.875)

    // The bite: 100 to 600 ticks of the lure, then 20 to 80 of a fish coming in, then a bite of 20 to 40 ticks. Nothing bites before the
    // lure's shortest wait, and a bite always comes within the longest path through the clock.
    for (int attempt = 0; attempt < 40; ++attempt) {
        FishingBobber hook;
        hook.state = FishingBobber::State::Floating;
        hook.y = 3.5;
        int ticks = 0, biteAt = -1, biteLength = 0, splashes = 0;
        while (ticks < 2000 && biteAt < 0) {
            const bool bit = hook.tick(water, rng);
            ++ticks;
            if (bit) {
                ++splashes;
                biteAt = ticks;
                biteLength = hook.biteTicks;
            }
        }
        LCHECK(biteAt >= fishing::kMinLureTicks + fishing::kMinApproachTicks);
        LCHECK(biteAt <= fishing::kMaxLureTicks + fishing::kMaxApproachTicks + 2);
        LCHECK(biteLength >= fishing::kMinBiteTicks && biteLength <= fishing::kMaxBiteTicks);
        LCHECK(hook.biting());
        // Left alone, the bite runs out: the bobber is not biting any more and waits again.
        for (int i = 0; i < fishing::kMaxBiteTicks + 2; ++i) hook.tick(water, rng);
        LCHECK(!hook.biting());
        bool again = false;
        int waited = 0;
        while (waited < 2000 && !again) again = hook.tick(water, rng), ++waited;
        LCHECK(again);  // (a fish comes again: the bobber was not used up)
    }

    // Open water: every block of the 5x5 area at four levels must be a source with nothing in it (FishingHook.calculateOpenWater).
    std::vector<std::array<int, 3>> seen;
    const auto cells = [&seen](int x, int y, int z) {
        seen.push_back({x, y, z});
        return falcon::fishing::WaterCell::OpenSource;
    };
    seen.clear();
    LCHECK(falcon::fishing::isOpenWater(10, 60, 20, cells));
    LCHECK(seen.size() == 5 * 5 * 4);  // (dx -2..2, dz -2..2, dy -1..2)
    int minX = 1 << 30, maxX = -(1 << 30), minY = 1 << 30, maxY = -(1 << 30), minZ = 1 << 30, maxZ = -(1 << 30);
    for (const auto& c : seen) {
        minX = std::min(minX, c[0]); maxX = std::max(maxX, c[0]);
        minY = std::min(minY, c[1]); maxY = std::max(maxY, c[1]);
        minZ = std::min(minZ, c[2]); maxZ = std::max(maxZ, c[2]);
    }
    LCHECK(minX == 8 && maxX == 12);
    LCHECK(minY == 59 && maxY == 62);
    LCHECK(minZ == 18 && maxZ == 22);
    // One cell that is merely water (a lily pad, a waterlogged slab, the shore) is enough to make it not open water.
    LCHECK(!falcon::fishing::isOpenWater(10, 60, 20, [](int x, int y, int z) {
        return x == 12 && y == 62 && z == 22 ? falcon::fishing::WaterCell::Water : falcon::fishing::WaterCell::OpenSource;
    }));
    LCHECK(!falcon::fishing::isOpenWater(10, 60, 20, [](int x, int y, int z) {
        return x == 8 && y == 59 && z == 18 ? falcon::fishing::WaterCell::Air : falcon::fishing::WaterCell::OpenSource;
    }));

    // The flag the loot table is rolled by: it is true while the bobber waits, and follows the level once a fish is coming in.
    {
        FishingBobber hook;
        hook.state = FishingBobber::State::Floating;
        hook.y = 3.5;
        const FishingLevel shore = shallowWater(3.875, 4, false);  // water the game does not call open
        bool bit = false;
        while (!bit) bit = hook.tick(shore, rng);
        // The approach and the bite were judged on this water, so what the catch is rolled by is not open water.
        LCHECK(!hook.openWater);
        LCHECK(hook.biting());
    }
}
