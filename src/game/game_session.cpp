#include "falcon/game/game_session.hpp"
#include "falcon/game/saved_hotbars.hpp"
#include "falcon/world/flat_settings.hpp"
#include "falcon/world/vanilla_world.hpp"
#include "falcon/util/log.hpp"
#include "game_session_internal.hpp"
#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/data_packs.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/features.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/platform/sampling_profiler.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/analog_output.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/worldgen/underground.hpp"

#include <algorithm>
#include <array>
#include "falcon/shaderpacks/iris_blocks.hpp"

#include "falcon/game/mod_content_apply.hpp"

#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <thread>

#include <GLFW/glfw3.h>

namespace falcon {

// What a world reads on its own threads while it opens: the advancement tree and the villagers' offers. Neither is needed to stand
// in the world, and together they were a third of a second of the pause on Play. Each result is picked up by the session on the
// game's thread (pollDeferredLoads) once its flag is set; the destructor joins the threads, so nothing runs past the session.
struct DeferredLoads {
    std::thread advancementsThread, tradesThread, spawnThread;
    std::atomic<bool> advancementsDone{false}, tradesDone{false}, spawnDone{false};
    bool advancementsTaken = false, tradesTaken = false;
    std::shared_ptr<const AdvancementTree> advancements;
    std::shared_ptr<const TradeData> trades;
    std::string advancementError, tradeError;
    double spawnX = 0.0, spawnY = 0.0, spawnZ = 0.0;
    ~DeferredLoads() { join(); }
    void join() {
        if (advancementsThread.joinable()) advancementsThread.join();
        if (tradesThread.joinable()) tradesThread.join();
        if (spawnThread.joinable()) spawnThread.join();
    }
};

namespace {

// What is sent to the server while one of these is alive waits for the next tick (MultiplayerClient::holdActions).
struct HeldSends {
    net::MultiplayerClient* client;
    explicit HeldSends(net::MultiplayerClient* c) : client(c) {
        if (client) client->holdActions(true);
    }
    ~HeldSends() {
        if (client) client->holdActions(false);
    }
    HeldSends(const HeldSends&) = delete;
    HeldSends& operator=(const HeldSends&) = delete;
};


// The block registry, read from the game's data on first use and then shared by every world this run opens.
std::mutex gDataCacheMutex;  // (the cache files of the game's tables are written by one thread at a time)

std::shared_ptr<const BlockRegistry> loadRegistry(const ScreenServices& services, const ResourceManager& resources) {
    const std::lock_guard<std::mutex> lock(gDataCacheMutex);
    std::shared_ptr<const BlockRegistry> registry = currentBlockRegistry();
    const bool firstLoad = !registry || !registry->isFromGameData();  // (the mods' blocks are added to the game's once)
    if (firstLoad) {
        std::string error;
        // The data sits next to the assets: <game>/assets and <game>/data, registries.json, ...
        registry = BlockRegistry::loadFromGameData(resources.dataRoot(), services.gameDir / "falcon_cache", error);
        if (!registry) throw std::runtime_error(error);
        installBlockRegistry(registry);
    }
    // The collision shapes of the same blocks, installed beside the registry. Without them only full cubes collide.
    if (!hasCollisionShapesFromGameData()) {
        std::string error;
        auto shapes = CollisionShapes::loadFromGameData(resources.dataRoot(), services.gameDir / "falcon_cache", *registry, error);
        if (shapes) {
            installCollisionShapes(std::move(shapes));
        } else {
            falcon::log::line("collision shapes: %s (only full blocks will collide)\n", error.c_str());
        }
    }
    // The outline shapes: what the cursor can hit (a torch is a small post, not a block) and the lines drawn round it.
    if (!hasBlockOutlinesFromGameData()) {
        std::string error;
        auto outlines = BlockOutlines::loadFromGameData(resources.dataRoot(), services.gameDir / "falcon_cache", *registry, error);
        if (outlines) {
            installBlockOutlines(std::move(outlines));
        } else {
            falcon::log::line("block outlines: %s (every block will be aimed at as a full cube)\n", error.c_str());
        }
    }
    // The blocks the mods registered: states after the game's, full cubes to collide with and aim at, drawn from the mod's own blockstates and models.
    if (firstLoad) {
        std::vector<ExtraBlock> extra = modExtraBlocks(services.mods.get());
        for (const ExtraBlock& block : modExtraBlocks(services.wasmMods.get())) extra.push_back(block);  // (Falcon's own mods land in the same table)
        if (const ModRegistrations* demo = demoModRegistrations()) {  // (FALCON_MOD_DEMO: what a mod would have registered, for a capture)
            for (const ExtraBlock& block : demo->blocks()) extra.push_back(block);
        }
        if (!extra.empty()) {
            registry = BlockRegistry::extended(*registry, extra);
            installBlockRegistry(registry);
            installCollisionShapes(CollisionShapes::withCubes(collisionShapes(), registry->stateCount()));
            installBlockOutlines(BlockOutlines::withCubes(blockOutlines(), registry->stateCount()));
            std::vector<CollisionShapes::Override> shaped;
            std::vector<BlockOutlines::Override> outlined;
            for (const ExtraBlock& block : extra) {
                const auto index = registry->findBlock(block.name);
                if (block.boxes.empty() || !index) continue;
                std::vector<Aabb> boxes;
                for (const auto& b : block.boxes) boxes.push_back({b[0], b[1], b[2], b[3], b[4], b[5]});
                for (int i = 0; i < registry->type(*index).stateCount; ++i) {
                    const auto state = static_cast<Block>(registry->type(*index).firstState + i);
                    shaped.push_back({state, boxes});
                    outlined.push_back({state, boxes});
                }
            }
            if (!shaped.empty()) {
                installCollisionShapes(CollisionShapes::withBoxes(collisionShapes(), shaped));
                installBlockOutlines(BlockOutlines::withBoxes(blockOutlines(), outlined));
            }
            falcon::log::line("mods: %zu block(s) added\n", extra.size());
        }
    }
    // The shader pack's block ids name blocks: they can be looked up now that the game has them.
    resolveInstalledIrisBlockIds();
    return registry;
}

// The item registry, the creative tabs and the recipes, read from the game's data on first use and shared by every world this run
// opens. The recipes (about 2000 small files the first time, one cache file afterwards) load on a background thread: until
// they are there the crafting grids simply show no result.
std::shared_ptr<const ItemRegistry> loadItems(const ScreenServices& services, const ResourceManager& resources, const BlockRegistry& blocks) {
    std::shared_ptr<const ItemRegistry> items = currentItemRegistry();
    if (!items || !items->isFromGameData()) {
        std::string error;
        const std::filesystem::path dataDir = resources.dataRoot();
        const std::filesystem::path cache = services.gameDir / "falcon_cache";
        items = ItemRegistry::loadFromGameData(dataDir, cache, &blocks, error);
        if (!items) throw std::runtime_error(error);
        std::vector<ExtraItem> extra = modExtraItems(services.mods.get());
        for (const ExtraItem& item : modExtraItems(services.wasmMods.get())) extra.push_back(item);
        if (const ModRegistrations* demo = demoModRegistrations()) {  // (FALCON_MOD_DEMO: what a mod would have registered, for a capture)
            for (const ExtraItem& item : demo->items()) extra.push_back(item);
        }
        if (!extra.empty()) {
            items = ItemRegistry::extended(*items, extra, &blocks);
            falcon::log::line("mods: %zu item(s) added\n", extra.size());
        }
        installItemRegistry(items);
        std::string tabError;
        if (auto tabs = CreativeTabs::loadFromGameData(dataDir, *items, tabError)) {
            std::vector<CreativeTabs::ExtraEntry> entries = modCreativeEntries(services.mods.get(), services.language);
            for (const CreativeTabs::ExtraEntry& entry : modCreativeEntries(services.wasmMods.get(), services.language)) entries.push_back(entry);
            if (!entries.empty()) tabs = CreativeTabs::extended(*tabs, *items, entries);
            installCreativeTabs(std::move(tabs));
        } else {
            falcon::log::line("creative tabs: %s\n", tabError.c_str());
        }
        // The mods' recipes, gathered here (on the game's thread) and handed to the loading thread by value: a mod's own list must not be read from another thread.
        const ExtraRecipes modRecipes = modExtraRecipes(services.wasmMods.get());
        // The mods' recipes: the game's own table first, theirs after it (RecipeManager::extended), here on the loading thread with the rest.
        std::thread([items, dataDir, cache, modRecipes] {
            std::string recipeError;
            auto recipes = RecipeManager::loadFromGameData(dataDir, cache, *items, recipeError);
            if (recipes) {
                const ExtraRecipes& added = modRecipes;
                if (!added.empty()) {
                    std::size_t dropped = 0;
                    recipes = RecipeManager::extended(*recipes, added, *items, dataDir, dropped);
                    falcon::log::line("mod recipes: %zu added, %zu dropped (an item or a tag they name is not there)\n", added.size() - dropped, dropped);
                }
                falcon::log::line("recipes: %zu crafting, %zu cooking, %zu brewing\n", recipes->shaped().size() + recipes->shapeless().size() + recipes->transmute().size(),
                                  recipes->cooking().size(), recipes->brewing().size());
                installRecipeManager(std::move(recipes));
            } else {
                falcon::log::line("recipes: %s\n", recipeError.c_str());
            }
        }).detach();
        // The work stations' tables (the stonecutting and smithing recipes and the banner patterns) are read from the same folder, so they are read
        // here too: one pass of the same few thousand small files, on the same kind of thread, rather than a stall the first time a station is opened.
        std::thread([items, dataDir] {
            std::string stationError;
            auto stations = StationData::loadFromGameData(dataDir, *items, stationError);
            if (stations) {
                falcon::log::line("stations: %zu stonecutting, %zu smithing, %zu banner pattern(s)\n", stations->stonecutting().size(),
                                  stations->smithingTransform().size() + stations->smithingTrim().size(), stations->bannerPatterns().size());
                installStationData(std::move(stations));
            } else {
                falcon::log::line("stations: %s\n", stationError.c_str());
            }
        }).detach();
    }
    return items;
}

// The game-exact world generator for this world's type (normal, amplified), or null for Superflat and when the game's
// data cannot be read (the simple built-in terrain is used then).
std::shared_ptr<const worldgen::OverworldGenerator> makeOverworld(const std::filesystem::path& dataDir, const BlockRegistry& registry, const LevelInfo& info) {
    if (info.remote) return nullptr;  // (a server makes the world)
    const char* preset = worldgen::worldPresetFor(info.style);
    if (preset == nullptr) return nullptr;
    worldgen::GeneratorOptions options;
    std::string error;
    if (!worldgen::loadWorldPreset(dataDir, preset, options, error)) {
        falcon::log::line("world preset %s unreadable (%s): using the simple terrain\n", preset, error.c_str());
        return nullptr;
    }
    if (info.style == TerrainStyle::SingleBiome && !info.singleBiome.empty()) options.singleBiome = info.singleBiome;
    options.dataPacks = dataDir.parent_path().filename() == "datapacks";  // (the merged tree of worldDataRoot)
    std::unique_ptr<worldgen::OverworldGenerator> generator = worldgen::OverworldGenerator::create(dataDir, registry, info.seed, error, options);
    if (!generator) {
        falcon::log::line("the world generator could not start (%s): using the simple terrain\n", error.c_str());
        return nullptr;
    }
    // After the terrain and its surface: the game's caves and canyons, and the ores (see worldgen/underground.hpp).
    auto underground = std::make_shared<const worldgen::Underground>(registry, info.seed);
    const worldgen::OverworldGenerator* self = generator.get();
    generator->setChunkStage([underground, self](std::vector<Block>& blocks, int chunkX, int chunkZ, worldgen::Aquifer& aquifer) { underground->apply(blocks, chunkX, chunkZ, *self, aquifer); });
    return generator;
}

// A running Falcon mod's own data pack: <mods>/<modid>/data/, beside the assets it may bring. The merged tree is kept by a stamp of the
// packs, and a folder's time says nothing of a file deeper in, so every file's size and time go into the id.
std::vector<DataPack> modDataPacks(const ScreenServices& services) {
    std::vector<DataPack> packs;
    if (!services.wasmMods) return packs;
    for (const wasm::ModEntry& mod : services.wasmMods->mods()) {
        if (mod.state != wasm::ModState::Loaded) continue;
        const std::filesystem::path folder = mod.file.parent_path() / mod.manifest.id;
        std::error_code ec;
        if (!std::filesystem::is_directory(folder / "data", ec)) continue;
        std::uint64_t stamp = 0;
        for (std::filesystem::recursive_directory_iterator it(folder / "data", ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fileEc;
            if (!it->is_regular_file(fileEc)) continue;
            stamp = stamp * 1099511628211ull + static_cast<std::uint64_t>(it->file_size(fileEc)) + static_cast<std::uint64_t>(it->last_write_time(fileEc).time_since_epoch().count());
        }
        DataPack pack;
        pack.id = "mod/" + mod.manifest.id + "@" + std::to_string(stamp);
        pack.path = folder;
        packs.push_back(std::move(pack));
    }
    return packs;
}

}  // namespace

// The game's data for this world: its own, with the data packs the world has on laid over it (no pack: the game's folder
// itself, nothing built). Every loader of this session reads through this one root, so the world generation, the loot tables,
// the tags, the advancements and the rest all see the packs.
std::filesystem::path worldDataRoot(const ScreenServices& services, const ResourceManager& resources, const LevelInfo& info) {
    if (info.remote) return resources.dataRoot();
    const std::filesystem::path worldDir = services.gameDir / "saves" / pathFromUtf8(info.folder);
    const std::vector<DataPack> available = findDataPacks(services.gameDir, worldDir);
    // As the game does when it opens a world: a pack that has turned up in the world's own folder, and was not turned off, is on.
    std::vector<std::string> enabled = info.dataPacks;
    for (const DataPack& pack : available) {
        const auto listed = [&pack](const std::vector<std::string>& ids) { return std::find(ids.begin(), ids.end(), pack.id) != ids.end(); };
        if (!pack.builtin && pack.path.parent_path() == worldDir / "datapacks" && !listed(enabled) && !listed(info.disabledDataPacks)) enabled.push_back(pack.id);
    }
    std::vector<DataPack> packs = modDataPacks(services);
    for (DataPack& pack : enabledDataPacks(available, enabled)) packs.push_back(std::move(pack));  // (the player's own packs have the last word)
    return dataRootWithPacks(resources.dataRoot(), packs, services.gameDir / "falcon_cache");
}

void preloadWorldData(const std::filesystem::path& dataRoot, const std::filesystem::path& cacheDir) {
    try {
        {   // the first time on a PC (or after new game data) these are built from the game's JSON, which takes seconds
            const std::lock_guard<std::mutex> lock(gDataCacheMutex);
            std::string error;
            if (const auto registry = BlockRegistry::loadFromGameData(dataRoot, cacheDir, error)) {
                static_cast<void>(CollisionShapes::loadFromGameData(dataRoot, cacheDir, *registry, error));
                static_cast<void>(BlockOutlines::loadFromGameData(dataRoot, cacheDir, *registry, error));
            }
        }
        worldgen::preloadGeneratorData(dataRoot);
    } catch (const std::exception& e) {  // (nothing is lost: opening a world reads the same files and says what is wrong)
        falcon::log::line("reading ahead: %s\n", e.what());
    }
}

GameSession::GameSession(ScreenServices& services, const ResourceManager& resources, Window& window, const LevelInfo& info)
    : services_(services),
      resources_(resources),
      window_(window),
      info_(info),
      dataRoot_(worldDataRoot(services, resources, info)),
      registry_(loadRegistry(services, resources)),
      models_(resources, *registry_),
      itemIcons_(models_),
      hand_(resources, models_, itemIcons_),
      overworld_(makeOverworld(dataRoot_, *registry_, info)),
      // The pool holds every core the Highest FPS Test may activate; setActiveWorkers() decides how many
      // take jobs: all but one while loading, all but two while playing, and every core for the test.
      renderer_(models_, info.seed, info.style, std::clamp(everyCore(), 3u, 32u), overworld_, dataRoot_) {
    // Before any block's storage is destroyed (a broken or replaced block, a command moving one), a menu showing it lets go.
    if (info.style == TerrainStyle::Flat) {  // the layers, before the first chunk is asked for
        FlatSettings flat = FlatSettings::classic();
        if (!info.flatSettings.empty() && !FlatSettings::parse(info.flatSettings, flat)) falcon::log::line("the world's superflat settings cannot be read\n");
        std::vector<Block> column;
        for (const FlatLayer& layer : flat.layers) column.insert(column.end(), static_cast<std::size_t>(layer.height), registry_->find(layer.block).value_or(Block::Air));
        renderer_.setFlatColumn(std::move(column));
        // FlatLevelSource's FixedBiomeSource: the whole world is the settings' biome, which colours it and decides its weather and spawns.
        std::string biomeError;
        remoteBiomes_ = worldgen::BiomeRegistry::load(dataRoot_ / "data" / "minecraft" / "worldgen" / "biome", biomeError);
        if (remoteBiomes_) {
            const worldgen::BiomeId id = remoteBiomes_->find(flat.biome);
            if (id != worldgen::kNoBiome) {
                auto grid = std::make_shared<BiomeGrid>();
                grid->ids.fill(static_cast<std::uint8_t>(id));
                renderer_.setFlatBiomes(std::move(grid));
            }
        }
    }
    if (!info.remote && !info.madeByFalcon) {  // a world Minecraft saved: its own chunks
        const std::filesystem::path regions = SavedRegions::regionFolder(services.gameDir / "saves" / pathFromUtf8(info.folder), 0);
        if (!regions.empty()) renderer_.setSavedChunks(std::make_shared<SavedRegions>(regions));
    }
    renderer_.setActiveWorkers(loadWorkerCount());  // before any job: a thread that never runs one never makes its scratch buffers
    storages_.beforeRemove = [this](const BlockStorages::Pos&, const BlockStorage& storage) { onBlockStorageRemoved(storage); };
    falcon::log::line("chunk workers: %u of %u logical processors (%u while loading, %u for LODs)\n", workerCount(), logicalCores(), loadWorkerCount(), lodWorkerCount());
    // The particles of this world: their pictures come out of the game's own assets (particles/<name>.json and textures/particle/), and the light of the block a
    // particle is in is the world's own, a torch in the hand included - the same one the entities round it are drawn with.
    particles_.init();
    thrownSprites_.init();
    particles_.setResources(&resources_);
    particles_.setLightSource([this](int x, int y, int z, int& sky, int& block) { renderer_.lightAtWithCarried(x, y, z, sky, block); });
    // ClientLevel.doAddParticle: a particle the game adds through Level.addParticle (a crit hit's stars, a server's named burst) is refused past 32 blocks
    // from the camera, with Particles: Minimal, and a third of the time with Decreased (calculateParticleLevel: one in three rolls becomes Minimal).
    particles_.setSpawnPolicy([this](double x, double y, double z) {
        const std::array<double, 3> eye = player_.cameraPosition(partialTick_);  // (the camera's place: the eye, or from behind in F5)
        const double dx = x - eye[0], dy = y - eye[1], dz = z - eye[2];
        if (dx * dx + dy * dy + dz * dz > 1024.0) return false;
        switch (services_.options.particles) {
            case ParticleStatus::Minimal: return false;
            case ParticleStatus::Decreased: return static_cast<int>(randomFloat() * 3.0f) != 0;
            case ParticleStatus::All: break;
        }
        return true;
    });
    // What a mod draws in the world (render/mod_world_draw.hpp): its pictures come out of the same assets (a mod's own folder is a resource pack), and every
    // primitive is lit by the light of the block it stands in, exactly as the particles are. Nothing is compiled or drawn until a mod draws something.
    modWorldDraw_.attach(resources_, [this](int x, int y, int z, int& sky, int& block) { renderer_.lightAtWithCarried(x, y, z, sky, block); });
    // An emitter anchored to the player follows the eyes of the player, wherever they go (a mod's vortex round the player, or the capture aid's).
    emitters_.setAnchor([this] { return player_.eye(); });
    // What Falcon's own mods may reach of this world (mods/wasm/): the same things the VM mods are given, and the three that write (a block, an item dropped, chat).
    if (services_.wasmMods) services_.wasmMods->setBridge(wasmBridge());
    enchantmentSeed_ = static_cast<int>(rng_());  // (a new world's enchanting seed; the save carries it from then on)
    (void)loadItems(services, resources, *registry_);
    deferred_ = std::make_unique<DeferredLoads>();
    {
        DeferredLoads* d = deferred_.get();
        const std::filesystem::path root = dataRoot_;
        d->advancementsThread = std::thread([d, root] {
            d->advancements = AdvancementTree::load(root);
            d->advancementsDone.store(true, std::memory_order_release);
        });
        std::shared_ptr<const ItemRegistry> items = currentItemRegistry();
        d->tradesThread = std::thread([d, root, items] {
            d->trades = TradeData::loadFromGameData(root, *items, d->tradeError);
            d->tradesDone.store(true, std::memory_order_release);
        });
        if (overworld_) {  // the search for the world's spawn is a few dozen chunks of the generator: on a thread of its own, while this one finishes setting up
            std::shared_ptr<const worldgen::OverworldGenerator> generator = overworld_;
            d->spawnThread = std::thread([d, generator] {
                const worldgen::OverworldGenerator::Spawn s = generator->findSpawn();
                d->spawnX = s.x; d->spawnY = s.y; d->spawnZ = s.z;
                d->spawnDone.store(true, std::memory_order_release);
            });
        }
    }
    if (!services.playerUuid.empty()) {  // the account's own skin (what anyone sees of an account is public)
        localSkins_ = std::make_unique<net::SkinFetcher>();
        localSkins_->requestProfile(services.playerUuid);
    }
    models_.setBiomes(overworld_ ? &overworld_->biomes() : remoteBiomes_.get());  // grass, leaves and water follow the biomes (a Superflat world's one)
    inventory_.infiniteMaterials = info.gameType == 1;
    MenuPlayer menuPlayer;
    menuPlayer.inventory = &inventory_;
    menuPlayer.infiniteMaterials = info.gameType == 1;
    menuPlayer.spectator = info.gameType == 3;
    menuPlayer.dropHook = [this](const ItemStack& thrown) {
        if (remote_) return;  // (on a server the click is told to it and it throws the item)
        dropFromPlayer(thrown);
        // ServerPlayer.drop with thrownFromHand: Stats.ITEM_DROPPED by the count thrown, and Stats.DROP.
        addStat("dropped/" + thrown.type().name, thrown.count);
        addStat("custom/drop");
    };  // (Player.drop: a click outside the menu throws it)
    menuPlayer.craftedHook = [this](const ItemStack& made) {  // ItemStack.onCraftedBy: Stats.ITEM_CRAFTED, by the count taken
        if (!remote_) addStat("crafted/" + made.type().name, made.count);
        if (tutorial_) tutorial_->onGetItem(made);  // (the game's server sends the crafted stack into the inventory: ClientPacketListener.handleSetCursorItem, onGetItem)
        // RecipeCraftedTrigger for the decorated pot with a sherd on every side (a brick side is not one).
        if (!remote_ && made.type().name == "decorated_pot" && made.components.find("pot_decorations") != std::string::npos &&
            made.components.find("minecraft:brick\"") == std::string::npos) {
            advancementEvent("recipe_crafted", {}, {}, {}, {}, "decorated_pot");
        }
    };
    menuPlayer.bundleSoundHook = [this](BundleSound sound) {  // BundleItem.playInsertSound (0.8, pitch 0.8..1.2), and the fail and remove sounds
        switch (sound) {
            case BundleSound::Insert: playWorldSound("item.bundle.insert", SoundSource::Players, 0.8f, 0.8f + randomFloat() * 0.4f); break;
            case BundleSound::InsertFail: playWorldSound("item.bundle.insert_fail", SoundSource::Players, 1.0f, 1.0f); break;
            case BundleSound::RemoveOne: playWorldSound("item.bundle.remove_one", SoundSource::Players, 0.8f, 0.8f + randomFloat() * 0.4f); break;
        }
    };
    inventoryMenu_ = std::make_unique<InventoryMenu>(menuPlayer);
    waterFogs_ = WaterFogTable::load(dataRoot_);  // the biomes' water fog colours (data/.../worldgen/biome)
    {
        std::string supportError;
        support_ = BlockSupport::loadFromGameData(dataRoot_, *registry_, supportError);
        {  // blocks that fall, fire and TNT
            std::string behaviourError;
            behaviours_ = BlockBehaviours::loadFromGameData(dataRoot_, *registry_, behaviourError);
            if (!behaviours_) {
                falcon::log::line("block behaviours: %s (sand will not fall, fire and TNT will not work)\n", behaviourError.c_str());
            } else {
                // The blocks the mods registered, with what they do with themselves (what mines them, what they drop, how they burn, tick and hold items): the
                // same table the game's own blocks answer from (BlockBehaviours::withModBlocks), so a mod's block is a block of the game's own kind once it is in it.
                std::vector<ModBlockBehaviour> modBehaviours = modBlockBehaviours(services_.wasmMods.get());
                if (!modBehaviours.empty()) {
                    const std::size_t count = modBehaviours.size();
                    behaviours_ = BlockBehaviours::withModBlocks(behaviours_, *registry_, std::move(modBehaviours));
                    falcon::log::line("mods: %zu block behaviour(s) added\n", count);
                }
                BlockPhysics::Host host;
                host.setBlock = [this](int x, int y, int z, Block b) { return setBlock(x, y, z, b); };
                // (the /place feature path: the features of this dimension, the nine chunks about the cell, and what the feature writes)
                host.placeFeature = [this](const std::string& feature, int x, int y, int z) {
                    const Features* features = dimension_ == 0 ? (dims_[0].decorator ? dims_[0].decorator->features() : nullptr) : dims_[static_cast<std::size_t>(dimension_)].features.get();
                    if (features == nullptr) return false;
                    const int chunkX = x >> 4, chunkZ = z >> 4;
                    Features::Nine nine;
                    for (int dz = -1; dz <= 1; ++dz) {
                        for (int dx = -1; dx <= 1; ++dx) nine.chunks[Features::Nine::index(dx, dz)] = renderer_.level().chunk({chunkX + dx, chunkZ + dz});
                    }
                    std::vector<Features::Write> writes;
                    std::random_device device;
                    if (!features->placeAt(nine, chunkX, chunkZ, "minecraft:" + feature, x, y, z, device(), writes)) return false;
                    for (const Features::Write& write : writes) (void)writePlaced(write.x, write.y, write.z, write.block);
                    return true;
                };
                // BellBlock.onHit for a shot: the bell swings from now on (a server's bell swings on the server, with its own ring).
                host.ringBell = [this](int x, int y, int z, int face) {
                    if (!remote_) ringBell(x, y, z, face);
                };
                host.sound = [this](const std::string& event, float volume, float pitch, double x, double y, double z) {
                    const std::array<double, 3> at = {x, y, z};
                    playWorldSound(event, SoundSource::Blocks, volume, pitch, &at);
                };
                // Each source has its own rule: primed TNT, a block (a bed, a respawn anchor: BLOCK) and a mob (a creeper, a fireball) as ServerLevel.explode picks them.
                host.explosionDecay = [this](BlockPhysics::ExplosionSource source) {
                    switch (source) {
                        case BlockPhysics::ExplosionSource::Tnt:
                        case BlockPhysics::ExplosionSource::PlayerTnt: return gameRuleOn("tnt_explosion_drop_decay");
                        case BlockPhysics::ExplosionSource::Block: return gameRuleOn("block_explosion_drop_decay");
                        case BlockPhysics::ExplosionSource::Mob: break;
                    }
                    return gameRuleOn("mob_explosion_drop_decay");
                };
                host.drops = [this](Block b, float explosionRadius) {
                    if (!gameRuleOn("block_drops")) return std::vector<ItemStack>{};
                    std::mt19937 random(rng_());
                    return loot_ ? loot_->drops(b, ItemStack(), random, 0.0f, explosionRadius) : std::vector<ItemStack>{};
                };
                host.player = [this] {
                    PhysicsPlayer p;
                    p.box = player_.boundingBox();
                    p.eyeY = player_.eyeY();
                    p.hurtable = survivalBars();
                    p.flying = player_.flying || player_.fallFlying;  // SimpleExplosionDamageCalculator.getKnockbackMultiplier: a flying player is not thrown
                    return p;
                };
                host.hurtPlayer = [this](float amount, const char* cause) { hurt(amount, false, false, DamageKind::Generic, cause); };  // (falling stalactites and anvils)
                host.blastPlayer = [this](float amount, double fromX, double fromZ, BlockPhysics::ExplosionSource source) {
                    if (blockingWithShield() && projectiles::shieldCovers(fromX, fromZ, player_.x, player_.z, player_.yaw)) {
                        playWorldSound("item.shield.block", SoundSource::Players, 1.0f, 0.8f + 0.4f * randomFloat());
                        ItemStack& shield = inventory_.item(usedSlot_);
                        for (int i = projectiles::shieldWear(amount); i > 0 && shield.isDamageable(); --i) wearTool(shield, 1);
                        return;
                    }
                    // A blast is its own death, unless a creeper that just went off is the one who set it. An earlier skeleton hit must not stick.
                    attackerName_.clear();
                    if (mobSim_) {
                        for (const Mob& m : mobSim_->mobs()) {
                            if (m.species == nullptr || (m.species->traits & kMobCreeper) == 0) continue;
                            if (m.fuse < 30 && !(m.dead() && m.deathTime >= 100)) continue;
                            const double dx = m.x - player_.x, dz = m.z - player_.z;
                            if (dx * dx + dz * dz > 36.0) continue;
                            attackerName_ = services_.language.get("entity.minecraft.creeper");
                            attackerTick_ = gameTime_;
                            break;
                        }
                    }
                    // DamageTypes.BAD_RESPAWN_POINT for a bed or an anchor (its death message is the bed's own), DamageTypes.PLAYER_EXPLOSION for
                    // TNT the player lit (the blast's igniter is the player), else DamageTypes.EXPLOSION.
                    const char* cause = source == BlockPhysics::ExplosionSource::Block        ? "badRespawnPoint"
                                        : source == BlockPhysics::ExplosionSource::PlayerTnt ? "explosion.player"
                                                                                             : nullptr;
                    hurt(amount, false, false, DamageKind::Explosion, cause);
                };
                host.light = [this](int lx, int ly, int lz, int& sky, int& blockLight) { renderer_.lightAt(lx, ly, lz, sky, blockLight); };
                host.rainsAt = [this](int x, int y, int z) { return rainsAt(x, y, z); };  // (the rain waters farmland and puts fire out)
                // What falls on a cell: the rain or the snow, or nothing (where the sky over it is closed, or the biome has no precipitation).
                host.precipitation = [this](int x, int y, int z) {
                    return rainsAt(x, y, z) ? precipitationAt(x, y, z) : weather::Precipitation::None;
                };
                host.coldAt = [this](int x, int y, int z) { return precipitationAt(x, y, z) == weather::Precipitation::Snow; };
                host.waterEvaporates = [this](int, int, int) { return dimension_ == 1; };  // (the Nether: gameplay/water_evaporates, as the buckets read it)
                host.increasedFireBurnout = [this](int x, int y, int z) {  // Biome gameplay/increased_fire_burnout, read as precipitationAt reads the biome
                    if (dimension_ != 0) return false;
                    const worldgen::OverworldGenerator* generator = activeGenerator();
                    const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : remoteBiomes_.get();
                    if (biomes == nullptr) return false;
                    worldgen::BiomeId id = worldgen::kNoBiome;
                    if (generator != nullptr) {
                        id = generator->biomeAt(x, y, z);
                    } else if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
                        id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
                    }
                    return id != worldgen::kNoBiome && id < biomes->size() && biomes->info(id).increasedFireBurnout;
                };
                // The turtle eggs' hatch chance is 1 (every random tick) from tick 21062 to 21905 and 0.002 the rest of the day: the day timeline's
                // gameplay/turtle_egg_hatch_chance (a constant ease, so the one keyframe holds until the next), with the maximum of the default.
                host.beforeDawn = [this] {
                    const long long hour = dayTime_ % 24000;
                    return hour >= 21062 && hour < 21905;
                };
                host.nightTime = [this] {
                    const long long hour = dayTime_ % 24000;
                    return dimension_ == 0 && hour >= 12600 && hour < 23401;
                };
                host.skyDarken = [this] { return skyDarken(); };  // (Level.getSkyDarken: what the grass needs of the light above it)
                // EyeblossomBlock.Type.spawnTransformParticle: a mote of the new state's colour (orange open, grey shut) flies from the middle of the
                // flower to a point up to two blocks off, and lives 20 ticks for every half second of its flight.
                host.eyeblossomTurned = [this](int x, int y, int z, bool open) {
                    const double lifetime = 0.5 + static_cast<double>(randomFloat());
                    const double vx = static_cast<double>(randomFloat()) - 0.5, vy = static_cast<double>(randomFloat()) + 1.0, vz = static_cast<double>(randomFloat()) - 0.5;
                    const double sx = x + 0.5, sy = y + 0.5, sz = z + 0.5;
                    ParticleOptions mote;
                    mote.colour = open ? std::array<float, 3>{252.0f / 255.0f, 120.0f / 255.0f, 18.0f / 255.0f} : std::array<float, 3>{95.0f / 255.0f, 95.0f / 255.0f, 95.0f / 255.0f};
                    mote.target = {sx + vx * lifetime, sy + vy * lifetime, sz + vz * lifetime};
                    mote.duration = static_cast<int>(20.0 * lifetime);
                    particles_.spawnWithOptions("trail", sx, sy, sz, 0.0, 0.0, 0.0, mote);
                };
                // A chest is open while its lid is wanted up (openChestLids); a closing lid has no viewer any more.
                host.chestOpen = [this](int x, int y, int z) {
                    const auto lid = chestLids_.find({x, y, z});
                    return lid != chestLids_.end() && lid->second.wanted;
                };
                host.hatchBaby = [this](const char* species, double x, double y, double z) {
                    if (!mobSim_) return;
                    if (const Mob* mob = mobSim_->spawn(species, x, y, z, true)) mobSim_->setAge(mob->id, -24000);
                };
                host.spawnMob = [this](const char* species, double x, double y, double z) {
                    if (mobSim_) mobSim_->spawn(species, x, y, z, true);
                };
                host.levelEvent = [this](int event, int x, int y, int z) { levelEventParticles(event, x, y, z, 0); };
                host.pushPlayer = [this](double dx, double dy, double dz) {
                    // ServerPlayer.onExplosionHit, for every blast that pushes the player (this host is only the block physics' explosions): the impact is
                    // where the player was hit; only a wind charge's blast also ignores the fall damage of the impulse
                    // (LivingEntity.setIgnoreFallDamageFromCurrentImpulse). The cause is empty for a blast whose source is not named here (TNT, creepers).
                    explosionImpactSet_ = true;
                    explosionImpactX_ = player_.x;
                    explosionImpactY_ = player_.y;
                    explosionImpactZ_ = player_.z;
                    explosionCause_ = explosionPushCause_;
                    player_.setIgnoreFallDamageFromCurrentImpulse(explosionPushCause_ == "wind_charge", player_.x, player_.y, player_.z);
                    // ServerExplosion: the push is cut by the player's explosion knockback resistance (blast protection).
                    const double keep = explosionKnockbackKeep();
                    player_.vx += dx * keep;
                    player_.vy += dy * keep;
                    player_.vz += dz * keep;
                };
                // ServerExplosion.hurtEntities' LivingEntity push (entity.push): the velocity of the blast adds to the mob's own.
                host.pushEntity = [this](int id, double dx, double dy, double dz) {
                    if (!mobSim_) return;
                    if (Mob* mob = mobSim_->find(id); mob != nullptr && !mob->dead()) {
                        mob->vx += dx;
                        mob->vy += dy;
                        mob->vz += dz;
                    }
                };
                // ServerExplosion.interactWithBlocks: BlockBehaviour.onExplosionHit, the trigger blocks of Wind Burst and Wind Charge.
                host.triggerBlock = [this](int x, int y, int z) {
                    if (redstone_) redstone_->windCharge(x, y, z);
                };
                // Explosion.hurtEntities: the mobs a bang stands near are hurt by how much of it they caught, and thrown the way the player is.
                // (Mobs::hurt takes no knockback here: the bang's push is a velocity of its own.)
                host.entities = [this] {
                    std::vector<PhysicsEntity> near;
                    if (!mobSim_) return near;
                    for (const Mob& mob : mobSim_->mobs()) {
                        if (mob.dead()) continue;
                        near.push_back(PhysicsEntity{mob.id, mob.box(), mob.eyeY()});
                    }
                    return near;
                };
                host.hurtEntity = [this](int id, float damage, double pushX, double pushY, double pushZ) {
                    if (!mobSim_) return;
                    mobSim_->hurtByExplosion(id, damage);  // (not a player's blow: it does not make the mob come for them)
                    if (Mob* mob = mobSim_->find(id); mob != nullptr && !mob->dead()) {
                        mob->vx += pushX;
                        mob->vy += pushY;
                        mob->vz += pushZ;
                    }
                };
                // Explosion.hurtEntities on the armor stands of this world: a visible stand takes the blast as a break (ArmorStand.hurtServer for
                // IS_EXPLOSION): the sound, then what it wears drops one block up (brokenByAnything; curse of vanishing keeps it), and the stand
                // is gone. Its box is the one the stand is drawn in: 0.5 wide and 1.975 tall, from its feet.
                host.stands = [this] {
                    std::vector<PhysicsEntity> near;
                    if (remote_) return near;
                    for (const LocalStand& stand : localStands_) {
                        near.push_back(PhysicsEntity{stand.id, Aabb{stand.x - 0.25, stand.y, stand.z - 0.25, stand.x + 0.25, stand.y + 1.975, stand.z + 0.25}, 0.0});
                    }
                    return near;
                };
                host.breakStand = [this](int id) {
                    const auto it = std::find_if(localStands_.begin(), localStands_.end(), [id](const LocalStand& stand) { return stand.id == id; });
                    if (it == localStands_.end()) return;
                    const std::array<double, 3> where = {it->x, it->y, it->z};
                    playWorldSound("entity.armor_stand.break", SoundSource::Neutral, 1.0f, 1.0f, &where);
                    const EnchantmentRegistry* registry = enchantments();
                    for (ItemStack& worn : it->slots) {
                        if (worn.isEmpty()) continue;
                        if (registry == nullptr || !enchantmentDestroysOnDeath(worn, *registry)) {
                            itemEntities_.spawn(worn, it->x, it->y + 1.0, it->z, (randomFloat() - 0.5) * 0.2, 0.1, (randomFloat() - 0.5) * 0.2, 10, randomFloat() * 6.2831855f);
                        }
                        worn = ItemStack();
                    }
                    localStands_.erase(it);
                };
                host.beginBatch = [this] { renderer_.beginBatch(); };
                host.endBatch = [this] { renderer_.endBatch(); };
                // Every bang the physics runs (TNT, a creeper, a mod's own call) tells the mods that want to hear of one. Nothing is stored in the explosion:
                // the mods are told here, from the client, as the game tells its own listeners.
                host.exploded = [this](double x, double y, double z, float power, int blocks) {
                    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->exploded(x, y, z, power, blocks);
                    explosionParticles(x, y, z, power);
                    // A bang is a vibration of the loudest frequency: a sculk sensor eight blocks off hears it.
                    if (redstone_) {
                        redstone_->vibrate(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)),
                                           vibration::explode);
                    }
                    if (mobSim_) mobSim_->hearVibration(x, y, z, false, false, false);  // (a blast with no one to blame: the wardens near by hear it)
                };
                physics_ = std::make_unique<BlockPhysics>(renderer_.level(), behaviours_, itemEntities_, std::move(host), static_cast<std::uint32_t>(rng_()));
                Redstone::Host redstone;
                redstone.setBlock = [this](int x, int y, int z, Block b) { return setBlock(x, y, z, b); };
                redstone.beginBatch = [this] { renderer_.beginBatch(); };  // (one remesh per section for a whole propagation, not one per wire that changes)
                redstone.endBatch = [this] { renderer_.endBatch(); };
                // VibrationSystem: the vibration a sensor takes goes out as a particle from where it happened to the sensor, at the block centres and for the
                // ticks it travels (VibrationParticleOption, sent when the vibration is chosen).
                redstone.vibrationSignal = [this](int x, int y, int z, int tx, int ty, int tz, int ticks) {
                    ParticleOptions signal;
                    signal.target = {tx + 0.5, ty + 0.5, tz + 0.5};
                    signal.duration = ticks;
                    particles_.spawnWithOptions("vibration", x + 0.5, y + 0.5, z + 0.5, 0.0, 0.0, 0.0, signal);
                };
                redstone.sound = [this](const std::string& event, float volume, float pitch, double x, double y, double z) {
                    const std::array<double, 3> at = {x, y, z};
                    playWorldSound(event, SoundSource::Blocks, volume, pitch, &at);
                    if (event == "block.sculk_sensor.clicking") sculkClicked(at);
                };
                // BellBlock.neighborChanged and the wind charge's explosion: the bell swings as it is rung (a server's bell swings on the server).
                redstone.ringBell = [this](int x, int y, int z, int face) {
                    if (!remote_) ringBell(x, y, z, face);
                };
                redstone.drop = [this](const ItemStack& stack, double x, double y, double z) { itemEntities_.spawn(stack, x, y, z, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f); };
                redstone.primeTnt = [this](int x, int y, int z) {
                    if (physics_) physics_->primeTnt(x, y, z);
                };
                redstone.pushEntities = [this](const PistonPush& push) { pushEntitiesForPiston(push); };
                // TrappedChestBlock.ownSignal: a trapped chest gives the number of things that have its window open, and this world's own
                // windows are the only ones it knows of (a server sends the count with the block entity's data, which is not read here).
                redstone.containerOpeners = [this](int x, int y, int z) {
                    if (!openStoragePos_) return 0;
                    return *openStoragePos_ == std::array<int, 3>{x, y, z} ? 1 : 0;
                };
                redstone.dispense = [this](int x, int y, int z) { dispenseFrom(x, y, z); };
                // StructureBlock.neighborChanged: a structure block beside a signal change works out whether it is a rising edge, and its mode runs then.
                redstone.structureBlockSignal = [this](int x, int y, int z, bool signal) { structureBlockSignal(x, y, z, signal); };
                // CrafterBlock.tick (the four-tick tick a pulse schedules): the grid is crafted and what it makes is thrown out in front.
                redstone.craft = [this](int x, int y, int z) { craftFrom(x, y, z); };
                // ItemFrame.getAnalogOutput: a frame on the cell past a wall that a comparator reads (ComparatorBlock.getItemFrame: the frame whose facing
                // is the comparator's). The redstone faces are 0 east, 1 west, 4 south, 5 north; a frame's facing is 0 south, 1 west, 2 north, 3 east.
                redstone.frameSignal = [this](int x, int y, int z, int face) {
                    int facing = -1;
                    switch (face) {
                        case 0: facing = 3; break;
                        case 1: facing = 1; break;
                        case 4: facing = 0; break;
                        case 5: facing = 2; break;
                        default: return -1;
                    }
                    for (const LocalHanging& hanging : localHangings_) {
                        if (hanging.frame && hanging.x == x && hanging.y == y && hanging.z == z && hanging.facing == facing) {
                            return hanging.item.isEmpty() ? 0 : hanging.rotation % 8 + 1;  // (ItemFrame.getAnalogOutput)
                        }
                    }
                    return -1;
                };
                // AbstractContainerMenu.getRedstoneSignalFromBlockEntity: what a comparator behind a block entity reads -- a
                // container's fill (a slot holding anything is worth at least one fifteenth of the signal, all of them full the whole
                // of it) or a lectern's page -- and nothing else: a wire or a repeater beside a chest is not powered by it.
                redstone.analogSignal = [this](int x, int y, int z) {
                    const Block block = renderer_.level().block(x, y, z);
                    const BlockStorage* storage = storages_.find({x, y, z});
                    if (const int own = stateAnalogSignal(*registry_, block); own >= 0) return own;
                    if (const auto heart = creakingHearts_.find({x, y, z}); heart != creakingHearts_.end() && registry_->type(block).name == "creaking_heart") return heart->second.signal;
                    // DetectorRailBlock.getAnalogOutputSignal: how full the container cart standing on a powered detector rail is.
                    if (registry_->type(block).name.find("detector_rail") != std::string::npos) {
                        if (registry_->get(block, "powered") != "true") return 0;
                        for (LocalMinecart& cart : localMinecarts_) {
                            const int slots = cart.items.size();
                            if (cart.detector != std::array<int, 3>{x, y, z} || slots <= 0) continue;
                            float fill = 0.0f;
                            int holding = 0;
                            for (int i = 0; i < slots; ++i) {
                                const ItemStack& stack = cart.items.item(i);
                                if (stack.isEmpty()) continue;
                                fill += static_cast<float>(stack.count) / static_cast<float>(std::min(64, std::max(1, stack.maxStackSize())));
                                ++holding;
                            }
                            return static_cast<int>(std::floor(fill / static_cast<float>(slots) * 14.0f)) + (holding > 0 ? 1 : 0);
                        }
                        return 0;
                    }
                    // CopperBulbBlock.getAnalogOutputSignal: fifteen while the bulb is lit, and it has no block entity of its own.
                    if (registry_->type(block).name.find("copper_bulb") != std::string::npos) return registry_->get(block, "lit") == "true" ? 15 : 0;
                    if (storage == nullptr || storage->kind == StorageKind::EnderChest || storage->kind == StorageKind::Beacon || storage->kind == StorageKind::Spawner ||
                        storage->kind == StorageKind::TrialSpawner || storage->kind == StorageKind::Vault || storage->kind == StorageKind::Beehive ||
                        storage->kind == StorageKind::Banner) return -1;
                    // JukeboxSong's comparator_output: each disc has a number of its own.
                    if (storage->kind == StorageKind::Jukebox) {
                        const ItemStack& disc = const_cast<SimpleContainer&>(storage->items).item(0);
                        if (disc.isEmpty()) return 0;
                        static constexpr std::pair<const char*, int> kDiscs[] = {{"13", 1},       {"cat", 2},        {"blocks", 3}, {"chirp", 4},      {"far", 5},      {"mall", 6},
                                                                                 {"mellohi", 7},  {"stal", 8},       {"strad", 9},  {"ward", 10},      {"11", 11},      {"creator_music_box", 11},
                                                                                 {"wait", 12},    {"creator", 12},   {"pigstep", 13}, {"precipice", 13}, {"otherside", 14}, {"relic", 14},
                                                                                 {"bounce", 8},   {"lava_chicken", 9}, {"tears", 10}, {"5", 15}};
                        const std::string song = disc.type().name.substr(11);
                        for (const auto& [name, signal] : kDiscs) {
                            if (song == name) return signal;
                        }
                        return 15;
                    }
                    // ChiseledBookShelfBlock.getAnalogOutputSignal: the place last touched, counted from one.
                    if (storage->kind == StorageKind::ChiseledBookshelf) return std::clamp(storage->lastShelfSlot + 1, 0, 15);
                    // (the items of a storage are only reachable through SimpleContainer's non-const item(): nothing is written here)
                    SimpleContainer& items = const_cast<SimpleContainer&>(storage->items);
                    if (registry_->type(block).name == "lectern" || storage->kind == StorageKind::Lectern) {
                        // LecternBlockEntity.getRedstoneSignal: the page the book is open at, and only that.
                        const ItemStack& book = items.item(0);
                        if (book.isEmpty()) return 0;
                        return lecternSignal(storage->lectern.page, lecternPageCount(book.book));
                    }
                    const int slots = items.size();
                    if (slots <= 0) return 0;
                    float fill = 0.0f;
                    int holding = 0;
                    // CrafterBlockEntity.getRedstoneSignal: not a fill, but one for every slot that holds something or is switched off.
                    if (storage->kind == StorageKind::Crafter) {
                        int taken = 0;
                        for (int i = 0; i < slots; ++i) {
                            if (!items.item(i).isEmpty() || !crafterSlotEnabled(storage->crafter, i)) ++taken;
                        }
                        return taken;
                    }
                    for (int i = 0; i < slots; ++i) {
                        const ItemStack& stack = items.item(i);
                        if (stack.isEmpty()) continue;
                        fill += static_cast<float>(stack.count) / static_cast<float>(std::min(64, std::max(1, stack.maxStackSize())));
                        ++holding;
                    }
                    fill /= static_cast<float>(slots);
                    return static_cast<int>(std::floor(fill * 14.0f)) + (holding > 0 ? 1 : 0);
                };
                redstone.entityInside = [this](const Aabb& box, bool items) {
                    if (info_.gameType != 3 && player_.boundingBox().intersects(box)) return true;
                    if (items) {
                        for (const ItemEntity& e : itemEntities_.items()) {
                            if (!e.stack.isEmpty() && e.box().intersects(box)) return true;
                        }
                    }
                    return false;
                };
                // BasePressurePlateBlock.getEntityCount, for a weighted pressure plate: every entity in the box but a spectator (the client's
                // own are the player, the mobs and the items lying about; arrows and boats do not count here).
                redstone.entityCount = [this](const Aabb& box) {
                    int count = 0;
                    if (info_.gameType != 3 && player_.boundingBox().intersects(box)) ++count;
                    for (const ItemEntity& e : itemEntities_.items()) {
                        if (!e.stack.isEmpty() && e.box().intersects(box)) ++count;
                    }
                    if (mobSim_ != nullptr) {
                        for (const Mob& m : mobSim_->mobs()) {
                            if (!m.dead() && m.box().intersects(box)) ++count;
                        }
                    }
                    return count;
                };
                // DaylightDetectorBlock.updateSignalStrength's two readings: the sky light of the block (Level.getBrightness(SKY, pos)) and
                // how many of its levels the night has taken away (Level.getSkyDarken, which is 15 less the sky light level of the day), plus
                // the sun's angle in degrees (EnvironmentAttributes.SUN_ANGLE, 0 at noon, 180 at midnight, turning the way the sun does).
                redstone.sky = [this](int x, int y, int z) {
                    Redstone::SkyState out;
                    if (dimension_ != 0) return out;  // (a dimension with no sky light builds no daylight detector ticker: 0 is never touched)
                    const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)});
                    if (chunk == nullptr || !chunk->light) {
                        out.light = 0;
                        return out;
                    }
                    out.light = chunk->light->skyAt(x & 15, y, z & 15);
                    const double ticks = static_cast<double>(dayTime_);
                    const daycycle::Sky over = timeline_ ? timeline_->sky(ticks) : daycycle::sky(ticks);
                    out.darken = static_cast<int>(std::lround(over.darkSteps));
                    double angle = std::atan2(-static_cast<double>(over.sunDir[0]), static_cast<double>(over.sunDir[1]));
                    if (angle < 0.0) angle += 6.283185307179586;
                    out.sunAngle = angle * 180.0 / 3.14159265358979323846;
                    return out;
                };
                redstone_ = std::make_unique<Redstone>(renderer_.level(), std::move(redstone), static_cast<std::uint32_t>(rng_()));
                if (const char* speed = std::getenv("FALCON_RANDOM_TICK_SPEED")) physics_->setRandomTickSpeed(std::atoi(speed));  // (tests: lava starts fires in seconds)
            }
        }
        {
            std::string commandError;
            commands_ = CommandTree::loadFromGameData(dataRoot_, commandError, /*integrated=*/true);
            if (!commands_) falcon::log::line("commands: %s (the chat cannot run commands)\n", commandError.c_str());
        }
        {
            std::string timelineError;
            timeline_ = daycycle::Timeline::loadFromGameData(dataRoot_, timelineError);
            if (!timeline_) falcon::log::line("day cycle: %s (using the approximation)\n", timelineError.c_str());
        }
        blockTags_ = std::make_unique<BlockTags>(dataRoot_ / "data" / "minecraft" / "tags" / "block", *registry_);
        // The mods' own entities hear of their own tick and of every blow they take, from here (never from a callback a mod stored).
        wireModEntityHost();
        // The tags the mods' blocks belong to ("minecraft:mineable/pickaxe"), before anything asks for one: the game's own tools are fast on such a block and it
        // needs one to drop anything. A mod's block is in none of the game's tags otherwise (a tag is a file of the game's data).
        std::vector<ExtraBlock> modBlockList = modExtraBlocks(services_.mods.get());
        for (const ExtraBlock& extra : modExtraBlocks(services_.wasmMods.get())) modBlockList.push_back(extra);
        if (const ModRegistrations* demo = demoModRegistrations()) {
            for (const ExtraBlock& extra : demo->blocks()) modBlockList.push_back(extra);
        }
        for (const ExtraBlock& extra : modBlockList) {
            for (const std::string& tag : extra.tags) blockTags_->define(tag, {extra.name});
        }
        mining_ = std::make_unique<MiningRules>(*registry_, *blockTags_);
        loot_ = std::make_unique<BlockLoot>(dataRoot_, *registry_);
        {  // what each animal eats (Animal.isFood): the game's item tags, tag by tag (data/minecraft/tags/item/*_food.json)
            std::string foodError;
            animalFoods_ = std::make_unique<AnimalFoods>(AnimalFoods::load(dataRoot_, itemRegistry(), foodError));
            if (!foodError.empty()) falcon::log::line("animal foods: %s (the foods of 26.3 are built in)\n", foodError.c_str());
        }
        {  // the item tags (data/minecraft/tags/item): which items are swords for the sweep, and whatever else asks
            std::string itemTagError;
            itemTags_ = std::make_unique<ItemTags>(ItemTags::load(dataRoot_, itemRegistry(), itemTagError));
            if (!itemTagError.empty()) falcon::log::line("item tags: %s (no item is in a tag)\n", itemTagError.c_str());
        }
        {  // the mobs: what they need of the world
            MobsHost mobHost;
            mobHost.structureEntity = [this](const PendingMob& pending) { addStructureStand(pending); };
            mobHost.sound = [this](const std::string& event, double x, double y, double z, float volume, float pitch, bool hostile) {
                // The dragon's death is the global level event 1028 (EnderDragon, ServerLevel.globalLevelEvent): with global_sound_events on it is
                // heard everywhere at full strength; with the rule off nothing plays (LevelEventHandler.levelEvent has no case for 1028).
                if (event == "entity.ender_dragon.death") {
                    if (gameRuleOn("global_sound_events")) playWorldSound(event, SoundSource::Hostile, volume, pitch);
                    return;
                }
                const std::array<double, 3> at = {x, y, z};
                playWorldSound(event, hostile ? SoundSource::Hostile : SoundSource::Neutral, volume, pitch, &at);
            };
            mobHost.hurtPlayer = [this](float amount, double fromX, double fromZ, float knockback) { mobHitsPlayer(amount, fromX, fromZ, knockback); };
            mobHost.explode = [this](double x, double y, double z, float power) {
                if (physics_) physics_->explode(x, y, z, power);
            };
            mobHost.wantsHeld = [this](const Mob& cube, Item held) {
                return cube.baby() ? held != Item::Air && itemRegistry().item(held).name == "slime_ball" : cube.carried == Block::Air && sulfurArchetypeOf(held) >= 0;
            };
            mobHost.hurting = [this](int id, const char* species, float& amount) {
                wasm::ModAsk asked;
                asked.id = id;
                asked.entity = species;
                asked.amount = amount;
                const bool goes = askMods(wasm::kEventMobHurting, asked);
                amount = asked.amount;
                return goes;
            };
            mobHost.swallow = [this](Mob& cube) {  // (SulfurCube: a grown, empty one takes the block it reaches)
                if (cube.pickupTimer > 0) {
                    --cube.pickupTimer;
                    return;
                }
                if (cube.baby() || cube.carried != Block::Air || cube.age % 10 != 0) return;
                for (ItemEntity& e : itemEntities_.items()) {
                    if (e.stack.isEmpty() || std::abs(e.x - cube.x) > 1.0 || std::abs(e.z - cube.z) > 1.0 || std::abs(e.y - cube.y) > 1.0 || sulfurArchetypeOf(e.stack.item) < 0) continue;
                    const Item item = e.stack.item;
                    e.stack.shrink(1);
                    giveCubeBlock(cube, item);
                    return;
                }
            };
            mobHost.shieldBlocks = [this](double fromX, double fromZ) { return blockingWithShield() && projectiles::shieldCovers(fromX, fromZ, player_.x, player_.z, player_.yaw); };
            mobHost.arrowEffects = [this](const std::vector<MobEffectSpec>& effects) {  // (also a splash potion's, which no shield turns)
                for (const MobEffectSpec& spec : effects) addEffect(spec.id, spec.duration, spec.amplifier, spec.showIcon);
            };
            // TargetBlock.onProjectileHit: an arrow (or a fireball) of the world's own came to a block, and a target block among them answers
            // it with the signal its twenty (an arrow) or eight ticks hold.
            mobHost.projectileHitBlock = [this](int x, int y, int z, int face, double hitX, double hitY, double hitZ, bool arrow, bool burning, const Projectile& shot) {
                if (physics_) physics_->projectileHit(x, y, z, face, hitY, burning);
                if (registry_) shatterPot(x, y, z);
                if (redstone_ && registry_ && registry_->type(renderer_.level().block(x, y, z)).name == "target") {
                    const int signal = redstone_->projectileHit(x, y, z, hitX, hitY, hitZ, face, arrow);
                    // TargetBlockTrigger: the player's own arrow (owner and origin kept on the shot) that hit the target, with how far it was shot.
                    if (signal > 0 && arrow && shot.ownerId == projectiles::kPlayerOwner) {
                        const double far = std::hypot(hitX - shot.shotX, hitZ - shot.shotZ);
                        advancementEvent("target_hit", {}, {}, {}, {}, {}, {}, signal, far);
                    }
                }
            };
            mobHost.lightFire = [this](int x, int y, int z) {
                if (physics_ == nullptr || !registry_) return;
                const Block fire = physics_->fireStateAt(x, y, z);
                if (!registry_->isAir(fire)) setBlock(x, y, z, fire);
            };
            mobHost.dragonBreath = [this](double x, double y, double z) { dragonFireballBreath(x, y, z); };
            mobHost.dropItem = [this](ItemStack stack, double x, double y, double z) {
                if (!gameRuleOn("mob_drops")) return;
                itemEntities_.spawn(std::move(stack), x, y, z, static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2, static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
            };
            // A mob's death rolls its entity table (BlockLoot::rollMob): furnace_smelt reads the smelting recipes of the running game.
            mobHost.rollTable = [this](const std::string& path, const MobLoot& mob) {
                if (!loot_) return std::vector<ItemStack>{};
                const auto recipes = currentRecipeManager();
                loot_->setRecipes(recipes.get());
                return loot_->rollMob(path, mob, rng_);
            };
            mobHost.thrownTaken = [this](const std::string& species, const std::string& item) {
                // A piglin does not count it while the player wears gold armour (the piglin-safe pieces are the golden ones).
                for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
                    const ItemStack& worn = inventory_.item(slot);
                    if (!worn.isEmpty() && worn.type().name.starts_with("golden_")) return;
                }
                advancementEvent("thrown_item_picked_up_by_entity", species, item);
            };
            // (a trap's bolt: a flash and the sound, no fire and no harm; LightningBolt with visualOnly)
            mobHost.trapBolt = [this](double x, double y, double z) {
                strikeLightning(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)), false, true);
            };
            mobHost.allayThrow = [this](ItemStack stack, double x, double y, double z) {
                if (!gameRuleOn("mob_drops")) return;
                itemEntities_.spawn(std::move(stack), x, y, z, static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2, static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f).thrower = ItemEntity::Thrower::Allay;
            };
            mobHost.allayDropOnBlock = [this](const std::string& item) { advancementEvent("allay_drop_item_on_block", {}, item, "note_block"); };
            // (a death or a birth drops its experience where it happened: the game rule mob_drops is about the items, and the experience
            // is dropped even when it is off)
            mobHost.addExperience = [this](int points, double x, double y, double z) { awardExperienceOrbs(points, x, y, z); };
            mobHost.entityDied = [this](double x, double y, double z, int experience) { catalystDied(x, y, z, experience); };
            mobHost.particle = [this](const char* name, double x, double y, double z, double vx, double vy, double vz) {
                if (std::string_view(name) == "explosion_emitter") explosionParticles(x, y, z, 6.0f);
                else if (const std::string_view item(name); item == "item_slime" || item == "item_cobweb" || item == "item_snowball") {
                    // ParticleTypes.ITEM_SLIME, ITEM_COBWEB and ITEM_SNOWBALL: BreakingItemParticle of the item's own picture (the items atlas, not a
                    // particles/ json), with no speed of the caller's.
                    const std::string texture = item == "item_slime" ? "item/slime_ball" : item == "item_cobweb" ? "block/cobweb" : "item/snowball";  // (Items.COBWEB is the block's own picture)
                    particles_.spawnItemBit(x, y, z, 0.0, 0.0, 0.0, static_cast<int>(models_.layerFor(texture)), true);
                } else particles_.spawnNamed(name, x, y, z, vx, vy, vz);
            };
            mobHost.blockBreak = [this](Block broken, int x, int y, int z) { spawnBlockBreakParticles(broken, x, y, z); };
            mobHost.blockParticle = [this](Block state, double x, double y, double z, double vx, double vy, double vz) {
                // TerrainParticle.createTerrainParticle: no bit for air, for a block whose shape is invisible (a barrier, a light, a moving piston)
                // or for one that throws none (fire, a structure void), as spawnBlockBreakParticles also leaves them out.
                const std::string& name = registry_->type(state).name;
                if (registry_->isAir(state) || name == "barrier" || name == "light" || name == "moving_piston" || name == "fire" || name == "soul_fire" ||
                    name == "structure_void") {
                    return;
                }
                const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
                const StateRender& render = models_.render(state);
                std::uint32_t tint = 0xFFFFFF;  // (the block's own tint at the cell, as BlockColors.getTintSource gives it; grass is left untinted here too)
                if (name != "grass_block") {
                    int biome = -1;
                    if (const Chunk* chunk = renderer_.level().chunk({chunkOf(bx), chunkOf(bz)}); chunk != nullptr && chunk->biomes) biome = chunk->biomes->at(bx & 15, by, bz & 15);
                    tint = models_.tintColorForBiome(render, biome, bx, bz);
                }
                particles_.spawnTerrainBit(x, y, z, vx, vy, vz, static_cast<int>(render.particleLayer), tint);
            };
            mobHost.enderTeleportBits = [this](int fromX, int fromY, int fromZ, int toX, int toY, int toZ, double width, double height) {
                // LevelEventHandler case 2018: 128 portal bits, each at a random point along the way from the old block to the new one (lerp by
                // nextDouble), jittered across the enderman's box, with a small random speed.
                for (int particle = 0; particle < 128; ++particle) {
                    const double along = static_cast<double>(randomFloat());
                    const float vx = (randomFloat() - 0.5f) * 0.2f, vy = (randomFloat() - 0.5f) * 0.2f, vz = (randomFloat() - 0.5f) * 0.2f;
                    const double x = toX + (fromX - toX) * along + (static_cast<double>(randomFloat()) - 0.5) * width * 2.0;
                    const double y = toY + (fromY - toY) * along + static_cast<double>(randomFloat()) * height;
                    const double z = toZ + (fromZ - toZ) * along + (static_cast<double>(randomFloat()) - 0.5) * width * 2.0;
                    particles_.spawnNamed("portal", x, y, z, vx, vy, vz);
                }
            };
            mobHost.dragonFlame = [this](bool on, double x, double y, double z) { dragonFlame(on, x, y, z); };
            mobHost.pushPlayer = [this](double vx, double vy, double vz) {
                player_.vx += vx;
                player_.vy += vy;
                player_.vz += vz;
            };
            mobHost.burnPlayer = [this](int ticks) { burnTicks_ = std::max(burnTicks_, burnTicksFor(ticks)); };
            mobHost.barter = [this](double x, double y, double z) {  // (data/minecraft/loot_table/gameplay/piglin_bartering)
                if (!loot_) return;
                for (ItemStack& stack : loot_->roll("gameplay/piglin_bartering", rng_)) itemEntities_.spawn(std::move(stack), x, y, z, static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2, static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
            };
            mobHost.bred = [this](const std::string& child, int parentA, int parentB) {  // (BreedGoal.breed: the player who fed a parent is the one credited)
                const bool byPlayer = loveCause_.count(parentA) != 0 || loveCause_.count(parentB) != 0;
                loveCause_.erase(parentA);
                loveCause_.erase(parentB);
                if (byPlayer) {
                    // BredAnimalsTrigger: the child, and the species of each parent (the frog, sniffer and turtle criteria name the parents).
                    std::string parent, partner;
                    if (mobSim_) {
                        if (const Mob* a = mobSim_->find(parentA); a != nullptr) parent = std::string(a->species->id);
                        if (const Mob* b = mobSim_->find(parentB); b != nullptr) partner = std::string(b->species->id);
                    }
                    if (advancementTree_ && !remote_) {
                        advancementTree_->bred(advancements_, child, parent, partner, [this](const AdvancementDef& d) {
                            advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
                            grantAdvancement(d.id);
                        });
                    }
                    addStat("custom/animals_bred");  // Animal.spawnChildFromBreeding: cause.awardStat(Stats.ANIMALS_BRED), once for the pair
                }
            };
            mobHost.arrowKill = [this](const std::string& species, bool crossbow, const std::vector<std::string>& victims, double reach) {
                const auto grant = [this](const AdvancementDef& d) {
                    advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
                    grantAdvancement(d.id);
                };
                if (advancementTree_ && !remote_) {  // KilledByArrowTrigger: the victims this arrow has killed, and the weapon that fired it
                    advancementTree_->killedByArrow(advancements_, victims, crossbow ? "crossbow" : "bow", grant);
                }
                // Mob.awardKillScore through LivingEntity.die: a player's arrow that kills counts like a blow (the kill statistics and player_killed_entity).
                if (remote_) return;
                ++stats_["custom/mob_kills"];
                ++stats_["killed/" + species];
                // PlayerKilledEntityTrigger: the arrow is the blow's direct entity, and the victim's distance from the player (sniper_duel).
                if (advancementTree_) advancementTree_->happened(advancements_, "player_killed_entity", species, {}, {}, grant, {}, {}, {}, -1, reach, "arrow");
            };
            mobHost.playerProjectileKill = [this](const std::string& species, const std::string& direct, double reach) {
                // The same kill as an arrow's: the statistics, and player_killed_entity with the fireball as the blow's direct entity (return_to_sender).
                if (remote_) return;
                ++stats_["custom/mob_kills"];
                ++stats_["killed/" + species];
                if (advancementTree_) {
                    advancementTree_->happened(advancements_, "player_killed_entity", species, {}, {}, [this](const AdvancementDef& d) {
                        advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
                        grantAdvancement(d.id);
                    }, {}, {}, {}, -1, reach, direct);
                }
            };
            mobHost.arrowInBlock = [this](int x, int y, int z) {
                if (redstone_) redstone_->arrowPress(x, y, z);
            };
            mobHost.playerArrowHurt = [this](double damage, bool spectral) {
                advancementEvent("player_hurt_entity", spectral ? "spectral_arrow" : "arrow", "", "", "", "", "", 0, damage);
            };
            mobHost.projectileBlockedByShield = [this] { advancementEvent("entity_hurt_player", "projectile"); };
            mobHost.arrowStuckInPlayer = [this] {
                advanceStuckArrows();  // (the count is brought up to this tick first, so the timer of the ones already there is right)
                ++playerArrows_;
            };
            mobHost.villagerCured = [this] { advancementEvent("cured_zombie_villager"); };
            mobHost.heroGift = [this](const std::string& table, double x, double y, double z) {  // (gameplay/hero_of_the_village/<profession>_gift)
                if (!loot_) return;
                for (ItemStack& stack : loot_->roll(table, rng_)) itemEntities_.spawn(std::move(stack), x, y, z, static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2, static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
            };
            mobHost.catGift = [this](double x, double y, double z) {  // (data/minecraft/loot_table/gameplay/cat_morning_gift)
                if (!loot_) return;
                for (ItemStack& stack : loot_->roll("gameplay/cat_morning_gift", rng_)) itemEntities_.spawn(std::move(stack), x, y, z, static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2, static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
            };
            mobHost.effectPlayer = [this](const char* effect, int ticks, int amplifier) { addEffect(effect, ticks, amplifier); };
            mobHost.surfaceY = [this](int x, int z) { return renderer_.surfaceHeight(x, z); };
            // WindChargedMobEffect's burst: the block physics' non-destructive blast, which pushes what is near and breaks nothing.
            mobHost.windBurst = [this](double x, double y, double z, float radius) {
                if (physics_ == nullptr) return;
                TriggerBlast blast;
                blast.radius = radius;
                physics_->triggerExplosion(x, y, z, blast);
            };
            mobHost.light = [this](int x, int y, int z, int& sky, int& block) { renderer_.lightAt(x, y, z, sky, block); };
            mobHost.setBlock = [this](int x, int y, int z, Block b) { return setBlock(x, y, z, b); };  // (a shorn sheep eats the grass under it)
            mobHost.compost = [this](int x, int y, int z, const std::string& item) { return compostInto(x, y, z, item); };
            mobHost.harvestCrop = [this](int x, int y, int z) {  // Level.destroyBlock with drops (levelEvent 2001)
                const Block crop = renderer_.level().block(x, y, z);
                const BlockType& type = registry_->type(crop);
                const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
                playBlockSound(crop, "break", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
                spawnBlockBreakParticles(crop, x, y, z);
                if (setBlock(x, y, z, Block::Air)) dropUnsupported(crop, x, y, z);
            };
            mobHost.throwItem = [this](ItemStack stack, double x, double y, double z, double toX, double toY, double toZ) {
                double dx = toX - x, dy = toY - y, dz = toZ - z;
                const double length = std::max(1e-4, std::sqrt(dx * dx + dy * dy + dz * dz));
                itemEntities_.spawn(std::move(stack), x, y, z, dx / length * 0.3, dy / length * 0.3, dz / length * 0.3, 10, randomFloat() * 6.2831855f);
            };
            mobSim_ = std::make_unique<Mobs>(std::move(mobHost), static_cast<std::uint64_t>(info_.seed));
        }
        loadBreakImages();
    if (!support_) falcon::log::line("plant rules: %s (plants will not pop off)\n", supportError.c_str());
        std::string previewError;
        playerPreview_ = PlayerPreview::create(resources, dataRoot_, previewError);
        if (!playerPreview_) falcon::log::line("player model: %s (the inventory will not show the player)\n", previewError.c_str());
        std::string mobError;
        mobs_ = MobRenderer::create(resources, dataRoot_, mobError);
        if (!mobs_) falcon::log::line("mobs: %s (they will not be drawn)\n", mobError.c_str());
    }
    TerrainGenerator::Spawn spawn{};
    if (deferred_ && deferred_->spawnThread.joinable()) {
        deferred_->spawnThread.join();
        spawn = {deferred_->spawnX, deferred_->spawnY, deferred_->spawnZ};
    } else {
        spawn = renderer_.findSpawn();
    }
    falcon::log::line("spawn found: %.1f %.1f %.1f (%s)\n", spawn.x, spawn.y, spawn.z, overworld_ ? "game generator" : "simple terrain");
    spawn_ = {spawn.x, spawn.y, spawn.z};
    worldSpawn_ = spawn_;
    player_.setPosition(spawn.x, spawn.y, spawn.z);
    spawnFixupPending_ = !remote_;
    player_.canFly = info.gameType == 1 || info.gameType == 3;  // creative and spectator
    player_.spectator = info.gameType == 3;
    player_.flying = player_.spectator;
    debugEntries_.load(services.gameDir / "debug-profile.json");
    // The world's own save: what the player changed comes back as the chunks are made, and the player stands where they left off.
    savePath_ = services.gameDir / "saves" / info.folder / "falcon_save.dat";
    chat_.useHistoryFile(services.gameDir / "command_history.txt");
    // The LOD columns made for this world (the "Real Terrain Distance" fill) are kept beside the save, so a place is
    // generated once: `<world>/lod`. Reading is always allowed; writing follows the save switch (see setSavingEnabled).
    renderer_.setLodStore(savePath_.parent_path());
    renderer_.setLodStoreWritable(info_.madeByFalcon && (savingEnabled_ || std::getenv("FALCON_SAVE") != nullptr));  // (nothing is written into a world of Minecraft's)
    renderer_.setEdits(edits_);
    lavaFluids_.setFizz([this](int fx, int fy, int fz) { fizzAt(fx, fy, fz); });
    dims_[0].generator = overworld_;
    dims_[0].decorator = renderer_.decoratorPtr();
    if (dims_[0].decorator) {  // (the window the Overworld's chunks are finished through: see DimensionState::features)
        dims_[0].features = dims_[0].decorator->featureTable();
        dims_[0].structures = dims_[0].decorator->structures();
        const std::shared_ptr<const Decorator> decorator = dims_[0].decorator;
        dims_[0].build = [decorator](Chunk& chunk, int cx, int cz) { decorator->build(chunk, cx, cz); };
    }
    dims_[0].edits = edits_;
    dims_[0].visited = true;
    if (info_.madeByFalcon) {
        loadSave();
    } else if (!remote_) {
        loadGamePlayer();
    }
    if (const char* start = std::getenv("FALCON_START_DIMENSION"); start != nullptr && !remote_) {  // (a test aid: begin in the Nether (1) or the End (2))
        const int d = std::atoi(start);
        if (d == 1) travelTo(1, spawn_[0] / 8.0, 70.0, spawn_[2] / 8.0, false);
        else if (d == 2) travelTo(2, 100.5, 49.0, 0.5, false);
    }
}

GameSession::~GameSession() {
    if (deferred_) deferred_->join();
    entityCullWorker_.stop();  // (the worker reads this session's entity lists: nothing may outlive it)
    renderer_.shutdownWorkers();  // (the chunk workers read the generators, structures and this session: they stop before any of it is destroyed)
    if (services_.mods && ready_ && !remote_) services_.mods->left();  // (ClientPlayConnectionEvents.DISCONNECT)
    if (services_.wasmMods) services_.wasmMods->setBridge({});  // (nothing of this world may be reached from a mod once it is gone)
    if (remote_) net::setComponentTranslator(nullptr);
    // PlayerList.remove: the player leaving the world is leave_game, and it is written with the rest of the statistics.
    if (ready_ && !remote_) addStat("custom/leave_game");
    // The underwater loop and its additions end with the world (the sounds outlive the session, and a loop would go on for ever).
    for (const UnderwaterLoop& loop : underwaterLoops_) services_.sounds.fadeOutLoop(loop.voice, 0.0f);
    stopUnderwaterAdditions();
    if (elytraWind_.voice != 0) services_.sounds.fadeOutLoop(elytraWind_.voice, 0.0f);  // (the glide's wind too)
    stopMinecartSounds();
    for (const auto& buzz : beeBuzz_) services_.sounds.fadeOutLoop(buzz.second.voice, 0.0f);
    for (const auto& beam : guardianBeams_) services_.sounds.fadeOutLoop(beam.second.voice, 0.0f);
    for (const auto& dig : digVoices_) services_.sounds.fadeOutLoop(dig.second, 0.0f);
    for (const auto& loop : biomeLoops_) services_.sounds.fadeOutLoop(loop.second.voice, 0.0f);
    save();
    finishSaving();  // (save() returns early in some cases: an autosave may still be writing)
}

// A world Minecraft saved: the player stands where the game left them, with what they carried. Nothing is written back.
void GameSession::loadGamePlayer() {
    for (const auto& [rule, value] : info_.gameRules) {
        gameRules_[rule] = value;
        applyGameRule(rule, value);
    }
    const std::optional<SavedGamePlayer> p = readSavedGamePlayer(services_.gameDir / "saves" / pathFromUtf8(info_.folder));
    if (!p) return;
    spawnFixupPending_ = false;
    if (p->gameType >= 0 && p->gameType != info_.gameType) setGameType(p->gameType);
    player_.yaw = player_.yawO = p->yaw;
    player_.pitch = player_.pitchO = p->pitch;
    vitals_.health = std::clamp(p->health, 1.0f, vitals_.maxHealth);
    vitals_.food = p->food;
    vitals_.level = p->level;
    vitals_.progress = p->progress;
    lastHealthShown_ = displayHealth_ = static_cast<int>(std::ceil(vitals_.health));
    for (const auto& [slot, tag] : p->items) {
        if (slot >= 0 && slot < Inventory::kSize) inventory_.item(slot) = stackFromNbt(tag);
    }
    inventory_.setSelected(p->selectedSlot);
    if (p->dimension == 0) {
        player_.setPosition(p->x, p->y, p->z);
    } else {
        travelTo(p->dimension, p->x, p->y, p->z, false);
    }
}

// What loadSave() puts back: the player (where they stood, what they carried and how they were), and the items lying about. The block edits are read into
// `edits_` and applied by the renderer to every chunk it makes.
void GameSession::loadSave() {
    // The world's game rules as level.dat keeps them (what Create New World's More tab set), then what /gamerule changed
    // since, which the save file carries and which is applied over these below.
    for (const auto& [rule, value] : info_.gameRules) {
        gameRules_[rule] = value;
        applyGameRule(rule, value);
    }
    loadCommandData();
    WorldSave saved;
    std::string error;
    finishSaving();
    if (!readWorldSave(savePath_, saved, *edits_, *registry_, error)) {
        if (!error.empty()) falcon::log::line("%s: starting from the spawn\n", error.c_str());
        return;
    }
    falcon::log::line("loaded the save: %zu edited blocks in %zu chunks, %zu items and %zu experience orbs lying about\n", edits_->size(), edits_->chunkCount(),
                      saved.items.size(), saved.orbs.size());
    if (saved.hasPlayer) {
        spawnFixupPending_ = false;
        const SavedPlayer& p = saved.player;
        if (p.gameType >= 0 && p.gameType != info_.gameType) setGameType(p.gameType);
        player_.setPosition(p.x, p.y, p.z);
        player_.yaw = player_.yawO = p.yaw;
        player_.pitch = player_.pitchO = p.pitch;
        player_.flying = p.flying && player_.canFly;
        vitals_.health = std::clamp(p.health, 1.0f, vitals_.maxHealth);
        vitals_.food = p.food;
        vitals_.saturation = p.saturation;
        vitals_.level = p.level;
        vitals_.progress = p.progress;
        lastHealthShown_ = displayHealth_ = static_cast<int>(std::ceil(vitals_.health));
        for (const auto& [slot, stack] : p.inventory) {
            if (slot >= 0 && slot < Inventory::kSize) inventory_.item(slot) = stack;
        }
        inventory_.setSelected(p.selectedSlot);
        for (const SavedEffect& e : p.effects) addEffect(e.id, e.duration, e.amplifier, e.showIcon, e.ambient);  // (the effects that were running come back)
        lastDeath_ = p.lastDeath;
        if (p.hasEnchantmentSeed) enchantmentSeed_ = p.enchantmentSeed;  // (the table's offers carry on from where they were)
    }
    for (const ItemEntity& e : saved.items) itemEntities_.items().push_back(e);
    xpOrbs_.setOrbs(saved.orbs);  // (the experience that was lying about comes back too: the game keeps it as entities of the level)
    loadBoats(saved.boats);
    loadMinecarts(saved.minecarts);
    loadHangings(saved.hangings);
    loadStands(saved.stands);
    loadModEntities(saved.modEntities);  // (the mod entities that asked to be kept, in the dimension the world was left in)
    storages_.fromNbt(saved.containers);
    session::sculkCursorsFromNbt(saved.sculk, sculkCursors_);  // (the charges walking out from the catalysts carry on where they stopped)
    signs_.fromNbt(saved.signs);
    structureBlocks_.fromNbt(saved.structureBlocks);
    signMeshes_.clear();
    maps_.fromNbt(saved.maps);  // (the maps of the Overworld: this file is its own)
    for (const auto& [slot, stack] : saved.enderChest) enderChest_.item(slot) = stack;
    for (const auto& [rule, value] : saved.gameRules) {  // /gamerule settings come back and take effect again
        gameRules_[rule] = value;
        applyGameRule(rule, value);
    }
    if (saved.difficulty >= 0 && saved.difficulty <= 3) difficulty_ = saved.difficulty;
    stats_ = saved.stats;
    advancements_.insert(saved.advancements.begin(), saved.advancements.end());
    // What the mods keep of this world, which the file the player was in holds: travelTo below stashes the Overworld's own when the world opens in the
    // Nether or the End, and those dimensions' files bring theirs back when they are prepared.
    modData_.load(saved.modData);
    if (mobSim_ && saved.mobs.type == NbtTag::Type::Compound) {
        mobSim_->fromNbt(saved.mobs);
        if (const NbtTag* shots = saved.mobs.get("shots"); shots != nullptr) mobSim_->projectiles() = projectilesFromNbt(*shots);
    }
    dayTime_ = saved.dayTime >= 0 ? saved.dayTime : daycycle::kNoon;  // (a world from before there was a clock was always noon)
    gameTime_ = saved.gameTime;
    inhabited_[0] = std::move(saved.inhabited);
    // The weather comes back as it was left (a save from before there was weather starts clear, and the cycle picks a spell for itself). The
    // levels the frame draws are set to what they eases towards, so a world reopened in the rain is wet from its first frame.
    if (saved.hasWeather) {
        weather_.raining = saved.weatherRaining;
        weather_.thundering = saved.weatherThundering;
        weather_.rainTime = saved.rainTime;
        weather_.thunderTime = saved.thunderTime;
        weather_.clearWeatherTime = saved.clearWeatherTime;
        weather_.rainLevel = weather_.raining ? 1.0f : 0.0f;
        weather_.thunderLevel = weather_.thundering ? 1.0f : 0.0f;
    }
    dragonStarted_ = saved.dragonState >= 1;
    dragonDead_ = saved.dragonState == 2;
    dragonPreviouslyKilled_ = saved.dragonState >= 2;
    respawnStage_ = -1;
    exitPortalY_ = -1;
    exitPortalBuilt_ = false;
    dragonEggPlaced_ = dragonPreviouslyKilled_;  // (the egg is the first kill's only)
    dragonGatewayOrder_.clear();
    if ((saved.dimension == 1 || saved.dimension == 2) && saved.hasPlayer) travelTo(saved.dimension, saved.player.x, saved.player.y, saved.player.z, false);  // (back in the Nether or the End)
}

void GameSession::save(bool inBackground) {
    static const bool forced = std::getenv("FALCON_SAVE") != nullptr;  // (test runs do not save unless asked to)
    if (!ready_ || !info_.madeByFalcon || (!forced && (!savingEnabled_ || pinnedPose_))) return;
    finishSaving();  // (one writer at a time)
    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->worldSaved();  // (before the file is written: a mod may still be changing things)
    WorldSave out;
    out.hasPlayer = true;
    SavedPlayer& p = out.player;
    // A survival player who is dead when the world is left starts again at the spawn with full health, as after Respawn.
    // A hardcore death has no respawn: the save keeps the body where it fell, as a spectator.
    const bool hardcoreDeath = dead_ && info_.hardcore;
    const bool reviveDead = dead_ && !info_.hardcore;
    p.x = reviveDead ? spawn_[0] : player_.x;
    p.y = reviveDead ? spawn_[1] : player_.y;
    p.z = reviveDead ? spawn_[2] : player_.z;
    p.yaw = player_.yaw;
    p.pitch = player_.pitch;
    p.flying = hardcoreDeath ? true : player_.flying;
    p.health = reviveDead ? vitals_.maxHealth : vitals_.health;
    p.food = reviveDead ? 20 : vitals_.food;
    p.saturation = vitals_.saturation;
    p.level = vitals_.level;
    p.progress = vitals_.progress;
    p.selectedSlot = inventory_.selected;
    p.lastDeath = lastDeath_;
    p.gameType = hardcoreDeath ? 3 : info_.gameType;
    p.enchantmentSeed = enchantmentSeed_;
    p.hasEnchantmentSeed = true;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        if (!inventory_.item(slot).isEmpty()) p.inventory.emplace_back(slot, inventory_.item(slot));
    }
    for (const ActiveEffect& e : effects_) p.effects.push_back(SavedEffect{e.id, e.duration, e.amplifier, e.showIcon, e.ambient});
    stashDimension();  // (what is lying about and walking now goes into its dimension's own part)
    out.items = dims_[0].items;
    out.orbs = dims_[0].orbs;
    out.boats = dims_[0].boats;
    out.minecarts = dims_[0].minecarts;
    out.hangings = dims_[0].hangings;
    out.stands = dims_[0].stands;
    out.modEntities = dims_[0].modEntities;
    out.containers = dims_[0].containers;
    out.sculk = session::sculkCursorsToNbt(sculkCursors_);  // (the sculk spreaders are not kept per dimension: the Overworld's file holds them all)
    out.signs = dims_[0].signs;
    out.structureBlocks = dims_[0].structureBlocks;
    out.maps = dims_[0].maps;
    for (int slot = 0; slot < enderChest_.size(); ++slot) {
        if (!enderChest_.item(slot).isEmpty()) out.enderChest.emplace_back(slot, enderChest_.item(slot));
    }
    out.gameRules = gameRules_;
    saveCommandData();
    out.difficulty = difficulty_;
    out.stats = stats_;
    out.advancements.assign(advancements_.begin(), advancements_.end());
    out.modData = dims_[0].modData;  // (each dimension's own keeps its data: this file is the Overworld's, whatever dimension the player is in)
    out.dayTime = dayTime_;
    out.hasWeather = true;
    out.weatherRaining = weather_.raining;
    out.weatherThundering = weather_.thundering;
    out.rainTime = weather_.rainTime;
    out.thunderTime = weather_.thunderTime;
    out.clearWeatherTime = weather_.clearWeatherTime;
    out.mobs = dims_[0].mobs;
    out.dimension = (dead_ && !info_.hardcore) ? 0 : dimension_;
    out.dragonState = dragonDead_ ? 2 : dragonPreviouslyKilled_ ? 3 : dragonStarted_ ? 1 : 0;
    out.gameTime = gameTime_;
    out.inhabited = inhabited_[0];
    // Everything to be written is now a copy (the block edits, shared with the game, lock themselves): making the files and writing them needs no more of the game.
    struct OtherDimension {
        int dimension;
        std::filesystem::path file;
        std::shared_ptr<WorldEdits> edits;
        WorldSave save;
    };
    std::vector<OtherDimension> others;
    for (int d = 1; d <= 2; ++d) {  // the Nether and the End, if the player has been
        const DimensionState& dim = dims_[static_cast<std::size_t>(d)];
        if (!dim.visited || !dim.edits) continue;
        WorldSave other;
        other.items = dim.items;
        other.orbs = dim.orbs;
        other.boats = dim.boats;
        other.minecarts = dim.minecarts;
        other.hangings = dim.hangings;
        other.stands = dim.stands;
        other.modEntities = dim.modEntities;
        other.containers = dim.containers;
        other.signs = dim.signs;
        other.structureBlocks = dim.structureBlocks;
        other.maps = dim.maps;
        other.mobs = dim.mobs;
        other.modData = dim.modData;
        other.inhabited = inhabited_[static_cast<std::size_t>(d)];
        others.push_back({d, dimensionSavePath(d), dim.edits, std::move(other)});
    }
    lastSaveTicks_ = playerAgeTicks_;
    auto write = [file = savePath_, out = std::move(out), edits = dims_[0].edits, registry = registry_, others = std::move(others)] {
        try {
            const std::string error = writeWorldSave(file, out, *edits, *registry);
            for (const OtherDimension& other : others) {
                const std::string otherError = writeWorldSave(other.file, other.save, *other.edits, *registry);
                if (!otherError.empty()) falcon::log::line("could not save the %s: %s\n", other.dimension == 1 ? "Nether" : "End", otherError.c_str());
            }
            if (!error.empty()) {
                falcon::log::line("could not save the world: %s\n", error.c_str());
                return;
            }
            falcon::log::line("saved the world: %zu edited blocks in %zu chunks\n", edits->size(), edits->chunkCount());
        } catch (const std::exception& e) {
            falcon::log::line("could not save the world: %s\n", e.what());
        }
    };
    if (inBackground) {
        savingNow_ = true;  // (the saving indicator shows while the thread writes)
        saveThread_ = std::thread([this, job = std::move(write)]() {
            job();
            savingNow_ = false;
        });
    }
    else write();
}

