#include "falcon/world/nether_decoration.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <numeric>

namespace falcon {
namespace {

constexpr int kNetherTop = 128;  // the Nether's blocks are y 0 to 127

std::uint64_t mix64(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

// A small deterministic generator for one chunk.
struct Rng {
    std::uint64_t state;
    std::uint64_t next() { return mix64(state += 0x9E3779B97F4A7C15ULL); }
    int below(int bound) { return bound <= 1 ? 0 : static_cast<int>(next() % static_cast<std::uint64_t>(bound)); }
    int between(int lo, int hiInclusive) { return lo + below(hiInclusive - lo + 1); }
    float unit() { return static_cast<float>(next() >> 40) * (1.0f / 16777216.0f); }
};

// The blocks y 0 to 127 of a chunk, to be edited freely and written back.
struct Canvas {
    Chunk& chunk;
    Block outside;           // what a cell outside the chunk reads as (a wall)
    std::vector<Block> data;  // (y * 16 + z) * 16 + x
    Canvas(Chunk& c, Block wall) : chunk(c), outside(wall), data(static_cast<std::size_t>(16 * 16 * kNetherTop), Block::Air) {
        std::vector<Block> section(kSectionVolume);
        for (int s = 0; s < kNetherTop / 16; ++s) {
            const SectionPtr& sec = chunk.sections[static_cast<std::size_t>(s + (0 - kMinY) / 16)];
            if (!sec) continue;
            sec->decode(section.data());
            for (int ly = 0; ly < 16; ++ly) {
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) data[index(x, s * 16 + ly, z)] = section[static_cast<std::size_t>((ly << 8) | (z << 4) | x)];
                }
            }
        }
    }
    static std::size_t index(int x, int y, int z) { return (static_cast<std::size_t>(y) * 16 + static_cast<std::size_t>(z)) * 16 + static_cast<std::size_t>(x); }
    [[nodiscard]] static bool inside(int x, int y, int z) { return x >= 0 && x < 16 && z >= 0 && z < 16 && y >= 0 && y < kNetherTop; }
    [[nodiscard]] Block get(int x, int y, int z) const { return inside(x, y, z) ? data[index(x, y, z)] : outside; }
    void set(int x, int y, int z, Block b) {
        if (inside(x, y, z)) data[index(x, y, z)] = b;
    }
    void write() {
        SectionBuilder builder;
        auto& raw = builder.raw();
        for (int s = 0; s < kNetherTop / 16; ++s) {
            for (int ly = 0; ly < 16; ++ly) {
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) raw[static_cast<std::size_t>((ly << 8) | (z << 4) | x)] = data[index(x, s * 16 + ly, z)];
                }
            }
            chunk.sections[static_cast<std::size_t>(s + (0 - kMinY) / 16)] = builder.build();
        }
    }
};

}  // namespace

std::array<EndSpike, 10> endSpikes(std::int64_t seed) {
    // EndSpikeFeature.getSpikesForLevel: RandomSource.createThreadLocalInstance(seed).nextLong() & 65535 is the cache key,
    // and SpikeCacheLoader.load builds the ten pillars from a LegacyRandomSource with that key: Util.toShuffledList of
    // 0..9 (a Fisher-Yates from the end), then ten centres on a circle of 42 blocks, taller and wider in turn.
    worldgen::LegacyRandomSource keySource(seed);
    const std::int64_t key = keySource.nextLong() & 65535;
    worldgen::LegacyRandomSource random(key);
    std::array<int, 10> order{};
    std::iota(order.begin(), order.end(), 0);
    for (int i = 10; i > 1; --i) {
        const int j = random.nextInt(i);
        std::swap(order[static_cast<std::size_t>(i - 1)], order[static_cast<std::size_t>(j)]);
    }
    std::array<EndSpike, 10> spikes{};
    for (int i = 0; i < 10; ++i) {
        const double angle = 2.0 * (-3.14159265358979323846 + 3.14159265358979323846 / 10.0 * i);
        EndSpike& s = spikes[static_cast<std::size_t>(i)];
        const int k = order[static_cast<std::size_t>(i)];
        s.centerX = static_cast<int>(std::floor(42.0 * std::cos(angle)));
        s.centerZ = static_cast<int>(std::floor(42.0 * std::sin(angle)));
        s.radius = 2 + k / 3;
        s.height = 76 + k * 3;
        s.guarded = k == 1 || k == 2;
    }
    return spikes;
}

