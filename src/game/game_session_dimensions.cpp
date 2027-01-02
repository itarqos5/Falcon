// GameSession: the dimensions. The Overworld, the Nether and the End each have a generator, the blocks the player changed in them, the items, mobs and containers that are in them, and a
// file of their own; the player is in one of them at a time, and travelling to another puts the loading screen up while its chunks are made.
#include "falcon/game/game_session.hpp"
#include "falcon/world/vanilla_world.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/util/log.hpp"
#include "game_session_internal.hpp"

#include "falcon/render/hand_renderer.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/worldgen/nether_carver.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace falcon {
namespace {
constexpr const char* kSection = "Â§";
}  // namespace

const worldgen::OverworldGenerator* GameSession::activeGenerator() const { return dims_[static_cast<std::size_t>(dimension_)].generator.get(); }

std::filesystem::path GameSession::dimensionSavePath(int dimension) const {
    return savePath_.parent_path() / (dimension == 1 ? "falcon_save_nether.dat" : "falcon_save_end.dat");
}

// The generator, the decoration and the edits of a dimension, made the first time it is needed. False when the game's data for it cannot be read.
bool GameSession::prepareDimension(int dimension) {
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension)];
    if (dim.generator) return true;
    worldgen::GeneratorOptions options;
    options.noiseSettings = dimension == 1 ? "minecraft:nether" : "minecraft:end";
    options.biomePreset = dimension == 1 ? "minecraft:nether" : "minecraft:the_end";
    options.dataPacks = dataRoot_.parent_path().filename() == "datapacks";
    worldgen::applyDimensionFile(dataRoot_, dimension == 1 ? "minecraft:the_nether" : "minecraft:the_end", options);
    std::string error;
    std::unique_ptr<worldgen::OverworldGenerator> generator = worldgen::OverworldGenerator::create(dataRoot_, *registry_, info_.seed, error, options);
    if (!generator) {
        falcon::log::line("the %s could not be made (%s)\n", dimension == 1 ? "Nether" : "End", error.c_str());
        return false;
    }
    if (dimension == 1) {  // the Nether's caves (the End has none)
        auto carver = std::make_shared<const worldgen::NetherCarver>(*registry_, info_.seed);
        generator->setChunkStage([carver](std::vector<Block>& blocks, int chunkX, int chunkZ, worldgen::Aquifer&) { carver->apply(blocks, chunkX, chunkZ); });
    }
    dim.generator = std::move(generator);
    const worldgen::OverworldGenerator* self = dim.generator.get();
    auto decoration = std::make_shared<NetherDecorator>(*self, *registry_, info_.seed, dimension, dataRoot_);
    dim.activateBeard = [decoration] { decoration->activateBeard(); };
    // The game's own model again (world/proto_window.hpp): one decoration pass a chunk, into the eight around it, and the
    // dimension's buildings on the chunk they belong to. The one-chunk `decorate` is kept for the tools that want a chunk on
    // its own; the client no longer calls it (it ran the nine passes of a chunk, at 116 ms against 36).
    dim.features = decoration->featureTable();
    dim.structures = decoration->structures();
    dim.build = [decoration](Chunk& chunk, int cx, int cz) { decoration->build(chunk, cx, cz); };
    dim.decorate = [decoration](Chunk& chunk, int cx, int cz, const worldgen::ChunkExtras& extras) { decoration->decorate(chunk, cx, cz, extras); };
    dim.edits = std::make_shared<WorldEdits>();
    // What the player left there before.
    WorldSave saved;
    std::string readError;
    finishSaving();
    if (info_.madeByFalcon && readWorldSave(dimensionSavePath(dimension), saved, *dim.edits, *registry_, readError)) {
        inhabited_[static_cast<std::size_t>(dimension)] = std::move(saved.inhabited);
        dim.items = std::move(saved.items);
        dim.orbs = std::move(saved.orbs);
        dim.boats = std::move(saved.boats);
        dim.minecarts = std::move(saved.minecarts);
        dim.hangings = std::move(saved.hangings);
        dim.stands = std::move(saved.stands);
        dim.modEntities = std::move(saved.modEntities);
        dim.containers = std::move(saved.containers);
        dim.signs = std::move(saved.signs);
        dim.structureBlocks = std::move(saved.structureBlocks);
        dim.maps = std::move(saved.maps);  // (the maps of this dimension: their pixels and where they are)
        dim.mobs = std::move(saved.mobs);
        dim.modData = std::move(saved.modData);  // (what the mods kept in this dimension before)
    }
    return true;
}

