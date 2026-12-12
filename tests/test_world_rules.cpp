// Rules of the world on the game's own data: how long blocks take to dig and what they drop, blocks that fall, burn and explode, redstone, and the command tree.
// (Needs the game's exported data; without it the tests say so and pass.)
#include "falcon/assets/asset_locator.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/mining.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/minecart.hpp"
#include "falcon/world/redstone.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace {
int g_failures = 0;
}

#define CHECK(expr)                                                                        \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " << #expr << '\n'; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

using namespace falcon;

// The game's command tree: what parses, what is suggested, what the usage says.
void test_commands_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto tree = CommandTree::loadFromGameData(dataDir, error);
    CHECK(tree != nullptr);
    if (!tree) {
        std::printf("  commands failed: %s\n", error.c_str());
        return;
    }
    std::vector<std::string> itemNames, blockNames;
    for (const ItemType& t : itemRegistry().items()) itemNames.push_back("minecraft:" + t.name);
    for (const BlockType& t : blocks.blocks()) blockNames.push_back("minecraft:" + t.name);
    CommandContext cheats;
    cheats.playerName = "Steve";
    cheats.cheats = true;
    cheats.names = [&](const std::string& registry) -> const std::vector<std::string>& {
        static const std::vector<std::string> none;
        return registry == "minecraft:item" ? itemNames : registry == "minecraft:block" ? blockNames : none;
    };
    CommandContext plain = cheats;
    plain.cheats = false;
    const auto parses = [&](const char* text) { return parseCommand(*tree, cheats, text).complete; };
    CHECK(parses("give @s diamond 2") && parses("give Steve minecraft:diamond_sword") && parses("gamemode creative") && parses("kill") && parses("seed"));
    CHECK(parses("tp @s ~ ~ ~") && parses("tp ~ 70 ~") && parses("teleport @s @a") && parses("setblock ~ ~-1 ~ oak_stairs[facing=east]"));
    CHECK(parses("fill 0 0 0 1 1 1 stone replace dirt") && parses("fill ~ ~ ~ ~5 ~5 ~5 glass hollow") && parses("execute as @a run say hi") && parses("gamerule random_tick_speed 0"));
    CHECK(parses("summon tnt ~ ~ ~ {fuse:20}") && parses("xp add @s 5 levels") && parses("say hello  there"));
    CHECK(!parses("give @s") && !parses("give") && !parses("gamemode") && !parses("seed ") && !parses("nonsense 1 2"));
    const CommandParse badMode = parseCommand(*tree, cheats, "gamemode foo");
    CHECK(!badMode.complete && badMode.error == "Invalid game mode 'foo'" && badMode.errorAt == 9);
    const CommandParse badItem = parseCommand(*tree, cheats, "give @s notanitem");
    CHECK(!badItem.complete && badItem.error == "Unknown item 'minecraft:notanitem'");
    const CommandParse badCount = parseCommand(*tree, cheats, "give @s stone abc");
    CHECK(!badCount.complete && badCount.error == "Expected integer");
    CHECK(parseCommand(*tree, cheats, "nonsense").error == "command.unknown.command");
    CHECK(parseCommand(*tree, cheats, "give @s").error == "command.unknown.command" && parseCommand(*tree, cheats, "give @s").errorAt == 7);
    // Without cheats only the commands anyone may use are there.
    CHECK(!parseCommand(*tree, plain, "give @s stone").complete && parseCommand(*tree, plain, "help").complete);
    // The parts of a command, for the colours and for running it.
    const CommandParse give = parseCommand(*tree, cheats, "give @s stone 5");
    CHECK(give.parts.size() == 4 && give.parts[0].node->name == "give" && !give.parts[0].node->isArgument() && give.parts[1].node->name == "targets" && give.parts[3].node->name == "count");
    CHECK(give.parts[3].start == 14 && give.parts[3].end == 15);
    // Suggestions: the words of a node, the values an argument knows, the rest of a name.
    const auto has = [](const CommandSuggestions& s, const char* what) { return std::find(s.list.begin(), s.list.end(), what) != s.list.end(); };
    const CommandSuggestions root = suggestCommands(*tree, cheats, "");
    CHECK(has(root, "give") && has(root, "gamemode") && has(root, "tp") && has(root, "help") && root.start == 0);
    CHECK(!has(suggestCommands(*tree, plain, ""), "give") && has(suggestCommands(*tree, plain, ""), "help"));
    CHECK(suggestCommands(*tree, cheats, "gamem").list == std::vector<std::string>{"gamemode"} && suggestCommands(*tree, cheats, "gamem").start == 0);
    const CommandSuggestions modes = suggestCommands(*tree, cheats, "gamemode c");
    CHECK(modes.list == std::vector<std::string>{"creative"} && modes.start == 9);
    const CommandSuggestions diamonds = suggestCommands(*tree, cheats, "give @s dia");
    CHECK(has(diamonds, "minecraft:diamond") && has(diamonds, "minecraft:diamond_pickaxe") && !has(diamonds, "minecraft:stone") && diamonds.start == 8);
    CHECK(has(suggestCommands(*tree, cheats, "give @s pick"), "minecraft:iron_pickaxe"));  // (the start of any word of the name)
    CHECK(has(suggestCommands(*tree, cheats, "setblock ~ ~ "), "~") && has(suggestCommands(*tree, cheats, "setblock ~ ~ ~ gla"), "minecraft:glass"));
    const CommandSuggestions tp = suggestCommands(*tree, cheats, "tp @s ");
    CHECK(has(tp, "@a") && has(tp, "~") && has(tp, "Steve"));  // an entity to go to, or a position
    CHECK(has(suggestCommands(*tree, cheats, "fill ~ ~ ~ ~ ~ ~ stone "), "replace") && has(suggestCommands(*tree, cheats, "execute "), "as"));
    CHECK(has(suggestCommands(*tree, cheats, "gamerule random"), "random_tick_speed") && has(suggestCommands(*tree, cheats, "gamerule keep_inventory "), "true"));
    // Usage: what could come next.
    const auto usage = commandUsage(*tree, cheats, "give @s diamond ");
    CHECK(usage.size() == 1 && usage[0] == "<count>");
    CHECK(commandUsage(*tree, cheats, "give ")[0] == "<item> [<count>]" || commandUsage(*tree, cheats, "give @s ")[0] == "<item> [<count>]");
    const CommandNode* giveNode = tree->resolve({"give"});
    CHECK(giveNode != nullptr && commandUsageLine(*tree, *giveNode, true) == "/give <targets> <item> [<count>]");
}

