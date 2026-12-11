// The behaviour a mod block carries (world/block_behaviours.hpp) and the systems that answer from it: the tag answers the game's tools read, the mining rules
// built on those tags, the drops it names, whether something may rest on it, the container it holds, the random tick it asked for and the every-tick callback of a
// machine. No game data and no graphics card: the small built-in registries, a level of one chunk, and callbacks that count.
#include "test_logic.hpp"

#include "falcon/game/mining.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace falcon;

// The mod's blocks, put after the game's own small set: a gem ore (hardness 3, needs a pickaxe of iron), a crate (a container), a machine (ticks every game
// tick), a reed (grows a block above it on its random tick) and a cloud (a cube a torch cannot stand on).
ExtraBlock extraBlock(const char* name, float hardness, bool requiresTool, const char* sound) {
    ExtraBlock block;
    block.name = name;
    block.hardness = hardness;
    block.resistance = hardness;
    block.requiresTool = requiresTool;
    block.sound = sound;
    return block;
}

std::vector<ExtraBlock> testExtraBlocks() {
    return {
        extraBlock("examplemod:gem_ore", 3.0f, true, "stone"),
        extraBlock("examplemod:crate", 1.0f, false, "wood"),
        extraBlock("examplemod:machine", 2.0f, false, "stone"),
        extraBlock("examplemod:reed", 0.0f, false, "grass"),
        extraBlock("examplemod:cloud", 0.2f, false, "wool"),
    };
}

std::vector<ModBlockBehaviour> testBehaviours() {
    std::vector<ModBlockBehaviour> mods;
    {
        ModBlockBehaviour gem;
        gem.name = "examplemod:gem_ore";
        gem.tool = ModToolClass::Pickaxe;
        gem.tier = ModToolTier::Iron;                                         // (the game's needs_iron_tool: a wooden pickaxe digs it but gets nothing)
        gem.dropKind = ModDropKind::Table;
        gem.drops.push_back(ModBlockDrop{"minecraft:stone", 2, 2, 1.0f});     // (the small item set has stone, not a gem)
        gem.flammable = true;                                                 // (no odds given: burns like planks)
        mods.push_back(std::move(gem));
    }
    {
        ModBlockBehaviour crate;
        crate.name = "examplemod:crate";
        crate.dropKind = ModDropKind::Nothing;
        crate.containerSlots = 12;
        crate.containerTitle = "container.examplemod.crate";
        mods.push_back(std::move(crate));
    }
    {
        ModBlockBehaviour machine;
        machine.name = "examplemod:machine";
        machine.ticksEveryTick = true;
        machine.conductsRedstone = false;
        mods.push_back(std::move(machine));
    }
    {
        ModBlockBehaviour reed;
        reed.name = "examplemod:reed";
        reed.randomTick = ModGrowKind::Cane;
        mods.push_back(std::move(reed));
    }
    {
        ModBlockBehaviour cloud;
        cloud.name = "examplemod:cloud";
        cloud.supportsAttachments = false;  // (drawn as a cube, but a torch cannot stand on it)
        cloud.collision = false;
        cloud.flammable = true;
        cloud.igniteOdds = 30;
        cloud.burnOdds = 60;
        mods.push_back(std::move(cloud));
    }
    // (a name the registry does not have is skipped, as is a second definition of one it does)
    ModBlockBehaviour ghost;
    ghost.name = "examplemod:ghost";
    ghost.ticksEveryTick = true;
    mods.push_back(std::move(ghost));
    return mods;
}

// A level of one chunk, stone at y = 60, whose writes go through the two steps GameSession::setBlock takes: the block, then the physics hears of it.
struct TestWorld {
    Level level;
    BlockPhysics* self = nullptr;
    int sounds = 0;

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
        h.sound = [this](const std::string&, float, float, double, double, double) { ++sounds; };
        h.player = [] { return PhysicsPlayer{Aabb{7.0, 70.0, 7.0, 7.6, 71.8, 7.6}, 71.6, false}; };
        h.light = [](int, int, int, int& sky, int& block) {
            sky = 15;
            block = 0;
        };
        return h;
    }
};

