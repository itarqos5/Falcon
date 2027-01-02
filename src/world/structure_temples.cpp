// The swamp hut, the desert pyramid and buried treasure: ports of SwampHutPiece, DesertPyramidPiece (with
// DesertPyramidStructure.afterPlace's suspicious sand) and BuriedTreasurePieces of 26.3, block for block. Their random
// facing comes from the structure's own seed as the game's does.

#include "structure_piece.hpp"

#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_place.hpp"  // positionSeed

#include <algorithm>
#include <array>
#include <set>
#include <tuple>
#include <vector>

namespace falcon {
namespace {

Facing startFacing(std::int64_t seed, int chunkX, int chunkZ) {
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed, chunkX, chunkZ);
    return static_cast<Facing>(random.nextInt(4));
}

}  // namespace

void Structures::swampHut(Placer& at) const {
    const int chunkX = at.ox >> 4, chunkZ = at.oz >> 4;
    GamePiece p{at, registry_};
    p.stand(chunkX * 16, 64, chunkZ * 16, startFacing(seed_, chunkX, chunkZ), 7, 7, 9);
    p.sitOnAverageGround(0);
    at.mobAt("witch", p.worldX(2, 5), p.worldY(2), p.worldZ(2, 5));  // SwampHutPiece.postProcess (the cat is Mobs::populateChunks')

    const Block planks = p.named("spruce_planks"), log = p.named("oak_log"), fence = p.named("oak_fence"), air = Block::Air;
    p.box(1, 1, 1, 5, 1, 7, planks);
    p.box(1, 4, 2, 5, 4, 7, planks);
    p.box(2, 1, 0, 4, 1, 0, planks);
    p.box(2, 2, 2, 3, 3, 2, planks);
    p.box(1, 2, 3, 1, 3, 6, planks);
    p.box(5, 2, 3, 5, 3, 6, planks);
    p.box(2, 2, 7, 4, 3, 7, planks);
    p.box(1, 0, 2, 1, 3, 2, log);
    p.box(5, 0, 2, 5, 3, 2, log);
    p.box(1, 0, 7, 1, 3, 7, log);
    p.box(5, 0, 7, 5, 3, 7, log);
    p.place(fence, 2, 3, 2);
    p.place(fence, 3, 3, 7);
    p.place(air, 1, 3, 4);
    p.place(air, 5, 3, 4);
    p.place(air, 5, 3, 5);
    p.place(p.named("potted_red_mushroom"), 1, 3, 5);
    p.place(p.named("crafting_table"), 3, 2, 6);
    p.place(p.named("cauldron"), 4, 2, 6);
    p.place(fence, 1, 2, 1);
    p.place(fence, 5, 2, 1);
    const Block north = p.named("spruce_stairs[facing=north]"), east = p.named("spruce_stairs[facing=east]");
    const Block west = p.named("spruce_stairs[facing=west]"), south = p.named("spruce_stairs[facing=south]");
    p.box(0, 4, 1, 6, 4, 1, north);
    p.box(0, 4, 2, 0, 4, 7, east);
    p.box(6, 4, 2, 6, 4, 7, west);
    p.box(0, 4, 8, 6, 4, 8, south);
    p.place(registry_.with(north, "shape", "outer_right"), 0, 4, 1);
    p.place(registry_.with(north, "shape", "outer_left"), 6, 4, 1);
    p.place(registry_.with(south, "shape", "outer_left"), 0, 4, 8);
    p.place(registry_.with(south, "shape", "outer_right"), 6, 4, 8);
    for (int z = 2; z <= 7; z += 5) {
        for (int x = 1; x <= 5; x += 4) p.columnDown(log, x, -1, z);
    }
}

