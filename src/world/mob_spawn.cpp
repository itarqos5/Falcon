// How mobs come and go: the animals a chunk starts with, the monsters that appear where it is dark (NaturalSpawner, in a simpler form), and the ones that fade away.
#include "falcon/world/mob.hpp"
#include "mob_brain.hpp"  // (parrotMimicOf, parrotMimicSound: the creatures a parrot copies)

#include "falcon/render/mob_renderer.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/spawn_tables.hpp"
#include "falcon/worldgen/random.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <limits>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <string_view>

namespace falcon {
namespace {

// The moon timeline's gameplay/surface_slime_spawn_chance (timeline/moon.json, constant between its keyframes, every 24000 ticks of the 192000-tick cycle).
float surfaceSlimeChance(long long dayTime) {
    static constexpr float kChances[8] = {0.5f, 0.375f, 0.25f, 0.125f, 0.0f, 0.125f, 0.25f, 0.375f};
    const long long t = ((dayTime % 192000) + 192000) % 192000;
    return kChances[t / 24000];
}

// WorldgenRandom.seedSlimeChunk (the salt 987234911 that Slime.checkSlimeSpawnRules passes): a chunk is a slime chunk when the random source seeded from
// its position and the world's seed gives 0 from nextInt(10). The int products wrap as 32-bit ints before they widen to long, as the game's do.
bool isSlimeChunk(std::int32_t chunkX, std::int32_t chunkZ, std::int64_t worldSeed) {
    const auto widen = [](std::uint32_t v) { return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(v))); };
    const std::uint32_t x = static_cast<std::uint32_t>(chunkX), z = static_cast<std::uint32_t>(chunkZ);
    std::uint64_t seed = static_cast<std::uint64_t>(worldSeed);
    seed += widen(x * x * 4987142u);
    seed += widen(x * 5947611u);
    seed += widen(z * z) * 4392871ull;
    seed += widen(z * 389711u);
    seed ^= 987234911ull;
    worldgen::LegacyRandomSource source(static_cast<std::int64_t>(seed));
    return source.nextInt(10) == 0;
}


int fl(double v) { return static_cast<int>(std::floor(v)); }

// SpecialDates.isHalloween: the local date is October 31 (the game's ZonedDateTime.now, in the machine's own zone).
bool isHalloween() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    return local.tm_mon == 9 && local.tm_mday == 31;
}

// The lists without the game's biome data (a test's world): each dimension's monsters and the grassland's animals.
const std::vector<SpawnChoice>& fallback(int dimension, SpawnCategory category) {
    static const std::vector<SpawnChoice> overworld = {{"zombie", 95, 4, 4}, {"skeleton", 100, 4, 4}, {"creeper", 100, 4, 4}, {"spider", 100, 4, 4}, {"enderman", 10, 1, 4}};
    static const std::vector<SpawnChoice> nether = {{"zombified_piglin", 100, 2, 4}, {"ghast", 50, 1, 1}};
    static const std::vector<SpawnChoice> end = {{"enderman", 10, 4, 4}};
    static const std::vector<SpawnChoice> animals = {{"sheep", 12, 4, 4}, {"pig", 10, 4, 4}, {"chicken", 10, 4, 4}, {"cow", 8, 4, 4}};
    static const std::vector<SpawnChoice> none;
    if (category == SpawnCategory::Monster) return dimension == 1 ? nether : dimension == 2 ? end : overworld;
    return category == SpawnCategory::Creature && dimension == 0 ? animals : none;
}

// A structure's own monster spawns: its file's spawn_overrides "monster" (worldgen/structure/<name>.json). `present` is whether the file
// gives one at all (an empty list is one: the biome's monsters do not spawn there).
struct MonsterOverride {
    bool present = false;
    std::vector<SpawnChoice> spawns;
};
// Read once per structure and kept. The counts are the game's: an int, or a uniform's min_inclusive and max_inclusive.
const MonsterOverride& monsterOverride(const std::string& dataRoot, const std::string& structure) {
    static std::map<std::string, MonsterOverride> cache;
    const std::string key = dataRoot + "|" + structure;
    if (const auto found = cache.find(key); found != cache.end()) return found->second;
    MonsterOverride& out = cache[key];
    std::ifstream file(std::filesystem::path(dataRoot) / "data" / "minecraft" / "worldgen" / "structure" / (structure + ".json"));
    if (!file) return out;
    const nlohmann::json doc = nlohmann::json::parse(file, nullptr, false, true);
    if (!doc.is_object() || !doc.contains("spawn_overrides") || !doc["spawn_overrides"].is_object() || !doc["spawn_overrides"].contains("monster")) return out;
    const nlohmann::json& monster = doc["spawn_overrides"]["monster"];
    out.present = true;
    if (!monster.is_object() || !monster.contains("spawns") || !monster["spawns"].is_array()) return out;
    for (const nlohmann::json& spawn : monster["spawns"]) {
        SpawnChoice choice;
        choice.id = spawn.value("type", std::string());
        if (choice.id.rfind("minecraft:", 0) == 0) choice.id.erase(0, 10);
        choice.weight = spawn.value("weight", 1);
        const nlohmann::json count = spawn.contains("count") ? spawn["count"] : nlohmann::json(1);
        if (count.is_number_integer()) {
            choice.minGroup = choice.maxGroup = count.get<int>();
        } else if (count.is_object()) {
            choice.minGroup = count.value("min_inclusive", 1);
            choice.maxGroup = count.value("max_inclusive", choice.minGroup);
        }
        if (!choice.id.empty()) out.spawns.push_back(choice);
    }
    return out;
}

const std::vector<SpawnChoice>& monumentMonsters() {
    static const std::vector<SpawnChoice> list = {{"guardian", 1, 2, 4}};
    return list;
}

const SpawnChoice& pickChoice(const std::vector<SpawnChoice>& list, float roll01) {
    int total = 0;
    for (const SpawnChoice& c : list) total += c.weight;
    int roll = std::min(total - 1, static_cast<int>(roll01 * static_cast<float>(total)));
    for (const SpawnChoice& c : list) {
        if (roll < c.weight) return c;
        roll -= c.weight;
    }
    return list.back();
}

// Which species stand on what (the game's <mob>_spawnable_on tags, in short).
bool spawnableOn(std::string_view species, std::string_view block, std::string_view biome) {
    if (species == "mooshroom") return block == "mycelium";
    // (PolarBear.checkPolarBearSpawnRules: ice in the frozen oceans, which have the alternate tag; grass on the rest of the land)
    if (species == "polar_bear") return biome.ends_with("frozen_ocean") ? block == "ice" : block == "grass_block";
    if (species == "turtle" || species == "camel") return block == "sand" || (species == "camel" && block == "red_sand");
    if (species == "frog") return block == "grass_block" || block == "mud" || block == "mangrove_roots" || block == "muddy_mangrove_roots";
    if (species == "armadillo") return block == "grass_block" || block == "red_sand" || block == "coarse_dirt" || block == "terracotta" || block == "white_terracotta" || block == "yellow_terracotta" || block == "orange_terracotta" || block == "red_terracotta" || block == "brown_terracotta" || block == "light_gray_terracotta";
    if (species == "goat") return block == "grass_block" || block == "stone" || block == "snow" || block == "snow_block" || block == "packed_ice" || block == "gravel";
    if (species == "parrot") return block == "grass_block" || block == "air" || block.ends_with("_leaves") || block.ends_with("_log") || block.ends_with("_wood");
    if (species == "rabbit") return block == "grass_block" || block == "snow" || block == "snow_block" || block == "sand";
    if (species == "wolf" || species == "fox") return block == "grass_block" || block == "snow" || block == "snow_block" || block == "podzol" || block == "coarse_dirt";
    if (species == "axolotl") return block == "clay";
    if (species == "strider") return true;
    return block == "grass_block";
}

// The game's numbers for the natural spawner. Each mob category has a cap counted over the chunks a player's spawn area holds (17x17 chunks): 70 monsters, 10 animals. A mob
// never appears within 24 blocks of a player and never further than 128 (MobCategory.getDespawnDistance); one that is further than 128 away is gone at once, and one between 32
// and 128 blocks away may go on any tick past its 600th, one in 800 (Mob.checkDespawn).
// MobCategory's caps, in SpawnCategory's order.
constexpr int kCategoryCap[kSpawnCategories] = {70, 10, 15, 5, 5, 5, 20};
constexpr int kCapAreaChunks = 17 * 17;
constexpr int kSpawnChunkRadius = 8;
constexpr double kNearPlayer = 24.0;
constexpr double kDespawnDistance = 128.0;
// MobCategory.getDespawnDistance: the water ambient category (cod, salmon, pufferfish, tropical fish) is 64 blocks, every other category 128.
double despawnDistanceOf(SpawnCategory category) { return category == SpawnCategory::WaterAmbient ? 64.0 : kDespawnDistance; }
constexpr double kNoDespawnDistance = 32.0;
constexpr int kNoDespawnAge = 600;
constexpr int kDespawnRoll = 800;