// What is lying, walking and stored in the dimension the player is in, put away with its dimension.
void GameSession::stashDimension() {
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension_)];
    dim.items = itemEntities_.items();
    dim.orbs = xpOrbs_.orbs();
    dim.displays = displays_.all();  // (a display belongs to the level it was summoned in, as the game's entities do)
    dim.boats = savedBoats();
    dim.minecarts = savedMinecarts();
    dim.hangings = savedHangings();
    dim.stands = savedStands();
    dim.modEntities = savedModEntities();  // (the mod entities belong to the level they were summoned in, as the displays do)
    dim.containers = storages_.toNbt();
    dim.signs = signs_.toNbt();
    dim.structureBlocks = structureBlocks_.toNbt();
    dim.maps = maps_.toNbt();
    if (mobSim_) {
        dim.mobs = mobSim_->toNbt();
        // The shots in flight are saved with the mobs (the game keeps its arrows and fireballs with their chunks).
        NbtTag shots = projectilesToNbt(mobSim_->projectiles());
        if (!shots.items.empty()) dim.mobs.put("shots", std::move(shots));
    }
    dim.modData = modData_.data();
    dim.visited = true;
}

void GameSession::travelTo(int dimension, double x, double y, double z, bool portal) {
    if (remote_ || dimension < 0 || dimension > 2 || (dimension == dimension_ && !arrival_.pending)) return;
    if (dimension != 0 && !prepareDimension(dimension)) {
        addChatMessage(std::string(kSection) + "cThe game's data for that dimension cannot be read");
        return;
    }
    if (dimension == dimension_) return;
    // ClientPacketListener.handleRespawn: a new dimension stops the music playing (MusicManager.stopPlaying).
    services_.music.stopPlaying();
    // ServerPlayer.enteredNetherPosition: where the player went into the Nether from the Overworld, and how far from there they are when they come back.
    if (dimension_ == 0 && dimension == 1) {
        enteredNether_ = true;
        enteredNetherX_ = player_.x;
        enteredNetherZ_ = player_.z;
    } else if (dimension_ == 1 && dimension == 0) {
        if (enteredNether_) advancementEvent("nether_travel", {}, {}, {}, {}, {}, {}, -1, std::hypot(x - enteredNetherX_, z - enteredNetherZ_));
        enteredNether_ = false;
    }
    closeOpenMenuForWorldChange();  // (a window that was left open cannot follow to the other dimension)
    stashDimension();
    dimension_ = dimension;
    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->dimensionChanged(dimension_ == 1 ? "minecraft:the_nether" : dimension_ == 2 ? "minecraft:the_end" : "minecraft:overworld");
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension)];
    itemEntities_.clear();
    pickups_.clear();
    signs_.fromNbt(dim.signs);
    structureBlocks_.fromNbt(dim.structureBlocks);
    signMeshes_.clear();
    signEdit_.reset();
    storages_.fromNbt(dim.containers);  // (a list, as toNbt writes it; an empty or missing one clears the map in fromNbt)
    maps_.clear();
    maps_.fromNbt(dim.maps);  // (a map belongs to the level it pictures, as MapItemSavedData does)
    mapTextures_.clear();     // (the pictures drawn for the dimension that was left: their ids mean other maps here)
    cartographyZoomId_ = -1;
    lecternPos_.reset();
    bookSlot_ = -1;
    creakingHearts_.clear();
    spawnerScanned_.clear();  // (the new dimension's chunks are searched for spawners as they load)
    lootScanned_.clear();     // (and their structure loot is adopted as they load)
    for (const ItemEntity& item : dim.items) itemEntities_.items().push_back(item);
    xpOrbs_.setOrbs(dim.orbs);
    displays_.setDisplays(dim.displays);
    loadBoats(dim.boats);
    loadMinecarts(dim.minecarts);
    loadHangings(dim.hangings);
    loadStands(dim.stands);
    loadModEntities(dim.modEntities);
    modData_.load(dim.modData);  // (what the mods keep of the dimension that is now open)
    if (physics_) physics_->reset();
    fluids_.reset();
    lavaFluids_.reset();
    lavaFluids_.setUltrawarm(dimension == 1);  // (the Nether's lava flows fast and far)
    fluidTouched_.clear();
    if (mobSim_) {
        mobSim_->clear();
        if (dim.mobs.type == NbtTag::Type::Compound) {
            mobSim_->fromNbt(dim.mobs);
            if (const NbtTag* shots = dim.mobs.get("shots"); shots != nullptr) mobSim_->projectiles() = projectilesFromNbt(*shots);
        }
    }
    if (mobSim_) {  // (the arrows and fireballs that went through a portal into this dimension fly on from the portal)
        for (Projectile& shot : dim.shots) mobSim_->projectiles().push_back(std::move(shot));
    }
    dim.shots.clear();
    for (LocalPotion& thrown : dim.thrown) {  // (the pearls, snowballs and bottles that went through a portal carry on in this dimension)
        thrown.dimension = dimension;
        potions_.push_back(std::move(thrown));
    }
    dim.thrown.clear();
    WorldRenderer::DimensionWorld world;
    world.generator = dim.generator;
    world.decorator = dimension == 0 ? dim.decorator : nullptr;
    world.structures = dimension == 0 ? (dims_[0].decorator ? dims_[0].decorator->structures() : nullptr) : dim.structures;
    world.decorate = dim.decorate;
    world.features = dim.features;
    world.build = dim.build;
    world.edits = dim.edits;
    world.skylight = dimension != 1;
    world.lods = true;  // (the Nether and the End too: every generated dimension has LODs beyond its chunks)
    world.dimension = dimension;
    if (dimension == 0) {  // the generator's beardifier hook is the buildings of the dimension being played
        if (dims_[0].decorator) const_cast<Decorator&>(*dims_[0].decorator).activateBeard();
    } else if (dim.activateBeard) {
        dim.activateBeard();
    }
    if (!info_.remote && !info_.madeByFalcon) {
        const std::filesystem::path regions = SavedRegions::regionFolder(services_.gameDir / "saves" / pathFromUtf8(info_.folder), dimension);
        if (!regions.empty()) world.saved = std::make_shared<SavedRegions>(regions);
    }
    renderer_.enterDimension(std::move(world));
    applyForcedChunks();
    particles_.clear();  // (they belonged to the dimension that was just left)
    renderer_.setEdits(dim.edits);
    edits_ = dim.edits;  // (the world's edits as far as the rest of the session goes: the debug screen, the saving)
    player_.setPosition(x, y, z);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    // The loading screen, as the game puts up the "Loading terrain" screen on the way through a portal.
    ready_ = false;
    loadingScreenShown_ = true;
    loadElapsed_ = 0.0;
    progress_ = smoothedProgress_ = 0.0f;
    renderer_.setActiveWorkers(loadWorkerCount());
    arrival_ = {true, dimension, portal, x, y, z};
    spawnFixupPending_ = false;
    portalTicks_ = 0;
    portalOverlay_ = 0.0f;
    portalLocked_ = true;
    fogSmoothSet_ = false;  // (the first fog of a dimension is the right one at once)
    falcon::log::line("travelling to the %s at %.1f %.1f %.1f\n", dimension == 0 ? "Overworld" : dimension == 1 ? "Nether" : "End", x, y, z);
}

