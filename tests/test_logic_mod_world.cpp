// world/mod_world.hpp: what a mod may write and ask of the world, on its own - no game files, no graphics card, no session. The fill's five modes, the
// whole-box check that keeps half a wall from being built, the volume and power caps that keep one call from freezing the client, the ray, the top of a
// column, the block tables' facts, and the events a mod hears of. Every write is checked against the level it was given: this is the logic, not the
// wiring (GameSession::modWorld fills the host with the world's own systems).
#include "test_logic.hpp"

#include "falcon/world/block_render.hpp"  // (the six faces of a block, which a ray hit reports)
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/mod_world.hpp"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace falcon;

namespace {

// Chunks cx0..cx1 of stone with the ground at y = -1 and air above: a floor to stand a ray on, and room to fill.
Level boxWorld(Block solid, int from = -1, int to = 1) {
    Level level;
    for (int cz = from; cz <= to; ++cz) {
        for (int cx = from; cx <= to; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(solid);  // y -64 to -1
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

// What a mod did: the events it emitted, and the numbers the host was asked for.
struct Told {
    int placed = 0, broken = 0, exploded = 0;
    float power = 0.0f;
    int blocks = 0;
    std::string lastPlaced, lastBroken;
    int lastItemCount = 0;
    int soundCount = 0;
};

// A world whose writes go straight into the level (which is what GameSession::setBlock does, and all a test can check), and whose bang is a number.
// The level is captured by its address, not by a reference: the world outlives this function.
ModWorld makeWorld(Level& level, const BlockRegistry& registry, Told& told) {
    Level* const levelPtr = &level;
    ModWorldHost host;
    host.setBlock = [levelPtr](int x, int y, int z, Block state) { return levelPtr->setBlock(x, y, z, state); };
    host.breakBlock = [levelPtr](int x, int y, int z) { return levelPtr->setBlock(x, y, z, Block::Air); };
    host.explode = [&told](double, double, double, float power, bool) {
        told.power = power;
        return told.blocks;
    };
    host.summonMob = [](const std::string& type, double, double, double) -> int { return type == "zombie" ? 42 : 0; };
    host.spawnItem = [&told](const ItemStack& stack, double, double, double) -> int {
        told.lastItemCount = stack.count;
        return 7;
    };
    host.sound = [&told](const std::string&, float, float, double, double, double) { ++told.soundCount; };
    host.light = [](int, int, int, int& sky, int& block) {
        sky = 15;
        block = 3;
    };
    host.biome = [](int, int, int, std::string& name) {
        name = "minecraft:plains";
        return true;
    };
    host.player = [] {
        ModPlayerLook look;
        look.x = 1.5;
        look.y = 2.0;
        look.z = 3.5;
        look.eye = {1.5, 3.62, 3.5};
        look.look = {0.0, 0.0, 1.0};
        look.yaw = 0.0f;
        look.pitch = 0.0f;
        return look;
    };
    host.dimension = [] { return 0; };
    host.dimensionLoaded = [](int dimension) { return dimension == 0; };
    ModWorld world(level, registry, std::move(host));
    ModWorldEvents events;
    events.blockPlaced = [&told](int, int, int, const std::string& block) {
        ++told.placed;
        told.lastPlaced = block;
    };
    events.blockBroken = [&told](int, int, int, const std::string& block) {
        ++told.broken;
        told.lastBroken = block;
    };
    events.exploded = [&told](double, double, double, float power, int blocks) {
        ++told.exploded;
        told.power = power;
        told.blocks = blocks;
    };
    world.setEvents(std::move(events));
    return world;
}

const BlockRegistry& testBlocks() { return blockRegistry(); }

Block stone() { return *testBlocks().find("stone"); }
Block dirt() { return *testBlocks().find("dirt"); }
Block airIsAir() { return *testBlocks().find("air"); }

}  // namespace

void testModWorld() {
    installBlockRegistry(BlockRegistry::makeMinimal());  // (spawnItem and the block tables read the installed registry)
    installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry()));
    const BlockRegistry& registry = blockRegistry();

    // ---- what may be written at all, and what is refused before anything is ----
    {
        Level level = boxWorld(stone());
        Told told;
        ModWorld world = makeWorld(level, registry, told);
        ModBlockState cell;
        LCHECK(world.setBlock(0, kMaxY, 0, "stone").status == ModWorldStatus::OutOfWorld);
        LCHECK(world.setBlock(0, kMinY - 1, 0, "stone").status == ModWorldStatus::OutOfWorld);
        LCHECK(world.setBlock(500, 0, 500, "stone").status == ModWorldStatus::NotLoaded);
        LCHECK(world.setBlock(0, 0, 0, "no_such_block").status == ModWorldStatus::UnknownBlock);
        LCHECK(world.blockAt(0, 0, 0, cell) && cell.name == "minecraft:air");  // (a loaded chunk knows its air)
        LCHECK(world.setBlock(0, 0, 0, "minecraft:stone").ok());
        LCHECK(world.blockAt(0, 0, 0, cell) && cell.state == stone());
        LCHECK(told.placed == 1 && told.lastPlaced == "minecraft:stone");
        LCHECK(world.setBlock(0, 0, 0, "stone").changed == 0);  // (already that block: nothing changed, nothing told)
        LCHECK(told.placed == 1);
        // A write of air takes a block away, and tells which one it took.
        LCHECK(world.setBlock(0, 0, 0, "air").changed == 1);
        LCHECK(told.broken == 1 && told.lastBroken == "minecraft:stone");
        LCHECK(world.blockAt(0, 0, 0, cell) && cell.name == "minecraft:air");
    }

    // ---- the fill's modes, on a floor of stone with air above it ----
    {
        Level level = boxWorld(stone());
        Told told;
        ModWorld world = makeWorld(level, registry, told);
        // replace: a 3 x 3 x 3 box of dirt, all 27 cells.
        const ModWorldResult filled = world.fill(0, 0, 0, 2, 2, 2, "dirt");
        LCHECK(filled.ok() && filled.changed == 27);
        LCHECK(told.placed == 27);
        LCHECK(level.block(1, 1, 1) == dirt());
        LCHECK(world.fill(0, 0, 0, 2, 2, 2, "dirt").changed == 0);  // (nothing left to do)
        // keep: only into air. Over the box of dirt nothing, above it everything.
        LCHECK(world.fill(0, 0, 0, 2, 2, 2, "stone", FillMode::Keep).changed == 0);
        LCHECK(world.fill(0, 3, 0, 2, 4, 2, "stone", FillMode::Keep).changed == 18);
        // outline: the shell only, the middle of the box left as it was.
        LCHECK(world.fill(0, 6, 0, 2, 8, 2, "dirt", FillMode::Outline).changed == 26);
        LCHECK(level.block(1, 7, 1) == airIsAir());
        LCHECK(level.block(0, 6, 0) == dirt() && level.block(2, 8, 2) == dirt());
        // hollow: the shell of a solid box, and air inside (all 27 cells change: 26 walls, and the middle one cleared).
        LCHECK(world.fill(0, 10, 0, 2, 12, 2, "stone").changed == 27);
        LCHECK(world.fill(0, 10, 0, 2, 12, 2, "dirt", FillMode::Hollow).changed == 27);
        LCHECK(level.block(1, 11, 1) == airIsAir());
        LCHECK(level.block(0, 10, 0) == dirt());
        // replace with a filter: only the dirt of the box turns to stone.
        LCHECK(world.fill(0, 6, 0, 2, 8, 2, "stone", FillMode::Replace, "dirt").changed == 26);
        LCHECK(level.block(1, 7, 1) == airIsAir());  // (the middle was air, and the filter names dirt)
        LCHECK(level.block(0, 6, 0) == stone());
        // destroy: what stood there is broken first, so the world hears of both.
        const int brokenBefore = told.broken;
        LCHECK(world.fill(0, 0, 0, 2, 2, 2, "stone", FillMode::Destroy).changed == 27);
        LCHECK(told.broken - brokenBefore == 27);
        LCHECK(level.block(1, 1, 1) == stone());
    }

    // ---- the caps, and the whole-box check ----
    {
        Level level = boxWorld(stone(), -2, 2);
        Told told;
        ModWorld world = makeWorld(level, registry, told);
        // 40 x 33 x 33 = 43,560 cells, over the game's own 32,768: refused whole, nothing written.
        LCHECK(world.fill(0, 0, 0, 39, 32, 32, "stone").status == ModWorldStatus::TooBig);
        LCHECK(told.placed == 0);
        LCHECK(level.block(0, 0, 0) == airIsAir());
        // A box that reaches into a chunk that is not loaded is refused whole too: not one column of it is standing afterwards.
        Level lonely = boxWorld(stone(), 0, 0);  // chunks 0: x and z 0..15
        Told lonelyTold;
        ModWorld lonelyWorld = makeWorld(lonely, registry, lonelyTold);
        LCHECK(lonelyWorld.fill(14, 0, 14, 17, 2, 17, "stone").status == ModWorldStatus::NotLoaded);
        LCHECK(lonelyTold.placed == 0);
        LCHECK(lonely.block(14, 0, 14) == airIsAir() && lonely.block(15, 2, 15) == airIsAir());
        // An explosion over the cap, and one in a chunk that is not there.
        LCHECK(world.explode(0.5, 1.0, 0.5, kModMaxExplosionPower + 1.0f, false).status == ModWorldStatus::TooBig);
        LCHECK(world.explode(500.0, 1.0, 500.0, 4.0f, false).status == ModWorldStatus::NotLoaded);
        LCHECK(told.exploded == 0);
        // A bang of a legal power reaches the world's physics, is counted and told.
        told.blocks = 12;
        const ModWorldResult bang = world.explode(0.5, 1.0, 0.5, 4.0f, true);
        LCHECK(bang.ok() && bang.changed == 12);
        LCHECK(told.exploded == 1 && told.power == 4.0f && told.blocks == 12);
        // A ray reach over the cap is clamped to it rather than refused: 100 blocks away, nothing is met through a 64 block look.
        ModRayHit far;
        LCHECK(world.raycast({0.5, 100.0, 0.5}, {0.0, -1.0, 0.0}, 1000.0, far) == false);
        LCHECK(world.raycast({0.5, 60.0, 0.5}, {0.0, -1.0, 0.0}, 1000.0, far) == true);
    }

    // ---- breaking ----
    {
        Level level = boxWorld(stone());
        Told told;
        ModWorld world = makeWorld(level, registry, told);
        LCHECK(world.breakBlock(0, -1, 0).changed == 1);
        LCHECK(level.block(0, -1, 0) == airIsAir());
        LCHECK(told.broken == 1 && told.lastBroken == "minecraft:stone");
        LCHECK(world.breakBlock(0, -1, 0).changed == 0);  // (nothing there: nothing happened, and nothing was told)
        LCHECK(told.broken == 1);
        LCHECK(world.breakBlock(500, 0, 500).status == ModWorldStatus::NotLoaded);
    }

    // ---- the questions ----
    {
        Level level = boxWorld(stone());
        level.setBlock(2, 4, 2, stone());
        Told told;
        ModWorld world = makeWorld(level, registry, told);
        LCHECK(world.topAt(2, 2) == 4);   // (the block that was put there)
        LCHECK(world.topAt(5, 5) == -1);  // (the floor's own top)
        LCHECK(world.topAt(500, 500) == kMinY - 1);
        LCHECK(world.chunkLoaded(0, 0) && !world.chunkLoaded(500, 500));
        int sky = 0, block = 0;
        LCHECK(world.lightAt(0, 0, 0, sky, block) && sky == 15 && block == 3);
        LCHECK(!world.lightAt(500, 0, 500, sky, block));  // (no light of a chunk that is not there)
        std::string biome;
        LCHECK(world.biomeAt(0, 0, 0, biome) && biome == "minecraft:plains");
        ModPlayerLook look;
        LCHECK(world.player(look) && look.eye[1] == 3.62 && look.look[2] == 1.0);
        LCHECK(world.dimension() == 0 && world.dimensionLoaded(0) && !world.dimensionLoaded(1));
        // A straight line down onto the floor: the top face of the block under it, and the cell a block put there would go in.
        ModRayHit hit;
        LCHECK(world.raycast({0.5, 5.0, 0.5}, {0.0, -1.0, 0.0}, 10.0, hit));
        LCHECK(hit.x == 0 && hit.y == -1 && hit.z == 0);
        LCHECK(hit.face == kUp);  // the face of the floor that was hit
        LCHECK(hit.distance > 4.999 && hit.distance < 5.001);  // (from y = 5 to the floor's top at y = 0)
        LCHECK(hit.block.name == "minecraft:stone");
        LCHECK(hit.placePosition[0] == 0 && hit.placePosition[1] == 0 && hit.placePosition[2] == 0);
        // A direction need not be a unit vector, and nothing is met short of the floor.
        ModRayHit again;
        LCHECK(world.raycast({0.5, 5.0, 0.5}, {0.0, -7.0, 0.0}, 10.0, again) && std::fabs(again.distance - hit.distance) < 1.0e-9);
        ModRayHit nothing;
        LCHECK(!world.raycast({0.5, 5.0, 0.5}, {0.0, -1.0, 0.0}, 4.0, nothing));
        LCHECK(!world.raycast({0.5, 5.0, 0.5}, {0.0, 0.0, 0.0}, 10.0, nothing));  // (a line with no direction meets nothing)
        // A block that stands above the floor is met first, and from the side it is its side face (the block stays where it was put).
        LCHECK(world.raycast({2.5, 6.0, 2.5}, {0.0, -1.0, 0.0}, 10.0, hit) && hit.y == 4);
        LCHECK(world.raycast({2.5, 4.5, -3.0}, {0.0, 0.0, 1.0}, 10.0, hit) && hit.z == 2 && hit.face == kNorth);  // (the side that was looked at)
    }

    // ---- the block tables' facts, and the names a mod passes ----
    {
        Level level = boxWorld(stone());
        Told told;
        ModWorld world = makeWorld(level, registry, told);
        ModBlockFacts facts;
        LCHECK(world.blockFacts("stone", facts) && facts.name == "minecraft:stone");
        LCHECK(facts.hardness == 1.5f && !facts.requiresTool && facts.sound == "stone");
        LCHECK(!world.blockFacts("no_such_block", facts));
        Block state = Block::Air;
        LCHECK(!world.parseBlock("no_such_block", state));  // (a name the game does not have)
        LCHECK(world.parseBlock("oak_log", state));
        const ModBlockState described = world.describeBlock(state);
        LCHECK(described.name == "minecraft:oak_log");
        LCHECK(described.properties.size() == 1 && described.properties[0].first == "axis" && described.properties[0].second == "y");  // (its default state)
        ModBlockState missing;
        LCHECK(!world.blockAt(500, 0, 500, missing));
    }

    // ---- mobs, items, sounds ----
    {
        Level level = boxWorld(stone());
        Told told;
        ModWorld world = makeWorld(level, registry, told);
        LCHECK(world.spawnMob("zombie", 0.5, 0.0, 0.5).entityId == 42);
        LCHECK(world.spawnMob("minecraft:zombie", 0.5, 0.0, 0.5).entityId == 42);  // (the namespace is the game's own)
        LCHECK(world.spawnMob("unicorn", 0.5, 0.0, 0.5).status == ModWorldStatus::UnknownMob);
        LCHECK(world.spawnMob("zombie", 500.0, 0.0, 500.0).status == ModWorldStatus::NotLoaded);
        LCHECK(world.spawnItem("stone", 500, 0.5, 0.0, 0.5).entityId == 7);
        LCHECK(told.lastItemCount == kModMaxItemCount);  // (one stack, whatever a mod asks for)
        LCHECK(world.spawnItem("no_such_item", 1, 0.5, 0.0, 0.5).status == ModWorldStatus::UnknownItem);
        LCHECK(world.playSound("block.stone.break", 0.5, 0.0, 0.5).ok() && told.soundCount == 1);
    }
}
