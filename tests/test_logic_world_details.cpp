// The small things the world does that a player notices, and the docs' own numbers (docs/GAMEPLAY.md, "Snow, cauldrons, powder snow, fish and what
// a death leaves"): the snow the sky piles up on a column and the light melts off it again, a cauldron filled by a bucket, a bottle or the rain, the
// cold a body takes in powder snow (Entity.freezeTime), and the experience a death drops (Player.dropExperience). No game data and no graphics card:
// the small built-in registry, a level of one chunk, and the rules on their own.
#include "test_logic.hpp"

#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/cauldron.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/powder_snow.hpp"
#include "falcon/world/weather.hpp"
#include "falcon/world/xp_orb.hpp"

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace falcon;

// A level of one chunk, stone at y 60, whose writes come back through the physics the way GameSession::setBlock does it. What falls out of the sky
// is `falls`, and the light the random ticks see is `blockLight`.
struct TestWorld {
    Level level;
    BlockPhysics* self = nullptr;
    weather::Precipitation falls = weather::Precipitation::None;
    int blockLight = 0;

    explicit TestWorld(const BlockRegistry& registry) {
        level.putChunk({0, 0}, std::make_shared<Chunk>());
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, registry.find("stone").value_or(Block::Air));
        }
    }

    bool place(int x, int y, int z, Block b) {
        if (!level.setBlock(x, y, z, b)) return false;
        if (self != nullptr) self->blockPlaced(x, y, z);
        return true;
    }

    BlockPhysics::Host host() {
        BlockPhysics::Host h;
        h.setBlock = [this](int x, int y, int z, Block b) { return place(x, y, z, b); };
        h.sound = [](const std::string&, float, float, double, double, double) {};
        h.player = [] { return PhysicsPlayer{Aabb{7.0, 61.0, 7.0, 7.6, 62.8, 7.6}, 62.6, false}; };
        h.light = [this](int, int, int, int& sky, int& block) {
            sky = 15;
            block = blockLight;
        };
        h.precipitation = [this](int, int, int) { return falls; };
        return h;
    }
};

// How many blocks of that name stand at a height of the one chunk.
std::size_t countAt(const Level& level, const BlockRegistry& registry, const char* name, int y) {
    std::size_t count = 0;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            if (registry.type(level.block(x, y, z)).name == name) ++count;
        }
    }
    return count;
}

// (a cauldron's contents as a value: the braces of an aggregate would split a LCHECK's argument in two at the comma)
cauldron::Contents held(cauldron::Fill fill, int level) { return cauldron::Contents{fill, level}; }

}  // namespace

// Level.handlePrecipitation through SnowLayerBlock: the snow grows a layer while it snows, up to the game rule's height, and melts a layer where
// the biome's precipitation is rain. SnowLayerBlock.randomTick melts it under a light of 12 or more.
void testSnowLayers() {
    using namespace falcon;
    // The rule of the game is max_snow_accumulation_height, one by default: one layer of snow, and never more.
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 0, 1).layers == 1);
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 0, 1).change == weather::SnowChange::Added);
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 1, 1).change == weather::SnowChange::None);
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 1, 1).layers == 1);
    // A taller rule piles it up an eighth of a block at a time, to the whole block and no further.
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 1, 3).layers == 2);
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 2, 3).layers == 3);
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 3, 3).change == weather::SnowChange::None);
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 7, 99).layers == 8);  // (a rule past a whole block asks for no more than one)
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 8, 99).change == weather::SnowChange::None);
    // Nothing falls at all with the rule at zero, whatever lies there.
    LCHECK(weather::precipitationStep(weather::Precipitation::Snow, 0, 0).change == weather::SnowChange::None);
    // The rain melts a layer where it falls in a warm biome, and does nothing to bare ground.
    LCHECK(weather::precipitationStep(weather::Precipitation::Rain, 3, 8).change == weather::SnowChange::Removed);
    LCHECK(weather::precipitationStep(weather::Precipitation::Rain, 3, 8).layers == 2);
    LCHECK(weather::precipitationStep(weather::Precipitation::Rain, 1, 8).layers == 0);
    LCHECK(weather::precipitationStep(weather::Precipitation::Rain, 0, 8).change == weather::SnowChange::None);
    // A sky with nothing falling leaves the snow alone.
    LCHECK(weather::precipitationStep(weather::Precipitation::None, 2, 8).change == weather::SnowChange::None);

    // SnowLayerBlock.randomTick's own threshold: the block light has to be 12 or more (the game's "> 11").
    LCHECK(!weather::snowMeltsInLight(11));
    LCHECK(weather::snowMeltsInLight(12));
    LCHECK(weather::snowMeltsInLight(15));
}