// A teleport far from the loaded area (/tp): the loading screen holds the player, as the game waits for the chunks of a place it sends someone to, so that they do not fall through
// what has not been made yet.
void GameSession::holdForLoading() {
    if (remote_ || !ready_) return;
    const auto eye = player_.eye();
    if (renderer_.sectionReady(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(player_.z)))) return;
    ready_ = false;
    loadingScreenShown_ = true;
    loadElapsed_ = 0.0;
    progress_ = smoothedProgress_ = 0.0f;
    renderer_.setActiveWorkers(loadWorkerCount());
}

// The new area has loaded: the player is put where they belong (at the portal that is there, or one made for them; on the End's platform).
void GameSession::completeArrival() {
    if (!arrival_.pending) return;
    arrival_.pending = false;
    const int dimension = arrival_.dimension;
    if (dimension == 2) {
        // (a pinned camera — a screenshot or a benchmark — stays where it was put: the platform is for a player who arrives.)
        if (!pinnedPose_) placeEndPlatform();
    } else if (arrival_.portal) {
        arriveByPortal(arrival_.x, arrival_.y, arrival_.z);
    } else {  // arriving where the world says (the saved place, /execute in ...): out of the ground if it is inside it
        liftOutOfBlocks();
    }
    placePortalTravellers();  // (after the player: the portal the player made is one they find)
    if (dimension == 2) startDragonFight();
}

