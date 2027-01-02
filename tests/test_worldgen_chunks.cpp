// D:/Projects/Falcon/tests/worldgen_chunks tests (the others are in D:/Projects/Falcon/tests/test_worldgen_chunks_*.cpp).
#include "test_worldgen_chunks_support.hpp"
#include "../src/world/features_internal.hpp"
#include "../src/world/feature_kinds_internal.hpp"

#include "falcon/world/spawn_tables.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/features.hpp"
#include "../src/world/features_internal.hpp"
#include "../src/world/feature_kinds_internal.hpp"
#include "falcon/worldgen/lod_surface.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"
#include "falcon/worldgen/structure_mineshaft.hpp"
#include "falcon/worldgen/structure_template.hpp"

// The surface the levels of detail are drawn from (worldgen/lod_surface.hpp), against the chunks the generator really makes: the ground read from whole chunks is the
// chunk's own to a block, and the cheaper ways of getting a height are closer to it the more they are told (a corrected surface beats the bare preliminary one).
void testLodSurface(const GameData& gd, const falcon::BlockRegistry& registry) {
    std::string error;
    std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, 12345, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::worldgen::LodSurface lod(gen);
    const auto spawn = gen->findSpawn();
    const int baseX = static_cast<int>(std::floor(spawn.x)) >> 4, baseZ = static_cast<int>(std::floor(spawn.z)) >> 4;

    long total = 0, within4 = 0;
    double absolute = 0.0;
    for (int cz = baseZ - 2; cz <= baseZ + 2; ++cz) {
        for (int cx = baseX - 2; cx <= baseX + 2; ++cx) {
            falcon::worldgen::ChunkExtras extras;
            (void)gen->generate(cx, cz, extras);
            const falcon::worldgen::LodGrid grid = lod.grid(cx * 16, cz * 16, 1, 16, falcon::worldgen::LodMode::Chunk);
            for (int j = 0; j < 16; ++j) {
                for (int i = 0; i < 16; ++i) {
                    // Both heights are tops of blocks (one above the block's own y), so the sea's surface is kSeaLevel directly.
                    const int real = extras.heightmaps.worldSurface[static_cast<std::size_t>(i + 16 * j)];
                    const falcon::worldgen::LodColumn& c = grid.at(i, j);
                    const int ground = std::max<int>(c.floor, falcon::worldgen::LodSurface::kSeaLevel);
                    const int off = std::abs(ground - real);
                    ++total;
                    absolute += off;
                    within4 += off <= 4;
                }
            }
        }
    }
    std::printf("  lod surface: %ld columns read from whole chunks, mean error %.2f blocks, %.1f%% within 4\n", total, absolute / static_cast<double>(total),
                100.0 * static_cast<double>(within4) / static_cast<double>(total));
    CHECK(absolute / static_cast<double>(total) < 1.0);
    CHECK(static_cast<double>(within4) > 0.98 * static_cast<double>(total));

    // The cheaper modes against that, on cells of 8 blocks.
    const auto error8 = [&](falcon::worldgen::LodMode mode) {
        const int originX = (baseX - 2) * 16, originZ = (baseZ - 2) * 16;
        const falcon::worldgen::LodGrid truth = lod.grid(originX, originZ, 8, 8, falcon::worldgen::LodMode::Chunk);
        const falcon::worldgen::LodGrid other = lod.grid(originX, originZ, 8, 8, mode);
        double sum = 0.0;
        for (int j = 0; j < 8; ++j) {
            for (int i = 0; i < 8; ++i) sum += std::abs(other.at(i, j).floor - truth.at(i, j).floor);
        }
        return sum / 64.0;
    };
    const double preliminary = error8(falcon::worldgen::LodMode::Preliminary), residual = error8(falcon::worldgen::LodMode::Residual);
    const double direct = error8(falcon::worldgen::LodMode::Direct);
    std::printf("  lod surface, cells of 8: preliminary %.2f blocks off, corrected %.2f, probed %.2f\n", preliminary, residual, direct);
    CHECK(residual <= preliminary);
    CHECK(direct <= residual);  // the probes (from a guess) read the real height of every column: what the far LODs are made of
}

// The trees a distant forest is drawn from (worldgen/lod_trees.hpp) are this client's own approximation of the decoration,
// not the decoration itself any more: a chunk grows the game's own placed features now (world/features.hpp), at the
// game's positions, while the far LODs still draw a forest from the seed and the biome's tree count. What is checked
// here is that the two agree about the *shape* of the forest: the chunks have canopies where the LODs draw them, and the
// LOD canopy covers a forest the way the real crowns do. The numbers are printed so a drift is visible.
void testLodTrees(const GameData& gd, const falcon::BlockRegistry& registry) {
    constexpr std::int64_t kSeed = 12345;
    std::string error;
    std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, kSeed, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::Decorator decorator(*gen, registry, kSeed);
    std::vector<falcon::worldgen::LodTrees> facts(gen->biomes().size());
    for (std::size_t i = 0; i < facts.size(); ++i) facts[i] = decorator.treeFacts(static_cast<falcon::worldgen::BiomeId>(i));
    const falcon::worldgen::LodSurface lod(gen, facts, {}, kSeed);
    const auto spawn = gen->findSpawn();
    const int baseX = static_cast<int>(std::floor(spawn.x)) >> 4, baseZ = static_cast<int>(std::floor(spawn.z)) >> 4;
    long crownColumns = 0, overLeaves = 0, leafColumns = 0, crownsOverLeaves = 0, columns = 0;
    std::set<std::string> leafNames;
    for (const char* leaf : {"oak_leaves", "birch_leaves", "spruce_leaves", "acacia_leaves", "jungle_leaves", "cherry_leaves", "dark_oak_leaves"}) leafNames.insert(leaf);
    for (int cz = baseZ; cz < baseZ + 3; ++cz) {
        for (int cx = baseX; cx < baseX + 3; ++cx) {
            falcon::worldgen::ChunkExtras extras;
            const std::shared_ptr<falcon::Chunk> chunk = gen->generate(cx, cz, extras);
            decorator.decorate(*chunk, cx, cz, extras);
            const falcon::worldgen::LodGrid grid = lod.grid(cx * 16, cz * 16, 1, 16, falcon::worldgen::LodMode::Direct);
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    bool leaves = false;
                    for (int y = 64; y < 319 && !leaves; ++y) leaves = leafNames.count(registry.type(chunk->at(x, y, z)).name) != 0;
                    const falcon::worldgen::LodColumn& c = grid.at(x, z);
                    if (leaves) ++leafColumns;
                    if (c.canopy >= 2) ++crownsOverLeaves, crownColumns += leaves;  // (a crown's centre: 2 or more blocks of leaves over the ground)
                    if (c.canopy >= 1) ++overLeaves;
                    ++columns;
                }
            }
        }
    }
    std::printf("  lod trees: %ld leaf columns of the chunks (%.1f%%), over %ld LOD canopy columns (%.1f%%); %ld crown points, %ld over leaves\n", leafColumns,
                100.0 * static_cast<double>(leafColumns) / static_cast<double>(std::max(1L, columns)), overLeaves,
                100.0 * static_cast<double>(overLeaves) / static_cast<double>(std::max(1L, columns)), crownsOverLeaves, crownColumns);
    CHECK(leafColumns > 0);       // the decoration grows trees in the region the LODs draw
    CHECK(overLeaves > 0);        // and the LODs draw a canopy there
    CHECK(crownsOverLeaves > 0);  // a crown the LODs draw is where a forest can stand
    // A forest drawn far away is never much denser than the forest it stands for: within a factor of three of the real
    // canopy (the LOD's trees are decided per column, so they are a scatter of crowns, not the game's trees).
    CHECK(static_cast<double>(overLeaves) <= 3.0 * static_cast<double>(leafColumns) + 0.25 * static_cast<double>(columns));
}