// Blocks that fall, burn and explode, with the game's own tables: which blocks do what, and a small world in which they do it.
void test_block_physics_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto behaviours = BlockBehaviours::loadFromGameData(dataDir, blocks, error);
    CHECK(behaviours != nullptr);
    if (!behaviours) {
        std::printf("  block behaviours failed: %s\n", error.c_str());
        return;
    }
    const auto index = [&](const char* name) { return blocks.findBlock(name).value_or(-1); };
    CHECK(behaviours->isFallable(index("sand")) && behaviours->isFallable(index("gravel")) && behaviours->isFallable(index("anvil")) &&
          behaviours->isFallable(index("white_concrete_powder")) && !behaviours->isFallable(index("stone")));
    CHECK(behaviours->isAnvil(index("chipped_anvil")) && behaviours->isTnt(index("tnt")) && behaviours->isFire(index("soul_fire")) && behaviours->isSpreadingFire(index("fire")));
    CHECK(!behaviours->isSpreadingFire(index("soul_fire")) && behaviours->concreteOf(index("white_concrete_powder")) == index("white_concrete"));
    CHECK(behaviours->igniteOdds(index("oak_planks")) == 5 && behaviours->burnOdds(index("oak_planks")) == 20);
    CHECK(behaviours->igniteOdds(index("tnt")) == 15 && behaviours->burnOdds(index("tnt")) == 100 && behaviours->burnOdds(index("oak_leaves")) == 60);
    CHECK(behaviours->igniteOdds(index("stone")) == 0);

    // A small world: one chunk, a stone floor at y = 60.
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    ItemEntities items;
    BlockPhysics* self = nullptr;
    BlockPhysics::Host host;
    int sounds = 0;
    host.setBlock = [&](int x, int y, int z, Block b) {  // (what GameSession::setBlock does: the block, then its neighbours are told)
        if (!level.setBlock(x, y, z, b)) return false;
        self->blockPlaced(x, y, z);
        static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        const BlockPhysics::Reader at = [&](int bx, int by, int bz) { return level.block(bx, by, bz); };
        for (const auto& d : kDir) {
            const Block n = level.block(x + d[0], y + d[1], z + d[2]);
            const Block now = self->afterNeighborChange(n, x + d[0], y + d[1], z + d[2], at);
            if (now != n) level.setBlock(x + d[0], y + d[1], z + d[2], now);
        }
        return true;
    };
    host.sound = [&](const std::string&, float, float, double, double, double) { ++sounds; };
    host.player = [] { return PhysicsPlayer{Aabb{8, 70, 8, 8.6, 71.8, 8.6}, 71.6, false}; };  // (near the fires: the game rule fire_spread_radius_around_player is 128)
    BlockPhysics physics(level, behaviours, items, host, 1234);
    self = &physics;

    // Sand over a hole falls and lands on the floor; the block above it follows; gravel on the floor stays.
    const Block sand = blocks.find("sand").value(), gravel = blocks.find("gravel").value();
    host.setBlock(4, 70, 4, sand);
    host.setBlock(4, 71, 4, gravel);
    host.setBlock(8, 61, 8, gravel);
    for (int i = 0; i < 120; ++i) physics.tick();
    CHECK(level.block(4, 61, 4) == sand && level.block(4, 62, 4) == gravel);  // the lower one lands first, the one above follows it down
    CHECK(level.block(4, 70, 4) == air && level.block(4, 71, 4) == air && level.block(8, 61, 8) == gravel);
    CHECK(physics.fallingBlocks().empty());

    // Concrete powder that lands in water sets.
    const Block water = blocks.find("water").value(), powder = blocks.find("white_concrete_powder").value();
    host.setBlock(10, 61, 10, water);
    host.setBlock(10, 66, 10, powder);
    for (int i = 0; i < 80; ++i) physics.tick();
    CHECK(level.block(10, 61, 10) == blocks.find("white_concrete").value() || level.block(10, 62, 10) == blocks.find("white_concrete").value());

    // TNT: a block of dirt round the middle is gone (stone would swallow the rays), and the TNT beside it is set off.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 61; y <= 70; ++y) level.setBlock(x, y, z, air);
        }
    }
    const Block dirt = blocks.find("dirt").value();
    for (int x = 5; x <= 11; ++x) {
        for (int z = 5; z <= 11; ++z) {
            for (int y = 61; y <= 66; ++y) level.setBlock(x, y, z, dirt);
        }
    }
    const Block tnt = blocks.find("tnt").value();
    level.setBlock(13, 61, 8, tnt);
    physics.explode(8.5, 63.5, 8.5, 4.0f);
    CHECK(level.block(8, 63, 8) == air && level.block(8, 64, 8) == air);   // the middle
    CHECK(level.block(8, 60, 8) == stone);  // the floor under it holds (stone: resistance 6, the rays run out)
    int dirtLeft = 0;
    for (int x = 5; x <= 11; ++x) {
        for (int z = 5; z <= 11; ++z) {
            for (int y = 61; y <= 66; ++y) dirtLeft += level.block(x, y, z) == dirt ? 1 : 0;
        }
    }
    CHECK(dirtLeft > 0 && dirtLeft < 7 * 7 * 6 - 60);  // a crater, not the whole lot
    CHECK(sounds > 0);
    // The TNT block was reached by the blast only if the rays got that far; a second explosion right beside it surely does.
    physics.explode(12.5, 61.5, 8.5, 4.0f);
    CHECK(level.block(13, 61, 8) == air && physics.primedTnt().size() == 1 && physics.primedTnt()[0].fuse >= 10 && physics.primedTnt()[0].fuse < 30);
    for (int i = 0; i < 40; ++i) physics.tick();
    CHECK(physics.primedTnt().empty());  // it went off

    // Fire: a flame next to a plank burns on for a while and, with leaves round it, they go (statistically); it cannot stand on nothing.
    const Block planks = blocks.find("oak_planks").value();
    level.setBlock(2, 61, 2, planks);
    level.setBlock(2, 62, 2, planks);
    CHECK(physics.canPlaceFireAt(3, 61, 2) && physics.canPlaceFireAt(2, 63, 2) && !physics.canPlaceFireAt(2, 62, 2) && !physics.canPlaceFireAt(14, 80, 14));
    // On a floor the flames stand on it; hanging off the side of a plank in the air they show on that side.
    CHECK(blocks.get(physics.fireStateAt(3, 61, 2), "west") == "false");
    level.setBlock(2, 70, 2, planks);
    const Block sideFire = physics.fireStateAt(3, 70, 2);
    CHECK(physics.canPlaceFireAt(3, 70, 2) && blocks.type(sideFire).name == "fire" && blocks.get(sideFire, "west") == "true" && blocks.get(sideFire, "up") == "false");
    level.setBlock(2, 70, 2, air);
    for (int attempt = 0; attempt < 12; ++attempt) {  // (a fire lives about a minute and burns what is next to it by chance: light it again until the wood goes)
        if (blocks.isAir(level.block(3, 61, 2))) host.setBlock(3, 61, 2, physics.fireStateAt(3, 61, 2));
        for (int i = 0; i < 400; ++i) physics.tick();
    }
    int planksLeft = (level.block(2, 61, 2) == planks ? 1 : 0) + (level.block(2, 62, 2) == planks ? 1 : 0);
    CHECK(planksLeft < 2);  // wood next to a fire for minutes does not survive

    // A fire with nothing to stand on or burn goes out when its floor goes.
    level.setBlock(12, 61, 12, stone);
    host.setBlock(12, 62, 12, physics.fireStateAt(12, 62, 12));
    CHECK(blocks.type(level.block(12, 62, 12)).name == "fire");
    host.setBlock(12, 61, 12, air);
    const BlockPhysics::Reader at = [&](int x, int y, int z) { return level.block(x, y, z); };
    CHECK(physics.afterNeighborChange(level.block(12, 62, 12), 12, 62, 12, at) == air);
}