// The sky the camera sees in the Nether and the End: no sun, no moon; a fog colour that comes from the biome in the Nether and is fixed in the End.
float GameSession::fogBrightness(const Camera& cam) const {
    if (hasEffect("blindness") || hasEffect("darkness")) return 0.0f;
    // ClientLevelData.voidDarknessOnsetRange: over the last 32 blocks above the bottom of the world (1 in a flat one).
    const float range = renderer_.flatWorld() ? 1.0f : 32.0f;
    const float bottom = dimension_ == 0 ? static_cast<float>(kMinY) : 0.0f;
    const float dark = std::clamp((range + bottom - static_cast<float>(cam.y)) / range, 0.0f, 1.0f);
    return (1.0f - dark) * (1.0f - dark);
}

void GameSession::applyForcedChunks() {
    std::vector<ChunkPos> here;
    for (const auto& [dimension, x, z] : forcedChunks_) {
        if (dimension == dimension_) here.push_back(ChunkPos{x, z});
    }
    renderer_.setForcedChunks(std::move(here));
}

void GameSession::applyAtmosphere(daycycle::Sky& sky, const Camera& cam) {
    const auto mix = [](std::array<float, 3>& into, const std::array<float, 3>& to, float t) {
        for (std::size_t i = 0; i < 3; ++i) into[i] += (to[i] - into[i]) * t;
    };
    const worldgen::OverworldGenerator* gen = activeGenerator();
    if (dimension_ == 0 && gen != nullptr) {
        // A biome's sky_color and fog_color take the place of the dimension's (#78a7ff, #c0d8ff), under the same hour of the day.
        const std::array<float, 3> baseSky{120.0f / 255.0f, 167.0f / 255.0f, 1.0f}, baseFog{192.0f / 255.0f, 216.0f / 255.0f, 1.0f};
        std::array<float, 3> skyScale{}, fogScale{};
        for (int dz = -16; dz <= 16; dz += 16) {
            for (int dx = -16; dx <= 16; dx += 16) {
                const WaterFog& b = waterFogs_.forBiome(
                    gen->biomeNameAt(static_cast<int>(std::floor(cam.x)) + dx, static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)) + dz));
                for (std::size_t i = 0; i < 3; ++i) {
                    skyScale[i] += (b.sky ? (*b.sky)[i] / baseSky[i] : 1.0f) / 9.0f;
                    fogScale[i] += (b.fog ? (*b.fog)[i] / baseFog[i] : 1.0f) / 9.0f;
                }
            }
        }
        const auto now = std::chrono::steady_clock::now();
        const double seconds = std::chrono::duration<double>(now - atmosphereAt_).count();
        atmosphereAt_ = now;
        const float blend = static_cast<float>(1.0 - std::exp(-std::max(0.0, seconds) / 2.0));  // (a long gap, as on entering, takes it all at once)
        mix(biomeSkyScale_, skyScale, blend);
        mix(biomeFogScale_, fogScale, blend);
        for (std::size_t i = 0; i < 3; ++i) {
            sky.zenith[i] *= biomeSkyScale_[i];
            sky.horizon[i] *= biomeFogScale_[i];
        }
    }
    const int chunks = renderDistance();
    if (dimension_ == 0) {
        if (chunks >= 4) {
            // Looking towards the sun at dawn or dusk, the fog takes its colour.
            const float towards = static_cast<float>(cam.look.forward()[0]) * (sky.sunDir[0] < 0.0f ? -1.0f : 1.0f);
            if (towards > 0.0f && sky.glow[3] > 0.0f) mix(sky.horizon, {sky.glow[0], sky.glow[1], sky.glow[2]}, towards * sky.glow[3]);
        }
        // The shorter the render distance, the more of the sky's colour the fog has (sky_fog_end_distance is 512 blocks).
        const float end = std::min(512.0f / 16.0f, static_cast<float>(chunks));
        mix(sky.horizon, sky.zenith, 1.0f - std::pow(std::clamp(0.25f + 0.75f * end / 32.0f, 0.25f, 1.0f), 0.25f));
    }
    const float brightness = fogBrightness(cam);
    for (float& c : sky.horizon) c *= brightness;
    if (hasEffect("blindness") || hasEffect("darkness")) {  // the fog closes in over the sky too
        sky.zenith = sky.horizon;
        sky.glow = {0.0f, 0.0f, 0.0f, 0.0f};
        sky.sunDir = {0.0f, 0.0f, 0.0f};
        sky.stars = 0.0f;
    } else if (hasEffect("night_vision")) {  // brightened until its strongest channel is full
        const float top = std::max({sky.horizon[0], sky.horizon[1], sky.horizon[2]});
        if (top > 0.0f) {
            for (float& c : sky.horizon) c /= top;
        }
    }
}