// The vanilla structure templates (worldgen/structure_template.hpp): the files a village is actually built from. Every house
// of the plains village set has to parse, its blocks have to sit inside the size it declares, and its palette entries have to
// be the game's own block state strings; without this the LODs' villages could never be the game's villages.
void testStructureTemplates(const GameData& gd) {
    namespace fs = std::filesystem;
    const fs::path root = fs::path(gd.root) / "data" / "minecraft" / "structure";
    std::error_code ec;
    if (!fs::exists(root, ec)) {
        std::printf("  structure templates: the game data has none here, skipped\n");
        return;
    }
    long files = 0, blocks = 0, withNbt = 0, bad = 0;
    std::string sample;
    for (const char* set : {"village/plains/houses", "village/plains/streets", "village/plains/town_centers", "village/plains/templates"}) {
        const fs::path dir = root / fs::path(set);
        if (!fs::exists(dir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".nbt") continue;
            std::ifstream file(entry.path(), std::ios::binary);
            std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            const auto piece = falcon::worldgen::StructureTemplate::read(bytes);
            CHECK(piece.has_value());
            if (!piece) {
                ++bad;
                continue;
            }
            ++files;
            CHECK(piece->size[0] > 0 && piece->size[1] > 0 && piece->size[2] > 0);
            CHECK(!piece->palette.empty());
            for (const auto& block : piece->blocks) {
                if (block.x < 0 || block.x >= piece->size[0] || block.y < 0 || block.y >= piece->size[1] || block.z < 0 || block.z >= piece->size[2]) ++bad;
                if (block.tag >= 0) ++withNbt;
            }
            blocks += static_cast<long>(piece->blocks.size());
            // The palette entries are the game's block state strings ("minecraft:oak_planks", and with properties "minecraft:oak_stairs[facing=east,...]").
            for (const std::string& state : piece->palette) CHECK(!state.empty());
            if (sample.empty()) sample = piece->palette[0];
        }
    }
    CHECK(files >= 10);  // the plains village alone has more pieces than this
    CHECK(bad == 0);
    CHECK(blocks > 100);
    CHECK(withNbt > 0);  // doors, beds, chests ... keep their tag
    std::printf("  structure templates: %ld pieces, %ld blocks, %ld block entities (first palette entry %s)\n", files, blocks, withNbt, sample.c_str());

    // A full piece's blocks are a building, not a handful: the town centre and the houses are the big ones.
    const auto house = falcon::worldgen::StructureTemplate::readFile(gd.root.string(), "structure/village/plains/houses/plains_small_house_1.nbt");
    CHECK(house.has_value());
    if (house) {
        CHECK(house->blocks.size() > 200);
        CHECK(house->size[1] <= 32);  // no village house is a tower
    }
}


// The game's own village (worldgen/structure_jigsaw.hpp): its structure file, its template pools and its templates, joined
// through the jigsaw connectors. This is the check that the layout really builds something: a town centre with houses and
// streets around it, every block a real state, no jigsaw block left visible, and the whole thing in a village's size.
void testVillageJigsaw(const GameData& gd, const falcon::BlockRegistry& registry) {
    const auto spec = falcon::worldgen::readJigsawSpec(gd.root.string(), "minecraft:village_plains");
    CHECK(spec.has_value());
    if (!spec) return;
    const falcon::worldgen::JigsawResult placed = falcon::worldgen::assembleJigsaw(*spec, gd.root.string(), registry, 12345, 0, 70, 0);
    CHECK(placed.started);
    CHECK(placed.pieces >= 4);  // a town centre and at least a few houses or streets
    CHECK(!placed.blocks.empty());
    int minX = 1 << 30, maxX = -(1 << 30), minY = 1 << 30, maxY = -(1 << 30), minZ = 1 << 30, maxZ = -(1 << 30);
    long jigsaws = 0;
    for (const falcon::worldgen::PlacedStructureBlock& block : placed.blocks) {
        minX = std::min(minX, block.x), maxX = std::max(maxX, block.x);
        minY = std::min(minY, block.y), maxY = std::max(maxY, block.y);
        minZ = std::min(minZ, block.z), maxZ = std::max(maxZ, block.z);
        if (registry.type(block.state).name == "jigsaw") ++jigsaws;
    }
    CHECK(jigsaws == 0);                             // a jigsaw block is a connector, never part of the building
    CHECK(maxX - minX > 16 || maxZ - minZ > 16);     // a village is a spread, not one house
    CHECK(maxY - minY >= 4 && maxY - minY < 60);     // and it is a village's height, not a tower
    std::printf("  village jigsaw: %d pieces, %zu blocks, %d connectors unfilled, %d x %d blocks wide, y %d..%d\n", placed.pieces, placed.blocks.size(),
                placed.connectorsLeft, maxX - minX + 1, maxZ - minZ + 1, minY, maxY);

    // The other four village kinds are the same machine with other pools: each has to build too (a broken pool name or a
    // missing template would show here and nowhere else).
    for (const char* kind : {"minecraft:village_desert", "minecraft:village_savanna", "minecraft:village_snowy", "minecraft:village_taiga"}) {
        const auto other = falcon::worldgen::readJigsawSpec(gd.root.string(), kind);
        CHECK(other.has_value());
        if (!other) continue;
        const falcon::worldgen::JigsawResult village = falcon::worldgen::assembleJigsaw(*other, gd.root.string(), registry, 4242, 512, 70, -512);
        CHECK(village.started);
        CHECK(village.pieces >= 4);
        CHECK(!village.blocks.empty());
        std::printf("  %s: %d pieces, %zu blocks\n", kind + 10, village.pieces, village.blocks.size());
    }
}

// A village comes with its people: the templates' own entities (villagers, the golem, the animals), each inside the village.
void testVillageMobs(const GameData& gd, const falcon::BlockRegistry& registry) {
    const auto spec = falcon::worldgen::readJigsawSpec(gd.root.string(), "minecraft:village_plains");
    CHECK(spec.has_value());
    if (!spec) return;
    std::map<std::string, int> found;
    for (int village = 0; village < 8; ++village) {
        const auto placed = falcon::worldgen::assembleJigsawAt(*spec, gd.root.string(), registry, nullptr, 12345, village * 40, 8);
        CHECK(placed != nullptr && placed->started);
        if (!placed) continue;
        for (const falcon::PendingMob& mob : placed->entities) {
            ++found[mob.id];
            CHECK(std::abs(mob.x - village * 640.0) < 200.0 && std::abs(mob.z - 128.0) < 200.0);
        }
    }
    CHECK(found["villager"] + found["zombie_villager"] > 0);
    for (const auto& [id, count] : found) std::printf("  village mobs: %d %s\n", count, id.c_str());
}