// How long blocks take to dig and what they drop, from the game's tags and loot tables.
void test_mining_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks, const ItemRegistry& items) {
    const BlockTags tags(dataDir / "data" / "minecraft" / "tags" / "block", blocks);
    const MiningRules mining(blocks, tags);
    const BlockLoot loot(dataDir, blocks);
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto stack = [&](const char* name) {
        const auto item = items.find(name);
        CHECK(item.has_value());
        return item ? ItemStack(*item, 1) : ItemStack();
    };
    const ItemStack hand, wooden = stack("wooden_pickaxe"), iron = stack("iron_pickaxe"), diamond = stack("diamond_pickaxe"), shears = stack("shears");
    const auto near = [](float a, float c) { return std::fabs(a - c) < 1.0e-5f * std::max(1.0f, std::fabs(c)); };
    // Tags follow other tags: #minecraft:logs holds oak logs through #minecraft:oak_logs.
    CHECK(tags.contains("#minecraft:logs", static_cast<std::size_t>(*blocks.findBlock("oak_log"))));
    CHECK(tags.contains("minecraft:mineable/pickaxe", static_cast<std::size_t>(*blocks.findBlock("stone"))));
    CHECK(!tags.contains("#minecraft:mineable/pickaxe", static_cast<std::size_t>(*blocks.findBlock("dirt"))));
    // Dirt (hardness 0.5) by hand: no tool is needed, and a shovel is faster. Stone (1.5): the pickaxe is the right tool, by hand it is 100 not 30.
    const Block dirt = b("dirt"), stone = b("stone");
    CHECK(mining.correctForDrops(hand, dirt) && near(mining.progressPerTick(hand, dirt, true, false), 1.0f / 0.5f / 30.0f));
    CHECK(!mining.correctForDrops(hand, stone) && near(mining.progressPerTick(hand, stone, true, false), 1.0f / 1.5f / 100.0f));
    CHECK(mining.correctForDrops(wooden, stone) && near(mining.progressPerTick(wooden, stone, true, false), 2.0f / 1.5f / 30.0f));
    CHECK(near(mining.progressPerTick(iron, stone, true, false), 6.0f / 1.5f / 30.0f));
    CHECK(near(mining.progressPerTick(wooden, stone, false, false), 2.0f / 1.5f / 30.0f / 5.0f));  // in the air: a fifth
    // Haste and mining fatigue reach the dig speed as the one multiplier the player's effects hand it (Player.getDigSpeed): haste I is 1.2 times.
    CHECK(near(mining.progressPerTick(wooden, stone, true, false, 1.2f), 2.0f / 1.5f / 30.0f * 1.2f));
    CHECK(near(mining.progressPerTick(wooden, stone, true, false, 0.3f), 2.0f / 1.5f / 30.0f * 0.3f));
    // Iron ore needs a stone pickaxe; a wooden one digs it at its speed but gets no drops. Obsidian wants diamond. Bedrock never breaks; a flower is instant.
    CHECK(!mining.correctForDrops(wooden, b("iron_ore")) && mining.correctForDrops(stack("stone_pickaxe"), b("iron_ore")));
    CHECK(!mining.correctForDrops(iron, b("obsidian")) && mining.correctForDrops(diamond, b("obsidian")));
    CHECK(mining.progressPerTick(diamond, b("bedrock"), true, false) == 0.0f);
    CHECK(mining.progressPerTick(hand, b("poppy"), true, false) >= 1.0f);
    CHECK(destroyStage(0.0f) == -1 && destroyStage(0.05f) == 0 && destroyStage(0.55f) == 5 && destroyStage(0.99f) == 9);
    // Loot: stone gives cobblestone, grass block gives dirt, a log gives itself, leaves give nothing by hand and themselves with shears.
    std::mt19937 random(7);
    const auto only = [&](const std::vector<ItemStack>& drops, const char* name, int count) {
        return drops.size() == 1 && drops[0].item == *items.find(name) && drops[0].count == count;
    };
    CHECK(only(loot.drops(stone, wooden, random), "cobblestone", 1));
    CHECK(only(loot.drops(b("grass_block[snowy=false]"), hand, random), "dirt", 1));
    CHECK(only(loot.drops(b("oak_log[axis=y]"), hand, random), "oak_log", 1));
    CHECK(only(loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), shears, random), "oak_leaves", 1));
    int leafDrops = 0;
    for (int i = 0; i < 400; ++i) leafDrops += loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), hand, random).empty() ? 0 : 1;
    CHECK(leafDrops > 0 && leafDrops < 100);  // a sapling, sticks or an apple now and then (a few in a hundred)
    CHECK(loot.drops(b("bedrock"), diamond, random).empty());
    // A slab: two slabs when it is double.
    CHECK(only(loot.drops(b("oak_slab[type=double,waterlogged=false]"), hand, random), "oak_slab", 2));
    CHECK(only(loot.drops(b("oak_slab[type=bottom,waterlogged=false]"), hand, random), "oak_slab", 1));
    // Silk touch: a block broken with it gives itself instead of its loot table (the tables' minecraft:tool/can_silk_touch predicate,
    // which is a match_tool over the item's enchantments) — and glass, which gives nothing by hand at all.
    ItemStack silk = stack("diamond_pickaxe");
    applyEnchantment(silk, "minecraft:silk_touch", 1);
    CHECK(only(loot.drops(stone, silk, random), "stone", 1));
    CHECK(only(loot.drops(b("grass_block[snowy=false]"), silk, random), "grass_block", 1));
    CHECK(only(loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), silk, random), "oak_leaves", 1));
    CHECK(loot.drops(b("glass"), hand, random).empty());
    CHECK(only(loot.drops(b("glass"), silk, random), "glass", 1));
    // Fortune is read from the tool by the tables themselves: a melon's 3..7 gains up to three more (uniform_bonus_count, limited to 9),
    // gravel's flint goes from a tenth to certain (table_bonus, 0.1 .. 1.0), and an ore's count multiplies (ore_drops).
    ItemStack fortune = stack("diamond_pickaxe");
    applyEnchantment(fortune, "minecraft:fortune", 3);
    int plainMelons = 0, luckyMelons = 0;
    for (int i = 0; i < 200; ++i) {
        const std::vector<ItemStack> plain = loot.drops(b("melon"), hand, random);
        const std::vector<ItemStack> lucky = loot.drops(b("melon"), fortune, random);
        plainMelons += plain.empty() ? 0 : plain[0].count;
        luckyMelons += lucky.empty() ? 0 : lucky[0].count;
    }
    CHECK(plainMelons > 200 * 3 && plainMelons < 200 * 7);
    CHECK(luckyMelons > plainMelons);
    int plainFlint = 0, luckyFlint = 0;
    for (int i = 0; i < 200; ++i) {
        const std::vector<ItemStack> plain = loot.drops(b("gravel"), hand, random);
        const std::vector<ItemStack> lucky = loot.drops(b("gravel"), fortune, random);
        plainFlint += (!plain.empty() && plain[0].type().name == "flint") ? 1 : 0;
        luckyFlint += (!lucky.empty() && lucky[0].type().name == "flint") ? 1 : 0;
    }
    CHECK(plainFlint > 0 && plainFlint < 60);  // (about a tenth)
    CHECK(luckyFlint == 200);                  // (certain at level III)
    int plainCopper = 0, luckyCopper = 0;
    for (int i = 0; i < 200; ++i) {
        const std::vector<ItemStack> plain = loot.drops(b("copper_ore"), hand, random);
        const std::vector<ItemStack> lucky = loot.drops(b("copper_ore"), fortune, random);
        plainCopper += plain.empty() ? 0 : plain[0].count;
        luckyCopper += lucky.empty() ? 0 : lucky[0].count;
    }
    CHECK(plainCopper > 200 * 2 && plainCopper < 200 * 5);
    CHECK(luckyCopper > plainCopper);
}

