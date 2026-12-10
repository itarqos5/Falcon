// The mobs' path finder (world/mob_path.cpp) on a flat world of stone with walls and steps built on it, and the species table.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/mob.hpp"
#include "test_logic.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace {

using namespace falcon;

// Chunks -2..2 of stone below y = 0 (the ground is the blocks at y = -1; a mob stands in the cells at y = 0).
Level flatWorld(Block stone) {
    Level level;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(stone);  // y -64 to -1
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

bool pathTouches(const std::vector<std::array<int, 3>>& path, int x, int y, int z) {
    return std::any_of(path.begin(), path.end(), [&](const std::array<int, 3>& c) { return c[0] == x && c[1] == y && c[2] == z; });
}

}  // namespace

void testMobPath() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;

    // Open ground: straight along.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(path.size() >= 5);
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2]) <= 1);
        for (const auto& c : path) LCHECK(c[1] == 0);
    }
    // A wall two blocks high across the way: it goes round the end of it, and never through.
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 1; ++y) level.setBlock(3, y, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 800, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2]) <= 1);
        LCHECK(std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return std::abs(c[2]) > 4; }));
        for (const auto& c : path) LCHECK(!(c[0] == 3 && std::abs(c[2]) <= 4 && c[1] <= 1));
    }
    // A step of one block: it climbs it.
    {
        Level level = flatWorld(*stone);
        for (int z = -6; z <= 6; ++z) {
            for (int x = 3; x <= 8; ++x) level.setBlock(x, 0, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 1, 0}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(pathTouches(path, 3, 1, 0) || std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return c[1] == 1; }));
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && path.back()[1] == 1);
    }
    // A step of two blocks cannot be climbed: the path stops where it can go no further.
    {
        Level level = flatWorld(*stone);
        for (int z = -32; z <= 47; ++z) {  // (all across: no way round it)
            for (int x = 3; x <= 8; ++x) {
                for (int y = 0; y <= 1; ++y) level.setBlock(x, y, z, *stone);
            }
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 2, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : path) LCHECK(c[0] < 3);
    }
    // Already there: nothing to walk.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {0, 0, 0}, 0.6f, 1.8f, 100, false);
        LCHECK(path.empty());
    }
    // The species table: the ones the game spawns have the game's health.
    const MobSpecies* zombie = mobSpecies("zombie");
    const MobSpecies* dragon = mobSpecies("ender_dragon");
    LCHECK(zombie != nullptr && zombie->health == 20.0f && zombie->attack == 3.0f);
    LCHECK(dragon != nullptr && dragon->health == 200.0f);
    LCHECK(mobSpecies("pig") != nullptr && mobSpecies("pig")->kind == MobKind::Passive);
    LCHECK(mobSpecies("not_a_mob") == nullptr);
}

