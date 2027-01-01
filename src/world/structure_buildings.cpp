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

// The desert pyramid (the game's is 21 blocks square, three tiers of sandstone steps, a hidden room under it): a stepped block of
// sandstone on levelled ground, a treasure room at its foot with four chests, and a shaft from the top down into it.
void Structures::pyramid(Placer& at) const {
    const Block sandstone = registry_.parse("sandstone").value_or(Block::Air);
    const Block cut = registry_.parse("cut_sandstone").value_or(sandstone);
    const Block chiseled = registry_.parse("chiseled_sandstone").value_or(cut);
    const Block chest = registry_.parse("chest").value_or(Block::Air);
    if (registry_.isAir(sandstone)) return;
    // The ground under the footprint: the pyramid stands on the LOWEST of it and the terrain above is left alone. Levelling every
    // column to one height used to cut a hillside down to the base (a cliff around a flat plateau) and to raise a sandstone plinth
    // where the ground fell away. A site whose foot would be buried too deep in a slope is not built on at all.
    constexpr int kMaxRelief = 4;  // (blocks of ground variation the pyramid's foot may sink into)
    int oy = at.groundAt(0, 0), highest = oy;
    for (int z = -10; z <= 10; ++z) {
        for (int x = -10; x <= 10; ++x) {
            const int ground = at.groundAt(x, z);
            oy = std::min(oy, ground);
            highest = std::max(highest, ground);
        }
    }
    if (highest - oy > kMaxRelief) return;
    // Three tiers: 21 wide and three blocks tall, 15 wide, 9 wide, then a small cap.
    at.box(-10, oy, -10, 10, oy + 2, 10, sandstone);
    at.box(-7, oy + 3, -7, 7, oy + 5, 7, sandstone);
    at.box(-4, oy + 6, -4, 4, oy + 8, 4, cut);
    at.box(-2, oy + 9, -2, 2, oy + 10, 2, cut);
    at.box(-1, oy + 11, -1, 1, oy + 11, 1, chiseled);
    // The cut edges of each tier, so the steps read as steps.
    for (const int tier : {3, 6, 9}) {
        const int half = tier == 3 ? 7 : tier == 6 ? 4 : 2;
        for (int i = -half; i <= half; ++i) {
            at.put(i, oy + tier, -half, cut);
            at.put(i, oy + tier, half, cut);
            at.put(-half, oy + tier, i, cut);
            at.put(half, oy + tier, i, cut);
        }
    }
    // The treasure room: a 7 by 7 chamber in the foot of the pyramid, with a chest in each corner.
    at.hollow(-3, oy + 1, -3, 3, oy + 3, 3);
    at.box(-3, oy, -3, 3, oy, 3, sandstone);
    if (!registry_.isAir(chest)) {
        for (const auto& [x, z] : {std::pair{-2, -2}, std::pair{2, -2}, std::pair{-2, 2}, std::pair{2, 2}}) {
            at.put(x, oy + 1, z, chest);
            at.lootAt(x, oy + 1, z, "chests/desert_pyramid");
        }
    }
    // The shaft: three blocks square from the top of the pyramid down into the room, with its neck one block wide at the top.
    at.hollow(0, oy + 4, 0, 0, oy + 11, 0);
    at.hollow(-1, oy + 4, -1, 1, oy + 4, 1);
    at.box(0, oy + 12, 0, 0, oy + 12, 0, chiseled);  // (the cap, broken open by the shaft)
    at.clear(0, oy + 12, 0);
}

// A village, from the game's own pieces (worldgen/structure_jigsaw.hpp): the town-centre template that its structure file
// names, its houses, streets and terminators drawn from the game's template pools and joined through their jigsaw blocks,
// turned as the game turns them and processed as its processor lists say. The old hand-made village below stays as the
// fallback for a data set that has no templates at all (a bare install), so a village still appears there.
// The witch hut (a hut on legs over the water of a swamp): a floor of spruce on four posts, walls with a doorway, a roof of spruce
// stepping up to a point, and a cauldron and a crafting table inside. The game's is where a witch lives; here it is the hut alone.
void Structures::swampHut(Placer& at) const {
    const Block log = named(registry_, "spruce_log");
    const Block plank = named(registry_, "spruce_planks");
    const Block stair = named(registry_, "spruce_stairs");
    const Block cauldron = named(registry_, "cauldron");
    const Block table = named(registry_, "crafting_table");
    if (registry_.isAir(plank) || registry_.isAir(log)) return;
    const int floor = at.oy + 1;
    for (const auto& [x, z] : {std::pair{-3, -3}, std::pair{3, -3}, std::pair{-3, 3}, std::pair{3, 3}}) at.post(x, floor - 1, z, log);  // (the legs, down into the water)
    at.box(-3, floor, -3, 3, floor, 3, plank);
    at.hollow(-2, floor + 1, -2, 2, floor + 3, 2);
    for (int y = floor + 1; y <= floor + 2; ++y) {
        at.box(-3, y, -3, 3, y, 3, plank);
        at.hollow(-2, y, -2, 2, y, 2);
        at.box(-3, y, -3, -3, y, -3, log);
        at.box(3, y, 3, 3, y, 3, log);
        at.box(-3, y, 3, -3, y, 3, log);
        at.box(3, y, -3, 3, y, -3, log);
    }
    at.clear(0, floor + 1, 3);
    at.clear(0, floor + 2, 3);  // (the doorway)
    roofEdge(at, -4, -4, 4, 4, floor + 3, "spruce_stairs", plank);
    roofEdge(at, -2, -2, 2, 2, floor + 4, "spruce_stairs", plank);
    at.box(-1, floor + 5, -1, 1, floor + 5, 1, plank);
    at.box(0, floor + 6, 0, 0, floor + 6, 0, plank);
    if (!registry_.isAir(cauldron)) at.put(1, floor + 1, 1, cauldron);
    if (!registry_.isAir(table)) at.put(-1, floor + 1, -1, table);
    (void)stair;
}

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