void Structures::pyramid(Placer& at) const {
    constexpr int kWidth = 21, kDepth = 21;
    const int chunkX = at.ox >> 4, chunkZ = at.oz >> 4;
    const int west = chunkX * 16, north = chunkZ * 16;
    // SinglePieceStructure.findGenerationPoint: the four corners of the footprint stand no lower than the sea.
    const int lowestCorner = std::min({topOccupiedAt(west, north), topOccupiedAt(west + kWidth, north), topOccupiedAt(west, north + kDepth),
                                       topOccupiedAt(west + kWidth, north + kDepth)});
    if (lowestCorner - 1 < generator_.seaLevel() && !at.anyBiome) return;
    GamePiece p{at, registry_};
    p.stand(west, 64, north, startFacing(seed_, chunkX, chunkZ), kWidth, 15, kDepth);
    p.sitOnLowestGround(-at.nextInt(3));

    const Block stone = p.named("sandstone"), cut = p.named("cut_sandstone"), carved = p.named("chiseled_sandstone"), air = Block::Air;
    const Block orange = p.named("orange_terracotta"), blue = p.named("blue_terracotta"), sand = p.named("sand"), slab = p.named("sandstone_slab");
    p.box(0, -4, 0, kWidth - 1, 0, kDepth - 1, stone);
    for (int i = 1; i <= 9; ++i) {
        p.box(i, i, i, kWidth - 1 - i, i, kDepth - 1 - i, stone);
        p.box(i + 1, i, i + 1, kWidth - 2 - i, i, kDepth - 2 - i, air);
    }
    for (int x = 0; x < kWidth; ++x) {
        for (int z = 0; z < kDepth; ++z) p.columnDown(stone, x, -5, z);
    }
    const Block stairN = p.named("sandstone_stairs[facing=north]"), stairS = p.named("sandstone_stairs[facing=south]");
    const Block stairE = p.named("sandstone_stairs[facing=east]"), stairW = p.named("sandstone_stairs[facing=west]");
    p.box(0, 0, 0, 4, 9, 4, stone, air);
    p.box(1, 10, 1, 3, 10, 3, stone);
    p.place(stairN, 2, 10, 0);
    p.place(stairS, 2, 10, 4);
    p.place(stairE, 0, 10, 2);
    p.place(stairW, 4, 10, 2);
    p.box(kWidth - 5, 0, 0, kWidth - 1, 9, 4, stone, air);
    p.box(kWidth - 4, 10, 1, kWidth - 2, 10, 3, stone);
    p.place(stairN, kWidth - 3, 10, 0);
    p.place(stairS, kWidth - 3, 10, 4);
    p.place(stairE, kWidth - 5, 10, 2);
    p.place(stairW, kWidth - 1, 10, 2);
    p.box(8, 0, 0, 12, 4, 4, stone, air);
    p.box(9, 1, 0, 11, 3, 4, air);
    for (const auto& [x, y] : {std::pair{9, 1}, {9, 2}, {9, 3}, {10, 3}, {11, 3}, {11, 2}, {11, 1}}) p.place(cut, x, y, 1);
    p.box(4, 1, 1, 8, 3, 3, stone, air);
    p.box(4, 1, 2, 8, 2, 2, air);
    p.box(12, 1, 1, 16, 3, 3, stone, air);
    p.box(12, 1, 2, 16, 2, 2, air);
    p.box(5, 4, 5, kWidth - 6, 4, kDepth - 6, stone);
    p.box(9, 4, 9, 11, 4, 11, air);
    p.box(8, 1, 8, 8, 3, 8, cut);
    p.box(12, 1, 8, 12, 3, 8, cut);
    p.box(8, 1, 12, 8, 3, 12, cut);
    p.box(12, 1, 12, 12, 3, 12, cut);
    p.box(1, 1, 5, 4, 4, 11, stone);
    p.box(kWidth - 5, 1, 5, kWidth - 2, 4, 11, stone);
    p.box(6, 7, 9, 6, 7, 11, stone);
    p.box(kWidth - 7, 7, 9, kWidth - 7, 7, 11, stone);
    p.box(5, 5, 9, 5, 7, 11, cut);
    p.box(kWidth - 6, 5, 9, kWidth - 6, 7, 11, cut);
    p.place(air, 5, 5, 10);
    p.place(air, 5, 6, 10);
    p.place(air, 6, 6, 10);
    p.place(air, kWidth - 6, 5, 10);
    p.place(air, kWidth - 6, 6, 10);
    p.place(air, kWidth - 7, 6, 10);
    p.box(2, 4, 4, 2, 6, 4, air);
    p.box(kWidth - 3, 4, 4, kWidth - 3, 6, 4, air);
    p.place(stairN, 2, 4, 5);
    p.place(stairN, 2, 3, 4);
    p.place(stairN, kWidth - 3, 4, 5);
    p.place(stairN, kWidth - 3, 3, 4);
    p.box(1, 1, 3, 2, 2, 3, stone);
    p.box(kWidth - 3, 1, 3, kWidth - 2, 2, 3, stone);
    p.place(stone, 1, 1, 2);
    p.place(stone, kWidth - 2, 1, 2);
    p.place(slab, 1, 2, 2);
    p.place(slab, kWidth - 2, 2, 2);
    p.place(stairW, 2, 1, 2);
    p.place(stairE, kWidth - 3, 1, 2);
    p.box(4, 3, 5, 4, 3, 17, stone);
    p.box(kWidth - 5, 3, 5, kWidth - 5, 3, 17, stone);
    p.box(3, 1, 5, 4, 2, 16, air);
    p.box(kWidth - 6, 1, 5, kWidth - 5, 2, 16, air);
    for (int z = 5; z <= 17; z += 2) {
        p.place(cut, 4, 1, z);
        p.place(carved, 4, 2, z);
        p.place(cut, kWidth - 5, 1, z);
        p.place(carved, kWidth - 5, 2, z);
    }
    for (const auto& [x, z] : {std::pair{10, 7}, {10, 8}, {9, 9}, {11, 9}, {8, 10}, {12, 10}, {7, 10}, {13, 10}, {9, 11}, {11, 11}, {10, 12}, {10, 13}}) {
        p.place(orange, x, 0, z);
    }
    p.place(blue, 10, 0, 10);
    // The two outer walls' pattern, rows 2 to 8, three blocks a row: c cut, o orange, h chiseled.
    static constexpr const char* kPattern[7] = {"coc", "coc", "oho", "coc", "oho", "ooo", "ccc"};
    const auto of = [&](char code) { return code == 'o' ? orange : code == 'h' ? carved : cut; };
    for (int row = 0; row < 7; ++row) {
        for (int i = 0; i < 3; ++i) {
            for (int x = 0; x <= kWidth - 1; x += kWidth - 1) p.place(of(kPattern[row][i]), x, row + 2, i + 1);
            for (int x = 2; x <= kWidth - 3; x += kWidth - 3 - 2) p.place(of(kPattern[row][i]), x - 1 + i, row + 2, 0);
        }
    }
    p.box(8, 4, 0, 12, 6, 0, cut);
    p.place(air, 8, 6, 0);
    p.place(air, 12, 6, 0);
    p.place(orange, 9, 5, 0);
    p.place(carved, 10, 5, 0);
    p.place(orange, 11, 5, 0);
    p.box(8, -14, 8, 12, -11, 12, cut);
    p.box(8, -10, 8, 12, -10, 12, carved);
    p.box(8, -9, 8, 12, -9, 12, cut);
    p.box(8, -8, 8, 12, -1, 12, stone);
    p.box(9, -11, 9, 11, -1, 11, air);
    p.place(p.named("stone_pressure_plate"), 10, -11, 10);
    p.box(9, -13, 9, 11, -13, 11, p.named("tnt"), air);
    for (const auto& [dx, dz] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
        p.place(air, 10 + dx * 2, -11, 10 + dz * 2);
        p.place(air, 10 + dx * 2, -10, 10 + dz * 2);
        p.place(carved, 10 + dx * 3, -10, 10 + dz * 3);
        p.place(cut, 10 + dx * 3, -11, 10 + dz * 3);
    }
    static constexpr int kStep[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
    for (const auto& step : kStep) p.chest(10 + step[0] * 2, -11, 10 + step[1] * 2, "chests/desert_pyramid");

    // ---- the cellar: addCellarStairs and addCellarRoom, about (16, -4, 13) ----
    const int cx = 16, cy = -4, cz = 13;
    p.place(stairW, 13, -1, 17);
    p.place(stairW, 14, -2, 17);
    p.place(stairW, 15, -3, 17);
    const bool variant = at.chance(0.5f);
    for (int dx = -4; dx <= 0; ++dx) p.place(sand, cx + dx, cy + 4, cz + 4);
    p.place(sand, cx - 2, cy + 3, cz + 4);
    p.place(variant ? sand : stone, cx - 1, cy + 3, cz + 4);
    p.place(variant ? stone : sand, cx, cy + 3, cz + 4);
    p.place(sand, cx - 1, cy + 2, cz + 4);
    p.place(stone, cx, cy + 2, cz + 4);
    p.place(sand, cx, cy + 1, cz + 4);

    p.box(cx - 3, cy + 1, cz - 3, cx - 3, cy + 1, cz + 2, cut, true);
    p.box(cx + 3, cy + 1, cz - 3, cx + 3, cy + 1, cz + 2, cut, true);
    p.box(cx - 3, cy + 1, cz - 3, cx + 3, cy + 1, cz - 2, cut, true);
    p.box(cx - 3, cy + 1, cz + 3, cx + 3, cy + 1, cz + 3, cut, true);
    p.box(cx - 3, cy + 2, cz - 3, cx - 3, cy + 2, cz + 2, carved, true);
    p.box(cx + 3, cy + 2, cz - 3, cx + 3, cy + 2, cz + 2, carved, true);
    p.box(cx - 3, cy + 2, cz - 3, cx + 3, cy + 2, cz - 2, carved, true);
    p.box(cx - 3, cy + 2, cz + 3, cx + 3, cy + 2, cz + 3, carved, true);
    p.box(cx - 3, -1, cz - 3, cx - 3, -1, cz + 2, cut, true);
    p.box(cx + 3, -1, cz - 3, cx + 3, -1, cz + 2, cut, true);
    p.box(cx - 3, -1, cz - 3, cx + 3, -1, cz - 2, cut, true);
    p.box(cx - 3, -1, cz + 3, cx + 3, -1, cz + 3, cut, true);

    using Cell = std::tuple<int, int, int>;  // y, z, x: Vec3i.compareTo's order
    std::set<Cell> sands;
    const auto sandAt = [&](int x, int y, int z) { sands.insert({p.worldY(y), p.worldZ(x, z), p.worldX(x, z)}); };
    for (int y = cy + 1; y <= cy + 3; ++y) {
        for (int x = cx - 2; x <= cx + 2; ++x) {
            for (int z = cz - 2; z <= cz + 2; ++z) sandAt(x, y, z);
        }
    }
    // placeCollapsedRoof
    for (int x = cx - 2; x <= cx + 2; ++x) {
        for (int z = cz - 2; z <= cz + 2; ++z) p.place(at.chance(0.33f) ? stone : sand, x, cy + 4, z);
    }
    const auto positional = [this](int x, int y, int z) {
        worldgen::JavaRandom root(seed_);
        const std::int64_t factory = root.nextLong();
        return worldgen::JavaRandom(worldgen::positionSeed(x, y, z) ^ factory);
    };
    worldgen::JavaRandom roof = positional(p.worldX(cx - 2, cz - 2), p.worldY(cy + 4), p.worldZ(cx - 2, cz - 2));
    const int roofX = roof.nextIntBetweenInclusive(cx - 2, cx + 2), roofZ = roof.nextIntBetweenInclusive(cz - 2, cz + 2);

    p.place(blue, cx, cy, cz);
    for (const auto& [dx, dz] : {std::pair{1, -1}, {1, 1}, {-1, -1}, {-1, 1}, {2, 0}, {-2, 0}, {0, 2}, {0, -2}}) p.place(orange, cx + dx, cy, cz + dz);
    for (const auto& [dx, dz] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
        p.place(orange, cx + dx * 3, cy, cz + dz * 3);
        sandAt(cx + dx * 3, cy + 1, cz + dz * 3);
        sandAt(cx + dx * 3, cy + 2, cz + dz * 3);
    }
    p.place(cut, cx + 4, cy + 1, cz);
    p.place(carved, cx + 4, cy + 2, cz);
    p.place(cut, cx - 4, cy + 1, cz);
    p.place(carved, cx - 4, cy + 2, cz);
    p.place(cut, cx, cy + 1, cz - 4);
    p.place(carved, cx, -2, cz - 4);

    // DesertPyramidStructure.afterPlace: five to seven of the cellar's sands are suspicious, the rest plain.
    const Block suspicious = p.named("suspicious_sand");
    p.setWorld(p.worldX(roofX, roofZ), p.worldY(cy + 4), p.worldZ(roofX, roofZ), suspicious);
    at.lootAtWorld(p.worldX(roofX, roofZ), p.worldY(cy + 4), p.worldZ(roofX, roofZ), "archaeology/desert_pyramid");
    std::vector<Cell> order(sands.begin(), sands.end());
    worldgen::JavaRandom random = positional((p.minX + p.maxX + 1) / 2, p.minY + (p.maxY - p.minY + 1) / 2, (p.minZ + p.maxZ + 1) / 2);
    for (std::size_t i = order.size(); i > 1; --i) std::swap(order[i - 1], order[static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)))]);
    int left = std::min(static_cast<int>(order.size()), random.nextInt(3) + 5);
    for (const auto& [y, z, x] : order) {
        p.setWorld(x, y, z, left > 0 ? suspicious : sand);
        if (left > 0) at.lootAtWorld(x, y, z, "archaeology/desert_pyramid");
        --left;
    }
}