// A place a mob `rows` blocks tall can stand near (x, y, z): air, with a block that holds it up below, room for its body, and nothing liquid or dangerous. `y` is moved to the floor.
bool findFloor(const Level& level, int x, int& y, int z, int rows) {
    if (!level.isLoaded(x, z)) return false;
    const BlockRegistry& registry = blockRegistry();
    for (int tries = 0; tries < 12; ++tries) {
        if (mobBlocks(level.block(x, y, z))) {
            ++y;  // inside rock: climb out
            continue;
        }
        const Block below = level.block(x, y - 1, z);
        if (!mobBlocks(below)) {
            if (y <= kMinY + 1) return false;
            --y;  // in the air: down to the floor
            continue;
        }
        if (mobHazard(below)) return false;
        for (int i = 0; i < rows; ++i) {
            const Block b = level.block(x, y + i, z);
            // (kelp, seagrass, bubble columns and waterlogged blocks hold water too: NaturalSpawner.isValidEmptySpawnBlock wants no fluid at all)
            if (mobBlocks(b) || mobHazard(b) || registry.state(b).has(kStateLiquid) || registry.state(b).has(kStateWater)) return false;
        }
        return true;
    }
    return false;
}

// Room for a mob that floats: a cube of air round it.
bool airAround(const Level& level, int x, int y, int z, int halfWidth, int rows) {
    for (int dx = -halfWidth; dx <= halfWidth; ++dx) {
        for (int dz = -halfWidth; dz <= halfWidth; ++dz) {
            if (!level.isLoaded(x + dx, z + dz)) return false;
            for (int dy = 0; dy < rows; ++dy) {
                const Block b = level.block(x + dx, y + dy, z + dz);
                if (mobBlocks(b) || mobHazard(b) || blockRegistry().state(b).has(kStateLiquid) || blockRegistry().state(b).has(kStateWater)) return false;
            }
        }
    }
    return true;
}

}  // namespace

// Zombie.hurtServer: on Hard, a zombie that is hit by a player (or has a target) may call a zombie of its kind to its side. The game tries 50 spots
// seven to forty blocks off in each direction, and takes the first with no player within seven blocks and room for the body. The caller's chance
// falls by 0.05 for each call (its modifier REINFORCEMENT_CALLER_CHARGE), and the one called starts 0.05 below its own rolled chance.
void Mobs::callReinforcement(int id, bool playerTarget) {
    if (level_ == nullptr || kitDifficulty_ != 3) return;
    const Mob* self = find(id);
    if (self == nullptr || self->species == nullptr || !(self->reinforcementChance > 0.0f)) return;
    if (random() >= self->reinforcementChance) return;
    const std::string kind = self->species->id;
    const Level& level = *level_;
    const int x = static_cast<int>(std::floor(self->x)), y = static_cast<int>(std::floor(self->y)), z = static_cast<int>(std::floor(self->z));
    for (int tries = 0; tries < 50; ++tries) {
        const int xt = x + (randomInt(34) + 7) * (randomInt(3) - 1);
        const int zt = z + (randomInt(34) + 7) * (randomInt(3) - 1);
        int yt = y + (randomInt(34) + 7) * (randomInt(3) - 1);
        if (!level.isLoaded(xt, zt)) continue;
        if (!findFloor(level, xt, yt, zt, 2)) continue;
        const double px = playerAt_[0] - (xt + 0.5), pz = playerAt_[1] - (zt + 0.5);
        if (px * px + pz * pz < 49.0) continue;
        Mob* called = spawn(kind, xt + 0.5, yt, zt + 0.5);
        if (called == nullptr) return;
        if (playerTarget) called->target = 1;
        called->reinforcementChance -= 0.05f;
        if (Mob* caller = find(id); caller != nullptr) caller->reinforcementChance -= 0.05f;
        return;
    }
}