// The precipitation pass of BlockPhysics: the snow appears on the ground under an open sky while it snows, within the rule's height, and melts
// back off when the column turns warm. The pass takes one random column of the chunk a tick, so the counts below are the ones a fixed seed gives
// rather than an exact number of blocks: what is checked is that it falls, stays within the rule, and goes away again.
void testSnowfall() {
    using namespace falcon;
    const auto registry = BlockRegistry::makeMinimal();
    installBlockRegistry(registry);
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, {});
    ItemEntities items;
    TestWorld world(*registry);
    world.falls = weather::Precipitation::Snow;
    BlockPhysics physics(world.level, behaviours, items, world.host(), 7);
    world.self = &physics;
    physics.setMaxSnowAccumulationHeight(1);  // (the game rule's own default)

    // Bare ground, a snowfall: the first layer of snow appears within the first ticks.
    LCHECK(countAt(world.level, *registry, "snow", 61) == 0);
    for (int i = 0; i < 6400; ++i) physics.tick();  // (a chunk is asked about once in sixteen ticks: ServerLevel.tickChunk)
    const std::size_t fallen = countAt(world.level, *registry, "snow", 61);
    LCHECK(fallen > 100);
    LCHECK(countAt(world.level, *registry, "snow", 62) == 0);  // (the layers are eighths of the one block, not blocks above it)

    // With the rule at 1 no column has more than the one layer of snow.
    bool oneLayer = true;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            const Block b = world.level.block(x, 61, z);
            if (registry->type(b).name != "snow") continue;
            if (std::atoi(std::string(registry->get(b, "layers")).c_str()) != 1) oneLayer = false;
        }
    }
    LCHECK(oneLayer);

    // A taller rule piles it up: never past three, where the rule says three.
    physics.setMaxSnowAccumulationHeight(3);
    for (int i = 0; i < 6400; ++i) physics.tick();
    bool withinRule = true;
    bool grown = false;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            const Block b = world.level.block(x, 61, z);
            if (registry->type(b).name != "snow") continue;
            const int layers = std::atoi(std::string(registry->get(b, "layers")).c_str());
            if (layers < 1 || layers > 3) withinRule = false;
            if (layers > 1) grown = true;
        }
    }
    LCHECK(withinRule);
    LCHECK(grown);

    // The warm biome melts it back off (the same pass, the other way): no column gains a layer, and most of it is gone.
    world.falls = weather::Precipitation::Rain;
    for (int i = 0; i < 12800; ++i) physics.tick();
    const std::size_t melted = countAt(world.level, *registry, "snow", 61);
    LCHECK(melted < fallen / 2);
    bool lostLayers = true;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            const Block b = world.level.block(x, 61, z);
            if (registry->type(b).name != "snow") continue;
            if (std::atoi(std::string(registry->get(b, "layers")).c_str()) > 3) lostLayers = false;
        }
    }
    LCHECK(lostLayers);

    // The rule at zero lets no snow fall at all, however long it snows.
    world.falls = weather::Precipitation::Snow;
    physics.setMaxSnowAccumulationHeight(0);
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) world.place(x, 61, z, Block::Air);
    }
    for (int i = 0; i < 400; ++i) physics.tick();
    LCHECK(countAt(world.level, *registry, "snow", 61) == 0);
}