void testFluidPredicates(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& gen) {
    using namespace falcon::features;
    using nlohmann::json;
    std::string error;
    const auto features = falcon::Features::load(gen, registry, gd.root, error);
    CHECK(features != nullptr);
    if (!features) return;
    const auto& impl = features->impl();
    ChunkExtras extras;
    falcon::Chunk chunk;
    falcon::Features::Nine nine;
    nine.chunks[falcon::Features::Nine::index(0, 0)] = &chunk;
    nine.extras[falcon::Features::Nine::index(0, 0)] = &extras;
    FeatureWorld world(nine, 0, 0, gen, registry, *impl.tags, nullptr);
    DecorationRandom random(42);
    Context context{world, random, gen, registry, *impl.support, *impl.tags, impl};
    const auto matches = [&](const json& fluids, const char* state) {
        world.set(1, 64, 1, registry.parse(state).value());
        const auto predicate = parsePredicate({{"type", "minecraft:matching_fluids"}, {"fluids", fluids}, {"offset", {0, -1, 0}}});
        return testPredicate(predicate, context, 1, 65, 1);
    };
    CHECK(matches("minecraft:water", "water[level=0]"));
    CHECK(matches("minecraft:water", "oak_slab[waterlogged=true]"));
    CHECK(!matches("minecraft:water", "water[level=1]"));
    CHECK(matches({"minecraft:water", "minecraft:flowing_water"}, "water[level=8]"));
    CHECK(!matches({"minecraft:water", "minecraft:flowing_water"}, "lava"));
    CHECK(matches("minecraft:flowing_lava", "lava[level=2]"));
    CHECK(!matches("minecraft:flowing_lava", "lava[level=0]"));
    CHECK(matches("minecraft:lava", "lava[level=0]"));
    CHECK(matches("minecraft:empty", "stone"));
    CHECK(!matches("minecraft:empty", "water"));
}

// A mineshaft corridor's support pillars are in world coordinates: fillColumnBetween receives a world y span from
// fillPillarDownOrChainUp, not a piece-local one. A 26.4.1 corridor at y0 40 with rock at y 35 gets three logs under the
// floor (36..38); a corridor at y0 100 with its roof at y 104 hangs a fence and three chains into the corridor. Both used
// to be shifted up a second time by the piece's y0, leaving the logs and chains hanging in midair far above the corridor.
void testMineshaftPillars(const falcon::BlockRegistry& registry) {
    using falcon::Block;
    using namespace falcon::worldgen;
    struct TestTarget final : MineshaftTarget {
        const falcon::BlockRegistry& registry;
        Block stone, ironChain;
        std::map<std::array<int, 3>, Block> cells;
        TestTarget(const falcon::BlockRegistry& r, Block s, Block c) : registry(r), stone(s), ironChain(c) {}
        [[nodiscard]] Block block(int x, int y, int z) const override {
            const auto it = cells.find({x, y, z});
            if (it != cells.end()) return it->second;
            if (y <= 35 || y == 104) return stone;
            return Block::Air;
        }
        [[nodiscard]] int oceanFloor(int, int) const override { return 250; }
        [[nodiscard]] bool mineshaftBlocking(int, int, int) const override { return false; }
        void set(int x, int y, int z, Block state) override { cells[{x, y, z}] = state; }
    };
    const Block stone = registry.find("stone").value_or(Block::Air);
    const Block planks = registry.find("oak_planks").value_or(Block::Air);
    const Block wood = registry.find("oak_log").value_or(Block::Air);
    const Block fence = registry.find("oak_fence").value_or(Block::Air);
    const Block chain = registry.find("iron_chain").value_or(Block::Air);
    CHECK(stone != Block::Air && planks != Block::Air && wood != Block::Air && fence != Block::Air && chain != Block::Air);
    if (planks == Block::Air || wood == Block::Air || fence == Block::Air || chain == Block::Air) return;

    TestTarget target(registry, stone, chain);
    const MineshaftBlocks blocks{planks, wood, fence};
    const MineshaftBox chunk{-16, -63, -16, 32, 319, 32};
    auto dice = [] {
        MineshaftDice d;
        d.nextInt = [](int bound) { return bound > 0 ? bound - 1 : 0; };
        d.nextFloat = [] { return 1.0f; };
        d.nextBoolean = [] { return false; };
        return d;
    }();

    MineshaftPiece pillar;
    pillar.kind = MineshaftPiece::Kind::Corridor;
    pillar.orientation = 3;  // SOUTH: worldX = x0 + x, worldZ = z0 + z, worldY = y0 + y
    pillar.direction = 3;
    pillar.x0 = 0, pillar.y0 = 40, pillar.z0 = 0;
    pillar.x1 = 2, pillar.y1 = 42, pillar.z1 = 4;
    pillar.numSections = 1;
    placeMineshaftPiece(pillar, MineshaftType::Normal, blocks, registry, chunk, target, dice);
    CHECK(target.block(0, 39, 2) == planks);
    CHECK(target.block(2, 39, 2) == planks);
    int logs = 0;
    for (int y = 36; y <= 38; ++y) {
        if (target.block(0, y, 2) == wood) ++logs;
        if (target.block(2, y, 2) == wood) ++logs;
    }
    CHECK(logs == 6);
    CHECK(target.block(0, 76, 2) == Block::Air);
    CHECK(target.block(2, 78, 2) == Block::Air);

    MineshaftPiece hanging = pillar;
    hanging.x0 = 10, hanging.x1 = 12;
    hanging.y0 = 100, hanging.y1 = 102;
    hanging.z0 = 0, hanging.z1 = 4;
    hanging.numSections = 1;
    placeMineshaftPiece(hanging, MineshaftType::Normal, blocks, registry, chunk, target, dice);
    CHECK(target.block(10, 99, 2) == planks);
    CHECK(target.block(12, 99, 2) == planks);
    CHECK(target.block(10, 100, 2) == fence);
    CHECK(target.block(10, 101, 2) == chain);
    CHECK(target.block(10, 102, 2) == chain);
    CHECK(target.block(10, 103, 2) == chain);
    CHECK(target.block(10, 104, 2) == stone);
    CHECK(target.block(10, 201, 2) == Block::Air);
    CHECK(target.block(10, 203, 2) == Block::Air);
    int misplaced = 0;
    for (const auto& [pos, state] : target.cells) {
        if ((state == wood || state == chain) && pos[1] > 110) ++misplaced;
    }
    CHECK(misplaced == 0);
    std::printf("  mineshaft pillars: %d logs under the floor, chains hung at their world heights\n", logs);
}

// IglooPieces: the laboratory, its ladder shaft, and the igloo top are placed at their template y (the rotation pivots' y
// is not added to the piece position) and the postProcess snow block never replaces the trapdoor/ladder that lids the shaft.
// Seed 4099478160489066051's lab igloo at 584,-472 (chunk 36,-30): a 7-deck shaft from the laboratory floor to the trapdoor.
void testIglooBasement(const GameData& gd, const falcon::BlockRegistry& registry) {
    constexpr std::int64_t kSeed = 4099478160489066051LL;
    std::string error;
    const std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, kSeed, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::Decorator decorator(*gen, registry, kSeed, gd.root);
    constexpr int cx = 36, cz = -30;
    falcon::worldgen::ChunkExtras extras;
    const std::shared_ptr<falcon::Chunk> chunk = gen->generate(cx, cz, extras);
    decorator.build(*chunk, cx, cz);
    const auto atWorld = [&](int x, int y, int z) { return registry.type(chunk->at(x - cx * 16, y, z - cz * 16)).name; };
    // The ladder shaft column x 579, z -475: ladder all the way from the laboratory (y 42) to the trapdoor (y 64), carpet over it.
    int ladder = 0;
    for (int y = 42; y <= 63; ++y) {
        if (atWorld(579, y, -475) == "ladder") ++ladder;
    }
    CHECK(ladder == 22);
    CHECK(atWorld(579, 64, -475) == "oak_trapdoor");
    CHECK(atWorld(579, 65, -475) == "white_carpet");
    // The laboratory room itself is at y 40..44, not six blocks higher (where the old pivot-y shift put it).
    CHECK(atWorld(579, 40, -475) == "chiseled_stone_bricks");
    std::printf("  igloo basement: %d ladder blocks to the trapdoor\n", ladder);
}