// Places up to `count` mobs of a species round a point, each on a spot of its own within five blocks, by the rules of its category: in the dark, on
// its ground in the light, or in water. Returns how many were placed.
int Mobs::spawnGroup(const std::string& id, int count, int x, int y, int z, const MobTick& in, SpawnCategory category) {
    const MobSpecies* species = mobSpecies(id);
    if (species == nullptr) return 0;
    float w = 0.6f, h = 1.8f;
    (void)MobRenderer::sizeOf(id, w, h);
    const int rows = std::max(2, static_cast<int>(std::ceil(static_cast<double>(h) - 1.0e-6)));
    const bool flies = (species->traits & kMobFlies) != 0;
    const bool swims = category == SpawnCategory::Water || category == SpawnCategory::WaterAmbient || category == SpawnCategory::UndergroundWater ||
                       category == SpawnCategory::Axolotls || id == "drowned" || id == "guardian";
    const Level& level = *in.level;
    const BlockRegistry& registry = blockRegistry();
    int placed = 0;
    for (int i = 0; i < count * 2 && placed < count; ++i) {
        const int gx = x + (i == 0 ? 0 : randomInt(11) - 5), gz = z + (i == 0 ? 0 : randomInt(11) - 5);
        if (in.isChunkRendered && !in.isChunkRendered(chunkOf(gx), chunkOf(gz))) continue;
        int gy = y;
        if (swims) {
            if (!level.isLoaded(gx, gz) || !registry.state(level.block(gx, gy, gz)).has(kStateWater)) continue;
        } else if (id == "strider") {  // (Strider.checkStriderSpawnRules, placed IN_LAVA: lava on the spot, and air or lava above it)
            if (registry.type(level.block(gx, gy, gz)).name != "lava") continue;
            const std::string_view above = registry.type(level.block(gx, gy + 1, gz)).name;
            if (above != "air" && above != "lava") continue;
        } else if (flies) {
            if (!airAround(level, gx, gy, gz, 2, 4)) continue;
        } else if (!findFloor(level, gx, gy, gz, rows)) {
            continue;
        }
        const double dx = gx + 0.5 - in.player[0], dy = gy - in.player[1], dz = gz + 0.5 - in.player[2];
        if (dx * dx + dy * dy + dz * dz < 24.0 * 24.0) continue;  // (the game keeps 24 blocks clear round a player)
        // (isValidSpawnPostitionForType: every category but the creatures stays inside its despawn distance, the pack's members too)
        if (category != SpawnCategory::Creature && dx * dx + dy * dy + dz * dz > despawnDistanceOf(category) * despawnDistanceOf(category)) continue;
        int sky = 0, block = 0;
        if (host_.light) host_.light(gx, gy, gz, sky, block);
        std::string biome;
        if (in.biomeAt) (void)in.biomeAt(gx, gy, gz, biome);
        if (id == "drowned") {  // Drowned.checkDrownedSpawnRules: water under it as well; often enough in a river, else rarely and only deep
            if (!registry.state(level.block(gx, gy - 1, gz)).has(kStateWater)) continue;
            if (biome.ends_with("river") ? randomInt(15) != 0 : (randomInt(40) != 0 || gy >= 58)) continue;
        }
        if (category == SpawnCategory::Monster) {
            if (id == "ghast" && randomInt(20) != 0) continue;  // (Ghast.checkGhastSpawnRules: a try in twenty, else no spawn)
            if (id == "hoglin" && registry.type(level.block(gx, gy - 1, gz)).name == "nether_wart_block") continue;  // (Hoglin.checkHoglinSpawnRules: not on a wart block)
            if (id == "piglin" && registry.type(level.block(gx, gy - 1, gz)).name == "nether_wart_block") continue;  // (Piglin.checkPiglinSpawnRules: not on a wart block)
            if (id == "zombified_piglin" && registry.type(level.block(gx, gy - 1, gz)).name == "nether_wart_block") continue;  // (ZombifiedPiglin: not on a wart block)
            // Endermite and Silverfish (checkAnyLightMonsterSpawnRules): no light test, but no player within 5 blocks.
            if ((id == "endermite" || id == "silverfish") && dx * dx + dy * dy + dz * dz <= 25.0) continue;
            // (Guardian.checkGuardianSpawnRules: a try in twenty skips the sky test; otherwise a spot that can see the sky from under the water is no good.
            // canSeeSkyFromBelowWater reads the sky at sea level (63) for a spot under it. Water under and at the spot, and no light test.)
            if (id == "guardian") {
                const int top = host_.surfaceY ? host_.surfaceY(gx, gz) : 80;  // (canSeeSky: above the highest block of the column)
                if (randomInt(20) != 0 && std::max(gy, 63) > top) continue;
                if (!registry.state(level.block(gx, gy - 1, gz)).has(kStateWater)) continue;  // (the water under the spot)
            }
            if (in.dimension == 0 && id != "endermite" && id != "silverfish" && id != "guardian" && id != "sulfur_cube") {  // Monster.isDarkEnoughToSpawnMonsters: no block light at all, and the sky's under what the night leaves
                const int effective = std::max(0, sky - static_cast<int>(std::lround(in.darkSteps)));
                // Monster.checkSurfaceMonstersSpawnRules: a husk or a parched needs the sky to see the spot (canSeeSky, taken as full sky light).
                if ((id == "husk" || id == "parched") && sky < 15) continue;
                // Monster.checkColdVariantSpawnRules: a stray in an ice cave, or over powder snow, or with the sky over the block below it (not the cold biomes' rule: the ice caves are the only tagged one in the data).
                if ((id == "stray" || id == "frostbite") && !biome.ends_with("ice_caves") && registry.type(level.block(gx, gy + 1, gz)).name != "powder_snow") {
                    int belowSky = 0, belowBlock = 0;
                    if (host_.light) host_.light(gx, gy - 1, gz, belowSky, belowBlock);
                    if (belowSky < 15) continue;
                }
                if (id == "slime") {
                    // Slime.checkSlimeSpawnRules: the swamps' surface at night, or deep down in a slime chunk.
                    const bool swamp = biome.ends_with("swamp") && gy > 50 && gy < 70 && random() < surfaceSlimeChance(in.dayTime) && std::max(effective, block) <= randomInt(8);  // (Slime.checkSlimeSpawnRules: getMaxLocalRawBrightness <= nextInt(8), the sky darkened as well)
                    const bool deep = gy < 40 && randomInt(10) == 0 && isSlimeChunk(chunkOf(gx), chunkOf(gz), worldSeed_);
                    if (!swamp && !deep) continue;
                } else if (block > 0 || sky > randomInt(32) || effective > randomInt(8)) {  // (Monster.isDarkEnoughToSpawn: the raw sky light, not darkened, against a random 0-31 first; then the light test against 0-7, darkened)
                    continue;
                }
            } else if (in.dimension == 2 && block > 7) {
                continue;
            }
        } else if (category == SpawnCategory::Creature) {
            if (id == "turtle" && gy >= 63 + 4) continue;  // (Turtle.checkTurtleSpawnRules: under sea level + 4, which is 63 here)
            if (id == "ocelot") {  // (Ocelot.checkOcelotSpawnRules: two tries in three, and no light or block test at all)
                if (randomInt(3) == 0) continue;
            } else if ((id != "strider" && std::max(sky, block) < 9) || (!flies && !spawnableOn(id, registry.type(level.block(gx, gy - 1, gz)).name, biome))) {
                continue;  // (Animal.isBrightEnoughToSpawn, but not for a strider)
            }
        } else if (category == SpawnCategory::Axolotls) {
            if (!spawnableOn(id, registry.type(level.block(gx, gy - 1, gz)).name, biome)) continue;  // (Axolotl.checkAxolotlSpawnRules: clay under the water)
        } else if (category == SpawnCategory::Ambient) {
            // Bat.checkBatSpawnRules: under the surface (WORLD_SURFACE, the first air above the top block), a coin toss, light no more than a random 0-3, and a stone
            // block of the base kinds under it (#base_stone_overworld).
            const int top = host_.surfaceY ? host_.surfaceY(gx, gz) : 80;
            if (gy > top) continue;
            if (randomInt(2) == 0) continue;
            const int batEffective = std::max(0, sky - static_cast<int>(std::lround(in.darkSteps)));
            if (std::max(batEffective, block) > randomInt(4)) continue;
            const std::string_view below = registry.type(level.block(gx, gy - 1, gz)).name;
            if (below != "stone" && below != "granite" && below != "diorite" && below != "andesite" && below != "tuff" && below != "deepslate") continue;
        } else if (category == SpawnCategory::UndergroundWater) {
            if (gy > 30 || sky > 0 || block > 0) continue;  // (GlowSquid.checkGlowSquidSpawnRules)
        } else if (category == SpawnCategory::Water || category == SpawnCategory::WaterAmbient) {
            // (WaterAnimal.checkSurfaceWaterAnimalSpawnRules: sea level - 13 up to sea level, which is 63 here. AbstractNautilus.checkNautilusSpawnRules: sea level - 25
            // up to sea level - 5, which is 38 to 58 here.)
            if (id == "nautilus") {
                if (gy < 38 || gy > 58) continue;
            } else if (!(id == "tropical_fish" && biome.ends_with("lush_caves")) && (gy < 50 || gy > 63)) {  // (a tropical fish is at any height in lush caves: BiomeTags.ALLOWS_TROPICAL_FISH_SPAWNS_AT_ANY_HEIGHT)
                continue;
            }
        }
        const SpawnCost* cost = in.spawns != nullptr ? in.spawns->cost(biome, id) : nullptr;
        if (cost != nullptr && spawnPotential(in, gx, gy, gz) * cost->charge > cost->energyBudget) continue;  // (NaturalSpawner's canSpawn)
        if (Mob* made = spawn(id, gx + 0.5, gy, gz + 0.5); made != nullptr) {
            ++placed;
            if (cost != nullptr) spawnCharges_.push_back({{gx, gy, gz}, cost->charge});
            // Zombie.finalizeSpawn and AbstractPiglin's: one in twenty is a baby, and stays one.
            if ((id == "zombie" || id == "husk" || id == "drowned" || id == "zombie_villager" || id == "zombified_piglin" || id == "piglin") && randomInt(20) == 0) {
                made->equipment = {};
                setAge(made->id, kAnimalBabyAge);
            }
            if (id == "polar_bear" && placed > 1) setAge(made->id, kAnimalBabyAge);  // (PolarBear.finalizeSpawn: the rest of a group are cubs)
            // Zombie.finalizeSpawn and AbstractSkeleton.finalizeSpawn: on Halloween, a quarter of those with no helmet wear a carved pumpkin (one in ten a jack o'lantern),
            // which does not drop. (Only these two base species are done here: the other zombies and skeletons keep their own finalizeSpawn, not read yet.)
            if ((id == "zombie" || id == "skeleton") && made->equipment[kMobHead].isEmpty() && isHalloween() && random() < 0.25f) {
                const char* head = random() < 0.1f ? "jack_o_lantern" : "carved_pumpkin";
                if (const auto item = itemRegistry().find(head)) made->equipment[kMobHead] = ItemStack(*item, 1);
                made->equipmentDropChance[kMobHead] = 0.0f;
            }
            if (id == "zombie_nautilus" && biome.ends_with("warm_ocean")) made->variant = 1;  // (ZombieNautilusVariants: coral in warm oceans)
            // (a frog's variant is set on its first tick, by its biome's tags: Mobs::tickMob)
            if (id == "chicken") {  // (Chicken.finalizeSpawn: VariantUtils.selectVariantToSpawn with the farm animals' warm and cold biome tags, else temperate)
                // The two tags, written out: #is_jungle, #is_savanna, #is_nether, #is_badlands and the desert, the warm and lukewarm oceans and
                // the mangrove swamp are warm; the snowy and frozen ones, the taigas, the windswept hills and forest, the dark deep, the ends and the cold oceans are cold.
                const std::string_view name = std::string_view(biome).substr(biome.find(':') == std::string::npos ? 0 : biome.find(':') + 1);
                const auto partOf = [&](std::string_view part) { return name.find(part) != std::string_view::npos; };
                const bool warm = name == "desert" || name == "mangrove_swamp" || name.ends_with("warm_ocean") || partOf("jungle") || partOf("savanna") || partOf("nether") || partOf("badlands");
                const bool cold = name.starts_with("snowy_") || name.starts_with("frozen_") || name.starts_with("end") || name == "the_end" || name == "small_end_islands" ||
                                  name == "ice_spikes" || name == "jagged_peaks" || name == "stony_peaks" || name == "grove" || name == "deep_dark" || name == "taiga" ||
                                  name.ends_with("_pine_taiga") || name.ends_with("_spruce_taiga") || name == "windswept_forest" || name == "windswept_hills" ||
                                  name == "windswept_gravelly_hills" || name == "dappled_forest" || name.ends_with("cold_ocean");
                made->variant = warm ? 1 : cold ? 2 : 0;
            }
            // Spider.finalizeSpawn: one spider in a hundred carries a skeleton. Zombie.finalizeSpawn: one baby in twenty rides a chicken.
            const int madeId = made->id;
            if (id == "spider" && randomInt(100) == 0) {
                if (Mob* rider = spawn("skeleton", gx + 0.5, gy, gz + 0.5); rider != nullptr) rider->vehicle = madeId;
            } else if (made->baby() && (id == "zombie" || id == "husk" || id == "drowned" || id == "zombie_villager" || id == "zombified_piglin") && randomInt(20) == 0) {
                if (const Mob* chicken = spawn("chicken", gx + 0.5, gy, gz + 0.5); chicken != nullptr) {
                    const int chickenId = chicken->id;
                    if (Mob* rider = find(madeId)) rider->vehicle = chickenId;
                }
            }
        }
    }
    return placed;
}