int GameSession::renderDistance() const { return std::clamp(services_.options.renderDistance, kMinRenderDistance, kMaxRenderDistance); }

std::string GameSession::describe() const {
    static const char* const kModes[] = {"survival", "creative", "adventure", "spectator"};
    const RenderStats rs = renderer_.stats();
    char buffer[480];
    std::snprintf(buffer, sizeof(buffer), "world '%s' (seed %lld), %s, game mode %s, %s at %.1f %.1f %.1f, render distance %d, %d chunks loaded, %d jobs waiting, %.0f fps", info_.name.c_str(),
                  static_cast<long long>(info_.seed), dimension_ == 0 ? "Overworld" : dimension_ == 1 ? "Nether" : "End", kModes[std::clamp(info_.gameType, 0, 3)], ready_ ? "playing" : "loading", player_.x, player_.y, player_.z,
                  renderDistance(), rs.chunksLoaded, rs.jobsWaiting, fps_);
    return buffer;
}

bool GameSession::isDown(const char* action) const {
    const std::size_t index = keyMappingIndex(action);
    if (index >= kKeyMappingCount) return false;
    const KeyId key = services_.options.keyBindings.key(index);
    if (key.isUnbound()) return false;
    return key.type == KeyId::Type::Keyboard ? window_.keyDown(key.code) : window_.mouseDown(key.code);
}