// How fast a mob walks and how far a blow throws it, measured on flat stone tick by tick against what the game does. A walking mob speeds itself up by its speed attribute times its own
// forward input (Mob.setSpeed makes that the attribute too, times 0.98): a zombie (0.23) gets 0.23 * 0.23 * 0.98 = 0.052 a tick, and the ground's 0.546 a tick holds it back, which
// ends at 0.114 blocks a tick: 2.3 blocks a second. A blow throws a mob 0.4 a tick from rest (LivingEntity.knockback), which the air (0.91 a tick) takes down slowly.
void testMobMovement() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const auto makeTick = [&](const Level& level) {
        MobTick in;
        in.level = &level;
        in.player = {20.5, 0.0, 0.5};
        in.playerEyeY = 1.62;
        in.playerTargetable = true;
        in.difficulty = 2;
        in.dayTime = 18000;
        in.daylightBurns = false;
        in.spawnMobs = false;
        in.spawnMonsters = false;
        return in;
    };
    // A zombie after the player: its speed once it has got going.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        LCHECK(zombie != nullptr);
        if (zombie == nullptr) return;
        const int id = zombie->id;
        const MobTick in = makeTick(level);
        double at40 = 0.0, at100 = 0.0;
        for (int t = 1; t <= 100; ++t) {
            mobs.tick(in);
            if (t == 20) at40 = mobs.find(id)->x;
            if (t == 80) at100 = mobs.find(id)->x;
        }
        const double perSecond = (at100 - at40) / 3.0;  // (60 ticks)
        std::printf("  a zombie chasing: %.2f blocks a second\n", perSecond);
        LCHECK(perSecond > 2.0 && perSecond < 2.6);
    }
    // A blow on a pig standing still, from the west: it goes east, a metre or so in the first half second.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig == nullptr) return;
        const int id = pig->id;
        MobTick in = makeTick(level);
        in.player = {-3.0, 0.0, 0.5};
        for (int t = 0; t < 5; ++t) mobs.tick(in);  // (it lands and settles)
        const double before = mobs.find(id)->x;
        LCHECK(mobs.hurt(id, 1.0f, -3.0, 0.5, 0.4f, true));
        double at10 = 0.0, at30 = 0.0, fastest = 0.0;
        for (int t = 1; t <= 30; ++t) {
            mobs.tick(in);
            fastest = std::max(fastest, std::abs(mobs.find(id)->x - mobs.find(id)->xo));
            if (t == 10) at10 = mobs.find(id)->x - before;
            if (t == 30) at30 = mobs.find(id)->x - before;
        }
        std::printf("  a pig hit: %.2f blocks away after 10 ticks, %.2f after 30 (fastest tick %.2f blocks)\n", at10, at30, fastest);
        LCHECK(at10 > 1.0 && at10 < 3.0);  // (after that it runs off the way it chooses, in panic: no more to say about where it is)
        LCHECK(fastest < 0.6);
    }
}

// A land animal whose eyes are under the surface paddles up (FloatGoal) and comes to rest at the top of the water, bobbing there, instead of walking about the bottom of
// the pool: the cow the user found strolling the sea floor.
void testMobFloats() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto water = blockRegistry().find("water");
    LCHECK(stone.has_value() && water.has_value());
    if (!stone || !water) return;
    Level level = flatWorld(*stone);
    for (int x = -6; x <= 6; ++x) {  // a tank three blocks deep over the ground at y = -1: its surface is y = 3, and its stone rim is a block higher
        for (int z = -6; z <= 6; ++z) {
            for (int y = 0; y <= 2; ++y) level.setBlock(x, y, z, *water);
        }
    }
    for (int side = -7; side <= 7; ++side) {
        for (int y = 0; y <= 3; ++y) {
            level.setBlock(side, y, -7, *stone);
            level.setBlock(side, y, 7, *stone);
            level.setBlock(-7, y, side, *stone);
            level.setBlock(7, y, side, *stone);
        }
    }
    MobsHost host;
    Mobs mobs(host, 11);
    Mob* cow = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
    LCHECK(cow != nullptr);
    if (cow == nullptr) return;
    const int id = cow->id;
    MobTick in;
    in.level = &level;
    in.player = {60.0, 0.0, 0.5};  // (far off: there is nothing to walk to)
    in.playerTargetable = false;
    in.difficulty = 0;
    in.dayTime = 6000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    for (int t = 0; t < 200; ++t) mobs.tick(in);
    const double after = mobs.find(id)->y;
    // FloatGoal paddles until the eyes are out of the water, not until the whole animal is: a cow is 1.4 tall, its eyes ~1.2 up, so it settles just under 1.8 of a pool that
    // is three deep. On the bottom it would still be at 0.
    std::printf("  a cow in a pool three deep: y = %.2f after 10 s\n", after);
    LCHECK(after > 1.6);
    for (int t = 0; t < 100; ++t) mobs.tick(in);
    std::printf("  and after another 5 s: y = %.2f\n", mobs.find(id)->y);
    LCHECK(mobs.find(id)->y > 1.6);  // (it stays up there, bobbing)
}

// ---------------------------------------------------------------------------------------------------------------
// The rules of the natural spawner (world/mob_spawn.cpp) and of despawning, on a flat world whose light the test decides.