// The game's JungleTemplePiece: a scattered feature of 12 by 10 by 15, its walls cobblestone and mossy cobblestone
// mixed block by block (MossStoneSelector), with the two arrow traps, the lever-and-piston puzzle and both chests.
void Structures::junglePyramid(Placer& at) const {
    constexpr int kWidth = 12, kDepth = 15;
    const int chunkX = at.ox >> 4, chunkZ = at.oz >> 4;
    const int west = chunkX * 16, north = chunkZ * 16;
    // SinglePieceStructure.findGenerationPoint: the four corners of the footprint stand no lower than the sea.
    const int lowestCorner = std::min({topOccupiedAt(west, north), topOccupiedAt(west + kWidth, north), topOccupiedAt(west, north + kDepth),
                                       topOccupiedAt(west + kWidth, north + kDepth)});
    if (lowestCorner - 1 < generator_.seaLevel() && !at.anyBiome) return;
    GamePiece p{at, registry_};
    p.stand(west, 64, north, startFacing(seed_, chunkX, chunkZ), kWidth, 10, kDepth);
    p.sitOnAverageGround(0);

    const Block cobblestone = p.named("cobblestone");
    const Block cobblestone_stairs_facing_north = p.named("cobblestone_stairs[facing=north]");
    const Block cobblestone_stairs_facing_south = p.named("cobblestone_stairs[facing=south]");
    const Block cobblestone_stairs_facing_east = p.named("cobblestone_stairs[facing=east]");
    const Block cobblestone_stairs_facing_west = p.named("cobblestone_stairs[facing=west]");
    const Block tripwire_hook_facing_east_attached_true = p.named("tripwire_hook[facing=east,attached=true]");
    const Block tripwire_hook_facing_west_attached_true = p.named("tripwire_hook[facing=west,attached=true]");
    const Block tripwire_east_true_west_true_attached_true = p.named("tripwire[east=true,west=true,attached=true]");
    const Block redstone_wire_north_side_south_side = p.named("redstone_wire[north=side,south=side]");
    const Block redstone_wire_north_side_west_side = p.named("redstone_wire[north=side,west=side]");
    const Block redstone_wire_east_side_west_side = p.named("redstone_wire[east=side,west=side]");
    const Block mossy_cobblestone = p.named("mossy_cobblestone");
    const Block vine_south_true = p.named("vine[south=true]");
    const Block tripwire_hook_facing_north_attached_true = p.named("tripwire_hook[facing=north,attached=true]");
    const Block tripwire_hook_facing_south_attached_true = p.named("tripwire_hook[facing=south,attached=true]");
    const Block tripwire_north_true_south_true_attached_true = p.named("tripwire[north=true,south=true,attached=true]");
    const Block redstone_wire_west_side_south_side = p.named("redstone_wire[west=side,south=side]");
    const Block redstone_wire_north_side_south_up = p.named("redstone_wire[north=side,south=up]");
    const Block vine_east_true = p.named("vine[east=true]");
    const Block chiseled_stone_bricks = p.named("chiseled_stone_bricks");
    const Block lever_facing_north_face_wall = p.named("lever[facing=north,face=wall]");
    const Block redstone_wire_north_side_south_side_east_side_west_side = p.named("redstone_wire[north=side,south=side,east=side,west=side]");
    const Block sticky_piston_facing_up = p.named("sticky_piston[facing=up]");
    const Block sticky_piston_facing_west = p.named("sticky_piston[facing=west]");
    const Block repeater_facing_north = p.named("repeater[facing=north]");
    // StructurePiece.generateBox with the moss selector: four blocks in ten are plain cobblestone.
    const auto stones = [&](int x0, int y0, int z0, int x1, int y1, int z1) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) p.place(at.nextFloat() < 0.4f ? cobblestone : mossy_cobblestone, x, y, z);
            }
        }
    };
    // StructurePiece.createDispenser.
    const auto dispenser = [&](int x, int y, int z, const char* facing) {
        p.place(p.named(std::string("dispenser[facing=") + facing + "]"), x, y, z);
        at.lootAtWorld(p.worldX(x, z), p.worldY(y), p.worldZ(x, z), "chests/jungle_temple_dispenser");
    };

    stones(0, -4, 0, 11, 0, 14);
    stones(2, 1, 2, 9, 2, 2);
    stones(2, 1, 12, 9, 2, 12);
    stones(2, 1, 3, 2, 2, 11);
    stones(9, 1, 3, 9, 2, 11);
    stones(1, 3, 1, 10, 6, 1);
    stones(1, 3, 13, 10, 6, 13);
    stones(1, 3, 2, 1, 6, 12);
    stones(10, 3, 2, 10, 6, 12);
    stones(2, 3, 2, 9, 3, 12);
    stones(2, 6, 2, 9, 6, 12);
    stones(3, 7, 3, 8, 7, 11);
    stones(4, 8, 4, 7, 8, 10);
    p.box(3, 1, 3, 8, 2, 11, Block::Air);
    p.box(4, 3, 6, 7, 3, 9, Block::Air);
    p.box(2, 4, 2, 9, 5, 12, Block::Air);
    p.box(4, 6, 5, 7, 6, 9, Block::Air);
    p.box(5, 7, 6, 6, 7, 8, Block::Air);
    p.box(5, 1, 2, 6, 2, 2, Block::Air);
    p.box(5, 2, 12, 6, 2, 12, Block::Air);
    p.box(5, 5, 1, 6, 5, 1, Block::Air);
    p.box(5, 5, 13, 6, 5, 13, Block::Air);
    p.place(Block::Air, 1, 5, 5);
    p.place(Block::Air, 10, 5, 5);
    p.place(Block::Air, 1, 5, 9);
    p.place(Block::Air, 10, 5, 9);
    for (const int z : {0, 14}) {
        for (const int x : {2, 4, 7, 9}) stones(x, 4, z, x, 5, z);
    }
    stones(5, 6, 0, 6, 6, 0);
    for (const int x : {0, 11}) {
        for (int z = 2; z <= 12; z += 2) stones(x, 4, z, x, 5, z);
        stones(x, 6, 5, x, 6, 5);
        stones(x, 6, 9, x, 6, 9);
    }
    stones(2, 7, 2, 2, 9, 2);
    stones(9, 7, 2, 9, 9, 2);
    stones(2, 7, 12, 2, 9, 12);
    stones(9, 7, 12, 9, 9, 12);
    stones(4, 9, 4, 4, 9, 4);
    stones(7, 9, 4, 7, 9, 4);
    stones(4, 9, 10, 4, 9, 10);
    stones(7, 9, 10, 7, 9, 10);
    stones(5, 9, 7, 6, 9, 7);
    p.place(cobblestone_stairs_facing_north, 5, 9, 6);
    p.place(cobblestone_stairs_facing_north, 6, 9, 6);
    p.place(cobblestone_stairs_facing_south, 5, 9, 8);
    p.place(cobblestone_stairs_facing_south, 6, 9, 8);
    p.place(cobblestone_stairs_facing_north, 4, 0, 0);
    p.place(cobblestone_stairs_facing_north, 5, 0, 0);
    p.place(cobblestone_stairs_facing_north, 6, 0, 0);
    p.place(cobblestone_stairs_facing_north, 7, 0, 0);
    p.place(cobblestone_stairs_facing_north, 4, 1, 8);
    p.place(cobblestone_stairs_facing_north, 4, 2, 9);
    p.place(cobblestone_stairs_facing_north, 4, 3, 10);
    p.place(cobblestone_stairs_facing_north, 7, 1, 8);
    p.place(cobblestone_stairs_facing_north, 7, 2, 9);
    p.place(cobblestone_stairs_facing_north, 7, 3, 10);
    stones(4, 1, 9, 4, 1, 9);
    stones(7, 1, 9, 7, 1, 9);
    stones(4, 1, 10, 7, 2, 10);
    stones(5, 4, 5, 6, 4, 5);
    p.place(cobblestone_stairs_facing_east, 4, 4, 5);
    p.place(cobblestone_stairs_facing_west, 7, 4, 5);
    for (int i = 0; i < 4; ++i) {
        p.place(cobblestone_stairs_facing_south, 5, -i, 6 + i);
        p.place(cobblestone_stairs_facing_south, 6, -i, 6 + i);
        p.box(5, -i, 7 + i, 6, -i, 9 + i, Block::Air);
    }
    p.box(1, -3, 12, 10, -1, 13, Block::Air);
    p.box(1, -3, 1, 3, -1, 13, Block::Air);
    p.box(1, -3, 1, 9, -1, 5, Block::Air);
    for (int z = 1; z <= 13; z += 2) stones(1, -3, z, 1, -2, z);
    for (int z = 2; z <= 12; z += 2) stones(1, -1, z, 3, -1, z);
    stones(2, -2, 1, 5, -2, 1);
    stones(7, -2, 1, 9, -2, 1);
    stones(6, -3, 1, 6, -3, 1);
    stones(6, -1, 1, 6, -1, 1);
    p.place(tripwire_hook_facing_east_attached_true, 1, -3, 8);
    p.place(tripwire_hook_facing_west_attached_true, 4, -3, 8);
    p.place(tripwire_east_true_west_true_attached_true, 2, -3, 8);
    p.place(tripwire_east_true_west_true_attached_true, 3, -3, 8);
    p.place(redstone_wire_north_side_south_side, 5, -3, 7);
    p.place(redstone_wire_north_side_south_side, 5, -3, 6);
    p.place(redstone_wire_north_side_south_side, 5, -3, 5);
    p.place(redstone_wire_north_side_south_side, 5, -3, 4);
    p.place(redstone_wire_north_side_south_side, 5, -3, 3);
    p.place(redstone_wire_north_side_south_side, 5, -3, 2);
    p.place(redstone_wire_north_side_west_side, 5, -3, 1);
    p.place(redstone_wire_east_side_west_side, 4, -3, 1);
    p.place(mossy_cobblestone, 3, -3, 1);
    dispenser(3, -2, 1, "north");
    p.place(vine_south_true, 3, -2, 2);
    p.place(tripwire_hook_facing_north_attached_true, 7, -3, 1);
    p.place(tripwire_hook_facing_south_attached_true, 7, -3, 5);
    p.place(tripwire_north_true_south_true_attached_true, 7, -3, 2);
    p.place(tripwire_north_true_south_true_attached_true, 7, -3, 3);
    p.place(tripwire_north_true_south_true_attached_true, 7, -3, 4);
    p.place(redstone_wire_east_side_west_side, 8, -3, 6);
    p.place(redstone_wire_west_side_south_side, 9, -3, 6);
    p.place(redstone_wire_north_side_south_up, 9, -3, 5);
    p.place(mossy_cobblestone, 9, -3, 4);
    p.place(redstone_wire_north_side_south_side, 9, -2, 4);
    dispenser(9, -2, 3, "west");
    p.place(vine_east_true, 8, -1, 3);
    p.place(vine_east_true, 8, -2, 3);
    p.chest(8, -3, 3, "chests/jungle_temple");
    p.place(mossy_cobblestone, 9, -3, 2);
    p.place(mossy_cobblestone, 8, -3, 1);
    p.place(mossy_cobblestone, 4, -3, 5);
    p.place(mossy_cobblestone, 5, -2, 5);
    p.place(mossy_cobblestone, 5, -1, 5);
    p.place(mossy_cobblestone, 6, -3, 5);
    p.place(mossy_cobblestone, 7, -2, 5);
    p.place(mossy_cobblestone, 7, -1, 5);
    p.place(mossy_cobblestone, 8, -3, 5);
    stones(9, -1, 1, 9, -1, 5);
    p.box(8, -3, 8, 10, -1, 10, Block::Air);
    p.place(chiseled_stone_bricks, 8, -2, 11);
    p.place(chiseled_stone_bricks, 9, -2, 11);
    p.place(chiseled_stone_bricks, 10, -2, 11);
    p.place(lever_facing_north_face_wall, 8, -2, 12);
    p.place(lever_facing_north_face_wall, 9, -2, 12);
    p.place(lever_facing_north_face_wall, 10, -2, 12);
    stones(8, -3, 8, 8, -3, 10);
    stones(10, -3, 8, 10, -3, 10);
    p.place(mossy_cobblestone, 10, -2, 9);
    p.place(redstone_wire_north_side_south_side, 8, -2, 9);
    p.place(redstone_wire_north_side_south_side, 8, -2, 10);
    p.place(redstone_wire_north_side_south_side_east_side_west_side, 10, -1, 9);
    p.place(sticky_piston_facing_up, 9, -2, 8);
    p.place(sticky_piston_facing_west, 10, -2, 8);
    p.place(sticky_piston_facing_west, 10, -1, 8);
    p.place(repeater_facing_north, 10, -2, 10);
    p.chest(9, -3, 10, "chests/jungle_temple");
}