void GameSession::setIrisPipeline(IrisPipeline* pipeline) { renderer_.setIris(pipeline); }

IrisFrame GameSession::irisFrame(int framebufferWidth, int framebufferHeight, float seconds, int frameCounter) const {
    const Camera cam = camera();
    IrisFrame frame;
    frame.view = falcon::cameraView(cam);
    frame.projection = falcon::perspective(cam.fov, static_cast<float>(framebufferWidth) / static_cast<float>(std::max(1, framebufferHeight)), 0.05f, renderer_.farPlane());
    frame.camera = {static_cast<float>(cam.x), static_cast<float>(cam.y), static_cast<float>(cam.z)};
    frame.nearPlane = 0.05f;
    // (Iris's `far` is the render distance in blocks: packs put their fog by it. With the LODs in the pack's picture it is theirs, or the fog would hide them.)
    frame.farPlane = std::max(static_cast<float>(renderDistance() * 16), renderer_.packLodBlocks());
    frame.time = seconds;
    frame.frameTime = 1.0f / 60.0f;
    frame.frameCounter = frameCounter;
    frame.worldTime = static_cast<int>(((dayTime_ % 24000) + 24000) % 24000);
    frame.worldDay = static_cast<int>(dayTime_ / 24000);
    {
        const float* m = frame.view.m.data();  // (the view matrix's third row is the way back from the eye)
        const auto hit = raycastBlocks(renderer_.level(), {cam.x, cam.y, cam.z}, {-m[2], -m[6], -m[10]}, renderDistance() * 16.0);
        frame.centerDistance = hit ? static_cast<float>(hit->distance) : 1.0e9f;
    }
    frame.sunAngle = 6.2831853f * (static_cast<float>(frame.worldTime) / 24000.0f);
    frame.shadowAngle = frame.sunAngle;  // (the light that casts the shadows follows the moon through the night: 0.5 sunset, 1 sunrise)
    const double skyTime = static_cast<double>(dayTime_) + (timeFrozen_ || timePaused_ || !gameRuleOn("advance_time") ? 0.0 : partialTick_ * timeRate_);
    daycycle::Sky skyNow = dimension_ != 0 ? dimensionSky(cam) : timeline_ ? timeline_->sky(skyTime) : daycycle::sky(skyTime);
    weather_.showFlash = !services_.options.hideLightningFlash;  // (Options.hideLightningFlash: read by applyToSky here and in the render)
    if (dimension_ == 0) weather::applyToSky(skyNow, weather_);  // (a shader pack's fogColor and skyColor follow the storm as the game's do)
    frame.fogColor = skyNow.horizon;
    frame.skyColor = skyNow.zenith;
    int sky = 15, block = 0;
    renderer_.lightAtWithCarried(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)), sky, block);
    frame.eyeSkyLight = sky;
    frame.eyeBlockLight = block;
    frame.eyeInWater = ready_ && player_.isUnderWater();
    frame.rainStrength = weather_.rainLevel;
    frame.wetness = frame.rainStrength;
    frame.maxHealth = vitals_.maxHealth;
    if (survivalBars()) {
        frame.health = vitals_.maxHealth > 0.0f ? vitals_.health / vitals_.maxHealth : 1.0f;
        frame.hunger = static_cast<float>(vitals_.food) / 20.0f;
        frame.air = static_cast<float>(airSupply_) / 300.0f;
        frame.armor = 0.0f;
    }
    frame.sneaking = player_.sneaking;
    frame.sprinting = player_.sprinting;
    frame.onGround = player_.onGround;
    frame.hideGui = hudHidden_;
    frame.firstPerson = perspective_ == 0;
    return frame;
}