namespace {

// `radius` chunks around the origin, ground `ground` up to y = -1, its top layer `top` (a mob stands in the cells at y = 0).
Level groundWorld(Block ground, Block top, int radius) {
    Level level;
    for (int cz = -radius; cz <= radius; ++cz) {
        for (int cx = -radius; cx <= radius; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 3; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(ground);
            if (top == ground) {
                chunk->sections[3] = uniformSection(ground);
            } else {
                SectionBuilder builder;
                builder.fill(ground);
                builder.fillLayers(15, 16, top);  // (a section's top layer is y = -1)
                chunk->sections[3] = builder.build();
            }
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

// What the world tells a mob: the same light everywhere (`sky`, `block`), and a surface at y = -1.
MobsHost lightHost(int sky, int block) {
    MobsHost host;
    host.surfaceY = [](int, int) { return -1; };
    host.light = [sky, block](int, int, int, int& s, int& b) {
        s = sky;
        b = block;
    };
    return host;
}

MobTick standingTick(const Level& level, bool monsters) {
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dayTime = 18000;  // the middle of the night
    in.darkSteps = 11.0f;
    in.spawnMobs = true;
    in.spawnMonsters = monsters;
    in.daylightBurns = false;
    in.renderDistance = 12;
    return in;
}

}  // namespace

// NaturalSpawner: monsters in the dark and never in the light, and no more than the cap the spawnable chunks allow (70 to a 17x17 area, so 70 * 25 / 289 = 6 for the five by
// five chunks here); animals in daylight on grass, one pass in four hundred ticks, capped at ten to an area.
void testMobSpawning() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto grass = blockRegistry().find("grass_block");
    LCHECK(stone.has_value() && grass.has_value());
    if (!stone || !grass) return;
    // A dark night: monsters come, and stop coming at the cap.
    {
        Level level = groundWorld(*stone, *stone, 2);
        Mobs mobs(lightHost(0, 0), 4242);
        const MobTick in = standingTick(level, true);
        int most = 0;
        for (int t = 0; t < 1200; ++t) {
            mobs.tick(in);
            most = std::max(most, mobs.count(MobKind::Hostile));
        }
        std::printf("  a dark night over 25 chunks: %d monsters at most (the cap is 6, a pack can overshoot it)\n", most);
        LCHECK(most >= 4);
        LCHECK(most <= 6 + 3);
    }
    // Noon with the sky at 15: none at all (Monster.isDarkEnoughToSpawn: the sky light has to be under what the night leaves).
    {
        Level level = groundWorld(*stone, *stone, 2);
        Mobs mobs(lightHost(15, 0), 4242);
        MobTick in = standingTick(level, true);
        in.darkSteps = 0.0f;
        in.dayTime = 6000;
        for (int t = 0; t < 1200; ++t) mobs.tick(in);
        LCHECK(mobs.count(MobKind::Hostile) == 0);
    }
    // A torch: block light 1 is one too many.
    {
        Level level = groundWorld(*stone, *stone, 2);
        Mobs mobs(lightHost(0, 1), 4242);
        const MobTick in = standingTick(level, true);
        for (int t = 0; t < 1200; ++t) mobs.tick(in);
        LCHECK(mobs.count(MobKind::Hostile) == 0);
    }
    // Animals: the slow pass brings a few in, and the animal cap holds them (10 to a 17x17 area).
    {
        Level level = groundWorld(*stone, *grass, 8);
        Mobs mobs(lightHost(15, 0), 99);
        MobTick in = standingTick(level, false);
        in.darkSteps = 0.0f;
        in.dayTime = 6000;
        int most = 0;
        for (int t = 0; t < 8000; ++t) {
            mobs.tick(in);
            most = std::max(most, mobs.count(MobKind::Passive));
        }
        std::printf("  a day over 289 chunks of grass: %d animals at most (the cap is 10, a herd can overshoot it)\n", most);
        LCHECK(most >= 1);
        LCHECK(most <= 10 + 3);
    }
}

// Mob.checkDespawn: beyond 128 blocks a monster is gone at once; between 32 and 128 it stays while its no-action count is under 600, and after that one tick in 800 sends it away.
void testMobDespawn() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const Level level = flatWorld(*stone);
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = false;  // (nothing to hunt: it does not come looking for the player)
    in.difficulty = 2;
    in.dayTime = 18000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    in.darkSteps = 11.0f;
    {  // 200 blocks off: gone on the next tick
        Mobs mobs(lightHost(0, 0), 77);
        Mob* far = mobs.spawn("zombie", 200.5, 0.0, 0.5, false);
        LCHECK(far != nullptr);
        if (far == nullptr) return;
        const int id = far->id;
        mobs.tick(in);
        std::printf("  a zombie 200 blocks off: %s\n", mobs.find(id) == nullptr ? "gone" : "still there");
        LCHECK(mobs.find(id) == nullptr);
    }
    {  // 100 blocks off: it waits out its 600 ticks, then the 1-in-800 rule takes it
        Mobs mobs(lightHost(0, 0), 77);
        Mob* away = mobs.spawn("zombie", 100.5, 0.0, 0.5, false);
        LCHECK(away != nullptr);
        if (away == nullptr) return;
        const int id = away->id;
        for (int t = 0; t < 600; ++t) mobs.tick(in);
        LCHECK(mobs.find(id) != nullptr);
        int gone = -1;
        for (int t = 600; t < 12000 && gone < 0; ++t) {
            mobs.tick(in);
            if (mobs.find(id) == nullptr) gone = t;
        }
        std::printf("  a zombie 100 blocks off went away on tick %d\n", gone);
        LCHECK(gone > 0);
    }
    {  // a named (persistent) one never goes
        Mobs mobs(lightHost(0, 0), 77);
        Mob* named = mobs.spawn("zombie", 100.5, 0.0, 0.5, true);
        LCHECK(named != nullptr);
        if (named == nullptr) return;
        const int id = named->id;
        for (int t = 0; t < 3000; ++t) mobs.tick(in);
        LCHECK(mobs.find(id) != nullptr);
    }
}

// What the path finder keeps out of: lava and fire (a walk through them is never worth it), water when there is dry ground, a corner with a block in it, and no more than four
// blocks of a drop. Plus the one way it is better than it was: it walks diagonally where both cells beside the diagonal are open.
void testMobPathRules() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto water = blockRegistry().find("water");
    const auto lava = blockRegistry().find("lava");
    LCHECK(stone.has_value() && water.has_value() && lava.has_value());
    if (!stone || !water || !lava) return;
    // A diagonal where the ground is open: the path cuts across it.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 4}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2] - 4) <= 1);
        int diagonals = 0;
        std::array<int, 3> prev = {0, 0, 0};
        for (const auto& c : path) {
            if (c[0] != prev[0] && c[2] != prev[2]) ++diagonals;
            prev = c;
        }
        LCHECK(diagonals > 0);
    }
    // Never through a corner: every diagonal step of the path has both cells beside it open.
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 1; ++y) level.setBlock(3, y, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 3}, 0.6f, 1.8f, 800, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2] - 3) <= 1);
        std::array<int, 3> prev = {0, 0, 0};
        for (const auto& c : path) {
            const int ddx = c[0] - prev[0], ddz = c[2] - prev[2];
            if (ddx != 0 && ddz != 0 && c[1] == prev[1]) {
                LCHECK(!mobBlocks(level.block(prev[0] + ddx, prev[1], prev[2])));
                LCHECK(!mobBlocks(level.block(prev[0], prev[1], prev[2] + ddz)));
            }
            prev = c;
        }
    }
    // A pool of lava across the way: it goes round it, never through it.
    {
        Level level = flatWorld(*stone);
        for (int z = -6; z <= 6; ++z) {
            for (int x = 3; x <= 5; ++x) level.setBlock(x, 0, z, *lava);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 900, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 8) <= 1);
        for (const auto& c : path) LCHECK(!mobHazard(level.block(c[0], c[1], c[2])));  // (mobHazard: lava, fire, magma, cactus and the like)
    }
    // Shallow water: a mob swims only when there is no dry way round it (PathFinder's malus: eight a cell of water).
    {
        Level level = flatWorld(*stone);
        for (int z = -3; z <= 3; ++z) {
            for (int x = 3; x <= 6; ++x) level.setBlock(x, 0, z, *water);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {10, 0, 0}, 0.6f, 1.8f, 1200, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 10) <= 1);
        int wet = 0;
        for (const auto& c : path) {
            if (blockRegistry().state(level.block(c[0], c[1], c[2])).has(kStateWater)) ++wet;
        }
        std::printf("  a pool four wide between it and the goal: %d wet cells in the path\n", wet);
        LCHECK(wet == 0);
    }
    // Four blocks down a cliff: a mob drops four.
    {
        Level level = flatWorld(*stone);
        for (int x = 3; x <= 12; ++x) {
            for (int z = -6; z <= 6; ++z) {
                for (int y = -4; y <= -1; ++y) level.setBlock(x, y, z, Block::Air);
            }
        }
        const auto path = findMobPath(level, {0, 0, 0}, {8, -4, 0}, 0.6f, 1.8f, 900, false);
        LCHECK(!path.empty());
        std::printf("  down a cliff of four: the path ends at y = %d\n", path.empty() ? 99 : path.back()[1]);
        LCHECK(!path.empty() && path.back()[1] == -4);
    }
}

