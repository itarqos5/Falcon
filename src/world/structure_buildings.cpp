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

}  // namespace



// A woodland mansion: a keep of dark oak twenty by sixteen and three floors tall, with a doorway at the front, windows, and rooms
// inside parted by walls of planks. The game's mansion is far bigger and made of many templates; this is the same wood and shape.
void Structures::mansion(Placer& at) const {
    const Block log = named(registry_, "dark_oak_log");
    const Block plank = named(registry_, "dark_oak_planks");
    const Block base = named(registry_, "cobblestone");
    const Block pane = named(registry_, "glass_pane");
    const Block cobweb = named(registry_, "cobweb");
    const Block chest = named(registry_, "chest");
    const Block lantern = named(registry_, "lantern");
    if (registry_.isAir(plank) || registry_.isAir(log)) return;
    constexpr int kx = 9, kz = 7, kFloor = 4;
    const int oy = at.oy;
    // The foundation, then the three floors (walls, windows and a parting wall to each).
    for (int z = -kz; z <= kz; ++z) {
        for (int x = -kx; x <= kx; ++x) at.post(x, oy - 1, z, base);
    }
    for (int floorIndex = 0; floorIndex < 3; ++floorIndex) {
        const int y0 = oy + floorIndex * (kFloor + 1);
        at.box(-kx, y0, -kz, kx, y0, kz, plank);
        at.hollow(-kx + 1, y0 + 1, -kz + 1, kx - 1, y0 + kFloor, kz - 1);
        for (int y = y0 + 1; y <= y0 + kFloor; ++y) {
            for (int i = -kx; i <= kx; ++i) {
                at.put(i, y, -kz, plank);
                at.put(i, y, kz, plank);
            }
            for (int i = -kz; i <= kz; ++i) {
                at.put(-kx, y, i, plank);
                at.put(kx, y, i, plank);
            }
            for (const auto& [x, z] : {std::pair{-kx, -kz}, std::pair{kx, -kz}, std::pair{-kx, kz}, std::pair{kx, kz}}) at.put(x, y, z, log);
        }
        for (int i = -2; i <= 2; i += 4) {
            at.put(i, y0 + 2, -kz, pane);
            at.put(i, y0 + 2, kz, pane);
            at.put(-kx, y0 + 2, i, pane);
            at.put(kx, y0 + 2, i, pane);
        }
        // A parting wall, with a way through it, and the webs and the lanterns of a place nobody has kept up.
        for (int z = -kz + 1; z <= kz - 1; ++z) {
            at.put(0, y0 + 1, z, plank);
            at.put(0, y0 + 2, z, plank);
        }
        at.clear(0, y0 + 1, 0);
        at.clear(0, y0 + 2, 0);
        if (!registry_.isAir(cobweb)) {
            for (int i = 0; i < 4; ++i) at.put(at.nextInt(2 * kx - 2) - kx + 1, y0 + kFloor, at.nextInt(2 * kz - 2) - kz + 1, cobweb);
        }
        if (!registry_.isAir(lantern)) at.put(kx - 1, y0 + kFloor, kz - 1, lantern);
    }
    // The doorway at the front (south), a chest in a back room, and the roof stepping in over the top floor.
    const int top = oy + 2 * (kFloor + 1) + kFloor;
    at.clear(0, oy + 1, kz);
    at.clear(1, oy + 1, kz);
    at.clear(0, oy + 2, kz);
    at.clear(1, oy + 2, kz);
    if (!registry_.isAir(chest)) {
        at.put(kx - 1, oy + 1, -kz + 1, chest);
        at.lootAt(kx - 1, oy + 1, -kz + 1, "chests/woodland_mansion");
    }
    for (int i = 0; i < 3; ++i) {
        const int x0 = -kx + i * 2, x1 = kx - i * 2, z0 = -kz + i * 2, z1 = kz - i * 2;
        if (x0 > x1 || z0 > z1) break;
        at.box(x0, top + 1 + i, z0, x1, top + 1 + i, z1, i == 2 ? log : plank);
    }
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