NetherDecorator::NetherDecorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension,
                                 std::filesystem::path dataRoot)
    : generator_(generator), registry_(registry), seed_(seed), dimension_(dimension),
      structures_(dataRoot, generator, registry, seed, dimension == 2 ? 2 : 1) {  // (dataRoot is read again below: not moved)
    const auto find = [&](const char* name) {
        const auto b = registry.find(name);
        return b ? *b : Block::Air;
    };
    b_.air = Block::Air;
    b_.netherrack = find("netherrack");
    b_.glowstone = find("glowstone");
    b_.fire = find("fire");
    b_.soulFire = find("soul_fire");
    b_.brownMushroom = find("brown_mushroom");
    b_.redMushroom = find("red_mushroom");
    b_.crimsonRoots = find("crimson_roots");
    b_.warpedRoots = find("warped_roots");
    b_.crimsonFungus = find("crimson_fungus");
    b_.warpedFungus = find("warped_fungus");
    b_.sprouts = find("nether_sprouts");
    b_.crimsonStem = find("crimson_stem");
    b_.warpedStem = find("warped_stem");
    b_.wartBlock = find("nether_wart_block");
    b_.warpedWartBlock = find("warped_wart_block");
    b_.shroomlight = find("shroomlight");
    b_.weepingVines = find("weeping_vines");
    b_.twistingVines = find("twisting_vines");
    b_.basalt = find("basalt");
    b_.crimsonNylium = find("crimson_nylium");
    b_.warpedNylium = find("warped_nylium");
    b_.soulSand = find("soul_sand");
    b_.soulSoil = find("soul_soil");
    b_.lava = find("lava");
    b_.obsidian = find("obsidian");
    b_.bedrock = find("bedrock");
    b_.ironBars = find("iron_bars");
    b_.endStone = find("end_stone");
    b_.chorusPlant = find("chorus_plant");
    b_.chorusFlower = find("chorus_flower");
    spikes_ = endSpikes(seed);
    // The game's placed features for the dimensions whose terrain is the game's: the Nether's ores, and the End's pillars,
    // exit platform, gateways and chorus plants (world/features.hpp). A dimension without them keeps this file's own
    // decoration for everything else.
    {
        std::string error;
        features_ = Features::load(generator_, registry_, dataRoot, error);
        if (!features_) {
            log::line("the %s's placed features cannot be read (%s): its decoration is this file's own\n", dimension_ == 2 ? "End" : "Nether", error.c_str());
        }
    }
}