daycycle::Sky GameSession::dimensionSky(const Camera& cam) const {
    daycycle::Sky sky;
    sky.sunDir = {0.0f, 0.0f, 0.0f};
    sky.stars = 0.0f;
    sky.glow = {0.0f, 0.0f, 0.0f, 0.0f};
    sky.darkSteps = 0.0f;
    if (dimension_ == 1) {
        // The fog colour of a biome (its fog_color attribute), averaged over the biomes within sixteen blocks of the camera, and then eased towards over a couple of seconds, so
        // that walking from one biome into the next changes the colour of the air slowly, as the game's biome blend does, and not at the line between them.
        const auto colorOf = [](std::string_view biome) {
            if (biome == "minecraft:crimson_forest") return std::array<float, 3>{0.2f, 0.012f, 0.012f};
            if (biome == "minecraft:warped_forest") return std::array<float, 3>{0.102f, 0.02f, 0.102f};
            if (biome == "minecraft:soul_sand_valley") return std::array<float, 3>{0.106f, 0.278f, 0.278f};
            if (biome == "minecraft:basalt_deltas") return std::array<float, 3>{0.408f, 0.373f, 0.439f};
            return std::array<float, 3>{0.2f, 0.03f, 0.03f};  // #330808: the wastes
        };
        std::array<float, 3> target{0.2f, 0.03f, 0.03f};
        if (const worldgen::OverworldGenerator* gen = activeGenerator()) {
            std::array<double, 3> sum{0.0, 0.0, 0.0};
            int count = 0;
            for (int dz = -16; dz <= 16; dz += 16) {
                for (int dx = -16; dx <= 16; dx += 16) {
                    const std::array<float, 3> c = colorOf(gen->biomeNameAt(static_cast<int>(std::floor(cam.x)) + dx, static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)) + dz));
                    for (std::size_t i = 0; i < 3; ++i) sum[i] += static_cast<double>(c[i]);
                    ++count;
                }
            }
            for (std::size_t i = 0; i < 3; ++i) target[i] = static_cast<float>(sum[i] / count);
        }
        const auto now = std::chrono::steady_clock::now();
        if (!fogSmoothSet_) {
            fogSmooth_ = target;
            fogSmoothSet_ = true;
        } else {
            const double seconds = std::clamp(std::chrono::duration<double>(now - fogSmoothAt_).count(), 0.0, 0.5);
            const float blend = static_cast<float>(1.0 - std::exp(-seconds / 2.0));
            for (std::size_t i = 0; i < 3; ++i) fogSmooth_[i] += (target[i] - fogSmooth_[i]) * blend;
        }
        fogSmoothAt_ = now;
        const std::array<float, 3> fog = fogSmooth_;
        sky.horizon = sky.zenith = fog;
        sky.skyLightFactor = 0.0f;
        sky.skyLightColor = {0.478f, 0.478f, 1.0f};  // #7a7aff
        sky.ambient = {0.188f, 0.157f, 0.129f};      // #302821
    } else {
        sky.horizon = {0.094f, 0.075f, 0.094f};  // #181318
        sky.zenith = {0.0f, 0.0f, 0.0f};
        sky.endSky = true;
        sky.sunDir = {0.0f, 0.0f, 0.0f};
        sky.skyLightFactor = 0.0f;
        sky.skyLightColor = {0.675f, 0.376f, 0.804f};  // #ac60cd
        sky.ambient = {0.247f, 0.278f, 0.247f};        // #3f473f
        sky.sinAngle = 0.0f;
        sky.cosAngle = 1.0f;
    }
    return sky;
}

}  // namespace falcon