void Mobs::despawn(const MobTick& in) {
    for (Mob& m : mobs_) {
        if (m.dead()) continue;
        if (m.species && (m.species->traits & kMobDragon) != 0) continue;
        if (m.leashed) continue;  // (Mob.checkDespawn: a leashed one stays)
        const int mcx = chunkOf(fl(m.x));
        const int mcz = chunkOf(fl(m.z));
        if (in.isChunkRendered && !in.isChunkRendered(mcx, mcz)) {
            if (m.tamed) continue;  // (a tamed animal waits where it was left for the player to come back for it)
            m.health = 0.0f;
            m.deathTime = 100;  // (gone: despawn in unrendered chunks)
            continue;
        }
        // WanderingTrader.maybeDespawn: forty minutes and it moves on.
        if (std::string_view(m.species->id) == "wandering_trader" && !m.persistent && m.age > 48000) {
            m.health = 0.0f;
            m.deathTime = 100;
            continue;
        }
        // (an animal stays, and so does a named, summoned or tamed one; bats and the water's creatures go like monsters do; a warden is never taken away:
        // Warden.removeWhenFarAway is false, and it leaves only by digging)
        if (m.persistent || m.tamed || m.carried != Block::Air || std::string_view(m.species->id) == "warden") continue;
        if (m.species->kind != MobKind::Hostile && spawnCategoryOf(m.species->id) == SpawnCategory::Creature) continue;
        const double dx = m.x - in.player[0], dy = m.y - in.player[1], dz = m.z - in.player[2];
        const double distSq = dx * dx + dy * dy + dz * dz;
        const double maxDist = in.renderDistance > 0 ? static_cast<double>(in.renderDistance) * 16.0 : kDespawnDistance;
        const double categoryDespawn = despawnDistanceOf(spawnCategoryOf(m.species->id));
        // Mob.checkDespawn: noActionTime counts the ticks a mob has spent with no player within 32 blocks. Past 600 of them, one tick in 800 sends it away — and at once
        // beyond 128 blocks (or beyond what Falcon has loaded and drawn).
        if (distSq < kNoDespawnDistance * kNoDespawnDistance) {
            m.idle = 0;
        } else {
            ++m.idle;
        }
        if (distSq > categoryDespawn * categoryDespawn || distSq > maxDist * maxDist || (m.idle > kNoDespawnAge && randomInt(kDespawnRoll) == 0)) {
            m.health = 0.0f;
            m.deathTime = 100;  // (gone: no drops, no sound)
        }
    }
}

// How many of the chunks round the player Falcon has loaded and drawn: the count the mob caps are scaled by (NaturalSpawner's spawnable chunk count).
int Mobs::spawnableChunks(const MobTick& in) const {
    if (in.level == nullptr) return 0;
    const int pcx = chunkOf(fl(in.player[0])), pcz = chunkOf(fl(in.player[2]));
    int count = 0;
    for (int cx = pcx - kSpawnChunkRadius; cx <= pcx + kSpawnChunkRadius; ++cx) {
        for (int cz = pcz - kSpawnChunkRadius; cz <= pcz + kSpawnChunkRadius; ++cz) {
            if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) continue;
            if (!in.level->isLoaded(cx * 16, cz * 16)) continue;
            ++count;
        }
    }
    return count;
}

// The list a position draws from for a category: its biome's, or a structure's where one has its own.
const std::vector<SpawnChoice>* Mobs::spawnList(const MobTick& in, SpawnCategory category, int x, int y, int z) const {
    if (in.spawns == nullptr || !in.biomeAt) return &fallback(in.dimension, category);
    if (category == SpawnCategory::Monster && in.structuresAt) {
        // (StructureManager.getAllStructuresAt: the first structure whose pieces hold the cell and that gives monsters of its own)
        static const std::vector<SpawnChoice> none;
        for (const std::string& structure : in.structuresAt(x, y, z)) {
            const MonsterOverride& own = monsterOverride(in.dataRoot, structure);
            if (own.present) return own.spawns.empty() ? &none : &own.spawns;
        }
    }
    if (category == SpawnCategory::Monster && in.level->isLoaded(x, z)) {
        // (the ocean monument has no box here yet, so it is still the floor under the point: the first block that holds something up, a few down)
        for (int down = 0; down < 6 && y - down > kMinY; ++down) {
            const std::string_view below = blockRegistry().type(in.level->block(x, y - down - 1, z)).name;
            if (in.dimension == 0 && below.find("prismarine") != std::string_view::npos) return &monumentMonsters();
            if (below != "air" && below != "water") break;
        }
    }
    std::string biome;
    if (!in.biomeAt(x, y, z, biome)) return &fallback(in.dimension, category);
    return in.spawns->list(biome, category);
}

// PhantomSpawner.tick: once every 1200 to 2400 ticks, with the sky dark enough (in the overworld), a player above sea level who can see the sky and
// has not slept for three days (a roll against the time since rest, the statistic TIME_SINCE_REST) gets one to difficulty + 1 phantoms 20 to 34
// blocks over their head. The chance is the regional difficulty of the player's block (the time the chunk has been lived in counts).
void Mobs::phantomSpawning(const MobTick& in) {
    if (!in.spawnPhantoms || !in.spawnMonsters || in.difficulty == 0 || in.level == nullptr) return;
    if (--phantomNextTick_ > 0) return;
    phantomNextTick_ += (60 + randomInt(60)) * 20;
    const bool skyLight = in.dimension == 0;  // (the Nether and the End have no sky light: no sky test)
    if (skyLight && std::lround(in.darkSteps) < 5) return;  // (ServerLevel.getSkyDarken below 5: the day is too bright)
    if (!in.playerAlive || in.playerSpectating) return;
    const int px = fl(in.player[0]), py = fl(in.player[1]), pz = fl(in.player[2]);  // the block the player stands in
    if (skyLight) {
        if (py < 63) return;  // (the sea level, which is 63 here)
        int sky = 0, block = 0;
        if (host_.light) host_.light(px, py, pz, sky, block);
        if (sky < 15) return;  // (ServerLevel.canSeeSky, taken as full sky light)
    }
    // DifficultyInstance.isHarderThan(nextFloat * 3), the player's block's own difficulty
    if (!(difficultyAt(in.player[0], in.player[2]).effectiveDifficulty() > random() * 3.0f)) return;
    // ServerStatsCounter TIME_SINCE_REST: a roll of nextInt(ticks) must reach 72000, so the longer the player has gone without sleep, the likelier.
    const int sinceRest = std::clamp(in.playerTimeSinceRest, 1, 2147483647);
    if (randomInt(sinceRest) < 72000) return;
    // The spot: 20 to 34 blocks up, and up to ten blocks out to either side (the game draws the height, then east, then south).
    const int gy = py + 20 + randomInt(15);
    const int gx = px + randomInt(21) - 10;
    const int gz = pz + randomInt(21) - 10;
    if (!airAround(*in.level, gx, gy, gz, 0, 1)) return;  // (NaturalSpawner.isValidEmptySpawnBlock: air the phantom can fill)
    const int count = 1 + randomInt(in.difficulty + 1);  // (1 + nextInt(difficulty id + 1))
    for (int i = 0; i < count; ++i) spawn("phantom", gx, gy, gz);
}