// Redstone: a lever through dust and a repeater to a lamp, a button's pulse, a door, TNT, a pressure plate and an observer.
void test_redstone_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto get = [&](int x, int y, int z, const char* property) { return std::string(blocks.get(level.block(x, y, z), property)); };
    Redstone* self = nullptr;
    bool plateInside = false;
    int primed = 0;
    int dispensed = 0;
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        if (!level.setBlock(x, y, z, block)) return false;
        self->blockChanged(x, y, z);
        return true;
    };
    host.primeTnt = [&](int, int, int) { ++primed; };
    host.dispense = [&](int, int, int) { ++dispensed; };
    host.entityInside = [&](const Aabb&, bool) { return plateInside; };
    Redstone redstone(level, host, 5);
    self = &redstone;
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, b(text)); };

    // A lever on the floor, four pieces of dust, a repeater (its input is on the west, where the dust is) and a lamp on its output side.
    put(8, 61, 2, "redstone_lamp");
    put(7, 61, 2, "repeater[facing=west,delay=1]");
    for (int x = 3; x <= 6; ++x) put(x, 61, 2, "redstone_wire");
    CHECK(get(3, 61, 2, "power") == "0" && get(8, 61, 2, "lit") == "false");
    put(2, 61, 2, "lever[face=floor,facing=east,powered=false]");
    CHECK(redstone.use(2, 61, 2) && get(2, 61, 2, "powered") == "true");  // a click on the lever
    CHECK(get(3, 61, 2, "power") == "15" && get(4, 61, 2, "power") == "14" && get(5, 61, 2, "power") == "13" && get(6, 61, 2, "power") == "12");  // the dust loses one a block
    CHECK(get(7, 61, 2, "powered") == "false");  // the repeater has not answered yet
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(7, 61, 2, "powered") == "true" && get(8, 61, 2, "lit") == "true");  // two ticks later it has, and the lamp is on
    CHECK(redstone.use(2, 61, 2) && get(2, 61, 2, "powered") == "false");
    for (int i = 0; i < 12; ++i) redstone.tick();
    CHECK(get(3, 61, 2, "power") == "0" && get(6, 61, 2, "power") == "0" && get(7, 61, 2, "powered") == "false" && get(8, 61, 2, "lit") == "false");

    // A button gives a pulse: 20 ticks for stone.
    put(3, 61, 8, "redstone_lamp");
    put(2, 61, 8, "stone_button[face=floor,facing=north,powered=false]");
    CHECK(redstone.use(2, 61, 8) && get(2, 61, 8, "powered") == "true" && get(3, 61, 8, "lit") == "true");
    for (int i = 0; i < 19; ++i) redstone.tick();
    CHECK(get(2, 61, 8, "powered") == "true");
    for (int i = 0; i < 8; ++i) redstone.tick();
    CHECK(get(2, 61, 8, "powered") == "false" && get(3, 61, 8, "lit") == "false");

    // A door opens with power, both halves, and shuts when it goes.
    put(12, 61, 2, "oak_door[facing=east,half=lower,hinge=left,open=false,powered=false]");
    put(12, 62, 2, "oak_door[facing=east,half=upper,hinge=left,open=false,powered=false]");
    put(12, 61, 3, "redstone_block");
    CHECK(get(12, 61, 2, "open") == "true" && get(12, 62, 2, "open") == "true" && get(12, 61, 2, "powered") == "true");
    host.setBlock(12, 61, 3, air);
    CHECK(get(12, 61, 2, "open") == "false" && get(12, 62, 2, "open") == "false");
    CHECK(redstone.use(12, 61, 2) && get(12, 61, 2, "open") == "true" && get(12, 62, 2, "open") == "true");  // by hand
    put(12, 61, 5, "iron_door[facing=east,half=lower,hinge=left,open=false,powered=false]");
    CHECK(!redstone.use(12, 61, 5));  // an iron door does not answer to a hand

    // TNT next to a block of redstone is lit.
    put(14, 61, 2, "tnt");
    put(14, 61, 3, "redstone_block");
    CHECK(primed == 1 && level.block(14, 61, 2) == air);

    // A dispenser fires once on the rising edge of a signal, four ticks later, and not again while the signal is held.
    put(10, 61, 6, "dispenser[facing=north]");
    CHECK(dispensed == 0 && get(10, 61, 6, "triggered") == "false");
    put(10, 61, 7, "redstone_block");
    CHECK(dispensed == 0 && get(10, 61, 6, "triggered") == "true");  // (the signal is taken and a tick is put four ticks out)
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(dispensed == 0);
    redstone.tick();
    CHECK(dispensed == 1);
    for (int i = 0; i < 10; ++i) redstone.tick();
    CHECK(dispensed == 1);  // (a signal that stays on does not fire it again)
    host.setBlock(10, 61, 7, air);
    CHECK(get(10, 61, 6, "triggered") == "false");
    put(10, 61, 7, "redstone_block");
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(dispensed == 2);  // (a second rising edge does)
    // A dropper goes off the same way (DropperBlock inherits the dispenser's edge).
    put(10, 61, 9, "dropper[facing=north]");
    put(10, 61, 10, "redstone_block");
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(dispensed == 3);

    // A pressure plate under a lamp's neighbour: pressed while something stands on it.
    put(4, 61, 11, "redstone_lamp");
    put(5, 61, 11, "oak_pressure_plate[powered=false]");
    plateInside = true;
    redstone.tick();
    CHECK(get(5, 61, 11, "powered") == "true" && get(4, 61, 11, "lit") == "true");
    plateInside = false;
    for (int i = 0; i < 6; ++i) redstone.tick();
    CHECK(get(5, 61, 11, "powered") == "false" && get(4, 61, 11, "lit") == "false");

    // An observer gives a two tick pulse when what it looks at changes.
    put(9, 61, 12, "observer[facing=north,powered=false]");
    CHECK(get(9, 61, 12, "powered") == "false");
    put(9, 61, 11, "stone");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(9, 61, 12, "powered") == "true");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(9, 61, 12, "powered") == "false");

    // A torch is lit, and goes out when the block it stands on is powered (an inverter).
    put(1, 61, 14, "redstone_block");
    put(1, 62, 14, "redstone_torch[lit=true]");
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(get(1, 62, 14, "lit") == "false");  // a block of redstone gives its signal to the torch on it, which goes out
    put(3, 61, 14, "stone");
    put(3, 62, 14, "redstone_torch[lit=true]");
    put(4, 61, 14, "lever[face=wall,facing=east,powered=false]");  // on the east side of the stone block (facing away from it)
    CHECK(redstone.use(4, 61, 14));
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(get(3, 62, 14, "lit") == "false");  // the lever powers the stone block strongly, so the torch on top goes out

    // A detector rail gives 15 to what is beside it while a cart stands on it: the cart is what sets the rail's own "powered" property
    // (GameSession::pressDetectorRail), so setting the property here is what the cart would do.
    put(2, 61, 10, "redstone_lamp");
    put(1, 61, 10, "detector_rail[powered=false,shape=north_south]");
    CHECK(get(2, 61, 10, "lit") == "false");
    put(1, 61, 10, "detector_rail[powered=true,shape=north_south]");
    CHECK(get(2, 61, 10, "lit") == "true");
    put(1, 61, 10, "detector_rail[powered=false,shape=north_south]");
    for (int i = 0; i < 5; ++i) redstone.tick();  // (a lamp goes out four ticks after it loses its power, as RedstoneLampBlock does)
    CHECK(get(2, 61, 10, "lit") == "false");
}