// A creeper within three blocks swells: thirty ticks (a second and a half) of fuse, then the blast — once, and it is gone. The blast hurts the player as Explosion does.
void testMobCreeper() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const Level level = flatWorld(*stone);
    auto blasts = std::make_shared<int>(0);
    auto hurt = std::make_shared<float>(0.0f);
    MobsHost host;
    host.explode = [blasts](double, double, double, float) { ++*blasts; };
    host.hurtPlayer = [hurt](float amount, double, double, float) { *hurt = amount; };
    Mobs mobs(std::move(host), 3);
    Mob* creeper = mobs.spawn("creeper", 0.5, 0.0, 0.5, false);
    LCHECK(creeper != nullptr);
    if (creeper == nullptr) return;
    const int id = creeper->id;
    MobTick in;
    in.level = &level;
    in.player = {3.0, 0.0, 0.5};  // two and a half blocks: inside the three the fuse needs
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dayTime = 18000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    int wentOff = -1;
    for (int t = 1; t <= 40; ++t) {
        mobs.tick(in);
        if (*blasts > 0) {
            wentOff = t;
            break;
        }
        LCHECK(mobs.find(id) != nullptr);
    }
    std::printf("  a creeper two and a half blocks off went off on tick %d, for %.1f\n", wentOff, static_cast<double>(*hurt));
    LCHECK(wentOff == 30);  // (the fuse starts at 0 and goes off as it reaches 30)
    LCHECK(*hurt > 5.0f);
    LCHECK(mobs.find(id) == nullptr);  // (gone at once: no drops, no death animation)
    for (int t = 0; t < 20; ++t) mobs.tick(in);
    LCHECK(*blasts == 1);
}