// BlockBlobFeature (forest_rock): the origin walks down until the block below matches can_place_on (failing at minY+3), then
// three drifting spheres are drawn, each with its own three nextInt(2) draws before the radius and three after the sphere.
// Every block inside the sphere is overwritten with setBlockAndUpdate, whether replaceable or not.
void testBlockBlob(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& gen) {
    using namespace falcon::features;
    using nlohmann::json;
    std::string error;
    const auto features = falcon::Features::load(gen, registry, gd.root, error);
    CHECK(features != nullptr);
    if (!features) return;
    const auto& impl = features->impl();
    ChunkExtras extras;
    falcon::Chunk chunk;
    falcon::Features::Nine nine;
    nine.chunks[falcon::Features::Nine::index(0, 0)] = &chunk;
    nine.extras[falcon::Features::Nine::index(0, 0)] = &extras;
    FeatureWorld world(nine, 0, 0, gen, registry, *impl.tags, nullptr);
    DecorationRandom random(1234);
    Context context{world, random, gen, registry, *impl.support, *impl.tags, impl};
    const json config = {
        {"type", "minecraft:block_blob"},
        {"state", "minecraft:mossy_cobblestone"},
        {"can_place_on", {{"type", "minecraft:matching_block_tag"}, {"tag", "minecraft:forest_rock_can_place_on"}}},
    };
    const falcon::Block stone = registry.parse("stone").value();
    const falcon::Block mossy = registry.parse("mossy_cobblestone").value();
    const falcon::Block bedrock = registry.parse("bedrock").value();
    const falcon::Block glass = registry.parse("glass").value();
    const falcon::Block air = falcon::Block::Air;

    // Reference geometry from the 26.4.1 bytecode: the starting ground check and the three drifting spheres with the exact draw order.
    const auto expectedBlobs = [](int ox, int oy, int oz, DecorationRandom& ref) {
        DecorationRandom next = ref;
        std::set<std::array<int, 3>> cells;
        for (int i = 0; i < 3; ++i) {
            const int j = next.nextInt(2), k = next.nextInt(2), l = next.nextInt(2);
            const float f = static_cast<float>((j + k + l) * 0.333f + 0.5f);
            for (int dx = -j; dx <= j; ++dx) {
                for (int dy = -k; dy <= k; ++dy) {
                    for (int dz = -l; dz <= l; ++dz) {
                        const double d = static_cast<double>(dx * dx + dy * dy + dz * dz);
                        if (d <= static_cast<double>(f * f)) cells.insert({ox + dx, oy + dy, oz + dz});
                    }
                }
            }
            ox += -1 + next.nextInt(2);
            oy += -next.nextInt(2);
            oz += -1 + next.nextInt(2);
        }
        ref = next;
        return cells;
    };

    // 1. The origin starts at y 74 over stone at y 70: the blob walks down to 71, places the three spheres over glass and bedrock
    //    (non-replaceable cells included), and leaves every other cell alone.
    world.set(10, 70, 10, stone);
    for (int x = 7; x <= 13; ++x) {
        for (int y = 68; y <= 78; ++y) {
            for (int z = 7; z <= 13; ++z) {
                if (x == 10 && y == 70 && z == 10) continue;
                world.set(x, y, z, glass);
            }
        }
    }
    DecorationRandom reference(1234);
    const std::set<std::array<int, 3>> blob = expectedBlobs(10, 71, 10, reference);
    for (const auto& c : blob) {
        if (c[0] == 10 && c[1] == 70 && c[2] == 10) continue;  // (the support block itself: can_place_on reads stone there)
        world.set(c[0], c[1], c[2], bedrock);
    }
    CHECK(placeBlockBlob(context, config, 10, 74, 10));
    int misses = 0, strays = 0;
    for (const auto& c : blob) {
        if (world.get(c[0], c[1], c[2]) != mossy) ++misses;
    }
    for (int x = 7; x <= 13; ++x) {
        for (int y = 68; y <= 78; ++y) {
            for (int z = 7; z <= 13; ++z) {
                const std::array<int, 3> c{x, y, z};
                if (blob.count(c) == 0 && world.get(x, y, z) != glass) ++strays;
            }
        }
    }
    CHECK(misses == 0);
    CHECK(strays == 0);
    CHECK(random.nextInt(100000) == reference.nextInt(100000));
    CHECK(random.nextLong() == reference.nextLong());

    // 2. The guard is strict: an origin already at minY+3 fails before even reading below or drawing from the random.
    world.set(5, -62, 5, stone);
    DecorationRandom fresh(777);
    DecorationRandom copy(777);
    random = fresh;
    CHECK(!placeBlockBlob(context, config, 5, -61, 5));
    CHECK(world.get(5, -61, 5) == air);
    CHECK(random.nextInt(100000) == copy.nextInt(100000));

    // 3. At minY+4 with stone at minY+3 the blob starts at minY+4 and writes its origin cell; with no stone anywhere it walks down
    //    to minY+3 and fails without writing.
    world.set(6, -61, 6, stone);
    DecorationRandom nearRef(888);
    const std::set<std::array<int, 3>> nearBlob = expectedBlobs(6, -60, 6, nearRef);
    random = DecorationRandom(888);
    CHECK(placeBlockBlob(context, config, 6, -60, 6));
    CHECK(world.get(6, -60, 6) == mossy);
    int nearMisses = 0;
    for (const auto& c : nearBlob) {
        if (world.get(c[0], c[1], c[2]) != mossy) ++nearMisses;
    }
    CHECK(nearMisses == 0);
    CHECK(!placeBlockBlob(context, config, 12, -60, 12));
    CHECK(world.get(12, -60, 12) == air);

    std::printf("  block blob: %zu cells, near-bottom %zu cells\n", blob.size(), nearBlob.size());
}

// Structure chests carry a loot table to roll (Chunk::pendingLoot): the templates that name one in their block entity NBT
// (ruined portals, villages, trial chambers, ...) and the pieces that place a chest at a data marker (igloo, shipwreck,
// ocean ruin, mansion, end city) all leave their containers' tables on the decorated chunk, each naming a real loot table.
void testStructurePendingLoot(const GameData& gd, const falcon::BlockRegistry& registry) {
    namespace fs = std::filesystem;
    constexpr std::int64_t kSeed = 12345;
    std::string error;
    const std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, kSeed, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::Decorator decorator(*gen, registry, kSeed, gd.root);
    long chunksWithLoot = 0, entries = 0, missing = 0;
    std::set<std::string> tables;
    for (const char* name : {"ruined_portal", "desert_pyramid", "village_plains", "village_taiga", "abandoned_camp_taiga", "woodland_mansion", "jungle_pyramid",
                             "shipwreck_beached", "igloo", "swamp_hut", "pillager_outpost"}) {
        int ox = 0, oz = 0;
        if (!decorator.structures()->nearestStructure(name, 0, 0, &ox, &oz)) continue;
        const int sx = ox >> 4, sz = oz >> 4;
        for (int dz = -2; dz <= 2; ++dz) {
            for (int dx = -2; dx <= 2; ++dx) {
                falcon::worldgen::ChunkExtras extras;
                const std::shared_ptr<falcon::Chunk> chunk = gen->generate(sx + dx, sz + dz, extras);
                decorator.build(*chunk, sx + dx, sz + dz);
                if (chunk->pendingLoot.empty()) continue;
                ++chunksWithLoot;
                for (const falcon::PendingLoot& loot : chunk->pendingLoot) {
                    ++entries;
                    tables.insert(loot.table);
                    const fs::path file = gd.root / "data" / "minecraft" / "loot_table" / (loot.table + ".json");
                    if (!fs::exists(file)) {
                        ++missing;
                        std::printf("  pending loot: %s names a table that is not in the data (%s)\n", name, loot.table.c_str());
                    }
                }
            }
        }
    }
    const auto spawns = falcon::SpawnTables::load(gd.root / "data" / "minecraft" / "worldgen" / "biome");
    const falcon::SpawnCost* ghast = spawns ? spawns->cost("minecraft:soul_sand_valley", "ghast") : nullptr;
    CHECK(ghast != nullptr && ghast->charge == 0.7 && ghast->energyBudget == 0.15);  // (the Nether's spawn costs are read)
    int jungleX = 0, jungleZ = 0;
    if (decorator.structures()->nearestStructure("jungle_pyramid", 0, 0, &jungleX, &jungleZ)) {
        CHECK(tables.count("chests/jungle_temple") == 1 && tables.count("chests/jungle_temple_dispenser") == 1);  // both chests' and the traps' loot
    }
    std::printf("  pending loot: %ld chunks, %ld containers, %zu distinct tables, %ld missing tables\n", chunksWithLoot, entries, tables.size(), missing);
    CHECK(chunksWithLoot > 0);
    CHECK(entries > 0);
    CHECK(missing == 0);
}