void Structures::buriedTreasure(Placer& at) const {
    GamePiece p{at, registry_};
    const int x = (at.ox >> 4) * 16 + 9, z = (at.oz >> 4) * 16 + 9;
    if (!p.inChunk(x, 0, z)) {
        // (the chest is one block in one chunk; the others have nothing of it)
        return;
    }
    const Block sandstone = p.named("sandstone");
    for (int y = oceanFloorAt(x, z); y > kMinY; --y) {
        const Block here = p.getWorld(x, y, z), below = p.getWorld(x, y - 1, z);
        const std::string& under = registry_.type(below).name;
        if (below != sandstone && under != "stone" && under != "andesite" && under != "granite" && under != "diorite") continue;
        const auto liquid = [&](Block block) {
            const std::string& name = registry_.type(block).name;
            return name == "water" || name == "lava";
        };
        const Block soft = !registry_.isAir(here) && !liquid(here) ? here : p.named("sand");
        static constexpr int kSides[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};  // Direction.values()
        for (const auto& side : kSides) {
            const int nx = x + side[0], ny = y + side[1], nz = z + side[2];
            const Block next = p.getWorld(nx, ny, nz);
            if (!registry_.isAir(next) && !liquid(next)) continue;
            const Block under2 = p.getWorld(nx, ny - 1, nz);
            p.setWorld(nx, ny, nz, (registry_.isAir(under2) || liquid(under2)) && side[1] != 1 ? below : soft);
        }
        p.chestAtWorld(x, y, z, "chests/buried_treasure");
        return;
    }
}

}  // namespace falcon