// Entity.getViewYRot: the look eases from the yaw of the tick before to this tick's; the mouse turns both (Player.turn), so it is not delayed.
float GameSession::viewYaw() const {
    float delta = std::fmod(player_.yaw - player_.yawO, 360.0f);
    if (delta >= 180.0f) delta -= 360.0f;
    if (delta < -180.0f) delta += 360.0f;
    return player_.yawO + delta * static_cast<float>(partialTick_);
}

Camera GameSession::camera() const {
    Camera c;
    // Between two ticks the camera is between the player's last two positions, and its eye height eases when crouching.
    const auto eye = player_.cameraPosition(partialTick_);
    c.x = eye[0];
    c.y = eye[1];
    c.z = eye[2];
    c.look = {viewYaw(), player_.pitch};  // the mouse moves the view at once, between ticks too
    c.fov = static_cast<float>(services_.options.fov) * (fovModifierO_ + (fovModifier_ - fovModifierO_) * static_cast<float>(partialTick_));
    if (services_.options.bobView && !pinnedPose_) {
        const ViewBob bob = player_.viewBob(partialTick_);
        c.bobX = bob.x;
        c.bobY = bob.y;
        c.bobRollDegrees = bob.rollDegrees;
        c.bobPitchDegrees = bob.pitchDegrees;
    }
    // GameRenderer.renderLevel: nausea and a portal warp the view, by the "distortion effects" option squared.
    const float distortion = static_cast<float>(services_.options.screenEffectScale);
    c.spinStrength = std::max(portalOverlay(static_cast<float>(partialTick_)), nauseaBlend(static_cast<float>(partialTick_))) * distortion * distortion;
    c.spinAngleDegrees = spinTime_ + static_cast<float>(partialTick_) * spinSpeed_;
    // LivingEntity death: the view rolls over as the body falls, even while the death screen is up.
    if (dead_ && deathTime_ > 0) {
        const float t = static_cast<float>(deathTime_) + static_cast<float>(partialTick_);
        c.bobRollDegrees += 40.0f - 8000.0f / (t + 200.0f);
    }
    // A hit tips the view to one side and back over half a second.
    if (hurtTime_ > 0) {
        const float left = std::max(0.0f, static_cast<float>(hurtTime_) - static_cast<float>(partialTick_)) / 10.0f;
        const float tilt = std::sin(left * left * left * left * 3.1415927f) * 14.0f * static_cast<float>(services_.options.damageTiltStrength);
        c.bobRollDegrees += hurtDirection_ == 0.0f ? -tilt : tilt;
    }
    // Camera.alignWithEntity: lying in a bed, the view is along it towards its foot, a little higher, wherever the mouse points.
    if (sleeping_ && perspective_ == 0) {
        int dx = 0, dz = 0;
        float facingYaw = 0.0f;
        if (bedFacing(registry_->get(renderer_.level().block(sleepBed_[0], sleepBed_[1], sleepBed_[2]), "facing"), dx, dz, facingYaw)) {
            c.look = {facingYaw - 180.0f, 0.0f};
            c.y += 0.15;
        }
    }
    // F5 (Camera.setup): from behind or in front, four blocks away along the view, brought closer where a block would be in the way (the nearest
    // hit of eight rays from the corners of a small box round the eye); in front the camera looks back at the player.
    if (perspective_ != 0 && ready_) {
        const bool front = perspective_ == 2;
        const Look look{front ? viewYaw() + 180.0f : viewYaw(), front ? -player_.pitch : player_.pitch};
        const auto forward = look.forward();
        double distance = 4.0;
        for (int i = 0; i < 8; ++i) {
            const std::array<double, 3> from = {c.x + ((i & 1) * 2 - 1) * 0.1, c.y + (((i >> 1) & 1) * 2 - 1) * 0.1, c.z + (((i >> 2) & 1) * 2 - 1) * 0.1};
            if (const auto hit = raycastBlocks(renderer_.level(), from, {-forward[0], -forward[1], -forward[2]}, distance)) distance = std::min(distance, hit->distance);
        }
        c.x -= forward[0] * distance;
        c.y -= forward[1] * distance;
        c.z -= forward[2] * distance;
        c.look = look;
    }
    return c;
}