void NetherDecorator::decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const {
    if (dimension_ == 2) {
        // ---- the End: the game's placed features over the game's own island terrain ----
        // the_end lists end_spike and end_platform, end_highlands end_gateway_return and chorus_plant. The terrain under
        // them is the game's (the End's noise settings), so there is nothing left to build by hand here.
        if (features_) {
            features_->decorate(chunk, chunkX, chunkZ, extras);
            structures_.decorate(chunk, chunkX, chunkZ);  // (the end cities of this chunk)
            return;
        }
        // (no feature data: the pillars and a stand-in chorus, as this file drew them before)
        const int x0 = chunkX * 16, z0 = chunkZ * 16;
        bool any = false;
        for (const EndSpike& s : spikes_) {
            if (s.centerX + s.radius + 3 >= x0 && s.centerX - s.radius - 3 <= x0 + 15 && s.centerZ + s.radius + 3 >= z0 && s.centerZ - s.radius - 3 <= z0 + 15) any = true;
        }
        // ---- the End: chorus plants on the islands out beyond the middle one ----
        // (the game grows none near the middle: they start on the small islands, 256 blocks out and further)
        const auto chorus = [&]() {
            if (b_.chorusPlant == Block::Air) return;
            const int centreX = x0 + 8, centreZ = z0 + 8;
            if (centreX * centreX + centreZ * centreZ <= 256 * 256) return;
            const int topY = kMinY + kSectionCount * 16;
            std::map<int, std::vector<Block>> sections;  // section index -> its blocks, made when a column is read
            std::set<int> dirty;
            const auto section = [&](int y) -> std::vector<Block>& {
                const int sy = (y - kMinY) / 16;
                const auto it = sections.find(sy);
                if (it != sections.end()) return it->second;
                std::vector<Block> cells(static_cast<std::size_t>(kSectionVolume), Block::Air);
                if (sy >= 0 && sy < kSectionCount) {
                    if (const SectionPtr& sec = chunk.sections[static_cast<std::size_t>(sy)]) sec->decode(cells.data());
                }
                return sections.emplace(sy, std::move(cells)).first->second;
            };
            // A reference to one block of the chunk, in section coordinates.
            const auto at = [&](int lx, int y, int lz) -> Block& {
                const int sy = (y - kMinY) / 16;
                std::vector<Block>& cells = section(y);
                return cells[static_cast<std::size_t>(((y - (kMinY + sy * 16)) << 8) | (lz << 4) | lx)];
            };
            const auto put = [&](int lx, int y, int lz, Block block) {
                at(lx, y, lz) = block;
                dirty.insert((y - kMinY) / 16);
            };
            Rng r{mix64(static_cast<std::uint64_t>(seed_) ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX)) << 32 | static_cast<std::uint32_t>(chunkZ)) ^ 0x5A5A5A5AULL)};

            for (int i = 0; i < 8; ++i) {
                const int lx = r.between(1, 14), lz = r.between(1, 14);
                const int y = generator_.surfaceHeightAt(x0 + lx, z0 + lz);
                if (y < kMinY + 2 || y >= topY - 30) continue;
                if (at(lx, y, lz) != b_.endStone || at(lx, y + 1, lz) != Block::Air) continue;
                const int height = r.between(2, 5);
                for (int k = 1; k <= height; ++k) put(lx, y + k, lz, b_.chorusPlant);
                put(lx, y + height + 1, lz, b_.chorusFlower);
            }
            for (const int sy : dirty) {
                SectionBuilder builder;
                std::copy(sections.at(sy).begin(), sections.at(sy).end(), builder.raw().begin());
                chunk.sections[static_cast<std::size_t>(sy)] = builder.build();
            }
        };
        if (!any) {
            chorus();
            structures_.decorate(chunk, chunkX, chunkZ);  // (the end cities of this chunk)
            return;
        }
        for (int sy = 0; sy < kSectionCount; ++sy) {
            const int yBase = kMinY + sy * 16;
            if (yBase < 0 || yBase >= 128 + 16 * 4) continue;  // (only up to the tops of the pillars)
            SectionBuilder builder;
            builder.load(chunk.sections[static_cast<std::size_t>(sy)]);
            bool changed = false;
            for (const EndSpike& s : spikes_) {
                for (int lz = 0; lz < 16; ++lz) {
                    for (int lx = 0; lx < 16; ++lx) {
                        const int dx = x0 + lx - s.centerX, dz = z0 + lz - s.centerZ, d2 = dx * dx + dz * dz;
                        for (int ly = 0; ly < 16; ++ly) {
                            const int y = yBase + ly;
                            Block put = Block::Air;
                            bool place = false;
                            if (d2 <= s.radius * s.radius + 1 && y <= s.height) {
                                place = true;
                                put = y == s.height && dx == 0 && dz == 0 ? b_.bedrock : b_.obsidian;
                            } else if (d2 <= s.radius * s.radius + 1 && y == s.height + 1 && dx == 0 && dz == 0) {
                                place = true;
                                put = b_.fire;
                            } else if (s.guarded && y >= s.height && y <= s.height + 3) {  // the cage: bars on a ring, and a roof
                                const int outer = (s.radius + 2) * (s.radius + 2);
                                const bool ring = d2 <= outer && d2 > (s.radius + 1) * (s.radius + 1);
                                const bool roof = y == s.height + 3 && d2 <= outer;
                                if (ring || roof) {
                                    place = true;
                                    put = b_.ironBars;
                                }
                            }
                            if (place && put != Block::Air) {
                                builder.set(lx, ly, lz, put);
                                changed = true;
                            }
                        }
                    }
                }
            }
            if (changed) chunk.sections[static_cast<std::size_t>(sy)] = builder.build();
        }
        chorus();
        structures_.decorate(chunk, chunkX, chunkZ);  // (the end cities of this chunk)
        return;
    }

    // ---- the Nether ----
    Canvas c(chunk, b_.bedrock);
    Rng r{mix64(static_cast<std::uint64_t>(seed_) ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX)) << 32 | static_cast<std::uint32_t>(chunkZ)))};
    const auto isAir = [&](Block b) { return b == Block::Air; };
    const auto biomeAt = [&](int x, int y, int z) -> const std::string& {
        return generator_.biomes().name(extras.biomes.at(x >> 2, y >> 2, z >> 2));
    };
    // The floor of an open place: from a random height, down to the first block that is not air. `floorY` is the block under the air.
    const auto findFloor = [&](int x, int z, int fromY, int& floorY) {
        int y = fromY;
        while (y > 1 && isAir(c.get(x, y, z))) --y;
        if (y <= 1 || y >= kNetherTop - 2 || y < 32) return false;
        floorY = y;
        return isAir(c.get(x, y + 1, z)) && isAir(c.get(x, y + 2, z));
    };

    // Glowstone: blobs that hang from the ceiling.
    for (int i = 0; i < 10; ++i) {
        const int x = r.between(2, 13), z = r.between(2, 13), y = r.between(25, 118);
        if (!(isAir(c.get(x, y, z)) && c.get(x, y + 1, z) == b_.netherrack)) continue;
        c.set(x, y, z, b_.glowstone);
        const int n = r.between(12, 36);
        for (int k = 0; k < n; ++k) {
            const int px = x + r.between(-3, 3), py = y - r.between(0, 4), pz = z + r.between(-3, 3);
            if (!isAir(c.get(px, py, pz))) continue;
            bool next = false;
            for (const auto& d : {std::array<int, 3>{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, -1}}) next = next || c.get(px + d[0], py + d[1], pz + d[2]) == b_.glowstone;
            if (next) c.set(px, py, pz, b_.glowstone);
        }
    }

    // The floor: fire, mushrooms, roots and fungi, vines, basalt columns, and the huge fungi of the forests.
    for (int i = 0; i < 40; ++i) {
        const int x = r.between(2, 13), z = r.between(2, 13);
        int floorY = 0;
        if (!findFloor(x, z, r.between(33, 118), floorY)) continue;
        const Block floor = c.get(x, floorY, z);
        const std::string& biome = biomeAt(x, floorY, z);
        const int above = floorY + 1;
        if (floor == b_.netherrack || floor == b_.soulSand || floor == b_.soulSoil) {
            if (biome == "minecraft:soul_sand_valley") {
                if (r.below(4) == 0 && (floor == b_.soulSoil || floor == b_.soulSand)) c.set(x, above, z, b_.soulFire);
            } else if (biome == "minecraft:nether_wastes") {
                const int roll = r.below(10);
                if (roll < 3 && floor == b_.netherrack) c.set(x, above, z, b_.fire);
                else if (roll == 3) c.set(x, above, z, b_.brownMushroom);
                else if (roll == 4) c.set(x, above, z, b_.redMushroom);
            } else if (biome == "minecraft:basalt_deltas") {
                if (r.below(3) == 0) {
                    const int h = r.between(2, 6);
                    for (int k = 0; k < h && isAir(c.get(x, above + k, z)); ++k) c.set(x, above + k, z, b_.basalt);
                }
            }
        } else if (floor == b_.crimsonNylium) {
            const int roll = r.below(12);
            if (roll < 6) c.set(x, above, z, b_.crimsonRoots);
            else if (roll < 8) c.set(x, above, z, b_.crimsonFungus);
            else if (roll == 8 || roll == 9) c.set(x, above, z, b_.twistingVines);
            else if (roll == 10 && floorY + 14 < kNetherTop) {  // a huge fungus: a trunk with a cap of warts
                bool room = true;
                for (int k = 1; k <= 12 && room; ++k) room = isAir(c.get(x, floorY + k, z));
                if (room) {
                    const int h = r.between(5, 9);
                    for (int k = 1; k <= h; ++k) c.set(x, floorY + k, z, b_.crimsonStem);
                    for (int dy = -1; dy <= 2; ++dy) {
                        for (int dx = -3; dx <= 3; ++dx) {
                            for (int dz = -3; dz <= 3; ++dz) {
                                if (dx * dx + dz * dz + dy * dy * 2 > 10 || (dx == 0 && dz == 0 && dy <= 0)) continue;
                                const int px = x + dx, py = floorY + h + dy, pz = z + dz;
                                if (isAir(c.get(px, py, pz))) c.set(px, py, pz, dy == -1 && r.below(5) == 0 ? b_.shroomlight : b_.wartBlock);
                            }
                        }
                    }
                    c.set(x, floorY + h + 2, z, b_.shroomlight);
                }
            }
        } else if (floor == b_.warpedNylium) {
            const int roll = r.below(12);
            if (roll < 4) c.set(x, above, z, b_.warpedRoots);
            else if (roll < 6) c.set(x, above, z, b_.warpedFungus);
            else if (roll < 8) c.set(x, above, z, b_.sprouts);
            else if (roll == 8 || roll == 9) c.set(x, above, z, b_.twistingVines);
            else if (roll == 10 && floorY + 14 < kNetherTop) {
                bool room = true;
                for (int k = 1; k <= 12 && room; ++k) room = isAir(c.get(x, floorY + k, z));
                if (room) {
                    const int h = r.between(5, 9);
                    for (int k = 1; k <= h; ++k) c.set(x, floorY + k, z, b_.warpedStem);
                    for (int dy = -1; dy <= 2; ++dy) {
                        for (int dx = -3; dx <= 3; ++dx) {
                            for (int dz = -3; dz <= 3; ++dz) {
                                if (dx * dx + dz * dz + dy * dy * 2 > 10 || (dx == 0 && dz == 0 && dy <= 0)) continue;
                                const int px = x + dx, py = floorY + h + dy, pz = z + dz;
                                if (isAir(c.get(px, py, pz))) c.set(px, py, pz, dy == -1 && r.below(5) == 0 ? b_.shroomlight : b_.warpedWartBlock);
                            }
                        }
                    }
                }
            }
        }
    }
    // Weeping vines on the ceiling of the crimson forest.
    for (int i = 0; i < 24; ++i) {
        const int x = r.between(1, 14), z = r.between(1, 14), y = r.between(34, 118);
        if (!(isAir(c.get(x, y, z)) && c.get(x, y + 1, z) == b_.netherrack) || biomeAt(x, y, z) != "minecraft:crimson_forest") continue;
        const int h = r.between(1, 5);
        for (int k = 0; k < h && isAir(c.get(x, y - k, z)); ++k) c.set(x, y - k, z, b_.weepingVines);
    }
    c.write();
    // The ores, the game's way and last: its placed features of the nether biomes, with its own decoration seeds (the
    // netherrack is in place by now, which is what a vein replaces).
    if (features_) {
        features_->decorateOnly(chunk, chunkX, chunkZ, extras, "minecraft:ore");
        features_->decorateOnly(chunk, chunkX, chunkZ, extras, "minecraft:scattered_ore");
    }
    structures_.decorate(chunk, chunkX, chunkZ);  // (the fortresses of this chunk, after the Nether's own features)
}

}  // namespace falcon