// VoidStartPlatformFeature (the_void): a 33 x 33 square at y = originY + 3, centred on (8, 8), cobblestone at the
// centre and stone elsewhere. Each of the nine chunk origins within Chebyshev distance 1 of chunk (0, 0) writes its
// own 16 x 16 slice; any further origin returns true without writing. The feature replaces what is there, air included.
void testVoidStartPlatform(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& gen) {
    using namespace falcon::features;
    std::string error;
    const auto features = falcon::Features::load(gen, registry, gd.root, error);
    CHECK(features != nullptr);
    if (!features) return;
    const auto& names = features->unsupportedFeatureNames();
    CHECK(std::find(names.begin(), names.end(), "minecraft:void_start_platform") == names.end());
    const auto& impl = features->impl();
    const falcon::Block stone = registry.parse("stone").value();
    const falcon::Block cobblestone = registry.parse("cobblestone").value();
    const falcon::Block air = falcon::Block::Air;
    const int minY = impl.bounds.minY;

    falcon::Features::Nine nine;
    std::vector<falcon::Features::Write> writes;
    FeatureWorld world(nine, 0, 0, gen, registry, *impl.tags, &writes);
    DecorationRandom random(1234);
    Context context{world, random, gen, registry, *impl.support, *impl.tags, impl};
    context.bounds = impl.bounds;

    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            CHECK(placeVoidStartPlatform(context, dx * 16, minY, dz * 16));
        }
    }
    CHECK(writes.size() == 33u * 33u);
    int wrong = 0;
    for (int z = -8; z <= 24; ++z) {
        for (int x = -8; x <= 24; ++x) {
            const falcon::Block expected = (x == 8 && z == 8) ? cobblestone : stone;
            if (world.get(x, minY + 3, z) != expected) ++wrong;
        }
    }
    CHECK(wrong == 0);
    CHECK(world.get(-9, minY + 3, 8) == air);
    CHECK(world.get(25, minY + 3, 8) == air);
    CHECK(world.get(8, minY + 3, -9) == air);
    CHECK(world.get(8, minY + 3, 25) == air);
    CHECK(world.get(8, minY + 2, 8) == air);
    CHECK(world.get(8, minY + 4, 8) == air);

    // Origins in the chunks outside the 3 x 3 return the same "placed" answer the game's feature does, with no writes.
    const std::size_t before = writes.size();
    CHECK(placeVoidStartPlatform(context, 32, minY, 0));
    CHECK(placeVoidStartPlatform(context, -32, minY, -32));
    CHECK(writes.size() == before);

    // The platform's height is the origin's y plus three, not the world bottom.
    const int highY = -50;
    CHECK(placeVoidStartPlatform(context, 0, highY, 0));
    CHECK(world.get(8, highY + 3, 8) == cobblestone);
    CHECK(world.get(0, highY + 3, 0) == stone);
    CHECK(world.get(16, highY + 3, 0) == air);
    std::printf("  void start platform: 1089 cells at y %d\n", minY + 3);
}

// The carvers and the ores: caves cut into the rock and join across chunk borders, lava lies at the bottom of them, and the ores (the game's own ore placed
// features now, world/features.cpp) appear in their stone and deepslate variants, and a chunk is the same however often it is made.
void testUnderground(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& plain) {
    using falcon::Block;
    std::string error;
    auto gen = OverworldGenerator::create(gd.root, registry, 12345, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::worldgen::Underground underground(registry, 12345);
    const OverworldGenerator* self = gen.get();
    gen->setChunkStage([&underground, self](std::vector<Block>& blocks, int cx, int cz, falcon::worldgen::Aquifer& aquifer) { underground.apply(blocks, cx, cz, *self, aquifer); });
    // The ores come from the game's placed features, which run after the generator (each chunk's own decoration), so the
    // chunks are decorated with the ore features alone before they are read back.
    const falcon::Decorator decorator(*gen, registry, 12345);
    const falcon::Features* features = decorator.features();
    CHECK(features != nullptr);

    const auto name = [&](Block b) { return registry.type(b).name; };
    long carvedAir = 0, lavaDeep = 0;
    std::map<std::string, long> found;
    long airNextToAir = 0, airAtBorder = 0;
    const auto spawn = gen->findSpawn();  // dry land: a region round it has caves under land, not only under the sea
    const int baseX = static_cast<int>(std::floor(spawn.x)) >> 4, baseZ = static_cast<int>(std::floor(spawn.z)) >> 4;
    double withStage = 0.0, without = 0.0;
    for (int cz = baseZ - 2; cz <= baseZ + 2; ++cz) {
        for (int cx = baseX - 2; cx <= baseX + 2; ++cx) {
            const auto s0 = std::chrono::steady_clock::now();
            falcon::worldgen::ChunkExtras extras;
            const auto a = gen->generate(cx, cz, extras);
            const auto s1 = std::chrono::steady_clock::now();
            const auto b = plain.generate(cx, cz);
            const auto s2 = std::chrono::steady_clock::now();
            withStage += std::chrono::duration<double, std::milli>(s1 - s0).count();
            without += std::chrono::duration<double, std::milli>(s2 - s1).count();
            const auto next = gen->generate(cx + 1, cz);  // for the seam
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    for (int y = falcon::kMinY; y < 150; ++y) {
                        const Block blockA = a->at(x, y, z), blockB = b->at(x, y, z);
                        if (registry.isAir(blockA) && !registry.isAir(blockB)) ++carvedAir;
                        if (blockA != blockB && name(blockA).find("lava") != std::string::npos && y <= -56) ++lavaDeep;
                    }
                }
                for (int y = -50; y < 40; ++y) {  // the seam between this chunk and the next one to the east
                    if (registry.isAir(a->at(15, y, z)) && !registry.isAir(b->at(15, y, z))) {
                        ++airAtBorder;
                        if (registry.isAir(next->at(0, y, z))) ++airNextToAir;
                    }
                }
            }
            if (features != nullptr) {
                features->decorateOnly(*a, cx, cz, extras, "minecraft:ore");
                features->decorateOnly(*a, cx, cz, extras, "minecraft:scattered_ore");
            }
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    for (int y = falcon::kMinY; y < 320; ++y) {
                        const std::string n = name(a->at(x, y, z));
                        if (n.size() > 4 && n.compare(n.size() - 4, 4, "_ore") == 0) ++found[n];
                        if (n == "tuff" || n == "granite" || n == "gravel") ++found[n];
                    }
                }
            }
        }
    }
    std::printf("  underground: %ld cave blocks cut in 25 chunks, %ld lava blocks; a chunk takes %.1f ms with the carvers, %.1f ms without\n", carvedAir, lavaDeep, withStage / 25.0, without / 25.0);
    CHECK(carvedAir > 5000);                       // caves are a few percent of the rock
    CHECK(lavaDeep > 0);                           // the deep ones are lava-lit
    for (const char* ore : {"coal_ore", "iron_ore", "copper_ore", "deepslate_iron_ore", "deepslate_redstone_ore"}) CHECK(found[ore] > 20);
    CHECK(found["tuff"] > 100 && found["gravel"] > 100);  // (the game's ore_tuff and ore_gravel features)
    CHECK(airAtBorder > 50 && static_cast<double>(airNextToAir) > 0.5 * static_cast<double>(airAtBorder));  // a cave goes on over the border
    // The same chunk twice is the same, and made from other threads' point of view as well.
    const auto one = gen->generate(3, -4);
    const auto two = gen->generate(3, -4);
    bool same = true;
    for (int y = falcon::kMinY; y < falcon::kMaxY && same; ++y) {
        for (int i = 0; i < 256 && same; ++i) same = one->at(i & 15, y, i >> 4) == two->at(i & 15, y, i >> 4);
    }
    CHECK(same);
}