void GameSession::teleport(double x, double y, double z, float yaw, float pitch) {
    player_.setPosition(x, y, z);
    player_.yaw = player_.yawO = yaw;
    player_.pitch = player_.pitchO = pitch;
    player_.canFly = true;
    player_.flying = true;
    pinnedPose_ = true;
}

void GameSession::startBenchmark(double seconds) {
    benchmark_ = {};
    benchmark_.running = true;
    benchmark_.seconds = seconds;
    profiler::registerThread("main");  // the frame thread; the worker threads registered themselves when they started (only with FALCON_SAMPLE set)
    profiler::start();
    pinnedPose_ = true;
    player_.canFly = true;
    player_.flying = true;
}

// --lod-bench: the numbers of making every LOD tile of a radius, on every core and then on one (the main thread, once the world is ready).
void GameSession::startLodBenchmark(int radiusChunks) {
    lodBench_ = {};
    lodBench_.running = true;
    lodBench_.radius = radiusChunks;
    pinnedPose_ = true;
    player_.canFly = true;
    player_.flying = true;
}
void GameSession::applyLook(bool active) {
    // The time since the last look (Blaze3D.getTime in MouseHandler.handleAccumulatedMovement), kept even while the window is not active.
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double elapsed = lastLookSeconds_ < 0.0 ? 0.0 : now - lastLookSeconds_;
    lastLookSeconds_ = now;
    if (!active) return;
    double dx = 0.0;
    double dy = 0.0;
    window_.takeCursorDelta(dx, dy);
    if (tutorial_) tutorial_->onMouse(dx, dy);  // (MouseHandler.turnPlayer: the tutorial hears the mouse move before the player turns)
    if (pinnedPose_) return;
    // The game's sensitivity curve (MouseHandler.handleAccumulatedMovement): f = s * 0.6 + 0.2, the turn is f^3 * 8 times the
    // mouse movement, and Player::turn applies the 0.15 degrees: 0.5 ("Sensitivity: 100%") is 0.15 degrees per pixel.
    const double f = services_.options.mouseSensitivity * 0.6000000238418579 + 0.20000000298023224;
    const double f3x8 = f * f * f * 8.0;
    const double lookScale = usingSpyglass_ || zoomKeyHeld_ ? static_cast<double>(fovModifier_) : 1.0;  // (the look slows down with the view, as a spyglass's does)
    // The Cinematic Camera (MouseHandler.turnPlayer with Options.smoothCamera): the movement is handed out over the time since the last look,
    // and a spyglass does not slow that look (the game's smooth branch takes no scope factor).
    double turnX = dx * f3x8 * lookScale;
    double turnY = dy * f3x8 * lookScale;
    if (services_.options.smoothCamera) {
        turnX = smoothTurnX_.getNewDeltaValue(dx * f3x8, elapsed * f3x8);
        turnY = smoothTurnY_.getNewDeltaValue(dy * f3x8, elapsed * f3x8);
    } else {
        smoothTurnX_.reset();
        smoothTurnY_.reset();
    }
    player_.turn(turnX * (services_.options.invertXMouse ? -1.0 : 1.0), turnY * (services_.options.invertYMouse ? -1.0 : 1.0));
    if (boat_ && riding()) clampRiderYaw(boat_->yaw);  // (Entity.turn: the vehicle is told, and a boat holds the rider's head within 105 degrees)
    if (LocalBoat* local = ridingLocalBoat() ? localBoat(ridingBoatId_) : nullptr) clampRiderYaw(local->body.yaw);
}

PlayerInput GameSession::sampleInput() const {
    PlayerInput input;
    input.forward = isDown("key.forward");
    input.backward = isDown("key.back");
    input.left = isDown("key.left");
    input.right = isDown("key.right");
    input.jump = isDown("key.jump");
    input.shift = services_.options.toggleCrouch ? sneakLatched_ : isDown("key.sneak");
    input.sprint = services_.options.toggleSprint ? sprintLatched_ : isDown("key.sprint");
    input.autoJump = services_.options.autoJump;
    input.jumpBoost = effectAmplifier("jump_boost");
    return input;
}