// The enchantments of the game's own data: the effect components Falcon now reads (the attributes respiration, aqua affinity, depth strider,
// swift sneak, soul speed and sweeping edge move; thorns' chance and damage; fire aspect's ignite; knockback; the fishing bonuses; the two
// curses), and the entity tags smite and impaling ask the species about.
void test_enchantments_real(const std::filesystem::path& dataDir, const ItemRegistry& items) {
    std::string error;
    const auto registry = EnchantmentRegistry::loadFromGameData(dataDir, items, error);
    CHECK(registry != nullptr);
    if (!registry) {
        std::printf("  enchantments failed: %s\n", error.c_str());
        return;
    }
    CHECK(registry->all().size() >= 40);  // (the 43 files of data/minecraft/enchantment)
    const auto near = [](float a, float b) { return std::fabs(a - b) < 1.0e-4f * std::max(1.0f, std::fabs(b)); };
    const auto item = [&](const char* name) {
        const auto found = items.find(name);
        CHECK(found.has_value());
        return ItemStack(found ? *found : Item::Air, 1);
    };
    ItemStack helmet = item("iron_helmet");
    applyEnchantment(helmet, "minecraft:respiration", 3);
    applyEnchantment(helmet, "minecraft:aqua_affinity", 1);
    applyEnchantment(helmet, "minecraft:depth_strider", 3);
    applyEnchantment(helmet, "minecraft:soul_speed", 2);
    applyEnchantment(helmet, "minecraft:frost_walker", 2);
    ItemStack leggings = item("iron_leggings");
    applyEnchantment(leggings, "minecraft:swift_sneak", 3);
    ItemStack chestplate = item("iron_chestplate");
    applyEnchantment(chestplate, "minecraft:thorns", 3);
    applyEnchantment(chestplate, "minecraft:binding_curse", 1);
    ItemStack sword = item("iron_sword");
    applyEnchantment(sword, "minecraft:knockback", 2);
    applyEnchantment(sword, "minecraft:fire_aspect", 2);
    applyEnchantment(sword, "minecraft:sweeping_edge", 3);
    applyEnchantment(sword, "minecraft:vanishing_curse", 1);
    ItemStack rod = item("fishing_rod");
    applyEnchantment(rod, "minecraft:luck_of_the_sea", 3);
    applyEnchantment(rod, "minecraft:lure", 3);
    ItemStack mace = item("mace");
    applyEnchantment(mace, "minecraft:density", 3);
    // The attributes: respiration's +1 oxygen_bonus a level, aqua affinity's all of the submerged speed back, a third a level of water
    // movement, 0.15 a level of sneaking speed, soul speed's movement speed and efficiency, and sweeping edge's 3/4.
    CHECK(near(enchantmentAttribute(helmet, "oxygen_bonus", 0.0f, *registry), 3.0f));
    CHECK(near(enchantmentAttribute(helmet, "submerged_mining_speed", 0.2f, *registry), 1.0f));
    CHECK(near(enchantmentAttribute(helmet, "water_movement_efficiency", 0.0f, *registry), 1.0f));
    CHECK(near(enchantmentAttribute(leggings, "sneaking_speed", 0.3f, *registry), 0.75f));
    CHECK(near(enchantmentAttribute(helmet, "movement_speed", 0.0f, *registry), 0.0405f + 0.0105f));
    CHECK(near(enchantmentAttribute(helmet, "movement_efficiency", 0.0f, *registry), 1.0f));
    CHECK(near(enchantmentAttribute(sword, "sweeping_damage_ratio", 0.0f, *registry), 0.75f));
    CHECK(near(enchantmentAttribute(item("iron_sword"), "sweeping_damage_ratio", 0.0f, *registry), 0.0f));
    // The "add" effects and the post_attack ones.
    CHECK(near(enchantmentEffectValue(sword, "minecraft:knockback", *registry), 2.0f));
    CHECK(near(enchantmentEffectValue(rod, "minecraft:fishing_luck_bonus", *registry), 3.0f));
    CHECK(near(enchantmentEffectValue(rod, "minecraft:fishing_time_reduction", *registry), 15.0f));
    CHECK(near(enchantmentEffectValue(mace, "minecraft:smash_damage_per_fallen_block", *registry), 1.5f));
    CHECK(near(enchantmentIgniteSeconds(sword, *registry), 8.0f));
    // Thorns: 0.15 + 0.15 a level, the data's 1 to 5 damage, two points of wear.
    const std::optional<ThornsReply> thorns = enchantmentThorns(chestplate, *registry);
    CHECK(thorns.has_value() && near(thorns->chance, 0.45f) && thorns->minDamage == 1.0f && thorns->maxDamage == 5.0f && thorns->itemDamage == 2);
    // Frost walker: frosted ice, in a disc of 4 at level II.
    const std::optional<FrostWalker> frost = enchantmentFrostWalker(helmet, *registry);
    CHECK(frost.has_value() && frost->block == "frosted_ice" && near(frost->radius, 4.0f));
    // The curses' flags (and that they are tagged as curses).
    CHECK(enchantmentKeepsArmorOn(chestplate, *registry));
    CHECK(enchantmentDestroysOnDeath(sword, *registry));
    CHECK(!enchantmentDestroysOnDeath(chestplate, *registry));
    CHECK(registry->find("minecraft:binding_curse") != nullptr && registry->find("minecraft:binding_curse")->curse);
    CHECK(registry->find("minecraft:vanishing_curse") != nullptr && registry->find("minecraft:vanishing_curse")->curse);
    // The protection family over the game's own data: the plain protection for any kind the game hurts with, projectile protection only
    // for a shot, blast protection only for a bang, and nothing at all for the void.
    ItemStack protections = item("diamond_chestplate");
    applyEnchantment(protections, "minecraft:protection", 4);
    CHECK(enchantmentProtection({protections}, DamageKind::Generic, *registry) == 4);
    CHECK(enchantmentProtection({protections}, DamageKind::Projectile, *registry) == 4);
    CHECK(enchantmentProtection({protections}, DamageKind::Explosion, *registry) == 4);
    CHECK(enchantmentProtection({protections}, DamageKind::OutOfWorld, *registry) == 0);
    ItemStack projectileGuard = item("iron_chestplate");
    applyEnchantment(projectileGuard, "minecraft:projectile_protection", 4);
    CHECK(enchantmentProtection({projectileGuard}, DamageKind::Projectile, *registry) == 8);
    CHECK(enchantmentProtection({projectileGuard}, DamageKind::Generic, *registry) == 0);
    ItemStack blastGuard = item("iron_chestplate");
    applyEnchantment(blastGuard, "minecraft:blast_protection", 4);
    CHECK(enchantmentProtection({blastGuard}, DamageKind::Explosion, *registry) == 8);
    CHECK(enchantmentProtection({blastGuard}, DamageKind::Projectile, *registry) == 0);
    // Smite's tag and impaling's (the aquatic: guardians, squid and fish, not the drowned): the species a trident's impaling bites.
    CHECK(registry->entityTag("sensitive_to_smite", "zombie"));
    CHECK(registry->entityTag("sensitive_to_impaling", "guardian"));
    CHECK(!registry->entityTag("sensitive_to_impaling", "zombie"));
    ItemStack trident = item("trident");
    applyEnchantment(trident, "minecraft:impaling", 3);
    CHECK(near(enchantmentAttackBonus(trident, "guardian", *registry), 7.5f));
    CHECK(enchantmentAttackBonus(trident, "zombie", *registry) == 0.0f);
}