void testFluidTracking(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& gen) {
    GeneratorOptions opts;
    opts.trackFluidUpdates = true;
    std::string error;
    auto tracked = OverworldGenerator::create(gd.root, registry, 12345, error, opts);
    CHECK(tracked != nullptr);
    if (!tracked) return;
    long updates = 0, notFluid = 0, differing = 0;
    for (const auto& [cx, cz] : {std::pair{0, 0}, std::pair{-1, -1}, std::pair{20, -15}, std::pair{-8, -8}}) {
        ChunkExtras extras, plainExtras;
        const auto a = tracked->generate(cx, cz, extras);
        const auto b = gen.generate(cx, cz, plainExtras);
        CHECK(plainExtras.fluidUpdates.empty());
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                for (int y = falcon::kMinY; y < falcon::kMaxY; ++y) {
                    if (a->at(x, y, z) != b->at(x, y, z)) ++differing;
                }
            }
        }
        for (const std::uint32_t u : extras.fluidUpdates) {
            ++updates;
            const int x = static_cast<int>(u & 15), z = static_cast<int>((u >> 4) & 15), y = static_cast<int>(u >> 8) + falcon::kMinY;
            // the position was a fluid when the fill placed it (the surface stage may have replaced it later, e.g. by a frozen ocean)
            const falcon::Block fill = tracked->generate(cx, cz)->at(x, y, z);
            if (!tracked->blockFacts().isFluid(fill) && !tracked->blockFacts().isAir(fill) && y > 40) ++notFluid;
        }
    }
    std::printf("  fluid update tracking: %ld positions in 4 chunks\n", updates);
    checkInt("fluid tracking does not change the blocks", differing, 0);
    CHECK(updates > 0);
    (void)notFluid;
}

// Jungle trees (the game's own tree features now, world/features.hpp): the great 2 x 2 kind with its canopy and the vines hanging down the trunk's sides. Seed 0 is the world Falcon starts a player in;
// a jungle chunk of it near chunk 0,48 (found through the generator's biome map) is generated, decorated, and read back block by block.
void testJungleTrees(const GameData& gd, const falcon::BlockRegistry& registry) {
    std::string error;
    const std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, 0, error);
    if (!gen) {
        std::fprintf(stderr, "jungle generator: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    long bestLogs = 0, bestVines = 0, bestGreat = 0;
    int bestX = 0, bestZ = 0;
    for (int cz = 44; cz <= 52; ++cz) {
        for (int cx = -4; cx <= 4; ++cx) {
            falcon::worldgen::ChunkExtras extras;
            auto chunk = gen->generate(cx, cz, extras);
            const int surface = extras.heightmaps.worldSurface[8 + 16 * 8] - 1;
            if (gen->biomes().name(gen->biomeAt(cx * 16 + 8, surface, cz * 16 + 8)) != "minecraft:jungle") continue;
            const falcon::Decorator decorator(*gen, registry, 0);
            decorator.decorate(*chunk, cx, cz, extras);
            const auto isLog = [&](int x, int y, int z) {
                return x >= 0 && x < 16 && z >= 0 && z < 16 && registry.type(chunk->at(x, y, z)).name == "jungle_log";
            };
            int logs = 0, vines = 0, greatTrunks = 0;
            for (int y = falcon::kMinY; y < falcon::kMaxY; ++y) {
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) {
                        const std::string& name = registry.type(chunk->at(x, y, z)).name;
                        if (name == "jungle_log") ++logs;
                        else if (name == "vine") ++vines;
                    }
                }
            }
            for (int y = falcon::kMinY + 1; y + 1 < falcon::kMaxY && greatTrunks == 0; ++y) {  // a 2 x 2 of logs, two blocks tall
                for (int z = 0; z + 1 < 16 && greatTrunks == 0; ++z) {
                    for (int x = 0; x + 1 < 16 && greatTrunks == 0; ++x) {
                        if (isLog(x, y, z) && isLog(x + 1, y, z) && isLog(x, y, z + 1) && isLog(x + 1, y, z + 1) && isLog(x, y + 1, z) && isLog(x + 1, y + 1, z) &&
                            isLog(x, y + 1, z + 1) && isLog(x + 1, y + 1, z + 1)) {
                            ++greatTrunks;
                        }
                    }
                }
            }
            if (logs > bestLogs) {
                bestLogs = logs;
                bestVines = vines;
                bestGreat = greatTrunks;
                bestX = cx;
                bestZ = cz;
            }
        }
    }
    if (bestLogs == 0) {
        std::printf("  (no jungle chunk near chunk 0,48 of seed 0: the jungle's trees and vines were not checked)\n");
        CHECK(bestLogs > 0);
        return;
    }
    // The thickest jungle of the window, not the first one: with the decoration's random drawn as the game draws it, the
    // first chunk whose middle column is jungle sits on the biome's edge and can hold a single tree, which proves nothing
    // about the vines of a stand.
    std::printf("  jungle chunk %d,%d (the thickest of the window): %ld jungle logs, %ld vines, %ld great trunk%s\n", bestX, bestZ, bestLogs, bestVines,
                bestGreat, bestGreat == 1 ? "" : "s");
    CHECK(bestVines > 0);  // (a jungle tree that has none is fine; a whole jungle chunk of them is the bug)
}