void testModBlockTags() {
    const auto extra = testExtraBlocks();
    const auto registry = BlockRegistry::extended(*BlockRegistry::makeMinimal(), extra);
    installBlockRegistry(registry);
    installItemRegistry(ItemRegistry::makeMinimal(registry.get()));
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, testBehaviours());
    // (no tag files: everything here is the mod blocks' own answers)
    const BlockTags tags(std::filesystem::path("no-such-tag-dir"), *registry, behaviours);

    const auto index = [&](const char* name) { return static_cast<std::size_t>(registry->findBlock(name).value()); };
    const auto gem = index("examplemod:gem_ore");
    LCHECK(behaviours->modBlock(static_cast<int>(gem)) != nullptr);
    LCHECK(behaviours->modBlock(static_cast<int>(index("stone"))) == nullptr);              // (the game's own block: its tags answer)
    LCHECK(behaviours->modBlock(static_cast<int>(registry->findBlock("examplemod:ghost").value_or(-1))) == nullptr);  // (a block the registry did not take)

    // The pickaxe class and the iron tier: a pickaxe digs it, wood, gold, stone and copper are too weak, and iron and up are enough.
    LCHECK(tags.contains("#minecraft:mineable/pickaxe", gem));
    LCHECK(!tags.contains("#minecraft:mineable/axe", gem));
    LCHECK(tags.contains("minecraft:incorrect_for_wooden_tool", gem));
    LCHECK(tags.contains("minecraft:incorrect_for_gold_tool", gem));
    LCHECK(tags.contains("minecraft:incorrect_for_stone_tool", gem));
    LCHECK(tags.contains("minecraft:incorrect_for_copper_tool", gem));
    LCHECK(!tags.contains("minecraft:incorrect_for_iron_tool", gem));
    LCHECK(!tags.contains("minecraft:incorrect_for_diamond_tool", gem));
    LCHECK(!tags.contains("minecraft:incorrect_for_netherite_tool", gem));
    LCHECK(tags.contains("minecraft:needs_stone_tool", gem) && tags.contains("minecraft:needs_iron_tool", gem) && !tags.contains("minecraft:needs_diamond_tool", gem));
    // A block that named no tool: no class tag, no tier tag, and the tag files (which have nothing) answer.
    const auto cloud = index("examplemod:cloud");
    LCHECK(!tags.contains("minecraft:mineable/pickaxe", cloud));
    LCHECK(!tags.contains("minecraft:incorrect_for_wooden_tool", cloud));

    // Mining time is the state's hardness as ever; the tool rules of the game (which the tags feed) say whether it drops.
    const MiningRules mining(*registry, tags);
    const Block gemState = registry->defaultState(registry->findBlock("examplemod:gem_ore").value());
    LCHECK(mining.hardness(gemState) == 3.0f);
    LCHECK(!mining.correctForDrops(ItemStack(), gemState));  // (no tool at all, and the block needs one)
}

void testModBlockDrops() {
    const auto extra = testExtraBlocks();
    const auto registry = BlockRegistry::extended(*BlockRegistry::makeMinimal(), extra);
    installBlockRegistry(registry);
    installItemRegistry(ItemRegistry::makeMinimal(registry.get()));
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, testBehaviours());
    std::mt19937 random(11);

    // A table: the item and the count it named, every time.
    const Block gemState = registry->defaultState(registry->findBlock("examplemod:gem_ore").value());
    for (int i = 0; i < 20; ++i) {
        const auto drops = modBlockDrops(*registry, *behaviours, gemState, random);
        LCHECK(drops.size() == 1 && drops[0].item == itemRegistry().find("minecraft:stone").value() && drops[0].count == 2);
    }
    // Nothing means nothing (and not the block's own item).
    const Block crateState = registry->defaultState(registry->findBlock("examplemod:crate").value());
    LCHECK(modBlockDrops(*registry, *behaviours, crateState, random).empty());
    // A block of the game's has no behaviour, so its loot table is the answer, not this.
    LCHECK(modBlockDrops(*registry, *behaviours, registry->defaultState(registry->findBlock("stone").value()), random).empty());
    // A block whose drops are itself, with no item standing for it in this small set, gives nothing.
    const Block cloudState = registry->defaultState(registry->findBlock("examplemod:cloud").value());
    LCHECK(modBlockDrops(*registry, *behaviours, cloudState, random).empty());
}