// The fishing rod's loot: gameplay/fishing.json and the fish, junk and treasure tables it rolls. The categories are the game's own
// weights (junk 10, fish 85, treasure 5 only over open water), so the test counts what a thousand bites give each way.
void test_fishing_loot_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks, const ItemRegistry& items) {
    const BlockLoot loot(dataDir, blocks);
    std::mt19937 random(31);
    const auto rolled = [&](bool openWater) {
        int fish = 0, junk = 0, treasure = 0, empty = 0;
        const std::initializer_list<const char*> kFish = {"cod", "salmon", "tropical_fish", "pufferfish"};
        const std::initializer_list<const char*> kTreasure = {"name_tag", "saddle", "bow", "book", "nautilus_shell"};
        for (int i = 0; i < 2000; ++i) {
            const std::vector<ItemStack> caught = loot.roll("gameplay/fishing", random, 0.0f, openWater);
            if (caught.empty()) {
                ++empty;
                continue;
            }
            const std::string& name = caught[0].type().name;
            bool known = false;
            for (const char* f : kFish) known = known || name == f;
            if (known) {
                ++fish;
                continue;
            }
            bool treasureItem = false;
            for (const char* t : kTreasure) treasureItem = treasureItem || name == t;
            if (treasureItem) {
                ++treasure;
                continue;
            }
            ++junk;
        }
        return std::array<int, 4>{fish, junk, treasure, empty};
    };
    const std::array<int, 4> shore = rolled(false);   // a puddle, or a bobber over the sea floor
    const std::array<int, 4> open = rolled(true);     // open water: the treasure entries are in the draw
    CHECK(shore[3] == 0 && open[3] == 0);            // every bite gives something
    CHECK(shore[2] == 0);                            // no treasure over water that is not open
    CHECK(open[2] > 0);                              // and some over open water
    CHECK(shore[0] > 1500 && open[0] > 1500);        // fish are most of it either way
    CHECK(shore[1] > 0 && open[1] > 0);              // junk is possible either way
    CHECK(open[2] < open[0] / 4);                    // treasure stays rare
    // the fishing rod is an item the game's table names (a junk catch wears one)
    CHECK(items.find("fishing_rod").has_value());
}

