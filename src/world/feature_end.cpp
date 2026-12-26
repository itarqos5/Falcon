// The End's features: the chorus plant that branches as it grows (and the dead flower it leaves when it stops), the
// obsidian platform the exit portal stands on, the end gateway between its two caps of bedrock, and the ten obsidian
// pillars (end_spike) with the iron-bar cages on the guarded ones.

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_tags.hpp"
#include "falcon/world/nether_decoration.hpp"

#include <array>
#include <climits>
#include <cmath>
#include <cstdlib>

namespace falcon {
namespace features {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// ChorusPlantFeature / ChorusFlowerBlock: a chorus plant of randomly branching arms, and the dead flower at the tip.
bool chorusNeighboursEmpty(Context& context, const std::array<int, 3>& pos, int except) {
    for (int i = 0; i < 4; ++i) {
        if (i == except) continue;
        if (!isAirBlock(context, context.world.get(pos[0] + kHorizontalDirs[i][0], pos[1], pos[2] + kHorizontalDirs[i][2]))) return false;
    }
    return true;
}

Block chorusPlantWithConnections(Context& context, int x, int y, int z, Block state) {
    const Block plant = state;
    const auto isPlant = [&](Block b) { return sameBlock(context.registry, b, plant) || sameBlock(context.registry, b, blockNamed(context, "minecraft:chorus_flower")); };
    Block out = state;
    const Block below = context.world.get(x, y - 1, z);
    const Block above = context.world.get(x, y + 1, z);
    const bool belowHolds = isPlant(below) || context.tags.contains("minecraft:supports_chorus_plant", context.registry.state(below).block);
    out = context.registry.with(out, "down", belowHolds ? "true" : "false");
    out = context.registry.with(out, "up", isPlant(above) ? "true" : "false");
    out = context.registry.with(out, "north", isPlant(context.world.get(x, y, z - 1)) ? "true" : "false");
    out = context.registry.with(out, "east", isPlant(context.world.get(x + 1, y, z)) ? "true" : "false");
    out = context.registry.with(out, "south", isPlant(context.world.get(x, y, z + 1)) ? "true" : "false");
    out = context.registry.with(out, "west", isPlant(context.world.get(x - 1, y, z)) ? "true" : "false");
    return out;
}

void chorusGrow(Context& context, int x, int y, int z, int originX, int originZ, int maxDistance, int depth) {
    const Block plant = blockNamed(context, "minecraft:chorus_plant");
    const Block flower = blockNamed(context, "minecraft:chorus_flower");
    if (plant == Block::Air) return;
    int branches = context.random.nextInt(4) + 1;
    if (depth == 0) ++branches;
    for (int i = 0; i < branches; ++i) {
        const int top = y + i + 1;
        if (!chorusNeighboursEmpty(context, {x, top, z}, -1)) return;
        context.world.set(x, top, z, chorusPlantWithConnections(context, x, top, z, plant));
        context.world.set(x, top - 1, z, chorusPlantWithConnections(context, x, top - 1, z, plant));
    }
    bool grew = false;
    if (depth < 4) {
        int arms = context.random.nextInt(4);
        if (depth == 0) ++arms;
        for (int i = 0; i < arms; ++i) {
            const int dir = context.random.nextInt(4);  // Direction.Plane.getRandomDirection: HORIZONTAL, in its plane order
            const int sx = x + kHorizontalDirs[dir][0], sz = z + kHorizontalDirs[dir][2];
            const int sy = y + branches;
            if (std::abs(sx - originX) >= maxDistance) continue;
            if (std::abs(sz - originZ) >= maxDistance) continue;
            if (!isAirBlock(context, context.world.get(sx, sy, sz))) continue;
            if (!isAirBlock(context, context.world.get(sx, sy - 1, sz))) continue;
            // allNeighborsEmpty(level, side, dir.getOpposite()): the block back towards the trunk is the plant just placed.
            const int back = dir < 2 ? dir + 2 : dir - 2;
            if (!chorusNeighboursEmpty(context, {sx, sy, sz}, back)) continue;
            grew = true;
            context.world.set(sx, sy, sz, chorusPlantWithConnections(context, sx, sy, sz, plant));
            const int bx = sx - kHorizontalDirs[dir][0], bz = sz - kHorizontalDirs[dir][2];
            context.world.set(bx, sy, bz, chorusPlantWithConnections(context, bx, sy, bz, plant));
            chorusGrow(context, sx, sy, sz, originX, originZ, maxDistance, depth + 1);
        }
    }
    if (!grew) {
        context.world.set(x, y + branches, z, context.registry.with(flower, "age", "5"));  // (a dead flower)
    }
}

}  // namespace

}  // namespace features
}  // namespace falcon