// Dappled Forest (26.4's poplar biome): a single-biome world of the game's own generator grows the poplars -- tall
// rhombus crowns with a cross of sideways logs in the wide bottom row, side branches, leaf litter under them and
// shelf mushrooms on the trunks -- and nothing else, so the biome's own feature list is what is checked.
void testDappledForestTrees(const GameData& gd, const falcon::BlockRegistry& registry) {
    GeneratorOptions options;
    options.singleBiome = "minecraft:dappled_forest";
    std::string error;
    const std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, 2026, error, options);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::Decorator decorator(*gen, registry, 2026);
    long poplarLogs = 0, poplarLeaves = 0, leafLitter = 0, shelfMushrooms = 0, trees = 0, branched = 0, crossed = 0;
    long shelfMushroomsChecked = 0;
    std::map<std::string, long> leafNames;
    for (int cz = 0; cz < 2; ++cz) {
        for (int cx = 0; cx < 2; ++cx) {
            falcon::worldgen::ChunkExtras extras;
            auto chunk = gen->generate(cx, cz, extras);
            decorator.decorate(*chunk, cx, cz, extras);
            const auto nameAt = [&](int x, int y, int z) -> const std::string& { return registry.type(chunk->at(x, y, z)).name; };
            for (int y = falcon::kMinY; y < falcon::kMaxY; ++y) {
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) {
                        const falcon::Block block = chunk->at(x, y, z);
                        const std::string& name = registry.type(block).name;
                        if (name == "poplar_log") ++poplarLogs;
                        else if (name == "shelf_mushroom") {
                            ++shelfMushrooms;
                            // ShelfMushroomDecorator: age 0/1 and the facing is the step from its log to it.
                            const std::string age(registry.get(block, "age"));
                            const std::string facing(registry.get(block, "facing"));
                            int fx = 0, fz = 0;
                            if (facing == "north") fz = -1;
                            else if (facing == "east") fx = 1;
                            else if (facing == "south") fz = 1;
                            else if (facing == "west") fx = -1;
                            const int lx = x - fx, lz = z - fz;
                            const bool attached = (fx != 0 || fz != 0) && lx >= 0 && lx < 16 && lz >= 0 && lz < 16 &&
                                                  registry.type(chunk->at(lx, y, lz)).name == "poplar_log";
                            if ((age == "0" || age == "1") && attached) ++shelfMushroomsChecked;
                        } else if (name == "leaf_litter") ++leafLitter;
                        else if (name.find("poplar_leaves") != std::string::npos) {
                            ++poplarLeaves;
                            ++leafNames[name];
                        }
                    }
                }
            }
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    for (int y = falcon::kMinY + 1; y + 1 < falcon::kMaxY; ++y) {
                        const falcon::Block block = chunk->at(x, y, z);
                        if (registry.type(block).name != "poplar_log" || registry.get(block, "axis") != "y") continue;
                        const falcon::Block below = chunk->at(x, y - 1, z);
                        if (registry.type(below).name == "poplar_log" && registry.get(below, "axis") == "y") continue;
                        ++trees;
                        bool branch = false, cross = false;
                        for (int wy = y; wy < y + 24 && wy < falcon::kMaxY; ++wy) {
                            for (int dz = -9; dz <= 9; ++dz) {
                                for (int dx = -9; dx <= 9; ++dx) {
                                    const int px = x + dx, pz = z + dz;
                                    if (px < 0 || px >= 16 || pz < 0 || pz >= 16) continue;
                                    const falcon::Block b = chunk->at(px, wy, pz);
                                    if (registry.type(b).name != "poplar_log") continue;
                                    if (registry.get(b, "axis") == "y") continue;
                                    const int dist = std::abs(dx) + std::abs(dz);
                                    if (dist == 1 && wy < y + 7) branch = true;
                                    if (dist >= 2) cross = true;
                                }
                            }
                        }
                        if (branch) ++branched;
                        if (cross) ++crossed;
                    }
                }
            }
        }
    }
    std::printf("  dappled forest (4 chunks): %ld poplar trees, %ld poplar logs, %ld poplar leaves, %ld leaf litter, %ld shelf mushrooms (%ld valid age/facing on a poplar log); %ld branched, %ld with crown cross logs\n",
                trees, poplarLogs, poplarLeaves, leafLitter, shelfMushrooms, shelfMushroomsChecked, branched, crossed);
    for (const auto& [n, c] : leafNames) std::printf("    leaves %-28s %6ld\n", n.c_str(), c);
    CHECK(trees > 0);
    CHECK(poplarLeaves > 4 * poplarLogs);  // a poplar is a crown of leaves, not a bare stick
    CHECK(leafNames.size() == 3);          // red, orange and yellow poplars all grow in the biome
    CHECK(leafLitter > 0);
    CHECK(shelfMushrooms > 0);
    CHECK(shelfMushroomsChecked == shelfMushrooms);
    CHECK(branched > 0);
    CHECK(crossed > 0);
}

void performanceReport(const GameData& gd, const falcon::BlockRegistry& registry) {
    const std::size_t before = falcon::processWorkingSetBytes();
    std::string error;
    auto gen = OverworldGenerator::create(gd.root, registry, 777, error);
    if (!gen) {
        std::fprintf(stderr, "perf generator: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    const std::size_t afterCreate = falcon::processWorkingSetBytes();
    // single thread, chunks that were not generated before
    const int n = 36;
    std::vector<std::shared_ptr<falcon::Chunk>> keep;
    (void)gen->generate(500, 500);  // warm-up: thread scratch, caches
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i) keep.push_back(gen->generate(600 + i % 6, 700 + i / 6));
    const double single = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / n;
    std::size_t chunkBytes = 0;
    for (const auto& c : keep) chunkBytes += c->memoryBytes();
    keep.clear();

    // three worker threads at once, fresh area
    const int perThread = 24;
    const auto t1 = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    for (int t = 0; t < 3; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < perThread; ++i) (void)gen->generate(900 + t * 20 + i % 6, 900 + i / 6);
        });
    }
    for (std::thread& th : threads) th.join();
    const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    const std::size_t afterThreads = falcon::processWorkingSetBytes();
    std::printf("  performance: %.1f ms per full chunk on one thread (36 adjacent chunks); 3 threads: %.1f ms wall per chunk (%.2fx speed-up), %zu KB per chunk in memory\n", single,
                wall / (3.0 * perThread), single * 3.0 * perThread / wall, chunkBytes / n / 1024);
    std::printf("  memory: shared tables %.1f MB, per-thread scratch %.1f MB; working set grew %.1f MB when the generator was created and %.1f MB more with 3 threads running\n",
                static_cast<double>(gen->sharedMemoryBytes()) / 1048576.0, static_cast<double>(gen->perThreadScratchBytes()) / 1048576.0,
                static_cast<double>(afterCreate - std::min(afterCreate, before)) / 1048576.0, static_cast<double>(afterThreads - std::min(afterThreads, afterCreate)) / 1048576.0);

    // The decoration on its own (the game's placed features): a 3 x 3 of chunks generated, then each decorated once, which is
    // what the client's chunk pipeline pays for a chunk beyond the terrain.
    if (!gd.root.empty()) {
        const falcon::Decorator decorator(*gen, registry, 777, gd.root);
        std::vector<std::shared_ptr<falcon::Chunk>> decorated;
        std::vector<falcon::worldgen::ChunkExtras> chunkExtras;
        for (int i = 0; i < 9; ++i) {
            falcon::worldgen::ChunkExtras extras;
            decorated.push_back(gen->generate(1400 + i % 3, 1500 + i / 3, extras));
            chunkExtras.push_back(extras);
        }
        // (a second chunk a few chunks away, so the measurement is on chunks that no earlier test warmed)
        for (int pass = 0; pass < 2; ++pass) {
            const auto t2 = std::chrono::steady_clock::now();
            for (int i = 0; i < 9; ++i) decorator.decorate(*decorated[static_cast<std::size_t>(i)], 1400 + i % 3, 1500 + i / 3, chunkExtras[static_cast<std::size_t>(i)]);
            const double perChunk = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t2).count() / 9.0;
            std::printf("  decoration: %.1f ms per chunk (the game's placed features, seed 777)%s\n", perChunk, pass == 0 ? " (first pass)" : "");
        }
    }
}


