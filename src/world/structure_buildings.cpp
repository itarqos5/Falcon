#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <tuple>

// Every building this client draws in code, one function each. They are approximations of the game's own buildings (the game reads
// them out of template files inside its jar, which this client does not read), but the shape and the materials are the game's, and
// wherever a building has a rule the game states in data — where it stands, how deep, how big — that rule is followed.
//
// A build is handed a Placer whose `oy` is the level the building stands on (the ground, the floor of the sea, or a depth in the
// stone) and whose `ox`/`oz` are the middle of its footprint. It writes blocks by their offset from that middle; anything that falls
// outside the chunk being decorated is dropped by the Placer itself. The dice (`at.nextInt`, `at.chance`) are seeded from the seed and
// the place, never from the chunk, so the same building comes out the same in every chunk it reaches into.

namespace falcon {
namespace {

constexpr int kSeaLevel = 63;

Block named(const BlockRegistry& registry, const char* name) { return registry.parse(name).value_or(Block::Air); }

}


// A jungle pyramid (the game's is a temple of mossy cobblestone in tiers with a treasure room inside and a staircase up one side).
void Structures::junglePyramid(Placer& at) const {
    const Block mossy = named(registry_, "mossy_cobblestone");
    const Block cobble = named(registry_, "cobblestone");
    const Block chiseled = named(registry_, "chiseled_stone_bricks");
    const Block stair = named(registry_, "cobblestone_stairs");
    const Block chest = named(registry_, "chest");
    const Block vine = named(registry_, "vine");
    if (registry_.isAir(mossy) || registry_.isAir(cobble)) return;
    const int oy = at.oy;
    // Three tiers, 11 then 7 then 3 square, the lower two of mossy cobblestone and the top of chiseled stone.
    at.box(-5, oy, -5, 5, oy + 2, 5, mossy);
    at.box(-3, oy + 3, -3, 3, oy + 5, 3, mossy);
    at.box(-1, oy + 6, -1, 1, oy + 8, 1, registry_.isAir(chiseled) ? cobble : chiseled);
    for (int i = -5; i <= 5; ++i) {
        for (const auto& [x, z] : {std::pair{i, -5}, std::pair{i, 5}, std::pair{-5, i}, std::pair{5, i}}) {
            if (at.chance(0.18f)) at.put(x, oy + 2, z, cobble);  // (the moss worn off, or the stone cracked)
        }
    }
    // The staircase up the south side, and the treasure room under the middle with two chests.
    if (!registry_.isAir(stair)) {
        for (int i = 0; i < 3; ++i) {
            at.put(0, oy + 1 + i, 4 - i, registry_.parse("cobblestone_stairs[facing=south]").value_or(stair));
        }
    }
    at.hollow(-2, oy + 1, -2, 2, oy + 3, 2);
    if (!registry_.isAir(chest)) {
        at.put(-1, oy + 4, -1, chest);
        at.put(1, oy + 4, 1, chest);
        at.lootAt(-1, oy + 4, -1, "chests/jungle_temple");
        at.lootAt(1, oy + 4, 1, "chests/jungle_temple");
    }
    at.hollow(0, oy + 4, 0, 0, oy + 6, 0);  // (the shaft from the top down into it)
    if (!registry_.isAir(vine)) {
        const Block hanging = registry_.with(vine, "south", "true");
        for (int i = -4; i <= 4; i += 2) {
            at.put(i, oy + 2, -5, hanging);
            at.put(-5, oy + 2, i, hanging);
        }
    }
}
}  // namespace falcon