// WanderingTraderSpawner.tick: every 1200 ticks the spawn delay (24000 at first) counts down; when it runs out the chance of a trader (25 per cent at
// first, up 25 each time none comes, to 75, and back to 25 once one does) is rolled. A trader comes to a spot within 48 blocks of the player, with two
// llamas within four of it. The spot is drawn round the nearest bell within 48 blocks (the meeting point) or else the player, and the trader walks
// towards that place (its wander target, see Mobs::passive). The trader has no home radius, so MoveTowardsRestrictionGoal never runs for it.
void Mobs::wanderingTraderSpawning(const MobTick& in) {
    if (!in.spawnWanderingTraders || in.level == nullptr) return;
    const Level& level = *in.level;
    // WanderingTraderSpawner.findSpawnPositionNear: ten tries at a random spot within `radius` of the point, on the ground found there.
    const auto findSpot = [&](int cx, int cz, int radius, int& x, int& y, int& z) {
        for (int tries = 0; tries < 10; ++tries) {
            const int tx = cx + randomInt(2 * radius) - radius;
            const int tz = cz + randomInt(2 * radius) - radius;
            int ty = (host_.surfaceY ? host_.surfaceY(tx, tz) : 80) + 1;
            if (!findFloor(level, tx, ty, tz, 2)) continue;
            x = tx;
            y = ty;
            z = tz;
            return true;
        }
        return false;
    };
    // WanderingTraderSpawner.hasEnoughSpace: a cell two wide and three high, none of it solid.
    const auto roomFor = [&](int x, int y, int z) {
        for (int dx = 0; dx <= 1; ++dx) {
            for (int dy = 0; dy <= 2; ++dy) {
                for (int dz = 0; dz <= 1; ++dz) {
                    if (mobBlocks(level.block(x + dx, y + dy, z + dz))) return false;
                }
            }
        }
        return true;
    };
    if (--traderTickDelay_ > 0) return;
    traderTickDelay_ = 1200;
    traderSpawnDelay_ -= 1200;
    if (traderSpawnDelay_ > 0) return;
    traderSpawnDelay_ = 24000;
    const int chance = traderSpawnChance_;
    traderSpawnChance_ = std::clamp(chance + 25, 25, 75);
    if (randomInt(100) > chance) return;
    // WanderingTraderSpawner.spawn: one time in ten it gives up; otherwise the trader comes where the search finds room.
    bool came = false;
    if (randomInt(10) == 0) {
        // PoiManager.find(MEETING, ANY) within 48 blocks: a bell is the meeting point (PoiTypes.MEETING is the bell's block). Falcon takes the nearest
        // one; the game takes the first of those in range, in its own order. Without one the player stands in for it (referencePos = playerPos).
        int bx = fl(in.player[0]), by = fl(in.player[1]), bz = fl(in.player[2]);
        {
            const BlockRegistry& registry = blockRegistry();
            const int px = fl(in.player[0]), py = fl(in.player[1]), pz = fl(in.player[2]);
            int best = 48 * 48 + 1;
            for (int dx = -48; dx <= 48; ++dx) {
                for (int dz = -48; dz <= 48; ++dz) {
                    const int x = px + dx, z = pz + dz;
                    if (!level.isLoaded(x, z)) continue;
                    for (int dy = -48; dy <= 48; ++dy) {
                        const int distance = dx * dx + dy * dy + dz * dz;
                        if (distance > 48 * 48 || distance >= best) continue;
                        if (registry.type(level.block(x, py + dy, z)).name != "bell") continue;
                        best = distance;
                        bx = x;
                        by = py + dy;
                        bz = z;
                    }
                }
            }
        }
        int gx = 0, gy = 0, gz = 0;
        if (findSpot(bx, bz, 48, gx, gy, gz) && roomFor(gx, gy, gz)) {
            // (a biome of #minecraft:without_wandering_trader_spawns keeps the trader out: the spawn gives up, and the chance is not reset)
            const bool keptOut = in.biomeInTag && in.biomeInTag(gx, gy, gz, "minecraft:without_wandering_trader_spawns");
            Mob* trader = keptOut ? nullptr : spawn("wandering_trader", gx + 0.5, gy, gz + 0.5);
            if (trader != nullptr) {
                trader->wanderTarget = std::array<int, 3>{bx, by, bz};  // (WanderingTraderSpawner.spawn: setWanderTarget(referencePos), the bell or the player)
                const int traderId = trader->id;  // (the llamas' spawns may move the list: the trader's id is kept, not its place)
                for (int i = 0; i < 2; ++i) {  // (tryToSpawnLlamaFor, twice, within four blocks of the trader)
                    int lx = 0, ly = 0, lz = 0;
                    if (!findSpot(gx, gz, 4, lx, ly, lz)) continue;
                    if (Mob* llama = spawn("trader_llama", lx + 0.5, ly, lz + 0.5)) {
                        llama->leashed = true;  // (llama.setLeashedTo(trader, true))
                        llama->leashHolder = traderId;
                    }
                }
                came = true;
            }
        }
    }
    if (came) traderSpawnChance_ = 25;
}

// PatrolSpawner.tick: every 12000 to 13199 ticks, in the day (the sky not dark), one try in five for a player who is not in a village: a pack of
// pillagers 24 to 47 blocks away, one to ceil(regional difficulty) + 1 of them, each a few blocks from the last. No patrol is made in a village
// (isCloseToVillage, as Falcon sees one: a villager within two sections of the player). Not ported: the patrol itself (the leader's walk to its targets and the followers that keep with it: these pillagers hunt as any pillager does).
void Mobs::patrolSpawning(const MobTick& in) {
    if (!in.spawnPatrols || in.difficulty == 0 || in.level == nullptr || in.dimension != 0) return;
    if (--patrolNextTick_ > 0) return;
    patrolNextTick_ += 12000 + randomInt(1200);
    if (std::lround(in.darkSteps) >= 4) return;  // (ServerLevel.isBrightOutside: the sky is not dark)
    if (randomInt(5) != 0) return;
    if (!in.playerAlive || in.playerSpectating) return;
    // ServerLevel.isCloseToVillage(player, 2), checked before the spot is drawn as the game does. Falcon has no point-of-interest map, so a villager
    // (who sleeps and works in a village) stands for a village section: one within two sections of the player's section, in any of the three axes.
    {
        const int pcx = chunkOf(fl(in.player[0])), pcy = fl(in.player[1]) >> 4, pcz = chunkOf(fl(in.player[2]));
        for (const Mob& m : mobs_) {
            if (m.dead() || std::string_view(m.species->id) != "villager") continue;
            if (std::abs(chunkOf(fl(m.x)) - pcx) <= 2 && std::abs((fl(m.y) >> 4) - pcy) <= 2 && std::abs(chunkOf(fl(m.z)) - pcz) <= 2) return;
        }
    }
    const Level& level = *in.level;
    // The spot: 24 to 47 blocks off on each axis, either way (the game draws the distance, then the sign, for x and then for z).
    int dx = 24 + randomInt(24);
    if (randomInt(2) != 0) dx = -dx;
    int dz = 24 + randomInt(24);
    if (randomInt(2) != 0) dz = -dz;
    int x = fl(in.player[0]) + dx, z = fl(in.player[2]) + dz;
    if (!level.isLoaded(x - 10, z - 10) || !level.isLoaded(x + 10, z + 10)) return;
    // PatrollingMonster.checkPatrollingMonsterSpawnRules: block light up to 8, and something solid to stand on; the pillager needs two cells of air.
    Mob* last = nullptr;
    const auto member = [&](int mx, int my, int mz) {
        if (!airAround(level, mx, my, mz, 0, 2)) return false;
        int sky = 0, block = 0;
        if (host_.light) host_.light(mx, my, mz, sky, block);
        if (block > 8) return false;
        if (!mobBlocks(level.block(mx, my - 1, mz))) return false;
        Mob* placed = spawn("pillager", mx, my, mz);
        if (placed != nullptr) last = placed;
        return placed != nullptr;
    };
    // (the game's count: ceil of the regional effective difficulty of the spot, plus one: PatrolSpawner.tick)
    const int groupSize = static_cast<int>(std::ceil(difficultyAt(x, z).effectiveDifficulty())) + 1;
    for (int i = 0; i < groupSize; ++i) {
        const int y = (host_.surfaceY ? host_.surfaceY(x, z) : 80) + 1;  // (the motion-blocking height: the air above the top block)
        if (i == 0) {
            if (!member(x, y, z)) break;  // (the leader; without one there is no patrol)
            makeCaptain(*last);
        } else {
            (void)member(x, y, z);
        }
        x += randomInt(5);
        x -= randomInt(5);
        z += randomInt(5);
        z -= randomInt(5);
    }
}