// A zombie after a player who stands on a one-block ledge: it walks to the step, jumps it (a step of 0.6 cannot climb a whole block) and strikes when it is in reach.
void testMobChase() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    for (int z = -6; z <= 6; ++z) {
        for (int x = 3; x <= 12; ++x) level.setBlock(x, 0, z, *stone);
    }
    auto hits = std::make_shared<int>(0);
    MobsHost host;
    host.hurtPlayer = [hits](float, double, double, float) { ++*hits; };
    Mobs mobs(std::move(host), 5);
    Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, false);
    LCHECK(zombie != nullptr);
    if (zombie == nullptr) return;
    const int id = zombie->id;
    MobTick in;
    in.level = &level;
    in.player = {8.5, 1.0, 0.5};
    in.playerEyeY = 2.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dayTime = 18000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    int climbed = -1;
    for (int t = 1; t <= 400; ++t) {
        mobs.tick(in);
        const Mob* m = mobs.find(id);
        if (m == nullptr) break;
        if (climbed < 0 && m->y > 0.9) climbed = t;
        if (*hits > 0) break;
    }
    std::printf("  a zombie climbed the ledge on tick %d and hit the player %d time(s)\n", climbed, *hits);
    LCHECK(climbed > 0);
    LCHECK(*hits > 0);
}