// SnowLayerBlock.randomTick: snow in a light of 12 or more melts, a layer at a time, through the random ticks of the world.
void testSnowMeltsInLight() {
    using namespace falcon;
    const auto registry = BlockRegistry::makeMinimal();
    installBlockRegistry(registry);
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, {});
    ItemEntities items;
    TestWorld world(*registry);
    world.blockLight = 13;
    BlockPhysics physics(world.level, behaviours, items, world.host(), 3);
    world.self = &physics;
    physics.setRandomTickSpeed(200);
    const Block snow = registry->with(registry->find("snow").value_or(Block::Air), "layers", "1");
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) world.place(x, 61, z, snow);
    }
    LCHECK(countAt(world.level, *registry, "snow", 61) == 256);
    for (int i = 0; i < 400; ++i) physics.tick();
    LCHECK(countAt(world.level, *registry, "snow", 61) == 0);  // (every cell of the layer has had its random ticks by now)

    // The same snow in the dark stays where it is: the block light is what melts it, not the sky.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) world.place(x, 61, z, snow);
    }
    world.blockLight = 11;
    for (int i = 0; i < 400; ++i) physics.tick();
    LCHECK(countAt(world.level, *registry, "snow", 61) == 256);
}

// The four cauldrons: what a bucket, a bottle or the sky does to them (CauldronInteraction and AbstractCauldronBlock.handlePrecipitation).
void testCauldrons() {
    using namespace falcon;
    const auto registry = BlockRegistry::makeMinimal();
    const auto water = [&](int level) { return cauldron::Contents{cauldron::Fill::Water, level}; };

    // The blocks and their contents, both ways.
    LCHECK(cauldron::isCauldron(*registry, registry->find("cauldron").value_or(Block::Air)));
    LCHECK(cauldron::isCauldron(*registry, registry->find("powder_snow_cauldron").value_or(Block::Air)));
    LCHECK(!cauldron::isCauldron(*registry, registry->find("stone").value_or(Block::Air)));
    LCHECK(cauldron::contentsOf(*registry, registry->find("cauldron").value_or(Block::Air)) == cauldron::Contents{});
    const Block waterLevel2 = registry->with(registry->find("water_cauldron").value_or(Block::Air), "level", "2");
    LCHECK(cauldron::contentsOf(*registry, waterLevel2) == water(2));
    LCHECK(cauldron::contentsOf(*registry, registry->find("lava_cauldron").value_or(Block::Air)).fill == cauldron::Fill::Lava);
    LCHECK(cauldron::contentsOf(*registry, cauldron::stateOf(*registry, water(3))) == water(3));

    // An empty cauldron takes the three full buckets, and the bucket is left empty.
    for (const char* full : {"water_bucket", "lava_bucket", "powder_snow_bucket"}) {
        const cauldron::Interaction done = cauldron::interact(cauldron::Contents{}, full);
        LCHECK(done.handled);
        LCHECK(done.give == "bucket");
        LCHECK(!done.sound.empty());
    }
    LCHECK(cauldron::interact(cauldron::Contents{}, "water_bucket").contents == water(3));
    LCHECK(cauldron::interact(cauldron::Contents{}, "lava_bucket").contents.fill == cauldron::Fill::Lava);
    LCHECK(cauldron::interact(cauldron::Contents{}, "powder_snow_bucket").contents == held(cauldron::Fill::PowderSnow, 3));
    // ... and nothing else does anything to it (a stone in the hand is not the cauldron's).
    LCHECK(!cauldron::interact(cauldron::Contents{}, "stone").handled);
    LCHECK(!cauldron::interact(cauldron::Contents{}, "bucket").handled);

    // A level of water comes out into an empty bucket, or into a glass bottle, and the last level leaves an empty cauldron.
    LCHECK(cauldron::interact(water(3), "bucket").contents == water(2));
    LCHECK(cauldron::interact(water(3), "bucket").give == "water_bucket");
    LCHECK(cauldron::interact(water(1), "bucket").contents == cauldron::Contents{});
    LCHECK(cauldron::interact(water(2), "glass_bottle").contents == water(1));
    LCHECK(cauldron::interact(water(2), "glass_bottle").give == "potion");
    LCHECK(cauldron::interact(water(1), "glass_bottle").contents == cauldron::Contents{});
    // A bucket of water tops a cauldron of water back up.
    LCHECK(cauldron::interact(water(1), "water_bucket").contents == water(3));
    LCHECK(!cauldron::interact(water(3), "water_bucket").handled);
    // A glass bottle does nothing to a cauldron of lava or of powder snow, and the two give their whole fill to an empty bucket.
    LCHECK(!cauldron::interact(held(cauldron::Fill::Lava, 0), "glass_bottle").handled);
    LCHECK(cauldron::interact(held(cauldron::Fill::Lava, 0), "bucket").contents == cauldron::Contents{});
    LCHECK(cauldron::interact(held(cauldron::Fill::Lava, 0), "bucket").give == "lava_bucket");
    LCHECK(cauldron::interact(held(cauldron::Fill::PowderSnow, 3), "bucket").give == "powder_snow_bucket");
    LCHECK(cauldron::interact(held(cauldron::Fill::PowderSnow, 3), "bucket").contents == cauldron::Contents{});

    // The sky: the rain fills a water cauldron a level (and no more than three), the snow fills a powder snow one, and an empty cauldron the snow
    // falls on becomes one.
    LCHECK(cauldron::precipitationStep(water(1), weather::Precipitation::Rain) == water(2));
    LCHECK(cauldron::precipitationStep(water(3), weather::Precipitation::Rain) == water(3));
    LCHECK(cauldron::precipitationStep(water(1), weather::Precipitation::Snow) == water(1));
    LCHECK(cauldron::precipitationStep(cauldron::Contents{}, weather::Precipitation::Snow) == held(cauldron::Fill::PowderSnow, 1));
    LCHECK(cauldron::precipitationStep(held(cauldron::Fill::PowderSnow, 1), weather::Precipitation::Snow) ==
           held(cauldron::Fill::PowderSnow, 2));
    LCHECK(cauldron::precipitationStep(held(cauldron::Fill::PowderSnow, 3), weather::Precipitation::Snow) ==
           held(cauldron::Fill::PowderSnow, 3));
    LCHECK(cauldron::precipitationStep(cauldron::Contents{}, weather::Precipitation::None) == cauldron::Contents{});
    LCHECK(cauldron::precipitationStep(held(cauldron::Fill::Lava, 0), weather::Precipitation::Rain) == held(cauldron::Fill::Lava, 0));
}