// The drops of a block that fell off what held it (a torch, a flower, the other half of a door). No tool did it, and in creative the other half of something
// two blocks big gives nothing (DoublePlantBlock / BedBlock.playerWillDestroy). Snow's loot wants an entity to have dug it, so it gives nothing either.
void GameSession::dropUnsupported(Block gone, int x, int y, int z) {
    if (!loot_ || !gameRuleOn("block_drops") || registry_->type(gone).name == "snow") return;
    if (creative() && (!registry_->get(gone, "half").empty() || !registry_->get(gone, "part").empty())) return;
    for (const ItemStack& stack : loot_->drops(gone, ItemStack(), rng_, 0.0f)) {
        itemEntities_.spawn(stack, x + 0.5, y + 0.25, z + 0.5, randomFloat() * 0.2 - 0.1, 0.2, randomFloat() * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
    }
}

bool GameSession::setBlock(int x, int y, int z, Block block) {
    const Block old = renderer_.level().block(x, y, z);
    if (!renderer_.setBlock(x, y, z, block)) return false;
    // Falcon's own mods hear of a block appearing. Not of air (a break is breakBlockAt's own event), and not while a mod is running: its own setBlock comes back
    // through here, and an event must never be delivered into the module that is still inside one.
    if (wasm::ModHost* wasmHost = wasmMods(); wasmHost != nullptr && !registry_->isAir(block)) {
        const std::string& id = registry_->type(block).name;
        wasmHost->blockPlaced(x, y, z, id.find(':') == std::string::npos ? "minecraft:" + id : id);
    }
    if (remote_) return true;
    // Portal construction changes a complete shape in one operation. Do not run the ordinary neighbour, fluid,
    // physics and redstone cascades for each of its nine blocks, which made the first End portal fill stall the game.
    if (portalEdit_) return true;
    if (mobSim_) mobSim_->blockUpdated(x, y, z, old, block);  // (ServerLevel.sendBlockUpdated: navigators near a changed collision shape re-plan)
    if (registry_->type(old).name != registry_->type(block).name) {  // (the text goes with the sign)
        signs_.erase({x, y, z});
        signMeshes_.erase({x, y, z});
        structureBlocks_.erase({x, y, z});  // (a structure block that goes takes its settings with it)
    }
    storageBlockReplaced(old, block, x, y, z);  // (a chest that goes spills what it held)  // on a server what happens to the neighbours is the server's to say (it sends the changes)
    if (isBlockNamed(block, "hopper") && !isBlockNamed(old, "hopper")) storages_.ensure({x, y, z}, StorageKind::Hopper);  // (it works from the moment it is down)
    if (isBlockNamed(block, "spawner") && !isBlockNamed(old, "spawner")) {
        BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Spawner);
        if (storage.spawner.mob.empty()) storage.spawner.mob = defaultSpawnerMob(x, y, z);
    }
    // TurtleEggBlock.onPlace: a clutch on sand sends levelEvent 2012 whenever its state changes (set down, or another egg laid), and
    // LevelEventHandler draws it as ParticleUtils.spawnParticleInBlock(count 15): bits of happy villager in the cell, from its middle across
    // and up to the top of the eggs' shape, with gaussian speeds of 0.02.
    if (isBlockNamed(block, "turtle_egg") && blockTags_->contains("#minecraft:sand", static_cast<std::size_t>(registry_->state(renderer_.level().block(x, y - 1, z)).block))) {
        double top = 0.0;
        for (const Aabb& box : blockOutlines().shape(block).boxes) top = std::max(top, box.maxY);
        const auto gaussian = [this]() {  // RandomSource.nextGaussian, as a Box-Muller pair of draws
            const double u = std::max(1.0e-12, static_cast<double>(randomFloat())), v = static_cast<double>(randomFloat());
            return std::sqrt(-2.0 * std::log(u)) * std::cos(6.283185307179586 * v);
        };
        for (int i = 0; i < 15; ++i) {
            const double px = x + static_cast<double>(randomFloat()), py = y + static_cast<double>(randomFloat()) * top, pz = z + static_cast<double>(randomFloat());
            particles_.spawnNamed("happy_villager", px, py, pz, gaussian() * 0.02, gaussian() * 0.02, gaussian() * 0.02);
        }
    }
    // WetSpongeBlock.onPlace: in the Nether it dries at once.
    if (dimension_ == 1 && isBlockNamed(block, "wet_sponge")) {
        if (const auto dry = registry_->find("sponge")) {
            const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
            playWorldSound("block.wet_sponge.dries", SoundSource::Blocks, 1.0f, (1.0f + randomFloat() * 0.2f) * 0.7f, &at);
            const bool dried = setBlock(x, y, z, *dry);
            // LevelEventHandler case 2009 (PARTICLES_WATER_EVAPORATING): eight clouds of steam over the block, the way the game's event sends them.
            for (int i = 0; i < 8; ++i) particles_.spawnNamed("cloud", x + static_cast<double>(randomFloat()), y + 1.2, z + static_cast<double>(randomFloat()), 0.0, 0.0, 0.0);
            return dried;
        }
    }
    fluids_.blockChanged(renderer_.level(), x, y, z);  // water next to it looks round again (flows into a hole, or loses its source)
    lavaFluids_.blockChanged(renderer_.level(), x, y, z);
    if (registry_->state(block).has(kStateLiquid)) fluidReact(x, y, z);  // (water in the Nether boils, lava next to water sets)
    if (physics_) physics_->blockPlaced(x, y, z);  // sand may fall, fire starts to burn
    if (!portalEdit_) {  // fire in a frame of obsidian lights a portal; a frame or a portal that is broken puts the portal out
        if (isBlockNamed(block, "fire")) tryLightPortal(x, y, z);
        else if (isBlockNamed(old, "obsidian") || isBlockNamed(old, "nether_portal")) checkPortalsAround(x, y, z);
    }
    if (redstone_) redstone_->blockChanged(x, y, z, &old);  // power runs through what is near
    if (support_ || physics_) {
        // The game's neighbour updates (updateShape): every block next to a change checks that it can still stand, and a plant that
        // cannot (its soil gone, the other half of a tall plant gone) disappears, which tells ITS neighbours in turn.
        const BlockSupport::Reader at = [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); };
        const BlockSupport::LightReader light = [this](int lx, int ly, int lz) { return rawBrightnessAt(lx, ly, lz); };
        // The block that was just put down follows its neighbours as well: a bar placed against stone meets it, and one placed in a run
        // joins the bars beside it. The loop below only looks at the blocks AROUND a change.
        // (Not a half of something two high: a door takes after its other half, which has yet to hear of this one.)
        if (support_ && !registry_->isAir(block) && !support_->isDoubleHalf(block)) {
            const Block placed = support_->afterNeighborChange(block, x, y, z, at, &light);
            if (placed != block && renderer_.setBlock(x, y, z, placed)) {
                if (mobSim_) mobSim_->blockUpdated(x, y, z, block, placed);
            }
        }
        std::vector<std::array<int, 3>> pending{{x, y, z}};
        for (int guard = 0; !pending.empty() && guard < 256; ++guard) {
            const std::array<int, 3> c = pending.back();
            pending.pop_back();
            static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            for (const auto& d : kDir) {
                const int nx = c[0] + d[0], ny = c[1] + d[1], nz = c[2] + d[2];
                if (ny < kMinY || ny >= kMaxY) continue;
                const Block neighbour = at(nx, ny, nz);
                Block now = support_ ? support_->afterNeighborChange(neighbour, nx, ny, nz, at, &light) : neighbour;
                if (physics_ && now == neighbour) now = physics_->afterNeighborChange(neighbour, nx, ny, nz, at);  // (a block over a hole falls, fire follows what burns)
                // Level.destroyBlock: a waterlogged plant that cannot stay leaves its water, and what it was drops.
                const bool destroyed = now != neighbour && registry_->isAir(now);
                if (destroyed && registry_->state(neighbour).has(kStateWater)) {
                    if (const auto water = registry_->find("water")) now = *water;
                }
                if (now != neighbour && renderer_.setBlock(nx, ny, nz, now)) {
                    if (mobSim_) mobSim_->blockUpdated(nx, ny, nz, neighbour, now);
                    if (destroyed) dropUnsupported(neighbour, nx, ny, nz);
                    fluids_.blockChanged(renderer_.level(), nx, ny, nz);
                    lavaFluids_.blockChanged(renderer_.level(), nx, ny, nz);
                    pending.push_back({nx, ny, nz});
                }
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Sounds of the world

// ---------------------------------------------------------------------------------------------------------------
// Health

int GameSession::rawBrightnessAt(int x, int y, int z) const {
    int sky = 0, block = 0;
    renderer_.lightAt(x, y, z, sky, block);
    int dark = 0;
    if (dimension_ == 0) {
        const double ticks = static_cast<double>(dayTime_);
        const daycycle::Sky over = timeline_ ? timeline_->sky(ticks) : daycycle::sky(ticks);
        dark = static_cast<int>(std::lround(over.darkSteps));
    }
    return std::max(block, std::max(0, sky - dark));
}

void GameSession::settleSpawn() {
    if (pinnedPose_ || player_.spectator || dimension_ != 0) { spawnFixupPending_ = false; return; }
    const Level& level = renderer_.level();
    const BlockRegistry& reg = *registry_;
    const auto blocked = [&](double px, double py, double pz) {
        if (Player::collides(level, px, py, pz)) return true;
        const double half = Player::kWidth * 0.5;
        const double minX = px - half, maxX = px + half, maxY = py + Player::kHeight, minZ = pz - half, maxZ = pz + half;
        for (int bz = static_cast<int>(std::floor(minZ)); bz < static_cast<int>(std::ceil(maxZ)); ++bz) {
            for (int by = static_cast<int>(std::floor(py)); by < static_cast<int>(std::ceil(maxY)); ++by) {
                for (int bx = static_cast<int>(std::floor(minX)); bx < static_cast<int>(std::ceil(maxX)); ++bx) {
                    const StateInfo& si = reg.state(level.block(bx, by, bz));
                    if (si.has(kStateWater) || si.has(kStateLava)) return true;
                }
            }
        }
        return false;
    };
    if (!blocked(player_.x, player_.y, player_.z)) { spawnFixupPending_ = false; return; }
    const int ox = static_cast<int>(std::floor(spawn_[0])), oz = static_cast<int>(std::floor(spawn_[2]));
    const int baseY = static_cast<int>(std::lround(spawn_[1]));
    std::vector<std::array<int, 2>> offsets;
    constexpr int kRadius = 24;
    for (int dz = -kRadius; dz <= kRadius; ++dz) {
        for (int dx = -kRadius; dx <= kRadius; ++dx) offsets.push_back({dx, dz});
    }
    std::sort(offsets.begin(), offsets.end(), [](const auto& a, const auto& b) {
        return a[0] * a[0] + a[1] * a[1] < b[0] * b[0] + b[1] * b[1];
    });
    bool unloaded = false;
    for (const auto& o : offsets) {
        const int cx = ox + o[0], cz = oz + o[1];
        const ChunkPos cp{chunkOf(cx), chunkOf(cz)};
        if (level.chunk(cp) == nullptr) { unloaded = true; continue; }
        for (int y = std::min(kMaxY - 3, baseY + 32); y >= std::max(kMinY + 1, baseY - 32); --y) {
            if (blocked(cx + 0.5, y, cz + 0.5)) continue;
            const Block ground = level.block(cx, y - 1, cz);
            if (collisionShapes().shape(ground).empty()) continue;
            const std::string& groundName = reg.type(ground).name;
            if (groundName.find("leaves") != std::string::npos || groundName.find("_log") != std::string::npos || groundName.find("_wood") != std::string::npos || groundName == "mushroom_stem") continue;  // (ground, not a tree top)
            falcon::log::line("spawn moved to %.1f %.1f %.1f (the generator's spawn was inside a block)\n", cx + 0.5, static_cast<double>(y), cz + 0.5);
            spawn_ = {cx + 0.5, static_cast<double>(y), cz + 0.5};
            if (!personalSpawn_) worldSpawn_ = spawn_;
            player_.setPosition(spawn_[0], spawn_[1], spawn_[2]);
            player_.vx = player_.vy = player_.vz = 0.0;
            spawnFixupPending_ = false;
            return;
        }
    }
    // (a chunk that has not arrived yet may still have the free spot: try again on the next frames, for a second of them)
    if (!unloaded || ++spawnFixupTries_ > 60) spawnFixupPending_ = false;
}

void GameSession::pollDeferredLoads() {
    if (!deferred_) return;
    if (!deferred_->advancementsTaken && deferred_->advancementsDone.load(std::memory_order_acquire)) {
        deferred_->advancementsTaken = true;
        advancementTree_ = std::move(deferred_->advancements);
    }
    if (!deferred_->tradesTaken && deferred_->tradesDone.load(std::memory_order_acquire)) {
        deferred_->tradesTaken = true;
        tradeData_ = std::move(deferred_->trades);
        if (!tradeData_) falcon::log::line("trades: %s (villagers have nothing to trade)\n", deferred_->tradeError.c_str());
    }
}

// The ten crack pictures drawn on a block being dug.
void GameSession::loadBreakImages() {
    std::vector<Image> stages;
    for (int i = 0; i < 10; ++i) {
        const auto bytes = resources_.readBytes(ResourceLocation("minecraft", format("textures/block/destroy_stage_%d.png", i)));
        const auto image = bytes ? decodePng(*bytes) : std::nullopt;
        if (!image) {
            stages.clear();
            break;
        }
        stages.push_back(*image);
    }
    renderer_.setBreakImages(stages);
}

void GameSession::reloadResources() {
    renderer_.reloadResources();
    itemIcons_.reload();
    if (postEffects_) postEffects_->reload();
    hand_.reload();
    particles_.reload();
    modWorldDraw_.reload();
    loadBreakImages();
    // What draws the living things keeps its pictures and models by name: made again, it reads the new ones.
    std::string error;
    if (playerPreview_) playerPreview_ = PlayerPreview::create(resources_, dataRoot_, error);
    if (mobs_) mobs_ = MobRenderer::create(resources_, dataRoot_, error);
    body_.reset();  // (ensurePlayerBody makes it when it is next wanted)
    if (!error.empty()) falcon::log::line("resource packs: %s\n", error.c_str());
    frameIcons_.clear();
    signMeshes_.clear();  // (they point into the font's pages)
    modEntityTextures_.clear();
    beaconBeamTried_ = crystalBeamTried_ = lecternBookTried_ = gatewayBeamTried_ = false;
}

void GameSession::ensurePlayerBody() {
    if (body_) return;
    std::string bodyError;
    body_ = PlayerBodyRenderer::create(resources_, dataRoot_, bodyError);
    if (!body_) falcon::log::line("player model: %s (F5 will not show the player)\n", bodyError.c_str());
}

void GameSession::releaseLoadingMemory(double frameSeconds) {
    const RenderStats stats = renderer_.stats();
    const bool busy = stats.jobsWaiting > 0 || renderer_.lodFillActive() || (services_.options.lodsEnabled && renderer_.lodStats().tilesBuilding > 0);
    sinceReady_ += frameSeconds;
    settledSeconds_ = busy ? 0.0 : settledSeconds_ + frameSeconds;
    if (settledSeconds_ < 3.0 && sinceReady_ < 30.0) return;  // (a player who keeps flying, or LODs still filling the horizon, are never quiet: the loading is long over by then)
    loadingMemoryReleased_ = true;
    const std::size_t before = processWorkingSetBytes();
    trimWorkingSet();
    falcon::log::line("world settled after %.0f s: released loading memory (%.0f MB held before)\n", sinceReady_, static_cast<double>(before) / 1048576.0);
}

void GameSession::update(double dt, bool active, int framebufferWidth, int framebufferHeight, bool keepTicking) {
    pollDeferredLoads();
    framebufferWidth_ = framebufferWidth;
    framebufferHeight_ = framebufferHeight;
    const double frameSeconds = dt;  // what the game ticks are made from (the catch-up limit is in ticks, not seconds)
    dt = std::min(dt, 0.25);
    systemMemoryAge_ += dt;
    if ((showDebug_ || debugEntries_.anyAlwaysOn()) && systemMemoryAge_ >= 1.0) {  // the PC's memory for the debug screen: once a second is plenty
        systemMemory_ = systemMemory();
        systemMemoryAge_ = 0.0;
    }
    fpsAccumulated_ += dt;
    ++fpsFrames_;
    renderLogAge_ += dt;
    if (ready_ && renderLogAge_ >= 10.0) {  // how the world draws, every ten seconds: what a log of a slow or a crashed run is read for
        renderLogAge_ = 0.0;
        const RenderStats rs = renderer_.stats();
        const LodStats ls = renderer_.lodStats();
        const auto perJob = [](const RenderStats::StageTime& t) { return t.jobs > 0 ? t.milliseconds / static_cast<double>(t.jobs) : 0.0; };
        falcon::log::info("render", "%.0f fps (%.1f ms, world pass %.2f ms); chunks %d, sections %d of %d drawn, %zu of %zu quads, %d draw calls, meshes %.1f MB, block data %.1f MB, textures %.2f MB, process %.0f MB",
                          fps_, frameMillis_, renderer_.gpuMillis(), rs.chunksLoaded, rs.sectionsDrawn, rs.sectionsLoaded, rs.quadsDrawn, rs.quadsTotal, rs.drawCalls, static_cast<double>(rs.meshBytes) / 1048576.0,
                          static_cast<double>(rs.levelBytes) / 1048576.0, static_cast<double>(rs.textureBytes) / 1048576.0, static_cast<double>(processWorkingSetBytes()) / 1048576.0);
        falcon::log::info("chunks", "%d jobs waiting, %d in flight; per job: terrain %.1f ms, decoration %.1f ms, light %.1f ms, mesh %.1f ms; %zu cached chunks (%.1f MB)", rs.jobsWaiting, rs.jobsInFlight,
                          perJob(rs.terrainTime), perJob(rs.decorateTime), perJob(rs.lightTime), perJob(rs.meshTime), rs.cachedChunks, static_cast<double>(rs.cacheBytes) / 1048576.0);
        if (services_.options.lodsEnabled) {
            falcon::log::info("lod", "%d tiles drawn of %d loaded (%d being built), %d levels, %ld triangles, %.1f MB; real %d (%d full, %d partial), predicted %d, cell %d, summaries %d",
                              ls.tilesDrawn, ls.tilesLoaded, ls.tilesBuilding, ls.levels, ls.trianglesDrawn, ls.megabytes, ls.realTilesDrawn, ls.fullRealTilesDrawn, ls.partialRealTilesDrawn,
                              ls.predictedTilesDrawn, ls.detailCellMin, ls.realSummaries);
        }
    }
    if (fpsAccumulated_ >= 0.5) {
        fps_ = fpsFrames_ / fpsAccumulated_;
        frameMillis_ = 1000.0 * fpsAccumulated_ / fpsFrames_;
        fpsAccumulated_ = 0.0;
        fpsFrames_ = 0;
    }

    if (static const bool camLog = std::getenv("FALCON_CAM_LOG") != nullptr; camLog && ready_) {  // (a test aid: where the camera is each frame, and how far into the tick)
        const Camera cam = camera();  // (the camera itself: what the frame is drawn from, interpolation included)
        falcon::log::line("cam %.5f %.5f %.5f %.3f %.4f fov %.4f\n", cam.x, cam.y, cam.z, partialTick_, dt, fovModifier_);  // (the last: the zoom, 1 is none)
    }
    pumpRemote();  // what a server sent since the last frame
    pumpSkins();
    openTestContainer();
    openTestVillager();
    openTestAnimals();
    testDispenser();
    testWorkStations();
    wearTestItem();
    spawnTestDisplays();
    spawnTestModEntities();
    const int distance = renderDistance();
    renderer_.setBrightness(effectiveGamma());  // (night vision lifts the Brightness option to its maximum, blindness takes it away)
    renderer_.setEffectLight(hasEffect("night_vision") ? 1.0f : 0.0f, effectLightScale());
    // (FALCON_GPU_LOG: measure the world pass even without the debug screen, so a test can read the GPU time per frame)
    static const bool gpuLog = std::getenv("FALCON_GPU_LOG") != nullptr;
    renderer_.setGpuTiming(showDebug_ || debugEntries_.anyAlwaysOn() || benchmark_.running || gpuLog);
    renderer_.setSmoothLighting(services_.options.ambientOcclusion);
    renderer_.setCutoutLeaves(services_.options.cutoutLeaves);
    renderer_.setHighContrastOutline(services_.options.highContrastBlockOutline);
    // (at the render distance there is nothing to limit: the chunks just past it, the corners of the view, keep their plants)
    renderer_.setPlantDistance(services_.options.limitPlantDistance && services_.options.plantDistance < renderDistance() ? services_.options.plantDistance : 0);
    renderer_.setGraphicsApi(services_.graphicsApi);  // (which shader variants exist: the Vulkan twins are precompiled)
    renderer_.setLods({services_.options.lodsEnabled, services_.options.lodChunkRadius, services_.options.lodDetail, services_.options.lodRealRadius});
    {   // A spyglass, or the zoom key of Falcon Extras, looks far, and what is far is a LOD: the chunks it looks at are made and
        // drawn as real chunks while it is up (out to 10 times the render distance, at most 56 chunks), in a cone as wide as
        // the zoomed view.
        constexpr float pi = 3.14159265358979f;
        // (Test aids: FALCON_TEST_ZOOM holds a spyglass to the eye of a pinned camera, where no tick would zoom it; FALCON_NO_ZOOM_CHUNKS leaves the cone out, to compare.)
        static const bool testZoom = std::getenv("FALCON_TEST_ZOOM") != nullptr, noZoomChunks = std::getenv("FALCON_NO_ZOOM_CHUNKS") != nullptr;
        if (testZoom && pinnedPose_) {
            usingSpyglass_ = true;
            fovModifier_ = fovModifierO_ = 0.1f;
        }
        // The zoom key (Falcon Extras), held: the view narrows to zoomFactor_. A pinned camera takes no ticks, where the
        // FOV would ease in, so there the narrow view is set at once (a test aid, like FALCON_TEST_ZOOM above).
        // `active` is what the client says about the keyboard: it is false the moment any screen is over the world (the
        // inventory, the chat, a menu), so the zoom key only zooms while the player is looking at the world itself -- the
        // chat box takes every key it is given, and a name typed into it must not pull the view in behind it.
        zoomKeyHeld_ = active && !usingSpyglass_ && ready_ && perspective_ == 0 && info_.gameType != 3 && !dead_ && isDown("key.zoom");
        if (pinnedPose_ && zoomKeyHeld_) fovModifier_ = fovModifierO_ = zoomFactor_;
        const bool zoom = (usingSpyglass_ || zoomKeyHeld_) && ready_ && perspective_ == 0 && info_.gameType != 3 && !remote_ && !noZoomChunks;
        const float yaw = static_cast<float>(player_.yaw) * pi / 180.0f;
        const float verticalFov = static_cast<float>(services_.options.fov) * fovModifier_ * pi / 180.0f;
        const float horizontalHalf = std::atan(std::tan(verticalFov * 0.5f) * lastAspect_);
        const float halfAngle = std::max(horizontalHalf, verticalFov * 0.5f) * 180.0f / pi + 5.0f;
        // (Falcon Extras > Zoom Reach: how far the zoom's cone of real chunks reaches, at most what the zoomed view can show.)
        const int reach = std::min(std::clamp(services_.options.zoomReach, 10, 60),
                                   static_cast<int>(std::lround(static_cast<double>(distance) / std::max(0.1, static_cast<double>(fovModifier_)))));
        // (FALCON_TEST_CONE=<degrees> draws a cone of real chunks of that half-width with the normal view, to put real chunks beside LODs.)
        static const char* const testCone = std::getenv("FALCON_TEST_CONE");
        float coneHalf = 0.0f, coneTurn = 0.0f;  // ("16" or "16,25": half-width, and how many degrees the cone is turned from where the camera looks)
        if (testCone != nullptr && pinnedPose_ && ready_ && std::sscanf(testCone, "%f,%f", &coneHalf, &coneTurn) >= 1) {
            const float turned = yaw + coneTurn * pi / 180.0f;
            renderer_.setZoom(player_.x, player_.z, -std::sin(turned), std::cos(turned), coneHalf, 40);
        } else renderer_.setZoom(player_.x, player_.z, -std::sin(yaw), std::cos(yaw), halfAngle, zoom ? reach : 0);
    }
    renderer_.setLodZoom(1.0f / std::max(0.05f, fovModifier_));  // (the LOD quadtree refines with the zoom, and builds the cone looked through first)
    renderer_.update(player_.x, player_.z, distance, ready_ ? 1.5 : 6.0);
    if (ready_) {  // far tiles are all work for the threads: while some are being made, more of the PC makes them
        // The LOD fill (Real Terrain Distance) is also pure worker work, and it is the slowest thing in the game while it
        // runs: it gets the same extra share, so a ring fills at three quarters of the PC, not half. It asks for its chunks
        // behind every chunk the player needs, so a frame is never delayed by it.
        const bool busy = (services_.options.lodsEnabled && renderer_.lodStats().tilesBuilding > 0) || renderer_.lodFillActive();
        const unsigned workers = busy ? lodWorkerCount() : workerCount();
        if (workers != renderer_.activeWorkers()) renderer_.setActiveWorkers(workers);
    }
    // (The old idle call to trimWorkingSet() was removed: SetProcessWorkingSetSize(-1,-1) empties every page out of RAM, so the
    // next frame faults them all back in - a ~0.7 s stall that showed up as a stutter whenever the world went quiet. The memory it
    // saved is not worth the hitch; the working set is only trimmed once, after the initial load, from the client loop.)
    if (spawnFixupPending_ && ready_) settleSpawn();
    if (ready_ && !loadingMemoryReleased_) releaseLoadingMemory(dt);
    if (!ready_) {
        // The game's LevelLoadTracker: wait for the chunks around the spawn, then for the section the player is in to be on the GPU
        // (nobody should open their eyes in empty space), and give up waiting after 30 seconds so this can never stay for good.
        loadElapsed_ += dt;
        // A world opened here starts as soon as the section the player stands in is on the GPU: the rest of the spawn area is made
        // while they stand in it (the workers have it long before they can walk out of it), and for the first moments there is no
        // loading screen over it either (see renderLoading). A server, a portal and a teleport still wait for their circle, and a
        // test that holds the loading screen (--hold-loading) still waits as it did.
        const bool quickOpen = !remote_ && !loadingScreenShown_ && minLoadSeconds_ <= 0.0;
        // What "around the spawn" means is not the same on a server: a world made here fills a circle of kLoadRadius chunks, but a server
        // sends only as far as its own view distance goes (it says how far with set_chunk_cache_radius) and its first chunk is the one the
        // player stands in. Waiting for a circle it will never fill held the screen - and every key with it - for the whole 30 seconds on
        // every join, so there it is the player's own chunk and the eight round it, and never past the radius the server promised.
        const int promised = remote_ ? std::clamp(remote_->chunkRadius(), 0, kLoadRadius) : kLoadRadius;
        const int gateRadius = remote_ ? std::min(promised, 1) : 1;
        const float chunks = renderer_.loadProgress(gateRadius);
        const auto eye = player_.eye();
        const bool playerSection =
            player_.spectator || renderer_.sectionReady(static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2])));
        progress_ = quickOpen ? (playerSection ? 1.0f : 0.3f) : chunks >= 1.0f ? (playerSection ? 1.0f : 0.97f) : chunks * 0.97f;
        // The bar eases towards the real progress: 0.2 of the gap each game tick (LevelLoadingScreen.tick).
        smoothedProgress_ += (progress_ - smoothedProgress_) * static_cast<float>(1.0 - std::pow(0.8, dt / kTickSeconds));
        // A dead player on a server waits for nothing: the server keeps no chunks for a body (it sends one empty chunk), so the wait can
        // never end; the death screen and its Respawn are what the player needs, and both are behind this screen.
        const bool loaded = (quickOpen ? playerSection : (chunks >= 1.0f && playerSection && loadElapsed_ >= minLoadSeconds_)) || (dead_ && remote_);
        const bool timedOut = loadElapsed_ >= (remote_ ? kRemoteLoadTimeoutSeconds : kLoadTimeoutSeconds);
        if (loaded || timedOut) {
            if (!remote_ && spawnFixupPending_) settleSpawn();
            ready_ = true;
            if (services_.mods && !remote_) {  // the mods are told a world was joined (ClientPlayConnectionEvents.JOIN)
                services_.mods->setHost(modHostState(modGuiWidth_, modGuiHeight_));
                services_.mods->joined();
            }
            completeArrival();
            if (!emitterAidStarted_) {  // FALCON_EMITTER: one emitter put in front of the player, for a scripted capture of a shape
                emitterAidStarted_ = true;
                startEmitterAid();
            }
            renderer_.setActiveWorkers(workerCount());  // playing: every processor but two (it all made the spawn area)
            progress_ = smoothedProgress_ = 1.0f;
            if (timedOut && !loaded) falcon::log::line("the spawn area did not finish loading in %.0f s: starting anyway\n", loadElapsed_);
            falcon::log::line("spawn area loaded in %.2f s\n", loadElapsed_);
        }
        // On a server the world is already running while this screen is up: the body is ticked from the moment the server put it
        // somewhere, as the game's client does, so it falls if it was put in the air and the server is told where it is every tick.
        // Nothing of it is sent before the load is finished, and a player left hanging in the air for the four seconds this screen
        // can take is kicked for flying (getMaximumFlyingTicks = 80 ticks off the ground).
        steeringThisTick_ = false;
        if (remote_) tickPlayer(frameSeconds, false);
        if (std::getenv("FALCON_NET_LOG") != nullptr) {  // (a lab aid: why the spawn area is not loading, a line a second)
            static double lastLogged = -1.0;
            if (loadElapsed_ - lastLogged >= 1.0) {
                lastLogged = loadElapsed_;
                const ChunkPos here{chunkOf(static_cast<int>(std::floor(player_.x))), chunkOf(static_cast<int>(std::floor(player_.z)))};
                falcon::log::line("net: loading %.1f s: progress %.2f, the player's chunk is %d, chunks %zu\n", loadElapsed_, progress_,
                                  static_cast<int>(renderer_.chunkLoadState(here)), renderer_.level().chunks().size());
            }
        }
        return;
    }

    if (lodBench_.running) {
        const Camera where = camera();
        const int detail = services_.options.lodDetail;
        const int nearChunks = services_.options.renderDistance;
        const int threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
        const LodRenderer::Bench many = renderer_.lodBench(where.x, where.z, nearChunks, lodBench_.radius, detail, threads);
        const LodRenderer::Bench one = renderer_.lodBench(where.x, where.z, nearChunks, lodBench_.radius, detail, 1);
        const auto describe = [](const std::string& what, const LodRenderer::Bench& b) {
            return format("%s: %.3f s (read %.3f, quads %.3f), %ld tiles, %ld columns, %.2f M vertices (%.2f M vertices a second)", what.c_str(), b.seconds, b.readSeconds, b.meshSeconds, b.tiles, b.columns,
                          static_cast<double>(b.vertices) / 1.0e6, static_cast<double>(b.vertices) / std::max(1.0e-9, b.seconds) / 1.0e6);
        };
        lodBench_.lines.push_back(format("lod bench: %d chunks of radius, detail %d, %d chunks of real world", lodBench_.radius, detail, nearChunks));
        lodBench_.lines.push_back(describe(format("%d threads", threads), many));
        lodBench_.lines.push_back(describe("1 thread", one));
        const auto byZone = [](const std::string& what, const LodRenderer::Bench& b) {
            return format("%s by zone: exact %.2f us a column (%ld), corrected %.2f us (%ld), interpolated %.2f us (%ld)", what.c_str(),
                          b.columnsByMode[0] > 0 ? b.byMode[0] * 1.0e6 / static_cast<double>(b.columnsByMode[0]) : 0.0, b.columnsByMode[0],
                          b.columnsByMode[1] > 0 ? b.byMode[1] * 1.0e6 / static_cast<double>(b.columnsByMode[1]) : 0.0, b.columnsByMode[1],
                          b.columnsByMode[2] > 0 ? b.byMode[2] * 1.0e6 / static_cast<double>(b.columnsByMode[2]) : 0.0, b.columnsByMode[2]);
        };
        lodBench_.lines.push_back(byZone("1 thread", one));
        lodBench_.running = false;
        lodBench_.done = true;
        falcon::log::line("lod bench: done\n");
    }
    // (profiling aid: FALCON_BENCH_WARMUP=<seconds> lets the far terrain be built before anything is measured)
    static const double warmup = std::getenv("FALCON_BENCH_WARMUP") != nullptr ? std::atof(std::getenv("FALCON_BENCH_WARMUP")) : 0.0;
    if (benchmark_.running && ready() && benchmark_.warmed < warmup) benchmark_.warmed += dt;
    if (benchmark_.running && benchmark_.warmed >= warmup) {
        // A fixed flight over the terrain: along +X at 24 blocks a second, turning slowly, 25 blocks above the ground.
        benchmark_.elapsed += dt;
        if (benchmark_.frame.empty()) benchmark_.startRss = processWorkingSetBytes();
        benchmark_.frame.push_back(static_cast<float>(dt * 1000.0));
        benchmark_.gpu.push_back(static_cast<float>(renderer_.gpuMillis()));
        {
            const LodStats lod = renderer_.lodStats();
            benchmark_.lodDraw.push_back(static_cast<float>(lod.drawMs));
            benchmark_.lodUpdate.push_back(static_cast<float>(lod.updateMs));
        }
        benchmark_.peakRss = std::max(benchmark_.peakRss, processWorkingSetBytes());
        static const bool still = std::getenv("FALCON_BENCH_STILL") != nullptr;  // (profiling aid: measure the loaded scene without flying)
        // (FALCON_BENCH_SPEED=<blocks a second>: about 6 is a sprint, 22 creative flying)
        static const double speed = std::getenv("FALCON_BENCH_SPEED") != nullptr ? std::atof(std::getenv("FALCON_BENCH_SPEED")) : 24.0;
        if (!still) {
            player_.yaw = player_.yawO = static_cast<float>(std::fmod(benchmark_.elapsed / benchmark_.seconds * 360.0, 360.0));
            player_.pitch = player_.pitchO = 20.0f;
            const double groundHeight = renderer_.surfaceHeight(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)));
            player_.setPosition(player_.x + speed * dt, std::max(groundHeight, 63.0) + 25.0, player_.z);
        }
        if (benchmark_.elapsed >= benchmark_.seconds) {
            benchmark_.running = false;
            benchmark_.done = true;
            profiler::finish();
            benchmark_.endRss = processWorkingSetBytes();
            const RenderStats s = renderer_.stats();
            benchmark_.finalStats = format("%d chunks, %d sections drawn of %d, %zu quads drawn of %zu, blocks %.1f MB, meshes %.1f MB; %d draw calls for %d runs (%s, %s)",
                                           s.chunksLoaded, s.sectionsDrawn, s.sectionsLoaded, s.quadsDrawn, s.quadsTotal, megabytes(s.levelBytes),
                                           megabytes(s.meshBytes), s.drawCalls, s.drawCommands, s.multiDraw ? "multi-draw" : "one call per run",
                                           s.occlusionCulling ? "occlusion culling" : "frustum culling only");
            benchmark_.finalStats += format(" [opaque %zu, cutout %zu, translucent %zu]", s.quadsOpaque, s.quadsCutout, s.quadsTranslucent);
            const auto stage = [](const char* name, const RenderStats::StageTime& t) {
                return t.jobs > 0 ? format("%s %ld x %.2f ms = %.0f ms", name, t.jobs, t.milliseconds / static_cast<double>(t.jobs), t.milliseconds) : std::string(name) + " none";
            };
            if (services_.options.lodsEnabled) {
                const LodStats lod = renderer_.lodStats();
                const double realPercent = lod.totalColumnsDrawn > 0 ? 100.0 * static_cast<double>(lod.realColumnsDrawn) / static_cast<double>(lod.totalColumnsDrawn) : 0.0;
                benchmark_.finalStats += format("; LODs: %d tiles drawn of %d (%d building), %ld triangles, %d levels, %.1f MB, %.2f ms a job, %.2f ms update, %d workers; "
                                                "real %d drawn (%d full, %d partial), predicted %d, real columns %ld/%ld (%.1f%%), cell %d, summaries %d",
                                                lod.tilesDrawn, lod.tilesLoaded, lod.tilesBuilding, lod.trianglesDrawn, lod.levels, lod.megabytes, lod.jobMs, lod.updateMs, lod.workers,
                                                lod.realTilesDrawn, lod.fullRealTilesDrawn, lod.partialRealTilesDrawn, lod.predictedTilesDrawn, lod.realColumnsDrawn, lod.totalColumnsDrawn, realPercent,
                                                lod.detailCellMin, lod.realSummaries);
            }
            benchmark_.workerStats = stage("terrain", s.terrainTime) + "; " + stage("decorate", s.decorateTime) + "; " + stage("light", s.lightTime) + "; " + stage("mesh", s.meshTime) + "; " +
                                     stage("pack", s.packTime);
        }
    }

    applyLook(active);
    // The clicks come before the tick, as they do in the game: Minecraft.tick() runs handleKeybinds (which is where a dig, a use, an
    // attack and a block placement are sent) and only then ticks the world, whose player tick ends with the movement packet. That order
    // is on the wire for a server to read, and Grim's Post check flags a digging/use/attack packet that follows the movement of the same
    // tick (the lab's place_break row got "Post (x20) player digging" from exactly that): the vanilla client never sends one.
    // On a server the clicks of a frame without a tick are held until the next one, so that they leave just before its movement as the game's do (and after the
    // answers to the server's pings, which go out as packets are read): sent at once they sat between two ticks, and Grim flagged the swing ("Post punch").
    if (active || keepTicking) {
        const HeldSends held(remote_.get());
        interact(dt, active);
    }
    // The game's clock runs while the player steers and while the inventory is open; the pause menu and the others stop it.
    if (active || keepTicking) {  // (a pinned camera, for screenshots, freezes the player, not the world)
        const auto started = std::chrono::steady_clock::now();
        steeringThisTick_ = active;
        tickPlayer(frameSeconds, active);
        const double spent = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        serverTickMs_ += (spent - serverTickMs_) * 0.1;
    }
    tickDebug(frameSeconds);
    if (active || keepTicking) tickHud(frameSeconds);
    tickOverlays(frameSeconds);  // the big text and the action bar go on while a menu is open (Gui.tick), so they are not stopped with the world
    if (playerAgeTicks_ - lastSaveTicks_ >= 6000.0) {  // every five minutes of play, as the game does
        lastSaveTicks_ = playerAgeTicks_;
        if (!autosaveOff_) save(true);
    }
}