// Minecarts on rails (world/minecart.hpp): the rail's shapes, a rail joining the rails beside it, a cart held on the middle of the line and
// slowed by its own friction, the push of a powered rail that redstone has lit, the hold of one that has none, the pull of a slope, and a cart
// that runs off the end of its line falling.
void test_minecart_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const RailSignal none = [](int, int, int) { return 0; };

    // The four rails, their shapes, and which of them redstone pushes or a cart presses.
    CHECK(railShapeOf(blocks, b("rail[shape=east_west]")) == RailShape::EastWest);
    CHECK(railShapeOf(blocks, b("powered_rail[powered=true,shape=north_south]")) == RailShape::NorthSouth);
    CHECK(!railShapeOf(blocks, stone).has_value() && !isRail(blocks, stone));
    CHECK(railShapeRunsAlongZ(RailShape::NorthSouth) && !railShapeRunsAlongZ(RailShape::EastWest));
    CHECK(railShapeAscends(RailShape::AscendingEast) && !railShapeAscends(RailShape::SouthEast));
    CHECK(isPoweredRail(blocks, b("activator_rail[powered=false,shape=north_south]")) && isPoweredRail(blocks, b("powered_rail[powered=false,shape=north_south]")));
    CHECK(!isPoweredRail(blocks, b("rail[shape=north_south]")) && isDetectorRail(blocks, b("detector_rail[powered=false,shape=east_west]")));

    // RailBlock.updateDir: a rail put down between rails that run east-west runs that way; one with no neighbour keeps the game's default.
    const auto at = [&](int x, int y, int z) { return level.block(x, y, z); };
    level.setBlock(2, 61, 2, b("rail[shape=east_west]"));
    level.setBlock(4, 61, 2, b("rail[shape=east_west]"));
    CHECK(blocks.get(railStateForPlacement(blocks, b("rail[shape=north_south]"), 3, 61, 2, at), "shape") == "east_west");
    CHECK(blocks.get(railStateForPlacement(blocks, b("rail[shape=east_west]"), 3, 61, 12, at), "shape") == "east_west");  // (no rail beside it)
    CHECK(blocks.get(railStateForPlacement(blocks, stone, 3, 61, 2, at), "shape") == "");  // (not a rail: left as it was)

    // A line of rails, and a cart put on it going east: the rail holds it on its line and its own friction slows it.
    for (int x = 1; x <= 10; ++x) level.setBlock(x, 61, 2, b("rail[shape=east_west]"));
    MinecartBody cart;
    cart.x = 1.5;
    cart.y = 61.0625;
    cart.z = 2.7;  // (off the rail's line: the rail pulls it back to the middle)
    cart.vx = 0.3;
    cart.tick(level, none, false);
    CHECK(cart.onRails && (cart.railCell == std::array<int, 3>{1, 61, 2}));
    CHECK(std::abs(cart.z - 2.5) < 1.0e-9);
    CHECK(std::abs(cart.y - 61.0625) < 1.0e-9);
    CHECK(std::abs(cart.vx - 0.3 * 0.96) < 1.0e-9);
    CHECK(cart.x > 1.5 && cart.x < 1.9 && std::abs(cart.yaw) < 0.01f);  // (a cart's own yaw: 0 is east)
    // It rolls a few blocks and stops on its own: with a cart's friction (0.96 a tick) 0.3 a tick is worth about seven blocks.
    for (int i = 0; i < 200; ++i) cart.tick(level, none, false);
    CHECK(cart.onRails && cart.x > 6.0 && cart.x < 10.5 && std::abs(cart.vx) < 1.0e-3);
    // A ridden cart keeps almost all of its speed a tick.
    MinecartBody ridden;
    ridden.x = 1.5;
    ridden.y = 61.0625;
    ridden.z = 2.5;
    ridden.vx = 0.3;
    ridden.tick(level, none, true);
    CHECK(std::abs(ridden.vx - 0.3 * 0.997) < 1.0e-9);

    // A powered rail that redstone lights starts a cart that stands still off the way it points, and adds to one that is moving.
    level.setBlock(3, 61, 5, b("powered_rail[powered=false,shape=east_west]"));
    const RailSignal lit = [](int x, int y, int z) { return x == 3 && y == 61 && z == 5 ? 15 : 0; };
    MinecartBody launched;
    launched.x = 3.5;
    launched.y = 61.0625;
    launched.z = 5.5;
    launched.yaw = 0.0f;  // east
    launched.tick(level, lit, false);
    CHECK(launched.onPoweredRail && launched.poweredRailLit && launched.vx > 0.0 && launched.vx < 0.03);
    MinecartBody pushed;
    pushed.x = 3.5;
    pushed.y = 61.0625;
    pushed.z = 5.5;
    pushed.vx = 0.3;
    pushed.tick(level, lit, false);
    CHECK(std::abs(pushed.vx - (0.3 * 0.96 + 0.06)) < 1.0e-9);
    pushed.vx = 0.39;  // (the game rule max_minecart_speed holds it to 0.4 a tick)
    pushed.tick(level, lit, false);
    CHECK(std::abs(pushed.vx - MinecartBody::kMaxSpeed) < 1.0e-9);
    // The same rail with no power holds a cart where it is on a slope (it does not roll back down).
    level.setBlock(6, 61, 8, b("powered_rail[powered=false,shape=ascending_east]"));
    MinecartBody held;
    held.x = 6.5;
    held.y = 61.5;
    held.z = 8.5;
    held.vx = 0.2;
    held.tick(level, none, false);
    CHECK(held.onRails && held.vx == 0.0);

    // A plain rail that climbs toward -x (ascending_west) pulls a cart the other way, down its slope.
    level.setBlock(7, 61, 11, b("rail[shape=ascending_west]"));
    MinecartBody rolling;
    rolling.x = 7.5;
    rolling.y = 61.5;
    rolling.z = 11.5;
    rolling.tick(level, none, false);
    CHECK(rolling.onRails && rolling.vx > 0.0 && std::abs(rolling.tilt) == 45.0f);

    // A detector rail is the one a cart presses.
    level.setBlock(9, 61, 13, b("detector_rail[powered=false,shape=east_west]"));
    MinecartBody detector;
    detector.x = 9.5;
    detector.y = 61.0625;
    detector.z = 13.5;
    detector.tick(level, none, false);
    CHECK(detector.onDetectorRail && !detector.onPoweredRail);

    // Off the end of its line a cart falls (the rail at the next block is gone).
    MinecartBody off;
    off.x = 10.5;
    off.y = 61.0625;
    off.z = 2.5;
    off.vx = 0.3;
    off.tick(level, none, false);
    off.tick(level, none, false);
    off.tick(level, none, false);
    CHECK(!off.onRails && off.y < 61.0625);

    // The rider sits on the cart's own passenger attachment (0.1875 up, less the player's 0.6).
    MinecartBody seat;
    seat.x = 4.5;
    seat.y = 62.0;
    seat.z = -1.5;
    const std::array<double, 3> where = seat.seat();
    CHECK(where[0] == 4.5 && where[2] == -1.5 && std::abs(where[1] - (62.0 + 0.1875 - 0.6)) < 1.0e-12);
    // A blow adds ten times its damage and shakes the cart; a cart heals a point of damage a tick.
    seat.hurt(1.0f);
    CHECK(seat.damage == 10.0f && seat.hurtTime == 10);
    seat.tick(level, none, false);
    CHECK(seat.damage == 9.0f && seat.hurtTime == 9);
}