// Powder snow's cold (Entity.freezeTime): 140 ticks to freeze, a point of damage every 40 from then on, and twice as fast off the snow. The leather
// boots (the freeze immune wearables) keep the cold off and hold the player on top.
void testPowderSnowCold() {
    using namespace falcon;
    using namespace falcon::powdersnow;
    // In the snow the cold climbs a tick at a time and stops at 140; out of it, two a tick come off, and never below nothing.
    LCHECK(freezeStep(0, true, true) == 1);
    LCHECK(freezeStep(139, true, true) == 140);
    LCHECK(freezeStep(140, true, true) == 140);
    LCHECK(freezeStep(10, false, true) == 8);
    LCHECK(freezeStep(1, false, true) == 0);
    LCHECK(freezeStep(-4, false, true) == 0);
    // A body that cannot freeze (the boots, or a spectator) takes none on and loses it when it can.
    LCHECK(freezeStep(0, true, false) == 0);
    LCHECK(freezeStep(50, false, false) == 48);
    // Frozen at 140, and then a point every 40 ticks.
    LCHECK(!frozen(139));
    LCHECK(frozen(140));
    LCHECK(freezeHurts(140, 40));
    LCHECK(!freezeHurts(140, 41));
    LCHECK(freezeHurts(200, 200));
    LCHECK(!freezeHurts(139, 40));
    LCHECK(kFreezeTicks == 140 && kDamageInterval == 40);
    // The boots: the leather pair of #minecraft:freeze_immune_wearables and nothing else.
    LCHECK(freezeImmuneBoots("leather_boots"));
    LCHECK(!freezeImmuneBoots("iron_boots"));
    LCHECK(!freezeImmuneBoots("leather_helmet"));
    LCHECK(!freezeImmuneBoots(""));

    // How long a player is in the snow before it hurts: seven seconds of the cold, then a point on every fortieth tick of the world from then on.
    int cold = 0;
    int damage = 0;
    for (long long tick = 0; tick < 300; ++tick) {
        cold = freezeStep(cold, true, true);
        if (freezeHurts(cold, tick)) ++damage;
    }
    LCHECK(cold == 140);
    LCHECK(damage == 4);  // (the ticks 160, 200, 240 and 280)
}