bool GameSession::keyIs(const char* action, int key) const { return keyIs(action, KeyId::keyboard(key)); }

bool GameSession::keyIs(const char* action, const KeyId& key) const {
    const std::size_t index = keyMappingIndex(action);
    return index < kKeyMappingCount && services_.options.keyBindings.key(index) == key;
}

void GameSession::onKey(int key, int mods) {
    modKeyEvent(KeyId::keyboard(key), true);
    // (a chord with F3 is not also the key's own action: F3 + 1 does not choose a slot)
    if (!debugHeld_) actionPress(KeyId::keyboard(key), mods);
    // The debug key (F3): the debug screen is shown or hidden when it is let go, unless a chord (F3 + H, F3 + F4 ...) was used while it was
    // down (KeyboardHandler: handledDebugKey).
    if (keyIs("key.debug.overlay", key) || keyIs("key.debug.modifier", key)) {
        if (!debugHeld_) {  // (a held key repeats: only the first press starts a new chord)
            debugHeld_ = true;
            debugCombo_ = false;
        }
    } else if (debugHeld_) {
        // F3 + H: advanced tooltips (the item id and its durability under the name).
        if (keyIs("key.debug.showAdvancedTooltips", key)) {
            debugCombo_ = true;
            advancedTooltips_ = !advancedTooltips_;
            addChatMessage("§e§l" + services_.language.get("debug.prefix") + "§r " + services_.language.get(advancedTooltips_ ? "debug.advanced_tooltips.on" : "debug.advanced_tooltips.off"));
        }
        // F3 + F4: the game mode switcher (the in-game screen opens it); without cheats the game says why not.
        if (keyIs("key.debug.switchGameMode", key)) {
            debugCombo_ = true;
            if (canSwitchGameMode()) {
                switcherRequested_ = true;
            } else if (ready_) {
                addChatMessage("§e§l" + services_.language.get("debug.prefix") + "§r " + services_.language.get("debug.gamemodes.error"));
            }
        }
        if (debugChord(key)) return;
        if (debugTool(key)) {
            debugCombo_ = true;
            return;
        }
        // F3 + N: spectator mode, and back to the mode before it.
        if (keyIs("key.debug.spectate", key)) {
            debugCombo_ = true;
            if (canSwitchGameMode()) {
                if (info_.gameType != 3) {
                    requestGameType(3);
                } else {
                    requestGameType(previousGameType_ >= 0 && previousGameType_ != 3 ? previousGameType_ : 1);
                }
            } else if (ready_) {
                addChatMessage("§e§l" + services_.language.get("debug.prefix") + "§r " + services_.language.get("debug.creative_spectator.error"));
            }
        }
    }
}

std::string GameSession::hotbarText(const char* translation, const char* activator, int row) const {
    std::string line = services_.language.get(translation);
    for (const std::string& action : {std::string(activator), format("key.hotbar.%d", row + 1)}) {
        if (const std::size_t at = line.find("%s"); at != std::string::npos) line.replace(at, 2, keyDisplayName(services_.options.keyBindings.key(keyMappingIndex(action)), services_.language));
    }
    return line;
}

// KeyboardHandler.handleKeybinds, but for the debug chords (which onKey reads a keyboard key for): the hotbar slots, the two toggles, picking a block, throwing
// an item, the perspective, and the swap with the offhand. A mouse button reaches the same actions through here, which is how a side button put on a hotbar
// slot selects it.
void GameSession::actionPress(const KeyId& id, int mods) {
    const HeldSends held(remote_.get());  // (a key's packets leave with the next tick: see update)
    for (int slot = 0; slot < 9; ++slot) {
        if (info_.gameType == 3 && keyIs(format("key.hotbar.%d", slot + 1).c_str(), id)) {  // a spectator's number key opens or chooses in its menu
            spectatorHotbarSlot(slot);
            continue;
        }
        if (info_.gameType != 3 && keyIs(format("key.hotbar.%d", slot + 1).c_str(), id)) {
            const bool saving = isDown("key.saveToolbarActivator"), loading = isDown("key.loadToolbarActivator");
            if (!creative() || (!saving && !loading)) {
                inventory_.setSelected(slot);  // (a spectator has no inventory to choose from)
                syncHeldSlot();
                continue;
            }
            // CreativeModeInventoryScreen.handleHotbarLoadOrSave
            SavedHotbars hotbars = SavedHotbars::load(services_.gameDir);
            SavedHotbars::Hotbar& saved = hotbars.rows[static_cast<std::size_t>(slot)];
            if (loading) {
                for (int i = 0; i < 9; ++i) {
                    inventory_.setItem(i, saved[static_cast<std::size_t>(i)]);
                }
            } else {
                for (int i = 0; i < 9; ++i) saved[static_cast<std::size_t>(i)] = inventory_.item(i);
                hotbars.save(services_.gameDir);
                overlays_.showActionBar({TextSpan{hotbarText("inventory.hotbarSaved", "key.loadToolbarActivator", slot)}});
            }
        }
    }
    if (services_.options.toggleCrouch && keyIs("key.sneak", id)) sneakLatched_ = !sneakLatched_;
    if (services_.options.toggleSprint && keyIs("key.sprint", id)) sprintLatched_ = !sprintLatched_;
    if (keyIs("key.pickItem", id)) pickBlockOrEntity((mods & GLFW_MOD_CONTROL) != 0);
    if (keyIs("key.smoothCamera", id)) services_.options.smoothCamera = !services_.options.smoothCamera;  // Minecraft.handleKeybinds: the Cinematic Camera flips
    if (info_.gameType == 3 && keyIs("key.spectatorHotbar", id)) spectatorHotbarAction();  // the middle button: opens the menu, or chooses in it
    // Q throws the held item (Ctrl + Q the whole stack) out in front of the player.
    if (keyIs("key.drop", id) && ready_ && info_.gameType != 3 && !dead_ && remote_) {  // on a server it takes the item (DROP_ITEM, DROP_ALL_ITEMS)
        // LocalPlayer.drop: what is in the hand leaves it here at once (the server's answer is what puts it back if it refuses),
        // and the packet goes out whether the hand held anything or not.
        const ItemStack thrown = inventory_.removeFromSelected((mods & GLFW_MOD_CONTROL) != 0);
        remote_->sendAction((mods & GLFW_MOD_CONTROL) != 0 ? net::kActionDropAll : net::kActionDropItem);
        if (!thrown.isEmpty()) swingArm();
    } else if (keyIs("key.drop", id) && ready_ && info_.gameType != 3 && !dead_) {
        const ItemStack thrown = inventory_.removeFromSelected((mods & GLFW_MOD_CONTROL) != 0);
        if (!thrown.isEmpty()) {
            dropFromPlayer(thrown);
            // ServerPlayer.drop with thrownFromHand: Stats.ITEM_DROPPED by the count thrown, and Stats.DROP.
            addStat("dropped/" + thrown.type().name, thrown.count);
            addStat("custom/drop");
            hand_.swing();
        }
    }
    // F5: first person, from behind, from the front, and round again.
    if (keyIs("key.togglePerspective", id) && ready_) perspective_ = (perspective_ + 1) % 3;
    // F swaps the held item with the offhand one.
    if (keyIs("key.swapOffhand", id) && ready_ && info_.gameType != 3) {
        if (remote_) remote_->sendAction(net::kActionSwapOffhand);  // the server swaps and sends the slots
        else std::swap(inventory_.selectedItem(), inventory_.offhand());
    }
}

void GameSession::drawPlayerPreview(GuiGraphics& g, int x0, int y0, int x1, int y1, float scale, float mouseX, float mouseY) {
    if (!playerPreview_) return;
    PlayerPreview::View view;
    view.x0 = x0;
    view.y0 = y0;
    view.x1 = x1;
    view.y1 = y1;
    view.guiScale = std::max(g.guiScale(), 1);
    view.scale = scale;
    view.mouseX = mouseX;
    view.mouseY = mouseY;
    view.ageTicks = playerAgeTicks_ + partialTick_;
    view.parts = services_.options.modelParts;
    static constexpr int kArmorSlots[4] = {Inventory::kHead, Inventory::kChest, Inventory::kLegs, Inventory::kFeet};
    for (std::size_t i = 0; i < 4; ++i) {
        const ItemStack& worn = inventory_.item(kArmorSlots[i]);
        if (!worn.isEmpty() && worn.type().armorSlot != EquipSlot::None) view.armor[i] = worn.type().name;
    }
    // The account's own skin once it has been downloaded (Steve only stands there while it is on its way, or for a player who has no skin).
    if (const auto found = skinImages_.find(localSkinHash_); !localSkinHash_.empty() && found != skinImages_.end()) {
        view.skin = &found->second;
        view.slim = skinSlim_[localSkinHash_];
    }
    HeldItemInHand held;
    if (!inventory_.selectedItem().isEmpty()) held = itemIcons_.heldInHand(inventory_.selectedItem());
    if (!held.empty()) view.held = &held;
    const Image picture = playerPreview_->render(view);
    // The picture goes through a texture of its own, replaced every frame (it is small), and is drawn 1:1 over the box.
    g.textures().add("falcon:player_preview", picture);
    g.blit(g.textures().get("falcon:player_preview"), x0, y0, 0.0f, 0.0f, x1 - x0, y1 - y0, x1 - x0, y1 - y0);
}