void testModBlockSupport() {
    const auto extra = testExtraBlocks();
    const auto registry = BlockRegistry::extended(*BlockRegistry::makeMinimal(), extra);
    installBlockRegistry(registry);
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, testBehaviours());
    // The smallest block-behaviours.json there can be: the class scan finds nothing, and the mod blocks answer through the behaviours.
    const auto dir = std::filesystem::temp_directory_path() / "falcon_logic_mod_blocks_support";
    std::filesystem::create_directories(dir);
    {
        std::ofstream out(dir / "block-behaviours.json", std::ios::binary | std::ios::trunc);
        out << "{\"blocks\":[]}";
    }
    std::string error;
    const auto support = BlockSupport::loadFromGameData(dir, *registry, error, behaviours);
    LCHECK(support != nullptr);
    if (!support) return;
    std::filesystem::remove_all(dir);

    const Block cloud = registry->defaultState(registry->findBlock("examplemod:cloud").value());
    const Block gem = registry->defaultState(registry->findBlock("examplemod:gem_ore").value());
    const Block stone = registry->defaultState(registry->findBlock("stone").value());
    // A mod block says whether anything may rest on it; a full block of the game's always can.
    LCHECK(!support->isSupport(cloud) && support->isSupport(gem) && support->isSupport(stone));
    // The torch stands on the block below: on the mod block that said it can hold it, not on the one that said it cannot.
    const Block torch = registry->defaultState(registry->findBlock("torch").value());
    LCHECK(support->isTorch(torch));
    const auto below = [](Block under) {
        return BlockSupport::Reader([under](int, int y, int) { return y == 60 ? under : Block::Air; });
    };
    LCHECK(support->canSurvive(torch, 3, 61, 3, below(gem)));
    LCHECK(!support->canSurvive(torch, 3, 61, 3, below(cloud)));
    LCHECK(support->canSurvive(torch, 3, 61, 3, below(stone)));
    LCHECK(!support->canSurvive(torch, 3, 61, 3, below(Block::Air)));
}

void testModBlockContainer() {
    const auto extra = testExtraBlocks();
    const auto registry = BlockRegistry::extended(*BlockRegistry::makeMinimal(), extra);
    installBlockRegistry(registry);
    installItemRegistry(ItemRegistry::makeMinimal(registry.get()));
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, testBehaviours());
    const Block crate = registry->defaultState(registry->findBlock("examplemod:crate").value());

    int slots = 0;
    std::string title;
    LCHECK(storageKindOf(*registry, *behaviours, crate, &slots, &title) == StorageKind::ModContainer);
    LCHECK(slots == 12 && title == "container.examplemod.crate");
    // A block of the game's and one that holds nothing are not containers.
    LCHECK(storageKindOf(*registry, *behaviours, registry->defaultState(registry->findBlock("stone").value())) == StorageKind::None);
    LCHECK(storageKindOf(*registry, *behaviours, registry->defaultState(registry->findBlock("examplemod:gem_ore").value())) == StorageKind::None);

    // The round trip: twelve slots with something in one of them, written and read back at the same place.
    BlockStorages storages;
    BlockStorage& storage = storages.ensure({4, 65, -3}, StorageKind::ModContainer, slots);
    LCHECK(storage.items.size() == 12);
    storage.items.item(7) = ItemStack(itemRegistry().find("minecraft:stone").value(), 5);
    const NbtTag saved = storages.toNbt();
    BlockStorages loaded;
    loaded.fromNbt(saved);
    BlockStorage* back = loaded.find({4, 65, -3});
    LCHECK(back != nullptr);
    if (back != nullptr) {
        LCHECK(back->kind == StorageKind::ModContainer && back->items.size() == 12);
        LCHECK(back->items.item(7).item == itemRegistry().find("minecraft:stone").value() && back->items.item(7).count == 5);
        LCHECK(back->items.item(0).isEmpty());
    }
    // (an empty mod container is not saved, as an empty chest is not)
    BlockStorages nearby;
    nearby.ensure({0, 61, 0}, StorageKind::ModContainer, slots);
    BlockStorages readBack;
    readBack.fromNbt(nearby.toNbt());
    LCHECK(readBack.size() == 0);
    // (the same place asked for with another slot count is a new storage, not the old contents in the wrong slots)
    BlockStorage& renamed = storages.ensure({4, 65, -3}, StorageKind::ModContainer, 9);
    LCHECK(renamed.items.size() == 9 && renamed.items.item(7).isEmpty());
}