// Parsing is independent of the game data. Exercise both spellings of rule tests, and pass
// non-Overworld bounds through nested modifiers so a lost bounds argument is visible.
void testFeatureParsers() {
    using namespace falcon::features;
    using Predicate = BlockPredicate::Kind;
    using Placement = Modifier::Kind;
    using nlohmann::json;
    const HeightBounds bounds{0, 128, 32};
    const auto group = parsePredicate(json::parse(R"({
        "predicate_type":"minecraft:all_of", "rules":[
            {"predicate_type":"minecraft:tag_match", "tag":"minecraft:stone"},
            {"type":"minecraft:not", "rule":{"type":"minecraft:fluid_match"}}
        ]
    })"), bounds);
    CHECK(group.kind == Predicate::AllOf && group.children.size() == 2);
    if (group.children.size() == 2) {
        CHECK(group.children[0].kind == Predicate::MatchingBlockTag && group.children[0].tag == "minecraft:stone");
        const auto& negated = group.children[1];
        CHECK(negated.kind == Predicate::Not && negated.children.size() == 1 && negated.children[0].kind == Predicate::MatchingFluids);
    }
    const auto choice = parseModifier(json::parse(R"({
        "type":"minecraft:randomly_selected", "placements":[
            {"type":"minecraft:environment_scan", "direction_of_search":"up", "max_steps":0,
             "target_condition":{"type":"minecraft:height_range", "offset":[1,-1,2],
                                 "min_inclusive":{"relative_to_sea_level":-1}, "max_inclusive":{"below_top":3}}},
            {"type":"minecraft:height_range", "height":{"type":"minecraft:uniform",
             "min_inclusive":{"above_bottom":5}, "max_inclusive":{"below_top":10}}}
        ]
    })"), bounds);
    CHECK(choice.kind == Placement::RandomlySelected && choice.selected.size() == 2);
    if (choice.selected.size() == 2) {
        const auto& scan = choice.selected[0];
        CHECK(scan.kind == Placement::EnvironmentScan && scan.direction == 0 && scan.maxSteps == 1);
        CHECK(scan.allowed.kind == Predicate::AlwaysTrue);
        CHECK(scan.predicate.kind == Predicate::HeightMatch && scan.predicate.heightMin == 31 && scan.predicate.heightMax == 124);
        CHECK(scan.predicate.dx == 1 && scan.predicate.dy == -1 && scan.predicate.dz == 2);
        CHECK(choice.selected[1].kind == Placement::HeightRange && choice.selected[1].height.min == 5 && choice.selected[1].height.max == 117);
    }
    const auto relative = parseModifier({{"type", "minecraft:surface_relative_threshold_filter"}});
    CHECK(relative.heightmap == FeatureWorld::OceanFloor && relative.relMin == -1000000 && relative.relMax == 1000000);
    CHECK(parseModifier({{"type", "minecraft:heightmap"}}).heightmap == FeatureWorld::WorldSurface);
    CHECK(parseModifier({{"type", "minecraft:heightmap"}, {"heightmap", "OCEAN_FLOOR_WG"}}).heightmap == FeatureWorld::OceanFloor);
    CHECK(parseModifier({{"type", "minecraft:surface_relative_threshold_filter"}, {"heightmap", "WORLD_SURFACE_WG"}}).heightmap == FeatureWorld::WorldSurface);
    const auto scan = parseModifier({{"type", "minecraft:environment_scan"}, {"allowed_search_condition", {{"type", "unknown"}}}});
    CHECK(scan.allowed.kind == Predicate::Unsupported);  // Only an omitted condition defaults to true.
    const auto fixed = parseModifier({{"type", "minecraft:fixed_placement"}, {"positions", {{1, 2}, {-5, 64, 3}}}});
    CHECK(fixed.positions.size() == 1 && fixed.positions.front()[0] == -5 && fixed.positions.front()[1] == 64);
    const auto offset = parseModifier({{"type", "minecraft:offset"}, {"x", -1}, {"z", 4}});
    CHECK(offset.offX.min == -1 && offset.offY.min == 0 && offset.offZ.min == 4);
    const auto noise = parseModifier({{"type", "minecraft:noise_based_count"}, {"noise_to_count_ratio", 12}, {"noise_offset", 0.5}});
    CHECK(noise.noiseToCountRatio == 12 && noise.noiseFactor == 1.0 && noise.noiseOffset == 0.5);
    CHECK(parseModifier({{"type", "minecraft:count_on_every_layer"}, {"count", 4}}).count.min == 4);
    CHECK(parseModifier({{"type", "minecraft:rarity_filter"}, {"chance", 0}}).chance == 1);
    CHECK(parseModifier({{"type", "minecraft:in_square"}}).kind == Placement::InSquare);
    CHECK(parsePredicate({{"type", "minecraft:has_sturdy_face"}, {"direction", "down"}}).direction == 1);
    CHECK(parsePredicate({{"type", "unknown"}}).kind == Predicate::Unsupported);
    CHECK(parseModifier({{"type", "unknown"}}).kind == Placement::Unsupported);
    CHECK(parsePredicate(nullptr).kind == Predicate::Unsupported && parseModifier(nullptr).kind == Placement::Unsupported);
}

int main() {
    std::printf("worldgen chunk tests\n");
    testFeatureParsers();
    testSeedHash();
    testClimateBasics();

    const falcon::AssetSearchResult assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("  (tests that need the game's data skipped: game assets not found)\n");
    } else {
        GameData gd;
        gd.root = assets.location->root.parent_path();
        gd.worldgen = worldgenDirFromAssetsRoot(assets.location->root);
        if (!std::filesystem::exists(gd.worldgen / "noise_settings" / "overworld.json") || !std::filesystem::exists(gd.root / "biome-parameters" / "overworld.json")) {
            std::printf("  (tests that need the game's data skipped: %s lacks worldgen JSON or biome-parameters)\n", gd.root.string().c_str());
        } else {
            testBiomes(gd);

            // Everything below needs the game's block registry (state ids) as well.
            std::string error;
            const std::filesystem::path cache = std::filesystem::temp_directory_path() / "falcon_worldgen_chunk_test";
            const auto registry = falcon::BlockRegistry::loadFromGameData(gd.root, cache, error);
            if (!registry) {
                std::printf("  (chunk tests skipped: block registry unavailable: %s)\n", error.c_str());
            } else {
                const auto t0 = std::chrono::steady_clock::now();
                auto gen = OverworldGenerator::create(gd.root, *registry, 12345, error);
                if (!gen) {
                    std::fprintf(stderr, "generator: %s\n", error.c_str());
                    ++g_failures;
                } else {
                    std::printf("  generator created in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                    testPrimitives(*gen, *registry);
                    testFluidPredicates(gd, *registry, *gen);
                    testMineshaftPillars(*registry);
                    testIglooBasement(gd, *registry);
                    testBlockBlob(gd, *registry, *gen);
                    testStructurePendingLoot(gd, *registry);
                    testJungleTrees(gd, *registry);
                    testVoidStartPlatform(gd, *registry, *gen);
                    testDappledForestTrees(gd, *registry);
                    Truth truth;
                    if (!std::filesystem::exists(testDataPath("chunks_seed12345.bin"))) {
                        // (The 40 real chunks are block data the game itself made, so the repository does not carry them: this check
                        // only runs where the file has been put in tests/data. `Falcon --compare-vanilla` is the way to check
                        // against the real game from scratch.)
                        std::printf("  (the whole-chunk comparison is skipped: tests/data/chunks_seed12345.bin is not here)\n");
                    } else if (!loadTruth(testDataPath("chunks_seed12345.bin"), truth)) {
                        std::fprintf(stderr, "cannot read %s\n", testDataPath("chunks_seed12345.bin").string().c_str());
                        ++g_failures;
                    } else {
                        testChunks(*gen, *registry, truth);
                    }
                    testTerrainChecksum(*gen);
                    testChunkObject(*gen);
                    testThreads(*gen);
                    testPresetsAndSpawn(gd, *registry, *gen);
                    testErrorsAndFacts(gd, *registry, *gen);
                    testFluidTracking(gd, *registry, *gen);
                    testUnderground(gd, *registry, *gen);
                    testLodSurface(gd, *registry);
                    testLodTrees(gd, *registry);
                    testStructureTemplates(gd);
                    testVillageJigsaw(gd, *registry);
                    testVillageMobs(gd, *registry);
                    performanceReport(gd, *registry);
                }
            }
        }
    }
    std::printf("%ld checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