void GameSession::onKeyReleased(int key) {
    modKeyEvent(KeyId::keyboard(key), false);
    if (keyIs("key.debug.crash", key)) crashHeld_ = -1.0;
    if ((keyIs("key.debug.overlay", key) || keyIs("key.debug.modifier", key)) && debugHeld_) {
        crashHeld_ = -1.0;
        debugHeld_ = false;
        if (!debugCombo_) showDebug_ = !showDebug_;
        debugCombo_ = false;
    }
}

void GameSession::requestGameType(int gameType) {
    if (!canSwitchGameMode()) return;
    if (remote_) {
        // The server owns the game mode: the switcher sends the command the game's GameModeSwitcherScreen sends ("gamemode creative"), and the
        // mode changes when the server's game_event says so (setGameType from h.gameMode), not before.
        static constexpr const char* kModeNames[4] = {"survival", "creative", "adventure", "spectator"};
        chatInput(std::string("/gamemode ") + kModeNames[std::clamp(gameType, 0, 3)]);
        return;
    }
    setGameType(gameType);
}

// The server's change of game mode as the player sees it: what a mode gives (infinite materials and flight in creative, flight and
// no clipping in spectator), what it takes (a survival or adventure player stops flying) and what it forbids (building).
void GameSession::setGameType(int gameType) {
    gameType = std::clamp(gameType, 0, 3);
    if (gameType == info_.gameType) return;
    static constexpr const char* kModeNames[4] = {"survival", "creative", "adventure", "spectator"};
    falcon::log::line("game mode: %s -> %s\n", kModeNames[info_.gameType], kModeNames[gameType]);
    previousGameType_ = info_.gameType;
    info_.gameType = gameType;
    inventory_.infiniteMaterials = gameType == 1;
    inventoryMenu_->player().infiniteMaterials = gameType == 1;
    inventoryMenu_->player().spectator = gameType == 3;
    player_.canFly = gameType == 1 || gameType == 3;
    player_.spectator = gameType == 3;
    if (gameType == 3) {
        player_.flying = true;
        // ServerPlayer.setGameMode: a spectator stops riding (Entity.stopRiding), and the camera is no longer on a mob from /spectate.
        if (ridingLocalBoat()) dismountLocalBoat();
        if (ridingLocalMinecart()) dismountLocalMinecart();
        if (ridingMobId_ >= 0) dismountMob();
    } else {
        if (gameType != 1) player_.flying = false;
        spectateId_ = -1;  // ServerPlayer.setCamera(this): leaving spectator puts the camera back on the player
    }
    sneakLatched_ = sprintLatched_ = false;
}

// A mouse button that goes down is a key that goes down: whatever action is bound to it starts (a side button on a hotbar slot selects it, one on the
// offhand swap swaps the hands), the way the game's KeyboardHandler reads them.
void GameSession::onMouseButton(int button) {
    const KeyId id = KeyId::mouse(button);
    modKeyEvent(id, true);
    if (ready_) actionPress(id, 0);
    modKeyEvent(id, false);
}

// ServerGamePacketListenerImpl.tryPickItem: if the inventory has the block's item, that slot is selected (a hotbar one) or
// swapped into the hotbar; with infinite materials (creative) a missing item is put into the hotbar instead.
void GameSession::pickBlock(Block block, const std::array<int, 3>* pos, bool includeData) {
    const int blockIndex = registry_->state(block).block;
    const Item item = itemRegistry().itemOfBlock(blockIndex);
    if (item == Item::Air) return;
    ItemStack wanted(item, 1);
    // ServerGamePacketListenerImpl.addBlockDataToItem (a Ctrl pick, with infinite materials): a block entity that extends
    // BaseContainerBlockEntity gives the item its CONTAINER component, every slot of it, empty ones too. Only these kinds do: an
    // ender chest, a jukebox or a lectern keep nothing in the block entity the item would take.
    if (includeData && pos != nullptr && creative()) {
        BlockStorage* storage = storages_.find(*pos);  // (item() is not const: the slots are copied out)
        const bool baseContainer = storage != nullptr && (storage->kind == StorageKind::Chest || storage->kind == StorageKind::Barrel ||
            storage->kind == StorageKind::Shulker || storage->kind == StorageKind::Hopper || storage->kind == StorageKind::Dispenser ||
            storage->kind == StorageKind::Furnace || storage->kind == StorageKind::BlastFurnace || storage->kind == StorageKind::Smoker ||
            storage->kind == StorageKind::BrewingStand || storage->kind == StorageKind::Crafter);
        if (baseContainer) {
            for (int slot = 0; slot < storage->items.size(); ++slot) wanted.contents.push_back(storage->items.item(slot));
        }
    }
    const PickAction action = pickActionFor(inventory_, wanted, creative());
    switch (action.kind) {
        case PickAction::Kind::Select: inventory_.setSelected(action.slot); break;
        case PickAction::Kind::Swap: inventory_.pickSlot(action.slot); break;
        case PickAction::Kind::Add: inventory_.addAndPick(wanted); break;
        case PickAction::Kind::None: break;
    }
    const HeldSends held(remote_.get());
    syncHeldSlot();
}

// The item a mob is picked up as (Entity.getPickResult / EntityType.getSpawnItem): its spawn egg. Built once, by the name of the
// species: a registry of a few hundred items is walked a single time.
static Item spawnEggOf(const std::string& species) {
    static const std::map<std::string, Item> eggs = [] {
        std::map<std::string, Item> found;
        for (const ItemType& type : itemRegistry().items()) {
            const std::string spawns = type.spawnEntityOrDerived();
            if (!spawns.empty()) found.emplace(spawns, itemRegistry().find(type.name).value_or(Item::Air));
        }
        return found;
    }();
    const auto found = eggs.find(species);
    return found != eggs.end() ? found->second : Item::Air;
}

// Minecraft.pickBlockOrEntity: a middle click picks whatever is under the crosshair. A mob or another entity nearer than the block
// behind it is picked as the item it is (its spawn egg); otherwise the block's own item is. Ctrl copies a block entity's contents
// into the item, which is the server's work: it is told here. (The game has no spectator check here: a spectator picks too.)
void GameSession::pickBlockOrEntity(bool includeData) {
    if (!ready_) return;
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    // The entity pick uses the reach of what is in the hand (Player.isWithinEntityInteractionRange: four blocks for a spear).
    const std::string& heldName = inventory_.selectedItem().type().name;
    const bool spear = heldName.size() > 6 && heldName.compare(heldName.size() - 6, 6, "_spear") == 0;
    const double reach = spear ? 4.0 : 3.0;
    const double distance = target_ ? std::min(reach, target_->distance) : reach;
    if (remote_) {  // (the server brings the item to the hand, and answers with the slot: nothing is changed here)
        if (const int entity = entityUnderCrosshair(eye, look, distance); entity >= 0) {
            remote_->sendPickItemFromEntity(entity, includeData);
            return;
        }
        if (target_.has_value()) remote_->sendPickItemFromBlock(target_->x, target_->y, target_->z, includeData);
        return;
    }
    if (mobSim_ && !mobSim_->mobs().empty()) {
        const int id = mobSim_->pick(eye, look, distance);
        const Mob* mob = id >= 0 ? mobSim_->find(id) : nullptr;
        if (mob != nullptr && mob->species != nullptr) {
            const Item egg = spawnEggOf(mob->species->id);
            if (egg != Item::Air) {
                const ItemStack wanted(egg, 1);
                const PickAction action = pickActionFor(inventory_, wanted, creative());
                switch (action.kind) {
                    case PickAction::Kind::Select: inventory_.setSelected(action.slot); break;
                    case PickAction::Kind::Swap: inventory_.pickSlot(action.slot); break;
                    case PickAction::Kind::Add: inventory_.addAndPick(wanted); break;
                    case PickAction::Kind::None: break;
                }
                return;
            }
        }
    }
    if (target_.has_value()) {
        const std::array<int, 3> pos{target_->x, target_->y, target_->z};
        pickBlock(renderer_.level().block(pos[0], pos[1], pos[2]), &pos, includeData);
    }
}

void GameSession::onScroll(double dy) {
    if (zoomKeyHeld_) {  // Falcon Extras' zoom: the wheel zooms in (up) or back (down), each notch a fifth closer or further
        if (dy == 0.0) return;
        const double notch = services_.options.discreteMouseScroll ? (dy > 0 ? 1.0 : -1.0) : dy;
        zoomFactor_ = std::clamp(zoomFactor_ * static_cast<float>(std::pow(0.8, notch)), 0.1f, 0.5f);  // 10x at most, 2x at least
        return;
    }
    // MouseHandler.onScroll: a spectator's wheel changes its flying speed (0 to 0.2, 0.005 a notch) and not the hotbar, which it does not have.
    if (info_.gameType == 3 && !spectatorGui_.isMenuActive()) {
        if (dy != 0.0) player_.abilitiesFlyingSpeed = std::clamp(player_.abilitiesFlyingSpeed + static_cast<float>(dy) * 0.005f, 0.0f, 0.2f);
        return;
    }
    if (dy == 0.0) return;
    // ScrollWheelHandler.onMouseScroll: the notches (all of them one, with the discrete wheel) times the sensitivity add up, and a hotbar slot is moved for each whole one.
    const double step = (services_.options.discreteMouseScroll ? (dy > 0 ? 1.0 : -1.0) : dy) * services_.options.mouseWheelSensitivity;
    if (scrollAccumulator_ != 0.0 && (step > 0) != (scrollAccumulator_ > 0)) scrollAccumulator_ = 0.0;
    scrollAccumulator_ += step;
    const int whole = static_cast<int>(scrollAccumulator_);
    if (whole == 0) return;
    scrollAccumulator_ -= whole;
    if (info_.gameType == 3) {  // SpectatorGui.onMouseScrolled: the wheel moves the menu's selection (the hotbar is not there)
        spectatorScroll(whole > 0 ? 1 : -1);
        return;
    }
    inventory_.setSelected(inventory_.selected - (whole > 0 ? 1 : -1));
    const HeldSends held(remote_.get());
    syncHeldSlot();
}

void GameSession::addChatMessage(const std::string& text) {
    // FALCON_CHAT_LOG=1: every line the chat is given, in the log. A scripted run is captured rather than read, and a command's answer is
    // in the chat and nowhere else (the same aid FALCON_SOUND_LOG gives the sounds).
    static const bool logLines = std::getenv("FALCON_CHAT_LOG") != nullptr;
    if (logLines) falcon::log::line("chat %s\n", text.c_str());
    if (chatFont_ != nullptr) chat_.addMessage(text, *chatFont_, services_.options);
}

void GameSession::addChatMessage(const StyledText& text) {
    static const bool logLines = std::getenv("FALCON_CHAT_LOG") != nullptr;
    if (logLines) falcon::log::line("chat %s\n", plainText(text).c_str());
    if (chatFont_ != nullptr) chat_.addMessage(text, *chatFont_, services_.options);
}

void GameSession::chatInput(const std::string& text) {
    if (text.empty()) return;
    chat_.remember(text);
    if (text[0] == '/' && runModCommand(text.substr(1))) return;  // (a mod's client command)
    std::string sent = text;
    if (wasm::ModHost* wasmHost = wasmMods(); wasmHost != nullptr && text[0] != '/') {
        wasm::ModAsk asked;
        asked.text = text;
        if (!wasmHost->ask(wasm::kEventChatSending, asked) || asked.text.empty() || asked.text[0] == '/') return;
        sent = asked.text;  // (a server too: it is only the words that are sent)
        wasmHost->chatSent(sent);
    }
    if (remote_) {  // on a server it is the server that answers
        if (text[0] == '/') remote_->sendCommand(text.substr(1));
        else remote_->sendChat(sent);
        return;
    }
    if (text[0] == '/') {
        runCommand(text.substr(1));
    } else {
        addChatMessage("<" + teamedName(services_.playerName) + "> " + sent);
    }
}

void GameSession::startUsingSpyglass() {
    if (usingSpyglass_) return;
    usingSpyglass_ = true;
    playWorldSound("item.spyglass.use", SoundSource::Players, 1.0f, 1.0f);
    addStat("used/spyglass");
}

void GameSession::stopUsingSpyglass() {
    if (!usingSpyglass_) return;
    usingSpyglass_ = false;
    playWorldSound("item.spyglass.stop_using", SoundSource::Players, 1.0f, 1.0f);
}

// FALCON_EMITTER=<shape>:<name>:<rate>:<seconds>[:<radius>[:<speed>[:<motion>[:<pull>[:<gravity>]]]]]: one emitter of that particle hung three blocks in
// front of where the player was looking when the world opened, and a little above the eye. A scripted capture cannot make a vortex, a ring or a column any
// other way (a burst is one frame of them), so this is the test aid for the shapes and the motions (a test aid, as FALCON_TEST_ANIMALS is). A gravity of 0
// is the hovering cloud: the same shape captured with and without it is what proves a particle that does not fall.
void GameSession::startEmitterAid() {
    const char* const setting = std::getenv("FALCON_EMITTER");
    if (setting == nullptr) return;
    std::vector<std::string> fields;
    const std::string text = setting;
    for (std::size_t at = 0; at <= text.size();) {
        const std::size_t colon = text.find(':', at);
        fields.push_back(text.substr(at, colon == std::string::npos ? std::string::npos : colon - at));
        if (colon == std::string::npos) break;
        at = colon + 1;
    }
    if (fields.size() < 4 || fields[0].empty() || fields[1].empty()) {
        falcon::log::line("FALCON_EMITTER: expected <shape>:<name>:<rate>:<seconds>, got '%s'\n", setting);
        return;
    }
    EmitterSpec emitter;
    const std::string& shape = fields[0];
    if (shape == "point") emitter.shape = EmitterShape::Point;
    else if (shape == "sphere") emitter.shape = EmitterShape::Sphere;
    else if (shape == "box") emitter.shape = EmitterShape::Box;
    else if (shape == "line") emitter.shape = EmitterShape::Line;
    else if (shape == "ring") emitter.shape = EmitterShape::Ring;
    else if (shape == "cone") emitter.shape = EmitterShape::Cone;
    else {
        falcon::log::line("FALCON_EMITTER: no shape called '%s' (point, sphere, box, line, ring, cone)\n", shape.c_str());
        return;
    }
    emitter.name = fields[1];
    emitter.rate = static_cast<float>(std::atof(fields[2].c_str()));
    emitter.duration = std::atof(fields[3].c_str());
    if (fields.size() > 4 && !fields[4].empty()) emitter.radius = std::atof(fields[4].c_str());
    if (fields.size() > 5 && !fields[5].empty()) {
        const double speed = std::atof(fields[5].c_str());
        emitter.speedMin = static_cast<float>(speed * 0.5);
        emitter.speedMax = static_cast<float>(speed);
    }
    if (fields.size() > 6 && !fields[6].empty()) {
        const std::string& motion = fields[6];
        if (motion == "outward") emitter.motion = EmitterMotion::Outward;
        else if (motion == "inward") emitter.motion = EmitterMotion::Inward;
        else if (motion == "upward") emitter.motion = EmitterMotion::Upward;
        else if (motion == "orbit") emitter.motion = EmitterMotion::Orbit;
        else if (motion == "fixed") emitter.motion = EmitterMotion::Fixed;
        else {
            falcon::log::line("FALCON_EMITTER: no motion called '%s' (outward, inward, upward, orbit, fixed)\n", motion.c_str());
            return;
        }
    }
    if (fields.size() > 7 && !fields[7].empty()) emitter.pull = static_cast<float>(std::atof(fields[7].c_str()));
    if (fields.size() > 8 && !fields[8].empty()) emitter.gravity = static_cast<float>(std::atof(fields[8].c_str()));  // (0: the particles hover)
    emitter.length = emitter.radius * 2.0;  // (a cone or a line reaches about twice as far as it is wide, so that one number is enough to place it)
    emitter.fullBright = true;              // (a capture should see it whatever the light is where it was put)
    emitter.anchor = EmitterAnchor::Player;
    // Three blocks ahead of the eye, and a little up: the offset the emitter keeps from the player it follows.
    const double yaw = static_cast<double>(player_.yaw) * 0.017453292519943295, pitch = static_cast<double>(player_.pitch) * 0.017453292519943295;
    emitter.x = -std::sin(yaw) * std::cos(pitch) * 3.0;
    emitter.y = -std::sin(pitch) * 3.0 + 0.4;
    emitter.z = std::cos(yaw) * std::cos(pitch) * 3.0;
    if (!particles_.hasSprites(emitter.name)) {
        falcon::log::line("FALCON_EMITTER: no particles/%s.json in these assets: the emitter is made and puts nothing out\n", emitter.name.c_str());
    }
    const std::uint32_t id = emitters_.add(emitter);
    const std::array<double, 3> eye = player_.eye();
    falcon::log::line("FALCON_EMITTER: emitter #%u, a %s of %s, %.1f a tick for %.1f s at %.2f %.2f %.2f\n", id, shape.c_str(), emitter.name.c_str(),
                      static_cast<double>(emitter.rate), emitter.duration, eye[0] + emitter.x, eye[1] + emitter.y, eye[2] + emitter.z);
}

std::vector<std::string> GameSession::benchmarkReport() const {
    const Benchmark& b = benchmark_;
    std::vector<std::string> lines;
    if (b.frame.empty()) {
        lines.push_back("benchmark: no frames were measured");
        return lines;
    }
    const float avgFrame = average(b.frame);
    lines.push_back(format("benchmark: %zu frames over %.1f s of flying at render distance %d", b.frame.size(), b.elapsed, renderDistance()));
    lines.push_back(format("  frame time (wall clock, includes the pacing sleep): avg %.2f ms, p50 %.2f, p95 %.2f, p99 %.2f, max %.2f", static_cast<double>(avgFrame),
                           static_cast<double>(percentile(b.frame, 0.5)), static_cast<double>(percentile(b.frame, 0.95)),
                           static_cast<double>(percentile(b.frame, 0.99)), static_cast<double>(percentile(b.frame, 1.0))));
    if (b.slowFrames > 0) {
        const double n = static_cast<double>(b.slowFrames);
        lines.push_back(format("  frame time of the %zu frames over 30 ms: avg %.1f ms = world update %.1f, world drawing %.1f, HUD and menus %.1f, showing it %.1f, other %.1f", b.slowFrames,
                               b.slowTotal / n, b.slowPhases[kFrameUpdate] / n, b.slowPhases[kFrameDraw] / n, b.slowPhases[kFrameGui] / n, b.slowPhases[kFramePresent] / n,
                               (b.slowTotal - b.slowPhases[kFrameUpdate] - b.slowPhases[kFrameDraw] - b.slowPhases[kFrameGui] - b.slowPhases[kFramePresent]) / n));
    }
    lines.push_back(format("  CPU work per frame: avg %.2f ms, p50 %.2f, p95 %.2f, p99 %.2f, max %.2f", static_cast<double>(average(b.cpu)), static_cast<double>(percentile(b.cpu, 0.5)),
                           static_cast<double>(percentile(b.cpu, 0.95)), static_cast<double>(percentile(b.cpu, 0.99)), static_cast<double>(percentile(b.cpu, 1.0))));
    lines.push_back(format("  GPU time of the world pass: avg %.2f ms, p50 %.2f, p95 %.2f, max %.2f", static_cast<double>(average(b.gpu)), static_cast<double>(percentile(b.gpu, 0.5)),
                           static_cast<double>(percentile(b.gpu, 0.95)), static_cast<double>(percentile(b.gpu, 1.0))));
    const double busy = std::max(static_cast<double>(average(b.cpu)), static_cast<double>(average(b.gpu)));
    if (busy > 0.0) lines.push_back(format("  headroom: the slower of CPU and GPU averages %.2f ms, so roughly %.0f fps if nothing else limited it", busy, 1000.0 / busy));
    lines.push_back(format("  RAM (working set): start %.0f MB, end %.0f MB, peak %.0f MB", megabytes(b.startRss), megabytes(b.endRss), megabytes(b.peakRss)));
    lines.push_back(format("  LOD CPU per frame: draw avg %.2f ms, p95 %.2f; update avg %.2f ms, p95 %.2f", static_cast<double>(average(b.lodDraw)), static_cast<double>(percentile(b.lodDraw, 0.95)),
                           static_cast<double>(average(b.lodUpdate)), static_cast<double>(percentile(b.lodUpdate, 0.95))));
    lines.push_back("  " + b.finalStats);
    if (!b.workerStats.empty()) lines.push_back("  worker time (jobs x average = total, summed over the threads): " + b.workerStats);
    return lines;
}

}  // namespace falcon