namespace falcon {

void lodEndIslands(std::int64_t seed, int chunkX, int chunkZ, const std::function<bool(int, int, int)>& grows, std::vector<LodIslandColumn>& out) {
    features::DecorationRandom random(0);
    const std::int64_t decoration = random.setDecorationSeed(seed, chunkX * 16, chunkZ * 16);
    random.setFeatureSeed(decoration, 0, 0);  // (end_island_decorated: raw generation, the only one there)
    if (random.nextFloat() >= 1.0f / 14.0f) return;
    const int count = random.nextInt(4) < 3 ? 1 : 2;
    for (int i = 0; i < count; ++i) {
        const int x = chunkX * 16 + random.nextInt(16);
        const int z = chunkZ * 16 + random.nextInt(16);
        const int y = 55 + random.nextInt(16);
        if (!grows(x, y, z)) continue;
        float size = static_cast<float>(random.nextInt(3)) + 4.0f;
        const std::size_t first = out.size();
        for (int layer = 0; size > 0.5f; --layer) {
            for (int dx = features::mthFloorF(-size); dx <= features::mthCeilF(size); ++dx) {
                for (int dz = features::mthFloorF(-size); dz <= features::mthCeilF(size); ++dz) {
                    if (static_cast<float>(dx * dx + dz * dz) > (size + 1.0f) * (size + 1.0f)) continue;
                    if (layer == 0) out.push_back({x + dx, z + dz, y, y});
                    for (std::size_t k = first; k < out.size(); ++k) {
                        if (out[k].x == x + dx && out[k].z == z + dz) out[k].bottom = y + layer;
                    }
                }
            }
            size -= static_cast<float>(random.nextInt(2)) + 0.5f;
        }
    }
}

void lodChorus(std::int64_t seed, int chunkX, int chunkZ, const std::function<int(int, int, int&)>& ground, const std::function<bool(int, int, int)>& grows,
               std::vector<LodPlantBlock>& out) {
    static constexpr int kHorizontal[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // (the plane's order: north, east, south, west)
    constexpr int kVegetalDecoration = 9;
    features::DecorationRandom random(0);
    const std::int64_t decoration = random.setDecorationSeed(seed, chunkX * 16, chunkZ * 16);
    random.setFeatureSeed(decoration, 0, kVegetalDecoration);  // (chorus_plant is the only feature of its step in the End)
    const std::size_t first = out.size();
    const auto written = [&](int x, int y, int z) -> LodPlantBlock* {
        for (std::size_t i = first; i < out.size(); ++i) {
            if (out[i].x == x && out[i].y == y && out[i].z == z) return &out[i];
        }
        return nullptr;
    };
    const auto air = [&](int x, int y, int z) {
        if (written(x, y, z) != nullptr) return false;
        int bottom = 0;
        const int top = ground(x, z, bottom);
        return top == INT_MIN || y > top || y < bottom;
    };
    const auto set = [&](int x, int y, int z, bool flower) {
        if (LodPlantBlock* block = written(x, y, z)) block->flower = flower;
        else out.push_back({x, y, z, flower});
    };
    const auto clear = [&](int x, int y, int z, int except) {  // ChorusFlowerBlock.allNeighborsEmpty
        for (int d = 0; d < 4; ++d) {
            if (d != except && !air(x + kHorizontal[d][0], y, z + kHorizontal[d][1])) return false;
        }
        return true;
    };
    const auto grow = [&](const auto& self, int x, int y, int z, int originX, int originZ, int depth) -> void {
        int height = random.nextInt(4) + 1;
        if (depth == 0) ++height;
        for (int i = 0; i < height; ++i) {
            const int top = y + i + 1;
            if (!clear(x, top, z, -1)) return;
            set(x, top, z, false);
            set(x, top - 1, z, false);
        }
        bool grew = false;
        if (depth < 4) {
            int arms = random.nextInt(4);
            if (depth == 0) ++arms;
            for (int i = 0; i < arms; ++i) {
                const int dir = random.nextInt(4);
                const int sx = x + kHorizontal[dir][0], sz = z + kHorizontal[dir][1], sy = y + height;
                if (std::abs(sx - originX) >= 8 || std::abs(sz - originZ) >= 8) continue;
                if (!air(sx, sy, sz) || !air(sx, sy - 1, sz)) continue;
                if (!clear(sx, sy, sz, dir < 2 ? dir + 2 : dir - 2)) continue;
                grew = true;
                set(sx, sy, sz, false);
                set(x, sy, z, false);
                self(self, sx, sy, sz, originX, originZ, depth + 1);
            }
        }
        if (!grew) set(x, y + height, z, true);
    };
    const int count = random.nextInt(5);
    for (int i = 0; i < count; ++i) {
        const int x = chunkX * 16 + random.nextInt(16);
        const int z = chunkZ * 16 + random.nextInt(16);
        int bottom = 0;
        const int top = ground(x, z, bottom);
        if (top == INT_MIN) continue;
        const int y = top + 1;
        if (!grows(x, y, z) || !air(x, y, z)) continue;
        set(x, y, z, false);
        grow(grow, x, y, z, x, z, 0);
    }
}

}  // namespace falcon

namespace falcon {
namespace features {

bool placeChorusPlant(Context& context, int x, int y, int z) {
    const Block plant = blockNamed(context, "minecraft:chorus_plant");
    if (plant == Block::Air) return false;
    if (!isAirBlock(context, context.world.get(x, y, z))) return false;
    const Block below = context.world.get(x, y - 1, z);
    if (!context.tags.contains("minecraft:supports_chorus_plant", context.registry.state(below).block)) return false;
    context.world.set(x, y, z, chorusPlantWithConnections(context, x, y, z, plant));
    chorusGrow(context, x, y, z, x, z, 8, 0);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// EndPlatformFeature (end_platform): the 5 x 5 obsidian platform at the exit portal, under a block of air.

bool placeEndPlatform(Context& context, int x, int y, int z) {
    const Block obsidian = blockNamed(context, "minecraft:obsidian");
    if (obsidian == Block::Air) return false;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dy = -1; dy <= 3; ++dy) {
                const Block wanted = dy == -1 ? obsidian : Block::Air;
                if (sameBlock(context.registry, context.world.get(x + dx, y + dy, z + dz), wanted)) continue;
                context.world.set(x + dx, y + dy, z + dz, wanted);
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// EndGatewayFeature (end_gateway): a gateway block between two caps of bedrock, the rest of the 3 x 5 x 3 box air.
bool placeEndGateway(Context& context, int x, int y, int z) {
    const Block gateway = blockNamed(context, "minecraft:end_gateway");
    const Block bedrock = blockNamed(context, "minecraft:bedrock");
    if (gateway == Block::Air) return false;
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const bool sameX = dx == 0, sameY = dy == 0, sameZ = dz == 0;
                Block wanted;
                if (sameX && sameY && sameZ) wanted = gateway;
                else if (sameY) wanted = Block::Air;
                else if (std::abs(dy) == 2 && sameX && sameZ) wanted = bedrock;
                else if ((sameX || sameZ) && std::abs(dy) != 2) wanted = bedrock;
                else wanted = Block::Air;
                context.world.set(x + dx, y + dy, z + dz, wanted);
            }
        }
    }
    return true;
}

// EndSpikeFeature (end_spike): the ten obsidian pillars. The feature is placed once per chunk and builds every pillar
// whose centre is in that chunk (EndSpike.isCenterWithinChunk); the parts that reach into the neighbouring chunks come
// from the neighbour pass, which runs this feature from their corners.
bool placeEndSpike(Context& context, int x, int z) {
    const Block obsidian = blockNamed(context, "minecraft:obsidian");
    const Block bars = blockNamed(context, "minecraft:iron_bars");
    const int minY = context.bounds.minY;
    const auto section = [](int v) { return v >= 0 ? v / 16 : -((-v + 15) / 16); };  // SectionPos.blockToSectionCoord
    for (const EndSpike& spike : endSpikes(context.generator.seed())) {
        if (section(x) != section(spike.centerX) || section(z) != section(spike.centerZ)) continue;
        const int radius = spike.radius;
        // The range is the pillar's box; the obsidian is where the flat distance to the centre is within radius^2 + 1,
        // and the air above y 65 clears the way to the fountain.
        for (int py = minY; py <= spike.height + 10; ++py) {
            for (int pz = spike.centerZ - radius; pz <= spike.centerZ + radius; ++pz) {
                for (int px = spike.centerX - radius; px <= spike.centerX + radius; ++px) {
                    const int dx = px - spike.centerX, dz = pz - spike.centerZ;
                    const int d2 = dx * dx + dz * dz;
                    if (d2 <= radius * radius + 1 && py < spike.height) {
                        context.world.set(px, py, pz, obsidian);
                    } else if (py > 65) {
                        context.world.set(px, py, pz, Block::Air);
                    }
                }
            }
        }
        // The crystal's block: bedrock under it and the fire it stands in (EndSpikeFeature.placeSpike; the crystal itself is the dragon fight's here).
        context.world.set(spike.centerX, spike.height, spike.centerZ, blockNamed(context, "minecraft:bedrock"));
        context.world.set(spike.centerX, spike.height + 1, spike.centerZ, blockNamed(context, "minecraft:fire"));
        if (!spike.guarded || bars == Block::Air) continue;
        // EndSpikeFeature.placeSpike's cage: an iron bar ring with a roof, its arms shaped like the bars they meet.
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dz = -2; dz <= 2; ++dz) {
                for (int dy = 0; dy <= 3; ++dy) {
                    const bool xEdge = std::abs(dx) == 2;
                    const bool zEdge = std::abs(dz) == 2;
                    const bool yEdge = dy == 3;
                    if (!(xEdge || zEdge || yEdge)) continue;
                    const bool alongX = xEdge || yEdge;
                    const bool alongZ = zEdge || yEdge;
                    Block state = bars;
                    state = context.registry.with(state, "north", alongX && dz != -2 ? "true" : "false");
                    state = context.registry.with(state, "south", alongX && dz != 2 ? "true" : "false");
                    state = context.registry.with(state, "west", alongZ && dx != -2 ? "true" : "false");
                    state = context.registry.with(state, "east", alongZ && dx != 2 ? "true" : "false");
                    context.world.set(spike.centerX + dx, spike.height + dy, spike.centerZ + dz, state);
                }
            }
        }
    }
    return true;
}

// EndIslandFeature (end_island): the small islands of the `small_end_islands` biome, at a place the placement chose
// between y 55 and 70. A ball of end stone of radius 4..6, each layer one block lower and half a block (or a whole one)
// smaller than the one above, so it comes out as an island rather than a ball. The outer islands' *terrain* is the
// End's own noise router (end/islands through end/sloped_cheese); this is only the little stone that sits on it.
bool placeEndIsland(Context& context, int x, int y, int z) {
    const Block endStone = blockNamed(context, "minecraft:end_stone");
    if (endStone == Block::Air) return false;
    float size = static_cast<float>(context.random.nextInt(3)) + 4.0f;
    int layer = 0;
    while (size > 0.5f) {
        for (int dx = mthFloorF(-size); dx <= mthCeilF(size); ++dx) {
            for (int dz = mthFloorF(-size); dz <= mthCeilF(size); ++dz) {
                if (static_cast<float>(dx * dx + dz * dz) <= (size + 1.0f) * (size + 1.0f)) {
                    context.world.set(x + dx, y + layer, z + dz, endStone);
                }
            }
        }
        size -= static_cast<float>(context.random.nextInt(2)) + 0.5f;
        --layer;
    }
    return true;
}

}  // namespace features
}  // namespace falcon