// VillageSiege.tick: at midnight (the roll_village_siege marker, tick 18000) one night in ten is a siege. While it is dark and monsters may spawn, a siege
// that is on is set up once a player stands in a village (ServerLevel.isVillage, taken as a villager within a section) and in a biome that does not keep
// sieges out (#minecraft:without_zombie_sieges). Then twenty zombies come two ticks apart, each on a spot drawn round the ring 32 blocks from the player.
// A day ends it. Not saved with the world, as the game does not save it.
void Mobs::villageSiegeSpawning(const MobTick& in) {
    const bool dark = std::lround(in.darkSteps) >= 4;  // (!ServerLevel.isBrightOutside)
    if (!dark || !in.spawnMonsters || in.dimension != 0 || in.level == nullptr) {
        siegeOn_ = false;
        siegeSetUp_ = false;
        return;
    }
    const long long time = ((in.dayTime % 24000) + 24000) % 24000;
    if (time == 18000) siegeOn_ = randomInt(10) == 0;  // (the roll_village_siege marker: nextInt(10) == 0)
    if (!siegeOn_) return;
    if (!siegeSetUp_) {
        if (!setUpSiege(in)) return;
        siegeSetUp_ = true;
    }
    if (siegeNextSpawn_ > 0) {
        --siegeNextSpawn_;
        return;
    }
    siegeNextSpawn_ = 2;
    if (siegeZombies_ > 0) {
        // (VillageSiege.trySpawn: a spot is drawn again each time; none found and the zombie is not made, but it still counts)
        std::array<int, 3> at{};
        if (siegeSpot(in, siegeAt_[0], siegeAt_[1], siegeAt_[2], at)) spawn("zombie", at[0] + 0.5, at[1], at[2] + 0.5);
        --siegeZombies_;
    } else {
        siegeOn_ = false;
    }
}

// VillageSiege.tryToSetupSiege: the first player who is not a spectator and stands in a village, in a biome that lets a siege come, gets ten tries at a
// ring point 32 blocks off. Returns true once the player was looked at, even when no spot was found: then the night has no zombies, as in the game.
bool Mobs::setUpSiege(const MobTick& in) {
    if (!in.playerAlive || in.playerSpectating) return false;
    const int px = fl(in.player[0]), py = fl(in.player[1]), pz = fl(in.player[2]);
    if (!villagerNear(px, py, pz, 1)) return false;  // (ServerLevel.isVillage)
    if (in.biomeInTag && in.biomeInTag(px, py, pz, "minecraft:without_zombie_sieges")) return false;
    constexpr float kTau = 6.2831855f;
    for (int i = 0; i < 10; ++i) {
        const float angle = random() * kTau;
        const int sx = px + fl(std::cos(angle) * 32.0f), sz = pz + fl(std::sin(angle) * 32.0f);
        std::array<int, 3> at{};
        if (siegeSpot(in, sx, py, sz, at)) {
            siegeAt_ = {sx, py, sz};
            siegeNextSpawn_ = 0;
            siegeZombies_ = 20;
            return true;
        }
    }
    siegeNextSpawn_ = 0;
    siegeZombies_ = 0;
    return true;
}

// VillageSiege.findRandomSpawnPos: ten tries at a column within eight blocks of the ring point, on the ground of its top (the world surface), where the
// spot is in a village and a zombie may stand: Monster.checkMonsterSpawnRules, which is isDarkEnoughToSpawn and the ground and air of checkMobSpawnRules.
bool Mobs::siegeSpot(const MobTick& in, int cx, int /*cy*/, int cz, std::array<int, 3>& out) {
    if (in.level == nullptr) return false;
    const Level& level = *in.level;
    for (int i = 0; i < 10; ++i) {
        const int x = cx + randomInt(16) - 8;
        const int z = cz + randomInt(16) - 8;
        const int y = (host_.surfaceY ? host_.surfaceY(x, z) : 80) + 1;  // (the world surface: the air above the top block)
        if (!level.isLoaded(x, z) || !villagerNear(x, y, z, 1)) continue;
        if (!airAround(level, x, y, z, 0, 2) || !mobBlocks(level.block(x, y - 1, z))) continue;
        int sky = 0, block = 0;
        if (host_.light) host_.light(x, y, z, sky, block);
        // Monster.isDarkEnoughToSpawn: the sky under what the night leaves must not beat nextInt(32); the overworld's block light limit is 0; and the
        // brightness of the spot must be at most the overworld's monster light test, a uniform 0 to 7.
        const int effective = std::max(0, sky - static_cast<int>(std::lround(in.darkSteps)));
        if (effective > randomInt(32)) continue;
        if (block > 0) continue;
        if (effective > randomInt(8)) continue;
        out = {x, y, z};
        return true;
    }
    return false;
}

bool Mobs::villagerNear(int x, int y, int z, int sections) const {
    const int cx = chunkOf(x), cy = y >> 4, cz = chunkOf(z);
    for (const Mob& m : mobs_) {
        if (m.dead() || std::string_view(m.species->id) != "villager") continue;
        if (std::abs(chunkOf(fl(m.x)) - cx) <= sections && std::abs((fl(m.y) >> 4) - cy) <= sections && std::abs(chunkOf(fl(m.z)) - cz) <= sections) return true;
    }
    return false;
}

void Mobs::makeCaptain(Mob& m) {
    m.captain = true;
    const auto banner = itemRegistry().find("white_banner");
    if (!banner) return;
    // Raid.getOminousBannerInstance
    constexpr const char* kLayers[][2] = {{"rhombus", "cyan"},         {"stripe_bottom", "light_gray"}, {"stripe_center", "gray"},   {"border", "light_gray"},
                                          {"stripe_middle", "black"},  {"half_horizontal", "light_gray"}, {"circle", "light_gray"}, {"border", "black"}};
    std::string layers;
    for (const auto& layer : kLayers) {
        layers += std::string(layers.empty() ? "" : ",") + "{pattern:\"minecraft:" + layer[0] + "\",color:\"" + layer[1] + "\"}";
    }
    ItemStack stack(*banner, 1);
    stack.components = "{minecraft:banner_patterns:[" + layers + "],minecraft:item_name:{translate:\"block.minecraft.ominous_banner\"},minecraft:rarity:\"uncommon\"}";
    const auto head = static_cast<std::size_t>(mobSlotFor(ItemStack(*itemRegistry().find("iron_helmet"), 1)));
    m.equipment[head] = std::move(stack);
    m.equipmentDropChance[head] = 2.0f;
}

namespace {

// CatSpawner.tick, the village branch: every 1200 ticks one try at a spot 8 to 31 blocks off the player on each axis, at the player's height. The spot must
// take a cat (SpawnPlacements.isSpawnPositionOk: ON_GROUND with Animal.checkAnimalSpawnRules, grass under it and light above 8), be close to a village
// (ServerLevel.isCloseToVillage(spot, 2)), and have more than four homes within 48 blocks (PoiManager.getCountInRange(HOME, IS_OCCUPIED) > 4). Falcon has
// no point-of-interest map, so each villager stands for one occupied home (a villager owns one bed). Then a cat comes if fewer than five cats are within
// 48 blocks across and 8 up and down (CatSpawner.spawnInVillage, not persistent). Away from a village, a spot inside a swamp hut's pieces takes a
// persistent cat (spawnInHut, see the end of the search). Not ported: the cadence's own count (the ticks since the world began stand in for it: gameTime % 1200).
void catSpawning(Mobs& mobs, const MobTick& in) {
    if (!in.spawnMobs || in.level == nullptr || in.gameTime % 1200 != 0 || !in.playerAlive || in.playerSpectating) return;
    // (a generator of its own, seeded from the tick, so the mobs' own dice are not drawn on)
    std::mt19937 dice(static_cast<std::uint32_t>(in.gameTime) * 2654435761u + 0x5bd1e995u);
    const auto draw = [&](std::uint32_t bound) { return static_cast<int>(dice() % bound); };
    const Level& level = *in.level;
    // (BlockPos offset of the player's block: (8 + nextInt(24)) times minus one or one, for x and then z)
    const int x = fl(in.player[0]) + (8 + draw(24)) * (draw(2) != 0 ? -1 : 1);
    const int z = fl(in.player[2]) + (8 + draw(24)) * (draw(2) != 0 ? -1 : 1);
    const int y = fl(in.player[1]);
    if (!level.isLoaded(x - 10, z - 10) || !level.isLoaded(x + 10, z + 10)) return;  // (level.hasChunksAt with a ten-block margin)
    // SpawnPlacements.isSpawnPositionOk(CAT): the cat's ground, and the light (Animal.isBrightEnoughToSpawn, as the animals here take it)
    if (!airAround(level, x, y, z, 0, 2)) return;
    if (!spawnableOn("cat", blockRegistry().type(level.block(x, y - 1, z)).name, "")) return;
    int sky = 0, block = 0;
    if (mobs.host().light) mobs.host().light(x, y, z, sky, block);
    if (std::max(sky, block) < 9) return;
    // ServerLevel.isCloseToVillage(spot, 2): a villager within two sections, as the patrol spawner takes it.
    const int cx = chunkOf(x), cy = y >> 4, cz = chunkOf(z);
    bool close = false;
    int homes = 0;
    for (const Mob& m : mobs.mobs()) {
        if (m.dead() || std::string_view(m.species->id) != "villager") continue;
        if (std::abs(chunkOf(fl(m.x)) - cx) <= 2 && std::abs((fl(m.y) >> 4) - cy) <= 2 && std::abs(chunkOf(fl(m.z)) - cz) <= 2) close = true;
        const double dx = m.x - (x + 0.5), dy = m.y - y, dz = m.z - (z + 0.5);
        if (dx * dx + dy * dy + dz * dz <= 48.0 * 48.0) ++homes;
    }
    if (!close) {
        // CatSpawner.spawnInHut: away from a village, a spot inside a swamp hut's pieces gets a persistent cat, unless a cat is within sixteen blocks
        // across and eight up and down (the box inflated from the spot).
        std::array<int, 8> hut{};
        if (!in.swampHut || !in.swampHut(x, z, hut) || x < hut[2] || x > hut[4] || z < hut[3] || z > hut[5]) return;
        for (const Mob& m : mobs.mobs()) {
            if (m.dead() || std::string_view(m.species->id) != "cat") continue;
            if (m.x >= x - 16.0 && m.x <= x + 17.0 && m.y >= y - 8.0 && m.y <= y + 9.0 && m.z >= z - 16.0 && m.z <= z + 17.0) return;
        }
        mobs.spawn("cat", x + 0.5, y, z + 0.5, true);  // (CatSpawner.spawnCat: setPersistenceRequired)
        return;
    }
    if (homes <= 4) return;
    // (CatSpawner.spawnInVillage: the cats within the box, inflated 48 across and 8 up and down, must number fewer than five)
    int cats = 0;
    for (const Mob& m : mobs.mobs()) {
        if (m.dead() || std::string_view(m.species->id) != "cat") continue;
        if (m.x >= x - 48.0 && m.x <= x + 49.0 && m.y >= y - 8.0 && m.y <= y + 9.0 && m.z >= z - 48.0 && m.z <= z + 49.0) ++cats;
    }
    if (cats >= 5) return;
    mobs.spawn("cat", x + 0.5, y, z + 0.5, false);  // (CatSpawner.spawnCat, not made persistent in a village)
}

}  // namespace