// Blocks a mod registered, on the game's own tags and tools: what mines them and with what, what they drop, how they burn, and whether something can rest on
// them. The behaviour (BlockBehaviours::withModBlocks) is added to the game's own tables, so the game's tools work on a mod block with no table of their own:
// its tool class puts it in #minecraft:mineable/pickaxe and its tier in #minecraft:incorrect_for_<material>_tool.
void test_mod_blocks_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks, const ItemRegistry& items) {
    const auto extraBlock = [](const char* name, float hardness, bool requiresTool, const char* sound) {
        ExtraBlock block;
        block.name = name;
        block.hardness = hardness;
        block.resistance = hardness;
        block.requiresTool = requiresTool;
        block.sound = sound;
        return block;
    };
    const std::vector<ExtraBlock> extra = {
        extraBlock("examplemod:gem_ore", 3.0f, true, "stone"),
        extraBlock("examplemod:soft", 0.5f, false, "dirt"),
        extraBlock("examplemod:cloud", 0.2f, false, "wool"),
    };
    const auto extended = BlockRegistry::extended(blocks, extra);
    std::string error;
    const auto base = BlockBehaviours::loadFromGameData(dataDir, *extended, error);
    CHECK(base != nullptr);
    if (!base) return;
    std::vector<ModBlockBehaviour> defs;
    {
        ModBlockBehaviour gem;
        gem.name = "examplemod:gem_ore";
        gem.tool = ModToolClass::Pickaxe;
        gem.tier = ModToolTier::Iron;
        gem.dropKind = ModDropKind::Table;
        gem.drops.push_back(ModBlockDrop{"minecraft:diamond", 1, 2, 1.0f});
        gem.flammable = true;  // (no odds given: it catches and burns like planks)
        defs.push_back(std::move(gem));
    }
    {
        ModBlockBehaviour soft;  // (the defaults: nothing special, and it drops itself)
        soft.name = "examplemod:soft";
        defs.push_back(std::move(soft));
    }
    {
        ModBlockBehaviour cloud;
        cloud.name = "examplemod:cloud";
        cloud.supportsAttachments = false;
        defs.push_back(std::move(cloud));
    }
    const auto behaviours = BlockBehaviours::withModBlocks(base, *extended, defs);
    const auto index = [&](const char* name) { return extended->findBlock(name).value(); };
    // The game's own tables survived the copy, and the mod's block burns like planks.
    CHECK(behaviours->isFallable(index("sand")) && behaviours->isTnt(index("tnt")) && behaviours->igniteOdds(index("oak_planks")) == 5);
    CHECK(behaviours->igniteOdds(index("examplemod:gem_ore")) == 5 && behaviours->burnOdds(index("examplemod:gem_ore")) == 20);
    CHECK(!behaviours->isFallable(index("examplemod:gem_ore")));

    const BlockTags tags(dataDir / "data" / "minecraft" / "tags" / "block", *extended, behaviours);
    const MiningRules mining(*extended, tags);
    const auto stack = [&](const char* name) { return ItemStack(items.find(name).value(), 1); };
    const ItemStack hand, wooden = stack("wooden_pickaxe"), stone = stack("stone_pickaxe"), iron = stack("iron_pickaxe"), diamond = stack("diamond_pickaxe");
    const Block gemState = extended->defaultState(index("examplemod:gem_ore"));
    const auto near = [](float a, float c) { return std::fabs(a - c) < 1.0e-5f * std::max(1.0f, std::fabs(c)); };
    // What mines it: a pickaxe, and only iron or better gets drops (the game's incorrect_for_<material>_tool tags, answered by the tier).
    CHECK(!mining.correctForDrops(hand, gemState));
    CHECK(!mining.correctForDrops(wooden, gemState));
    CHECK(!mining.correctForDrops(stone, gemState));
    CHECK(!mining.correctForDrops(stack("wooden_axe"), gemState));
    CHECK(mining.correctForDrops(iron, gemState) && mining.correctForDrops(diamond, gemState));
    // How fast: the tool's own speed from its mineable/pickaxe rule, and the hardness of the block, as for any block of the game's.
    CHECK(near(mining.toolSpeed(wooden, gemState), 2.0f) && near(mining.toolSpeed(stone, gemState), 4.0f) && near(mining.toolSpeed(iron, gemState), 6.0f) &&
          near(mining.toolSpeed(diamond, gemState), 8.0f));
    CHECK(near(mining.progressPerTick(iron, gemState, true, false), 6.0f / 3.0f / 30.0f));
    CHECK(near(mining.progressPerTick(stone, gemState, true, false), 4.0f / 3.0f / 100.0f));  // (a stone pickaxe is not good enough for it: the wrong-tool divisor of 100)
    CHECK(near(mining.progressPerTick(hand, gemState, true, false), 1.0f / 3.0f / 100.0f));  // (by hand: the wrong-tool rule of 100)
    CHECK(mining.progressPerTick(hand, gemState, true, false) * 300.0f > 0.99f && mining.progressPerTick(hand, gemState, true, false) * 300.0f < 1.01f);  // (15 s by hand)
    // A block that needs no tool is dug by hand and drops at once.
    const Block softState = extended->defaultState(index("examplemod:soft"));
    CHECK(mining.correctForDrops(hand, softState) && near(mining.progressPerTick(hand, softState, true, false), 1.0f / 0.5f / 30.0f));

    // What it drops: the table it named, itself, and a block of the game's whose loot table answers elsewhere.
    const auto originalItems = currentItemRegistry();
    const auto extraItem = [](const char* name) {
        ExtraItem item;
        item.name = name;
        item.translationKey = std::string("block.") + name;
        item.itemModel = name;
        item.block = name;
        return item;
    };
    const std::vector<ExtraItem> extraItems = {extraItem("examplemod:gem_ore"), extraItem("examplemod:soft")};
    if (originalItems) installItemRegistry(ItemRegistry::extended(*originalItems, extraItems, extended.get()));
    std::mt19937 random(3);
    int low = 0, high = 0;
    for (int i = 0; i < 40; ++i) {
        const auto drops = modBlockDrops(*extended, *behaviours, gemState, random);
        CHECK(drops.size() == 1 && drops[0].item == itemRegistry().find("minecraft:diamond").value());
        if (drops.size() == 1 && drops[0].count == 1) ++low;
        if (drops.size() == 1 && drops[0].count == 2) ++high;
    }
    CHECK(low > 0 && high > 0);  // (the count is picked between min and max)
    const auto softDrops = modBlockDrops(*extended, *behaviours, softState, random);
    CHECK(softDrops.size() == 1 && softDrops[0].item == itemRegistry().find("examplemod:soft").value() && softDrops[0].count == 1);
    CHECK(modBlockDrops(*extended, *behaviours, extended->defaultState(index("stone")), random).empty());
    if (originalItems) installItemRegistry(originalItems);

    // Whether something can rest on it: a torch stands on one mod block and not on the other.
    const auto support = BlockSupport::loadFromGameData(dataDir, *extended, error, behaviours);
    CHECK(support != nullptr);
    if (support) {
        const Block torch = extended->defaultState(index("torch"));
        const Block cloud = extended->defaultState(index("examplemod:cloud"));
        const auto below = [](Block under) {
            return BlockSupport::Reader([under](int, int y, int) { return y == 60 ? under : Block::Air; });
        };
        CHECK(support->canSurvive(torch, 3, 61, 3, below(gemState)));
        CHECK(!support->canSurvive(torch, 3, 61, 3, below(cloud)));
    }
}

int main() {
    const auto assets = locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("world rule tests skipped: no game data found\n");
        return 0;
    }
    const std::filesystem::path dataDir = assets.location->root.parent_path();
    std::string error;
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "falcon_world_tests_cache";
    const auto blocks = BlockRegistry::loadFromGameData(dataDir, cache, error);
    if (!blocks) {
        std::printf("world rule tests skipped: %s\n", error.c_str());
        return 0;
    }
    const auto items = ItemRegistry::loadFromGameData(dataDir, cache, blocks.get(), error);
    if (!items) {
        std::printf("world rule tests skipped: %s\n", error.c_str());
        return 0;
    }
    installBlockRegistry(blocks);
    installItemRegistry(items);
    test_mining_real(dataDir, *blocks, *items);
    test_enchantments_real(dataDir, *items);
    test_fishing_loot_real(dataDir, *blocks, *items);
    test_block_physics_real(dataDir, *blocks);
    test_commands_real(dataDir, *blocks);
    test_redstone_real(*blocks);
    test_minecart_real(*blocks);
    test_mod_blocks_real(dataDir, *blocks, *items);
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All world rule tests passed\n";
    return 0;
}