// Player.dropExperience: seven points a level, a hundred at most, dropped as orbs where the player died.
void testDeathExperience() {
    using namespace falcon;
    LCHECK(deathXpPoints(0) == 0);
    LCHECK(deathXpPoints(1) == 7);
    LCHECK(deathXpPoints(5) == 35);
    LCHECK(deathXpPoints(14) == 98);
    LCHECK(deathXpPoints(15) == 100);  // (105 asked for, a hundred dropped)
    LCHECK(deathXpPoints(30) == 100);
    LCHECK(deathXpPoints(-3) == 0);
    // A death at level 30 is four orbs of the game's ladder, worth a hundred points between them.
    const std::vector<int> orbs = xpOrbSplit(deathXpPoints(30));
    int total = 0;
    for (const int value : orbs) total += value;
    LCHECK(total == 100);
    LCHECK(orbs.size() == 4);
    LCHECK(orbs.front() == 73);  // (the largest rung of ExperienceOrb.getExperienceValue that fits)
}

// The plants of the random ticks (world/plant_ticks.cpp): a stem ripens and bears, and is free again when the melon goes; bamboo and kelp grow;
// a vine spreads; mushrooms spread on mycelium and stop at five.
void testPlantTicks() {
    using namespace falcon;
    const auto registry = BlockRegistry::makeMinimal();
    installBlockRegistry(registry);
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, {});
    ItemEntities items;
    TestWorld world(*registry);
    BlockPhysics physics(world.level, behaviours, items, world.host(), 5);
    world.self = &physics;
    physics.setRandomTickSpeed(2000);
    const auto find = [&](const char* name) { return registry->find(name).value_or(Block::Air); };
    const auto named = [&](int x, int y, int z) { return registry->type(world.level.block(x, y, z)).name; };
    const auto run = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) physics.tick();
    };

    world.level.setBlock(2, 60, 2, find("farmland"));
    for (const auto& [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) world.level.setBlock(2 + dx, 60, 2 + dz, find("dirt"));
    world.place(2, 61, 2, find("melon_stem"));
    world.place(8, 61, 8, find("bamboo"));
    for (int k = 0; k < 6; ++k) world.level.setBlock(12, 61 + k, 12, find("water"));
    world.place(12, 61, 12, find("kelp"));
    run(600);
    LCHECK(named(2, 61, 2) == "attached_melon_stem");
    const std::string_view facing = registry->get(world.level.block(2, 61, 2), "facing");
    const int fx = 2 + (facing == "east" ? 1 : facing == "west" ? -1 : 0), fz = 2 + (facing == "south" ? 1 : facing == "north" ? -1 : 0);
    LCHECK(named(fx, 61, fz) == "melon");
    LCHECK(named(8, 62, 8) == "bamboo");
    LCHECK(named(12, 61, 12) == "kelp_plant");
    LCHECK(named(12, 62, 12) == "kelp_plant" || named(12, 62, 12) == "kelp");

    // The melon gone, the stem stands ripe again.
    const Block attached = world.level.block(2, 61, 2);
    world.level.setBlock(fx, 61, fz, Block::Air);
    const Block after = physics.afterNeighborChange(attached, 2, 61, 2, [&](int x, int y, int z) { return world.level.block(x, y, z); });
    LCHECK(registry->type(after).name == "melon_stem");
    LCHECK(registry->get(after, "age") == "7");

    // A vine on the side of a wall gets about.
    for (int y = 61; y < 66; ++y) world.level.setBlock(5, y, 4, find("stone"));
    world.place(5, 63, 5, registry->with(find("vine"), "north", "true"));
    run(600);
    int vines = 0;
    for (int x = 0; x < 16; ++x) {
        for (int y = 61; y < 68; ++y) {
            for (int z = 0; z < 16; ++z) vines += named(x, y, z) == "vine" ? 1 : 0;
        }
    }
    LCHECK(vines > 1);

    // Mushrooms on mycelium spread, but never past five about one.
    TestWorld dark(*registry);
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) dark.level.setBlock(x, 60, z, find("mycelium"));
    }
    ItemEntities more;
    BlockPhysics spread(dark.level, behaviours, more, dark.host(), 11);
    dark.self = &spread;
    spread.setRandomTickSpeed(2000);
    dark.place(7, 61, 7, find("brown_mushroom"));
    for (int i = 0; i < 400; ++i) spread.tick();
    const std::size_t mushrooms = countAt(dark.level, *registry, "brown_mushroom", 61);
    LCHECK(mushrooms > 1);
    LCHECK(mushrooms < 40);
}
