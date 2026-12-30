// How mobs come and go: the animals a chunk starts with, the monsters that appear where it is dark (NaturalSpawner, in a simpler form), and the ones that fade away.
#include "falcon/world/mob.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/spawn_tables.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

namespace falcon {
namespace {

int fl(double v) { return static_cast<int>(std::floor(v)); }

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

// What the two structures with spawns of their own (their structure's spawn_overrides) give, told by what they are built of.
const std::vector<SpawnChoice>& fortressMonsters() {
    static const std::vector<SpawnChoice> list = {{"blaze", 10, 2, 3}, {"zombified_piglin", 5, 4, 4}, {"wither_skeleton", 8, 5, 5}, {"skeleton", 2, 5, 5}, {"magma_cube", 3, 4, 4}};
    return list;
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
bool spawnableOn(std::string_view species, std::string_view block) {
    if (species == "mooshroom") return block == "mycelium";
    if (species == "polar_bear" && (block == "ice" || block == "snow_block")) return true;
    if (species == "turtle" || species == "camel") return block == "sand" || (species == "camel" && block == "red_sand");
    if (species == "frog") return block == "grass_block" || block == "mud" || block == "moss_block";
    if (species == "armadillo") return block == "grass_block" || block == "red_sand" || block == "coarse_dirt" || block.ends_with("terracotta");
    if (species == "goat") return block == "grass_block" || block == "stone" || block == "snow_block" || block == "gravel";
    if (species == "parrot") return block == "grass_block" || block.ends_with("_leaves") || block.ends_with("_log");
    if (species == "rabbit") return block == "grass_block" || block == "sand" || block == "snow_block";
    if (species == "wolf" || species == "fox") return block == "grass_block" || block == "snow_block" || block == "podzol" || block == "coarse_dirt";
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
            if (mobBlocks(b) || mobHazard(b) || registry.state(b).has(kStateLiquid)) return false;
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
                if (mobBlocks(b) || mobHazard(b) || blockRegistry().state(b).has(kStateLiquid)) return false;
            }
        }
    }
    return true;
}

}  // namespace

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
        } else if (flies) {
            if (!airAround(level, gx, gy, gz, 2, 4)) continue;
        } else if (!findFloor(level, gx, gy, gz, rows)) {
            continue;
        }
        const double dx = gx + 0.5 - in.player[0], dy = gy - in.player[1], dz = gz + 0.5 - in.player[2];
        if (dx * dx + dy * dy + dz * dz < 24.0 * 24.0) continue;  // (the game keeps 24 blocks clear round a player)
        int sky = 0, block = 0;
        if (host_.light) host_.light(gx, gy, gz, sky, block);
        std::string biome;
        if (in.biomeAt) (void)in.biomeAt(gx, gy, gz, biome);
        if (category == SpawnCategory::Monster) {
            if (in.dimension == 0) {  // Monster.isDarkEnoughToSpawnMonsters: no block light at all, and the sky's under what the night leaves
                const int effective = std::max(0, sky - static_cast<int>(std::lround(in.darkSteps)));
                if (id == "slime") {
                    // Slime.checkSlimeSpawnRules: the swamps' surface at night, or deep down in one chunk in ten.
                    const bool swamp = biome.ends_with("swamp") && gy > 50 && gy < 70 && block <= randomInt(8);
                    const bool deep = gy < 40 && ((chunkOf(gx) * 341873128LL ^ chunkOf(gz) * 132897987LL) % 10 == 0);
                    if (!swamp && !deep) continue;
                } else if (block > 0 || effective > randomInt(8)) {
                    continue;
                }
            } else if (in.dimension == 2 && block > 7) {
                continue;
            }
        } else if (category == SpawnCategory::Creature) {
            if (sky < 9 || (!flies && !spawnableOn(id, registry.type(level.block(gx, gy - 1, gz)).name))) continue;  // (Animal.isBrightEnoughToSpawn)
        } else if (category == SpawnCategory::Ambient) {
            if (gy >= 63 || block > 4) continue;  // (Bat.checkBatSpawnRules)
        } else if (category == SpawnCategory::UndergroundWater) {
            if (gy > 30 || sky > 0 || block > 0) continue;  // (GlowSquid.checkGlowSquidSpawnRules)
        } else if (category == SpawnCategory::Water || category == SpawnCategory::WaterAmbient) {
            if (gy < 50 || gy > 64) continue;  // (WaterAnimal.checkSurfaceWaterAnimalSpawnRules)
        }
        if (Mob* made = spawn(id, gx + 0.5, gy, gz + 0.5); made != nullptr) {
            ++placed;
            // Villager.finalizeSpawn: the biome a villager comes into gives it its clothes (VillagerType.byBiome); the same for a zombie villager.
            if (id == "villager" || id == "zombie_villager") made->variant = villagerTypeOfBiome(biome);
            // Zombie.finalizeSpawn and AbstractPiglin's: one in twenty is a baby, and stays one.
            if ((id == "zombie" || id == "husk" || id == "drowned" || id == "zombie_villager" || id == "zombified_piglin" || id == "piglin") && randomInt(20) == 0) {
                made->equipment = {};
                setAge(made->id, kAnimalBabyAge);
            }
            if (id == "polar_bear" && placed > 1) setAge(made->id, kAnimalBabyAge);  // (PolarBear.finalizeSpawn: the rest of a group are cubs)
            if (id == "frog") {  // (FrogVariants.selectVariant: by the biome's warmth)
                const bool warm = biome.ends_with("mangrove_swamp") || biome.ends_with("desert") || biome.find("jungle") != std::string::npos || biome.find("savanna") != std::string::npos;
                const bool cold = biome.find("snowy") != std::string::npos || biome.find("frozen") != std::string::npos;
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
        // (an animal stays, and so does a named, summoned or tamed one; bats and the water's creatures go like monsters do)
        if (m.persistent || m.tamed || m.carried != Block::Air || (m.species->kind != MobKind::Hostile && spawnCategoryOf(m.species->id) == SpawnCategory::Creature)) continue;
        const double dx = m.x - in.player[0], dy = m.y - in.player[1], dz = m.z - in.player[2];
        const double distSq = dx * dx + dy * dy + dz * dz;
        const double maxDist = in.renderDistance > 0 ? static_cast<double>(in.renderDistance) * 16.0 : kDespawnDistance;
        // Mob.checkDespawn: noActionTime counts the ticks a mob has spent with no player within 32 blocks. Past 600 of them, one tick in 800 sends it away — and at once
        // beyond 128 blocks (or beyond what Falcon has loaded and drawn).
        if (distSq < kNoDespawnDistance * kNoDespawnDistance) {
            m.idle = 0;
        } else {
            ++m.idle;
        }
        if (distSq > kDespawnDistance * kDespawnDistance || distSq > maxDist * maxDist || (m.idle > kNoDespawnAge && randomInt(kDespawnRoll) == 0)) {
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
    if (category == SpawnCategory::Monster && in.level->isLoaded(x, z)) {
        // (the floor under the point: the first block that holds something up, a few down)
        for (int down = 0; down < 6 && y - down > kMinY; ++down) {
            const std::string_view below = blockRegistry().type(in.level->block(x, y - down - 1, z)).name;
            if (in.dimension == 1 && below == "nether_bricks") return &fortressMonsters();
            if (in.dimension == 0 && below.find("prismarine") != std::string_view::npos) return &monumentMonsters();
            if (below != "air" && below != "water") break;
        }
    }
    std::string biome;
    if (!in.biomeAt(x, y, z, biome)) return &fallback(in.dimension, category);
    return in.spawns->list(biome, category);
}

void Mobs::naturalSpawning(const MobTick& in) {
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
            if (distSq <= kNearPlayer * kNearPlayer || distSq > kDespawnDistance * kDespawnDistance) continue;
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

// The animals a chunk starts with (NaturalSpawner.spawnMobsForChunkGeneration): a chunk the player comes near for the first time has one chance in ten of a herd on its ground.
void Mobs::populateChunks(const MobTick& in) {
    if (tickCount_ % 10 != 0 || !in.spawnMobs) return;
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