// Player.removeEntitiesOnShoulder and Player.respawnEntityOnShoulder: once the parrots have sat for more than twenty ticks, they are put down beside the
// player at the height of its head (y + 0.7) and are tame again (tamed.setOwner(player)). Nothing happens before that.
void Mobs::hurtShoulders(std::int64_t gameTime, double x, double y, double z) {
    if (shoulders_[0].variant < 0 && shoulders_[1].variant < 0) return;
    if (shoulderSince_ + 20 >= gameTime) return;
    for (ShoulderSlot& slot : shoulders_) {
        if (slot.variant < 0) continue;
        if (Mob* parrot = spawn("parrot", x, y + 0.7, z)) {
            parrot->tamed = true;
            parrot->variant = slot.variant;
        }
        slot.variant = -1;
    }
}

// Player.handleShoulderEntities: each parrot on a shoulder speaks one tick in two hundred (playShoulderEntityAmbientSound). Parrot.imitateNearbyMobs
// first: half the time, when a mob is within twenty blocks of the player, the parrot copies that mob's sound at 0.7. Otherwise Parrot.getAmbient: one
// time in a thousand (not on peaceful) a copy of some creature, else the parrot's own ambient. Then the dismount: a fall past half a block, water, flight,
// sleep or powder snow puts both down (removeEntitiesOnShoulder).
void Mobs::shoulderTick(const MobTick& in) {
    for (const ShoulderSlot& slot : shoulders_) {
        if (slot.variant < 0 || randomInt(200) != 0) continue;
        bool imitated = false;
        if (randomInt(2) == 0) {
            const double half = in.playerWidth / 2.0;
            const Aabb reach{in.player[0] - half - 20.0, in.player[1] - 20.0, in.player[2] - half - 20.0, in.player[0] + half + 20.0,
                             in.player[1] + in.playerHeight + 20.0, in.player[2] + half + 20.0};
            std::vector<const Mob*> around;
            for (const Mob& other : mobs_) {
                if (other.dead() || std::string_view(other.species->id) == "parrot" || !other.box().intersects(reach)) continue;
                around.push_back(&other);
            }
            if (!around.empty()) {
                const Mob* mob = around[static_cast<std::size_t>(randomInt(static_cast<int>(around.size())))];
                const float pitch = (random() - random()) * 0.2f + 1.0f;  // (Parrot.getPitch)
                if (host_.sound) host_.sound(parrotMimicOf(mob->species->id), in.player[0], in.player[1], in.player[2], 0.7f, pitch, false);
                imitated = true;
            }
        }
        if (!imitated) {
            std::string ambient = "entity.parrot.ambient";
            if (in.difficulty != 0 && randomInt(1000) == 0) ambient = parrotMimicSound(randomInt(parrotMimicCount()));  // (Parrot.getAmbient's copy)
            const float pitch = (random() - random()) * 0.2f + 1.0f;
            if (host_.sound && !ambient.empty()) host_.sound(ambient, in.player[0], in.player[1], in.player[2], 1.0f, pitch, false);
        }
    }
    if (in.playerLeavesShoulders) hurtShoulders(in.gameTime, in.player[0], in.player[1], in.player[2]);
}

// Player.setEntityOnShoulder: the left shoulder when it is free, else the right; with both taken the parrot stays where it is. The parrot keeps the
// variant it had (the game saves its whole entity) and leaves the world (ShoulderRidingEntity.setEntityOnShoulder discards it).
bool Mobs::landOnShoulder(Mob& m, const MobTick& in) {
    int slot = -1;
    if (shoulders_[0].variant < 0) slot = 0;
    else if (shoulders_[1].variant < 0) slot = 1;
    if (slot < 0) return false;
    shoulders_[static_cast<std::size_t>(slot)].variant = m.variant;
    shoulderSince_ = in.gameTime;
    m.onShoulder = true;
    return true;
}

double Mobs::spawnPotential(const MobTick& in, int x, int y, int z) {
    if (!spawnChargesReady_) {
        spawnChargesReady_ = true;
        spawnCharges_.clear();
        for (const Mob& m : mobs_) {
            std::string biome;
            if (m.dead() || m.persistent || !in.biomeAt || !in.biomeAt(fl(m.x), fl(m.y), fl(m.z), biome)) continue;
            if (const SpawnCost* cost = in.spawns->cost(biome, m.species->id)) spawnCharges_.push_back({{fl(m.x), fl(m.y), fl(m.z)}, cost->charge});
        }
    }
    double sum = 0.0;
    for (const auto& [at, charge] : spawnCharges_) {
        const double distance = std::hypot(static_cast<double>(at[0] - x), static_cast<double>(at[1] - y), static_cast<double>(at[2] - z));
        if (distance == 0.0) return std::numeric_limits<double>::infinity();
        sum += charge / distance;
    }
    return sum;
}