// An ocean monument (the game's is a hall of prismarine fifty-eight blocks square with three tiers of wings and a room of gold in
// the middle): a prismarine keep with sea lanterns in its walls and a room of gold at its heart. Guardians are not in yet.
void Structures::monument(Placer& at) const {
    const Block prismarine = named(registry_, "prismarine");
    const Block bricks = named(registry_, "prismarine_bricks");
    const Block dark = named(registry_, "dark_prismarine");
    const Block lantern = named(registry_, "sea_lantern");
    const Block gold = named(registry_, "gold_block");
    if (registry_.isAir(bricks) || registry_.isAir(dark)) return;
    const int oy = at.oy;
    // Three tiers of walls, 25 then 21 then 17 square, the lower one of bricks and the others of prismarine, on a floor of dark
    // prismarine. The inside is left clear, with the room of gold at the bottom of it.
    at.box(-12, oy - 1, -12, 12, oy, 12, dark);
    at.box(-12, oy + 1, -12, 12, oy + 5, 12, bricks);
    at.hollow(-11, oy + 1, -11, 11, oy + 5, 11);
    at.box(-10, oy + 6, -10, 10, oy + 8, 10, prismarine);
    at.hollow(-9, oy + 6, -9, 9, oy + 8, 9);
    at.box(-8, oy + 9, -8, 8, oy + 10, 8, prismarine);
    at.hollow(-7, oy + 9, -7, 7, oy + 10, 7);
    at.box(-4, oy + 11, -4, 4, oy + 13, 4, prismarine);
    at.hollow(-3, oy + 11, -3, 3, oy + 13, 3);
    at.box(-2, oy + 14, -2, 2, oy + 15, 2, prismarine);
    at.box(-1, oy + 16, -1, 1, oy + 16, 1, bricks);
    // The wings on the four corners, each two blocks of dark prismarine and a lantern.
    for (const auto& [x, z] : {std::pair{-9, -9}, std::pair{9, -9}, std::pair{-9, 9}, std::pair{9, 9}}) {
        at.box(x - 1, oy + 1, z - 1, x + 1, oy + 6, z + 1, dark);
        at.hollow(x, oy + 1, z, x, oy + 5, z);
        if (!registry_.isAir(lantern)) at.put(x, oy + 6, z, lantern);
    }
    if (!registry_.isAir(lantern)) {
        for (int i = -11; i <= 11; i += 5) {
            at.put(i, oy + 4, -12, lantern);
            at.put(i, oy + 4, 12, lantern);
            at.put(-12, oy + 4, i, lantern);
            at.put(12, oy + 4, i, lantern);
        }
    }
    // The room of gold: a shell of prismarine with gold on every face of it, in the middle of the hall.
    at.box(-2, oy + 1, -2, 2, oy + 4, 2, prismarine);
    at.hollow(-1, oy + 2, -1, 1, oy + 3, 1);
    if (!registry_.isAir(gold)) {
        for (const auto& [x, y, z] : {std::tuple{-2, 2, 0}, std::tuple{2, 2, 0}, std::tuple{0, 2, -2}, std::tuple{0, 2, 2}, std::tuple{0, 3, 0}, std::tuple{-1, 2, -1}, std::tuple{1, 3, 1}}) {
            at.put(x, oy + y, z, gold);
        }
    }
}

// Buried treasure: a chest under the sand of a beach, which is what the game buries (it is found by following a treasure map; here
// it is simply under the sand, four blocks down, in the middle of a beach).
void Structures::buriedTreasure(Placer& at) const {
    const Block chest = named(registry_, "chest");
    const Block sand = named(registry_, "sand");
    if (registry_.isAir(chest)) return;
    const int oy = at.oy;
    at.put(0, oy - 3, 0, chest);
    at.lootAt(0, oy - 3, 0, "chests/buried_treasure");
    at.clear(0, oy - 2, 0);
    at.put(0, oy - 1, 0, sand);
    at.put(0, oy, 0, sand);
    at.put(0, oy + 1, 0, sand);
}

}  // namespace falcon