void testModBlockTicks() {
    const auto extra = testExtraBlocks();
    const auto registry = BlockRegistry::extended(*BlockRegistry::makeMinimal(), extra);
    installBlockRegistry(registry);
    installItemRegistry(ItemRegistry::makeMinimal(registry.get()));
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, testBehaviours());
    const Block machine = registry->defaultState(registry->findBlock("examplemod:machine").value());
    const int machineIndex = registry->findBlock("examplemod:machine").value();
    LCHECK(behaviours->ticksEveryTick(machineIndex) && behaviours->anyEveryTickBlock());
    LCHECK(!behaviours->ticksEveryTick(registry->findBlock("examplemod:gem_ore").value()));

    TestWorld world(*registry);
    ItemEntities items;
    BlockPhysics physics(world.level, behaviours, items, world.host(), 99);
    world.self = &physics;
    int ticks = 0;
    std::vector<std::array<int, 3>> seen;
    physics.setModBlockTickHost(ModBlockTickHost{[&](int blockIndex, int x, int y, int z) {
        if (blockIndex != machineIndex) return;
        ++ticks;
        seen.push_back({x, y, z});
    }});

    physics.tick();  // (the first tick looks the chunks over; there is no machine yet)
    LCHECK(ticks == 0);
    // A machine put down through the place hook ticks from the next tick on, and stops when a block takes its place.
    LCHECK(world.place(3, 61, 3, machine));
    LCHECK(physics.modBlocksTicking() == 1);
    physics.tick();
    LCHECK(ticks == 1 && seen.size() == 1 && (seen[0] == std::array<int, 3>{3, 61, 3}));
    LCHECK(world.place(3, 61, 3, Block::Air));
    LCHECK(physics.modBlocksTicking() == 0);
    physics.tick();
    LCHECK(ticks == 1);

    // A thousand of them cannot eat the frame: only kMaxModBlockTicksPerTick answer a tick, and the rest get the next one.
    int placed = 0;
    for (int y = 61; y <= 62; ++y) {
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                if (world.place(x, y, z, machine)) ++placed;
            }
        }
    }
    LCHECK(placed == 512 && physics.modBlocksTicking() == 512);
    ticks = 0;
    seen.clear();
    physics.tick();
    LCHECK(ticks == kMaxModBlockTicksPerTick);
    const std::size_t firstSlice = seen.size();
    physics.tick();
    LCHECK(ticks == 2 * kMaxModBlockTicksPerTick);
    // (the second tick is a different slice: over the two, more than a tick's worth of places were served)
    std::vector<std::array<int, 3>> distinct = seen;
    std::sort(distinct.begin(), distinct.end());
    distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
    LCHECK(distinct.size() > firstSlice);

    // A machine that came in another way (a loaded save) is found when the chunks near the player are looked over again.
    for (int y = 61; y <= 62; ++y) {
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) world.place(x, y, z, Block::Air);
        }
    }
    LCHECK(physics.modBlocksTicking() == 0);
    LCHECK(world.level.setBlock(5, 61, 5, machine));  // (no place hook, as when a save is read)
    ticks = 0;
    for (int i = 0; i < kModTickRescanTicks + 4; ++i) physics.tick();
    LCHECK(ticks > 0);
}

void testModBlockGrowth() {
    const auto extra = testExtraBlocks();
    const auto registry = BlockRegistry::extended(*BlockRegistry::makeMinimal(), extra);
    installBlockRegistry(registry);
    installItemRegistry(ItemRegistry::makeMinimal(registry.get()));
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *registry, testBehaviours());
    const Block reed = registry->defaultState(registry->findBlock("examplemod:reed").value());
    LCHECK(behaviours->randomTicks(registry->findBlock("examplemod:reed").value()));

    TestWorld world(*registry);
    ItemEntities items;
    BlockPhysics physics(world.level, behaviours, items, world.host(), 7);
    world.self = &physics;
    physics.setRandomTickSpeed(4096);  // (every block of the section sampled every tick, which is what the game's own random ticks would do in about an hour)
    LCHECK(world.place(5, 61, 5, reed));
    for (int i = 0; i < 400 && world.level.block(5, 62, 5) == Block::Air; ++i) physics.tick();
    LCHECK(world.level.block(5, 62, 5) == reed);  // (a cane block puts one of itself above, up to three high)
    for (int i = 0; i < 400 && world.level.block(5, 63, 5) == Block::Air; ++i) physics.tick();
    LCHECK(world.level.block(5, 63, 5) == reed);
    for (int i = 0; i < 400; ++i) physics.tick();
    LCHECK(world.level.block(5, 64, 5) == Block::Air);  // (three high is the cap, as sugar cane's)
}

}  // namespace

void testModBlocks() {
    testModBlockTags();
    testModBlockDrops();
    testModBlockSupport();
    testModBlockContainer();
    testModBlockTicks();
    testModBlockGrowth();
}