void Mobs::naturalSpawning(const MobTick& in) {
    spawnChargesReady_ = false;
    phantomSpawning(in);
    wanderingTraderSpawning(in);
    patrolSpawning(in);
    catSpawning(*this, in);
    villageSiegeSpawning(in);
    if (!in.spawnMobs) return;
    const Level& level = *in.level;
    const int spawnable = spawnableChunks(in);
    if (spawnable <= 0) return;
    std::array<int, kSpawnCategories> alive{};
    for (const Mob& m : mobs_) {
        if (m.dead() || m.persistent) continue;
        ++alive[static_cast<std::size_t>(spawnCategoryOf(m.species->id))];
    }
    const BlockRegistry& registry = blockRegistry();
    // A place for a pack: a random chunk of the 17x17 round the player, a point in it (the game's ten-block spread), and a random height in the column, kept between 24 and
    // 128 blocks of the player (NaturalSpawner.isRightDistanceToPlayerAndSpawnPoint and isValidSpawnPostitionForType). A water category wants water there.
    const auto pickPos = [&](SpawnCategory category, int& x, int& y, int& z) {
        const bool water = category == SpawnCategory::Water || category == SpawnCategory::WaterAmbient || category == SpawnCategory::UndergroundWater ||
                           category == SpawnCategory::Axolotls;
        const int pcx = chunkOf(fl(in.player[0])), pcz = chunkOf(fl(in.player[2]));
        for (int tries = 0; tries < 4; ++tries) {
            const int cx = pcx + randomInt(2 * kSpawnChunkRadius + 1) - kSpawnChunkRadius;
            const int cz = pcz + randomInt(2 * kSpawnChunkRadius + 1) - kSpawnChunkRadius;
            // (not the frustum: the game spawns behind a player's back as readily as in front; isChunkRendered is the renderer's loaded radius)
            if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) continue;
            if (!level.isLoaded(cx * 16, cz * 16)) continue;
            x = cx * 16 + randomInt(16);
            z = cz * 16 + randomInt(16);
            if (in.dimension == 1) {
                y = 1 + randomInt(120);
            } else if (in.dimension == 2) {
                y = 40 + randomInt(60);
            } else {
                const int top = host_.surfaceY ? host_.surfaceY(x, z) : 80;
                y = kMinY + 1 + randomInt(std::max(2, top + 2 - kMinY));  // (anywhere under the surface: a cave is as good as a field)
            }
            if (water && !registry.state(level.block(x, y, z)).has(kStateWater)) continue;
            const double dx = x + 0.5 - in.player[0], dy = static_cast<double>(y) - in.player[1], dz = z + 0.5 - in.player[2];
            const double distSq = dx * dx + dy * dy + dz * dz;
            const double farLimit = despawnDistanceOf(category);  // (isValidSpawnPostitionForType: a mob that cannot spawn far from a player stays inside its category's despawn distance)
            if (distSq <= kNearPlayer * kNearPlayer || distSq > farLimit * farLimit) continue;
            return true;
        }
        return false;
    };
    const auto attempt = [&](SpawnCategory category) {
        if (alive[static_cast<std::size_t>(category)] >= kCategoryCap[static_cast<std::size_t>(category)] * spawnable / kCapAreaChunks) return false;
        int x = 0, y = 0, z = 0;
        if (!pickPos(category, x, y, z)) return false;
        const std::vector<SpawnChoice>* list = spawnList(in, category, x, y, z);
        if (list == nullptr || list->empty()) return false;
        const SpawnChoice& choice = pickChoice(*list, random());
        const int count = choice.minGroup + randomInt(choice.maxGroup - choice.minGroup + 1);
        return spawnGroup(choice.id, count, x, y, z, in, category) > 0;
    };
    // Monsters: while the cap (scaled by the spawnable chunks) has room, a few packs are tried every other tick; the first that finds a place stops the go.
    if (in.spawnMonsters && in.difficulty > 0 && in.playerTargetable && tickCount_ % 2 == 0) {
        for (int tries = 0; tries < 3; ++tries) {
            if (attempt(SpawnCategory::Monster)) break;
        }
    }
    // Bats and the water's creatures, one category every few ticks.
    if (tickCount_ % 8 == 1 && in.spawns != nullptr) {  // (only the biomes' data says where these live)
        constexpr SpawnCategory kOthers[5] = {SpawnCategory::Ambient, SpawnCategory::Axolotls, SpawnCategory::UndergroundWater, SpawnCategory::Water, SpawnCategory::WaterAmbient};
        (void)attempt(kOthers[(tickCount_ / 8) % 5]);
    }
    // Animals: the game's second pass, one tick in four hundred, for the occasional herd while the animal cap has room (NaturalSpawner.spawnFriendlies).
    if (randomInt(400) == 0) (void)attempt(SpawnCategory::Creature);
}

// One mob of a structure's template. The game runs finalizeSpawn over it (EntitySpawnReason.STRUCTURE), which rolls its looks again, so only what
// that leaves alone is taken from the file: its place, age, persistence, a nitwit's job, a piglin's weapon and a cushion's dye.
void Mobs::makeStructureMob(const PendingMob& pending) {
    Mob* mob = spawn(pending.id, pending.x, pending.y, pending.z, pending.persistent);
    if (mob == nullptr) {
        if (host_.structureEntity) host_.structureEntity(pending);
        return;
    }
    if (pending.saved) {
        applySavedEntity(*mob, *pending.saved);
        return;
    }
    if (mob->trader && pending.profession == "nitwit") mob->trader->profession = pending.profession;
    if (!pending.mainHand.empty()) {
        if (const auto item = itemRegistry().find(pending.mainHand)) mob->equipment[kMobHand] = ItemStack(*item, 1);
    }
    if (pending.id == "cushion") {
        for (std::size_t dye = 0; dye < kAnimalDyes.size(); ++dye) {
            if (kAnimalDyes[dye].name == pending.color) mob->variant = static_cast<int>(dye);
        }
    }
    // (Piglin.finalizeSpawn rolls no baby for a structure's piglin)
    if (pending.age < 0 || pending.id == "piglin") setAge(mob->id, pending.age);
}

// The animals a chunk starts with (NaturalSpawner.spawnMobsForChunkGeneration): a chunk the player comes near for the first time has one chance in ten of a herd on its ground.
void Mobs::populateChunks(const MobTick& in) {
    if (tickCount_ % 10 != 0) return;
    const Level& level = *in.level;
    const int pcx = chunkOf(fl(in.player[0])), pcz = chunkOf(fl(in.player[2]));
    const int r = in.renderDistance > 0 ? std::min(in.renderDistance, 6) : 6;
    for (int cx = pcx - r; cx <= pcx + r; ++cx) {
        for (int cz = pcz - r; cz <= pcz + r; ++cz) {
            if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) continue;
            if (in.isChunkVisible && !in.isChunkVisible(cx, cz)) continue;
            if (populated_.count({cx, cz}) != 0) continue;
            // (every neighbour has to be there too, so the herd's ground and the light are final)
            bool ready = true;
            for (int ox = -1; ox <= 1 && ready; ++ox) {
                for (int oz = -1; oz <= 1 && ready; ++oz) ready = level.chunk({cx + ox, cz + oz}) != nullptr && level.chunk({cx + ox, cz + oz})->light != nullptr;
            }
            if (!ready) continue;
            populated_.emplace(cx, cz);
            // The structures' own mobs come with the chunk whether or not mobs spawn (StructureTemplate.placeEntities).
            const auto chunk = level.chunk({cx, cz});
            for (const PendingMob& pending : chunk->pendingMobs) makeStructureMob(pending);
            if (!in.spawnMobs || chunk->fromSave) continue;
            // SwampHutPiece.postProcess: a swamp hut's black cat (and its witch) is made when the chunk its cat's column lies in is generated, once per hut.
            // The cat stands on the hut's floor: the first air block with ground under it that has a roof over it within three blocks.
            // (huts stand only in swamps: the search runs only where a corner or the middle of the chunk is one, which keeps the first load quick)
            const auto swampAt = [&](int x, int z) {
                std::string name;
                return in.biomeAt && in.biomeAt(x, 64, z, name) && name.find("swamp") != std::string::npos;
            };
            if (in.swampHut && in.dimension == 0 && (swampAt(cx * 16 + 8, cz * 16 + 8) || swampAt(cx * 16, cz * 16) || swampAt(cx * 16 + 15, cz * 16) ||
                                                    swampAt(cx * 16, cz * 16 + 15) || swampAt(cx * 16 + 15, cz * 16 + 15))) {
                std::array<int, 8> hut{};
                if (in.swampHut(cx * 16 + 8, cz * 16 + 8, hut) && chunkOf(hut[6]) == cx && chunkOf(hut[7]) == cz &&
                    std::find(witchHutCats_.begin(), witchHutCats_.end(), std::array<int, 2>{hut[0], hut[1]}) == witchHutCats_.end()) {
                    witchHutCats_.push_back({hut[0], hut[1]});
                    const int top = host_.surfaceY ? host_.surfaceY(hut[6], hut[7]) : 80;
                    for (int y = top + 1; y > top - 12; --y) {
                        if (mobBlocks(level.block(hut[6], y, hut[7])) || !mobBlocks(level.block(hut[6], y - 1, hut[7]))) continue;
                        bool roofed = false;
                        for (int up = 1; up <= 3 && !roofed; ++up) roofed = mobBlocks(level.block(hut[6], y + up, hut[7]));
                        if (!roofed) continue;
                        if (Mob* cat = spawn("cat", hut[6] + 0.5, y, hut[7] + 0.5, true)) cat->variant = 11;  // (all_black: pick's 11th, the witch's hut's coat)
                        break;
                    }
                }
            }
            if (in.dimension != 0 || random() >= 0.1f) continue;
            const int x = cx * 16 + randomInt(16), z = cz * 16 + randomInt(16);
            const int top = host_.surfaceY ? host_.surfaceY(x, z) : 80;
            const std::vector<SpawnChoice>* list = spawnList(in, SpawnCategory::Creature, x, top + 1, z);
            if (list == nullptr || list->empty()) continue;
            const SpawnChoice& choice = pickChoice(*list, random());
            spawnGroup(choice.id, choice.minGroup + randomInt(choice.maxGroup - choice.minGroup + 1), x, top + 2, z, in, SpawnCategory::Creature);
        }
    }
}

}  // namespace falcon
