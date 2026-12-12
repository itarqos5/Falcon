#include "features_internal.hpp"

#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace falcon {
namespace features {
namespace {

constexpr int kSeaLevel = 63;

int intOf(const nlohmann::json& j, const char* key, int fallback) {
    const auto it = j.find(key);
    return it == j.end() || !it->is_number() ? fallback : it->get<int>();
}

bool replaceable(const BlockRegistry& registry, Block block) {
    const StateInfo& info = registry.state(block);
    return info.has(kStateAir) || info.has(kStateReplaceable) || info.has(kStateLiquid);
}

// SimpleBlockFeature: one block where the provider says, if it may stand there (and on air or a replaceable block).
bool placeSimpleBlock(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto toPlace = config.find("to_place");
    if (toPlace == config.end()) return false;
    const Block state = stateOf(*toPlace, context.registry, context.random);
    if (state == Block::Air) return false;
    const bool replace = replaceable(context.registry, context.world.get(x, y, z));
    auto reader = [&context](int rx, int ry, int rz) { return context.world.get(rx, ry, rz); };
    const bool survives = context.support.canSurvive(state, x, y, z, reader);
    static const bool trace = std::getenv("FALCON_FEATURE_TRACE") != nullptr;
    if (trace && context.nearOnly == false) {
        std::fprintf(stderr, "[simple] %s at %d,%d,%d: here %s replaceable %d survives %d\n", context.registry.describe(state).c_str(), x, y, z,
                     context.registry.describe(context.world.get(x, y, z)).c_str(), replace ? 1 : 0, survives ? 1 : 0);
    }
    if (!replace || !survives) return false;
    // A waterlogged block in water is waterlogged.
    const StateInfo& info = context.registry.state(context.world.get(x, y, z));
    Block placed = state;
    if (context.registry.get(state, "waterlogged") == "false" && info.has(kStateWater)) placed = context.registry.with(state, "waterlogged", "true");
    context.world.set(x, y, z, placed);
    return true;
}

// BlockColumnFeature: layers of blocks going up (or down), each layer as tall as its provider says. For the data's
// columns (cactus, sugar cane, kelp) each layer is one provider, so this is the game's column block for block.
bool placeBlockColumn(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto layersJson = config.find("layers");
    if (layersJson == config.end() || !layersJson->is_array() || layersJson->empty()) return false;
    struct Layer {
        int height = 0;
        Block state = Block::Air;
    };
    std::vector<Layer> layers;
    int total = 0;
    for (const auto& layerJson : *layersJson) {
        Layer layer;
        const auto height = layerJson.find("height");
        if (height != layerJson.end()) layer.height = parseIntProvider(*height).sample(context.random);
        const auto provider = layerJson.find("provider");
        if (provider != layerJson.end()) layer.state = stateOf(*provider, context.registry, context.random);
        total += layer.height;
        layers.push_back(layer);
    }
    if (total <= 0) return false;
    const bool down = config.value("direction", std::string("up")) == "down";
    const int step = down ? -1 : 1;
    // The allowed placement predicate (a block column may only grow through what it names: water, air, ...).
    std::optional<BlockPredicate> allowed;
    const auto allowedJson = config.find("allowed_placement");
    if (allowedJson != config.end()) allowed = parsePredicate(*allowedJson);
    const bool prioritizeTip = config.value("prioritize_tip", false);
    int placed = 0;
    for (int i = 0; i < total; ++i) {
        const int yy = y + i * step;
        if (yy < kMinY || yy >= kMaxY) break;
        if (allowed && !testPredicate(*allowed, context, x, yy, z)) break;
        // Pick a layer: the tip first when the column is a kelp (prioritize_tip) or the lowest one still standing.
        const Layer& layer = layers[(prioritizeTip && i == total - 1) ? layers.size() - 1 : 0];
        if (layer.state == Block::Air) continue;
        context.world.set(x, yy, z, layer.state);
        ++placed;
    }
    return placed > 0;
}

// BlockPileFeature: a small cone of blocks over the ground (pumpkins, melons, hay, snow). The game throws 32 tries into a
// 5 x 3 x 5 box and keeps the ones that land on the ground or on the pile.
bool placeBlockPile(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto provider = config.find("state_provider");
    if (provider == config.end()) return false;
    bool any = false;
    for (int tryIndex = 0; tryIndex < 32; ++tryIndex) {
        const int ox = context.random.nextInt(5) - context.random.nextInt(5);
        const int oz = context.random.nextInt(5) - context.random.nextInt(5);
        const int oy = context.random.nextInt(3) - context.random.nextInt(3);
        const Block state = stateOf(*provider, context.registry, context.random);
        if (state == Block::Air) continue;
        const Block there = context.world.get(x + ox, y + oy, z + oz);
        if (!replaceable(context.registry, there)) continue;
        // On the ground or on a block of the pile itself.
        if (context.world.get(x + ox, y + oy - 1, z + oz) == Block::Air) continue;
        context.world.set(x + ox, y + oy, z + oz, state);
        any = true;
    }
    return any;
}

// DiskFeature: a flat disc of a block through the ground (sand, clay and gravel under the sea, grass on land).
bool placeDisk(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int radius = parseIntProvider(config.contains("radius") ? config["radius"] : nlohmann::json(4)).sample(context.random);
    const int halfHeight = intOf(config, "half_height", 0);
    const auto stateProvider = config.find("state_provider");
    if (stateProvider == config.end()) return false;
    // The target: what the disc may replace (dirt, stone, ...).
    std::optional<BlockPredicate> target;
    const auto targetJson = config.find("target");
    if (targetJson != config.end()) target = parsePredicate(*targetJson);
    int replaced = 0;
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            if (dx * dx + dz * dz > radius * radius) continue;
            for (int dy = -halfHeight; dy <= halfHeight; ++dy) {
                const int yy = y + dy;
                if (yy < kMinY || yy >= kMaxY) continue;
                if (target && !testPredicate(*target, context, x + dx, yy, z + dz)) continue;
                const Block state = stateOf(*stateProvider, context.registry, context.random);
                if (state == Block::Air) continue;
                context.world.set(x + dx, yy, z + dz, state);
                ++replaced;
            }
        }
    }
    return replaced > 0;
}

// SpringFeature: a spring in the rock (water or lava), kept if the block above is air and the walls are solid.
bool placeSpring(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto stateJson = config.find("state");
    if (stateJson == config.end()) return false;
    const Block state = stateOf(*stateJson, context.registry, context.random);
    if (state == Block::Air) return false;
    const auto above = context.world.get(x, y + 1, z);
    const auto here = context.world.get(x, y, z);
    // The game: the spring needs rock all round (all four sides and below solid) and air (or the same fluid) above.
    static constexpr int kSides[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, 1, 0}};
    for (const auto& side : kSides) {
        const Block neighbour = context.world.get(x + side[0], y + side[1], z + side[2]);
        const StateInfo& info = context.registry.state(neighbour);
        if (side[1] == 1) {
            if (!info.has(kStateAir)) return false;
        } else if (!info.has(kStateFullCollision)) {
            return false;
        }
    }
    (void)above;
    (void)here;
    context.world.set(x, y, z, state);
    return true;
}

// AbstractHugeMushroomFeature: a stem of `foliage_radius`-ish height and a cap; the cap of a brown mushroom is a flat
// slab, a red one is domed. Drawn as the game draws it (the cap rows by radius, the stem in the middle).
bool placeHugeMushroom(Context& context, const nlohmann::json& config, int x, int y, int z, bool red) {
    const int radius = std::clamp(intOf(config, "foliage_radius", 2), 1, 8);
    const int height = 4 + context.random.nextInt(3) + (radius > 2 ? radius : 0);
    const auto stem = config.find("stem_provider");
    const auto cap = config.find("cap_provider");
    if (stem == config.end() || cap == config.end()) return false;
    const Block stemState = stateOf(*stem, context.registry, context.random);
    const Block capState = stateOf(*cap, context.registry, context.random);
    if (stemState == Block::Air || capState == Block::Air) return false;
    // The ground check (can_place_on): the game refuses a mushroom that has no solid ground under it.
    std::optional<BlockPredicate> canPlaceOn;
    const auto canJson = config.find("can_place_on");
    if (canJson != config.end()) canPlaceOn = parsePredicate(*canJson);
    if (canPlaceOn && !testPredicate(*canPlaceOn, context, x, y - 1, z)) return false;
    for (int i = 0; i < height; ++i) {
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (dx * dx + dz * dz > 1) continue;
                if (context.registry.isAir(context.world.get(x + dx, y + i, z + dz))) context.world.set(x + dx, y + i, z + dz, stemState);
            }
        }
    }
    const int capBase = y + height;
    if (red) {  // domed: the radius shrinks going up, two rows
        for (int row = -radius; row <= 1; ++row) {
            const int r = radius - std::abs(row);
            for (int dx = -r; dx <= r; ++dx) {
                for (int dz = -r; dz <= r; ++dz) {
                    if (std::abs(dx) == r && std::abs(dz) == r) continue;
                    context.world.set(x + dx, capBase + row, z + dz, capState);
                }
            }
        }
    } else {  // flat: one wide slab and one row above in the middle
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dz = -radius; dz <= radius; ++dz) {
                context.world.set(x + dx, capBase, z + dz, capState);
            }
        }
        for (int dx = -radius + 1; dx <= radius - 1; ++dx) {
            for (int dz = -radius + 1; dz <= radius - 1; ++dz) context.world.set(x + dx, capBase + 1, z + dz, capState);
        }
    }
    return true;
}

// BlockBlobFeature: the mossy boulders of a forest (a rough ball of the block over the ground).
bool placeBlockBlob(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto stateJson = config.find("state");
    if (stateJson == config.end()) return false;
    const Block state = stateOf(*stateJson, context.registry, context.random);
    if (state == Block::Air) return false;
    if (config.contains("can_place_on")) {
        BlockPredicate predicate = parsePredicate(config["can_place_on"]);
        resolvePredicateStates(predicate, context.registry);
        if (!testPredicate(predicate, context, x, y - 1, z)) return false;
    }
    const int radius = 2;
    for (int dy = 0; dy <= radius * 2; ++dy) {
        const int r = dy < radius ? radius - dy : dy - radius;
        for (int dx = -r; dx <= r; ++dx) {
            for (int dz = -r; dz <= r; ++dz) {
                if (dx * dx + dz * dz > r * r + 1) continue;
                if (!replaceable(context.registry, context.world.get(x + dx, y + dy, z + dz))) continue;
                context.world.set(x + dx, y + dy, z + dz, state);
            }
        }
    }
    return true;
}

// SnowAndFreezeFeature (freeze_top_layer): snow on the ground of a cold biome and ice on its water.
bool placeFreezeTopLayer(Context& context, int chunkX, int chunkZ) {
    int placed = 0;
    const Block snow = context.registry.parse("snow[layers=1]").value_or(Block::Air);
    const Block ice = context.registry.parse("ice").value_or(Block::Air);
    if (snow == Block::Air || ice == Block::Air) return false;
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const int wx = chunkX * 16 + x, wz = chunkZ * 16 + z;
            // Biome.shouldSnow / shouldFreeze: cold enough (the height-adjusted temperature of the game's Biome).
            const int surface = context.world.height(FeatureWorld::MotionBlocking, wx, wz) - 1;
            if (surface < kMinY || surface + 1 >= kMaxY) continue;
            const worldgen::BiomeId biome = context.world.biomeAt(wx, surface, wz);
            if (biome >= context.generator.biomes().size()) continue;
            const worldgen::BiomeInfo& info = context.generator.biomes().info(biome);
            float temperature = info.temperature;
            if (surface > kSeaLevel + 17) temperature -= (static_cast<float>(surface) - (kSeaLevel + 17)) * 0.00125f;
            if (temperature >= 0.15f) continue;
            const Block top = context.world.get(wx, surface, wz);
            const StateInfo& topInfo = context.registry.state(top);
            if (topInfo.has(kStateWater)) {
                if (ice != Block::Air) context.world.set(wx, surface, wz, ice);
                ++placed;
            } else if (!topInfo.has(kStateAir) && context.registry.isAir(context.world.get(wx, surface + 1, wz))) {
                context.world.set(wx, surface + 1, wz, snow);
                ++placed;
            }
        }
    }
    return placed > 0;
}

// RootSystemFeature (the mangrove's roots): a mat of root blocks over the mud round the trunk.
bool placeRootSystem(Context& context, const nlohmann::json& config, int x, int y, int z) {
    (void)y;
    const auto rootProvider = config.find("root_provider");
    if (rootProvider == config.end()) return false;
    const Block root = stateOf(*rootProvider, context.registry, context.random);
    if (root == Block::Air) return false;
    const int radius = 4;
    int placed = 0;
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            if (dx * dx + dz * dz > radius * radius) continue;
            const int surface = context.world.height(FeatureWorld::MotionBlocking, x + dx, z + dz) - 1;
            if (surface < kMinY || surface + 1 >= kMaxY) continue;
            if (!context.registry.isAir(context.world.get(x + dx, surface + 1, z + dz))) continue;
            if (!context.registry.state(context.world.get(x + dx, surface, z + dz)).has(kStateFullCollision)) continue;
            context.world.set(x + dx, surface + 1, z + dz, root);
            ++placed;
        }
    }
    return placed > 0;
}

// BambooFeature: a stalk of bamboo, 1 to 16 tall, on the ground of a bamboo jungle.
bool placeBamboo(Context& context, int x, int y, int z) {
    const Block bamboo = context.registry.parse("bamboo").value_or(Block::Air);
    if (bamboo == Block::Air) return false;
    if (!replaceable(context.registry, context.world.get(x, y, z))) return false;
    const int height = 1 + context.random.nextInt(16);
    for (int i = 0; i < height; ++i) {
        if (!replaceable(context.registry, context.world.get(x, y + i, z))) break;
        context.world.set(x, y + i, z, bamboo);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Ores (AbstractOreFeature / OreFeature / ScatteredOreFeature, 26.3)
//
// A vein's blocks are the blocks its `targets` rule tests accept (stone and deepslate, each with its own height band),
// so the ore a seed has is this loop's drawn angle, line and blob radii and nothing else. Every draw below is the
// game's, in the game's order: a drop of one of them and every later ore of the chunk moves.

// Mth.sin / Mth.cos: the game's 65536-entry sine table (SIN[i] = (float)Math.sin(i / 10430.378350470453)), not libm.
// OreFeature.doPlace reads it for each blob's radius, so a libm sine would place a slightly different vein.
const float* sinTable() {
    static const std::array<float, 65536> table = [] {
        std::array<float, 65536> values{};
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = static_cast<float>(std::sin(static_cast<double>(i) / 10430.378350470453));
        return values;
    }();
    return table.data();
}
float mthSinF(double angle) {
    return sinTable()[static_cast<std::uint32_t>(static_cast<std::int64_t>(angle * 10430.378350470453)) & 65535u];
}
// Mth.ceil(float) / Mth.floor(float)
int mthCeilF(float value) { return worldgen::javaD2I(std::ceil(static_cast<double>(value))); }
int mthFloorF(float value) { return worldgen::javaD2I(std::floor(static_cast<double>(value))); }
// Mth.lerp(double, double, double)
double lerpD(double t, double a, double b) { return a + t * (b - a); }

struct OreTarget {
    BlockPredicate target;
    Block state = Block::Air;
};

// The `targets` of an ore feature: which block each state may replace.
std::vector<OreTarget> oreTargets(Context& context, const nlohmann::json& config) {
    std::vector<OreTarget> out;
    const auto targets = config.find("targets");
    if (targets == config.end() || !targets->is_array()) return out;
    for (const auto& entry : *targets) {
        if (!entry.is_object()) continue;
        OreTarget target;
        const auto rule = entry.find("target");
        if (rule != entry.end()) target.target = parsePredicate(*rule);
        resolvePredicateStates(target.target, context.registry);
        const auto state = entry.find("state");
        if (state != entry.end()) target.state = stateOf(*state, context.registry, context.random);
        if (target.state != Block::Air && target.target.kind != BlockPredicate::Kind::Unsupported) out.push_back(target);
    }
    return out;
}

// A block next to the vein: a chunk outside this one reads as rock, not as air (the game sees its neighbour chunk;
// this port has one chunk at a time, and reading the seam as rock is the choice that leaves an ore at the border
// rather than throwing it away as air-exposed).
bool neighbourIsAir(Context& context, int x, int y, int z) {
    if (y < context.bounds.minY || y >= context.bounds.minY + context.bounds.height) return false;  // (the edge of the world)
    if (!context.world.inside(x, z)) return false;
    return context.registry.isAir(context.world.get(x, y, z));
}

// AbstractOreFeature.canPlaceOre: the target rule accepts the block, and the vein's discard_chance_on_air_exposure roll
// did not throw it away for touching air. The roll is drawn before the air test, as the game draws it.
bool oreCanPlace(Context& context, const OreTarget& target, int x, int y, int z, float discardChance) {
    if (!testPredicate(target.target, context, x, y, z)) return false;
    // AbstractOreFeature.shouldSkipAirCheck: a chance outside (0,1) skips the check without a draw.
    bool skipAirCheck = true;
    if (discardChance > 0.0f && discardChance < 1.0f) skipAirCheck = context.random.nextFloat() >= discardChance;
    if (skipAirCheck) return true;
    static constexpr int kOffsets[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    for (const auto& offset : kOffsets) {
        if (neighbourIsAir(context, x + offset[0], y + offset[1], z + offset[2])) return false;
    }
    return true;
}

// OreFeature.doPlace: the vein's line from (x1, y1, z1) to (x2, y2, z2), one blob per step, each blob a ball of the
// radius the sine gives; a blob swallowed by a bigger neighbour is dropped, and the rest fill the rock their targets
// accept.
bool oreDoPlace(Context& context, const std::vector<OreTarget>& targets, int size, float discardChance, double x1, double x2, double y1, double y2,
                double z1, double z2, int minX, int minY, int minZ, int width, int height) {
    std::vector<bool> visited(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(width), false);
    std::vector<double> nodes(static_cast<std::size_t>(size) * 4, 0.0);  // x, y, z, radius
    for (int i = 0; i < size; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(size);
        const double radius = (static_cast<double>(mthSinF(static_cast<double>(3.1415927f * t)) + 1.0f) *
                                   (context.random.nextDouble() * static_cast<double>(size) / 16.0) +
                               1.0) /
                              2.0;
        nodes[static_cast<std::size_t>(i) * 4 + 0] = lerpD(static_cast<double>(t), x1, x2);
        nodes[static_cast<std::size_t>(i) * 4 + 1] = lerpD(static_cast<double>(t), y1, y2);
        nodes[static_cast<std::size_t>(i) * 4 + 2] = lerpD(static_cast<double>(t), z1, z2);
        nodes[static_cast<std::size_t>(i) * 4 + 3] = radius;
    }
    // OreFeature.doPlace, the pass that drops the small blobs swallowed by a bigger one.
    for (int i = 0; i < size - 1; ++i) {
        if (nodes[static_cast<std::size_t>(i) * 4 + 3] <= 0.0) continue;
        for (int j = i + 1; j < size; ++j) {
            if (nodes[static_cast<std::size_t>(j) * 4 + 3] <= 0.0) continue;
            const double dx = nodes[static_cast<std::size_t>(i) * 4 + 0] - nodes[static_cast<std::size_t>(j) * 4 + 0];
            const double dy = nodes[static_cast<std::size_t>(i) * 4 + 1] - nodes[static_cast<std::size_t>(j) * 4 + 1];
            const double dz = nodes[static_cast<std::size_t>(i) * 4 + 2] - nodes[static_cast<std::size_t>(j) * 4 + 2];
            const double dr = nodes[static_cast<std::size_t>(i) * 4 + 3] - nodes[static_cast<std::size_t>(j) * 4 + 3];
            if (dr * dr > dx * dx + dy * dy + dz * dz) {
                if (dr > 0.0) nodes[static_cast<std::size_t>(j) * 4 + 3] = -1.0;
                else nodes[static_cast<std::size_t>(i) * 4 + 3] = -1.0;
            }
        }
    }
    int placed = 0;
    for (int i = 0; i < size; ++i) {
        const double radius = nodes[static_cast<std::size_t>(i) * 4 + 3];
        if (radius < 0.0) continue;
        const double cx = nodes[static_cast<std::size_t>(i) * 4 + 0];
        const double cy = nodes[static_cast<std::size_t>(i) * 4 + 1];
        const double cz = nodes[static_cast<std::size_t>(i) * 4 + 2];
        const int fromX = std::max(worldgen::javaFloor(cx - radius), minX);
        const int fromY = std::max(worldgen::javaFloor(cy - radius), minY);
        const int fromZ = std::max(worldgen::javaFloor(cz - radius), minZ);
        const int toX = std::max(worldgen::javaFloor(cx + radius), fromX);
        const int toY = std::max(worldgen::javaFloor(cy + radius), fromY);
        const int toZ = std::max(worldgen::javaFloor(cz + radius), fromZ);
        for (int bx = fromX; bx <= toX; ++bx) {
            const double dx = (static_cast<double>(bx) + 0.5 - cx) / radius;
            if (dx * dx >= 1.0) continue;
            for (int by = fromY; by <= toY; ++by) {
                const double dy = (static_cast<double>(by) + 0.5 - cy) / radius;
                if (dx * dx + dy * dy >= 1.0) continue;
                for (int bz = fromZ; bz <= toZ; ++bz) {
                    const double dz = (static_cast<double>(bz) + 0.5 - cz) / radius;
                    if (dx * dx + dy * dy + dz * dz >= 1.0) continue;
                    if (by < context.bounds.minY || by >= context.bounds.minY + context.bounds.height) continue;
                    // (a cell of the neighbouring chunk: dropped on write -- that chunk makes its own side of the seam --
                    // and it reads as air here, so no target rule accepts it and no draw is owed to it)
                    if (!context.world.inside(bx, bz)) continue;
                    const std::size_t index = static_cast<std::size_t>(bx - minX) * static_cast<std::size_t>(width) +
                                              static_cast<std::size_t>(by - minY) +
                                              static_cast<std::size_t>(bz - minZ) * static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
                    if (index >= visited.size() || visited[index]) continue;
                    visited[index] = true;
                    for (const OreTarget& target : targets) {
                        // (canPlaceOre reads the *current* block, which an earlier blob of this vein may have set)
                        if (oreCanPlace(context, target, bx, by, bz, discardChance)) {
                            context.world.set(bx, by, bz, target.state);
                            ++placed;
                            break;
                        }
                    }
                }
            }
        }
    }
    return placed > 0;
}

// OreFeature.place
bool placeOre(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int size = intOf(config, "size", 0);
    const float discardChance = static_cast<float>(config.value("discard_chance_on_air_exposure", 0.0));
    if (size <= 0) return false;
    const std::vector<OreTarget> targets = oreTargets(context, config);
    if (targets.empty()) return false;
    const float angle = context.random.nextFloat() * 3.1415927f;
    const float spread = static_cast<float>(size) / 8.0f;
    const int i = mthCeilF((static_cast<float>(size) / 16.0f * 2.0f + 1.0f) / 2.0f);
    const double x1 = static_cast<double>(x) + std::sin(static_cast<double>(angle)) * static_cast<double>(spread);
    const double x2 = static_cast<double>(x) - std::sin(static_cast<double>(angle)) * static_cast<double>(spread);
    const double z1 = static_cast<double>(z) + std::cos(static_cast<double>(angle)) * static_cast<double>(spread);
    const double z2 = static_cast<double>(z) - std::cos(static_cast<double>(angle)) * static_cast<double>(spread);
    const double y1 = static_cast<double>(y + context.random.nextInt(3) - 2);
    const double y2 = static_cast<double>(y + context.random.nextInt(3) - 2);
    const int minX = x - mthCeilF(spread) - i;
    const int minY = y - 2 - i;
    const int minZ = z - mthCeilF(spread) - i;
    const int width = 2 * (mthCeilF(spread) + i);
    const int height = 2 * (2 + i);
    for (int bx = minX; bx <= minX + width; ++bx) {
        for (int bz = minZ; bz <= minZ + width; ++bz) {
            // OreFeature.place skips a vein whose bottom is above the column's ocean floor (nothing to replace up there).
            // A column outside this chunk has no heightmap here (the game reads its neighbour chunk's), and asking the
            // generator for one is a whole column's worth of work per ore of every neighbour chunk; the check is taken as
            // passed there instead, which costs a vein that lies entirely over the terrain and changes no block.
            if (!context.world.inside(bx, bz) || minY <= context.world.height(FeatureWorld::OceanFloor, bx, bz)) {
                return oreDoPlace(context, targets, size, discardChance, x1, x2, y1, y2, z1, z2, minX, minY, minZ, width, height);
            }
        }
    }
    return false;
}

// ScatteredOreFeature.place (the ancient debris): a handful of single blocks scattered round the origin, each one
// allowed to be a little further out than the last.
bool placeScatteredOre(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int size = intOf(config, "size", 0);
    const float discardChance = static_cast<float>(config.value("discard_chance_on_air_exposure", 0.0));
    if (size <= 0) return false;
    const std::vector<OreTarget> targets = oreTargets(context, config);
    if (targets.empty()) return false;
    const int count = context.random.nextInt(size + 1);
    for (int i = 0; i < count; ++i) {
        const int range = std::min(i, 7);
        // ScatteredOreFeature.getRandomPlacementInOneAxisRelativeToOrigin: Math.round((nextFloat - nextFloat) * range),
        // two draws each, x then y then z.
        const auto offset = [&context, range]() {
            const float value = (context.random.nextFloat() - context.random.nextFloat()) * static_cast<float>(range);
            return mthFloorF(value + 0.5f);  // Math.round(float)
        };
        const int px = x + offset(), py = y + offset(), pz = z + offset();
        for (const OreTarget& target : targets) {
            if (oreCanPlace(context, target, px, py, pz, discardChance)) {
                context.world.set(px, py, pz, target.state);
                break;
            }
        }
    }
    return true;
}

// MultifaceGrowthFeature (glow lichen, 26.3): a face of a block that can hold it, found by looking at the four walls,
// the floor and the ceiling round the position. The six directions are Direction's own order (DOWN, UP, NORTH, SOUTH,
// WEST, EAST) and the block's properties carry their names.
struct GrowthFace {
    int dx, dy, dz;
    const char* property;
};
constexpr GrowthFace kGrowthFaces[6] = {{0, -1, 0, "down"}, {0, 1, 0, "up"}, {0, 0, -1, "north"}, {0, 0, 1, "south"}, {-1, 0, 0, "west"}, {1, 0, 0, "east"}};

// Util.shuffle: Fisher-Yates from the end down, one nextInt per step (the draws are the game's).
void shuffleDirections(std::vector<int>& dirs, DecorationRandom& random) {
    for (std::size_t i = dirs.size(); i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)));
        std::swap(dirs[i - 1], dirs[j]);
    }
}

bool isAirOrWater(Context& context, Block block) {
    const StateInfo& info = context.registry.state(block);
    return info.has(kStateAir) || info.has(kStateWater);
}

// MultifaceGrowthFeature.placeGrowthIfPossible: the first direction whose neighbour is one of `can_be_placed_on` takes
// the growth, with its face toward that neighbour set.
bool placeGrowthIfPossible(Context& context, Block growth, const std::vector<std::string>& canBePlacedOn, int x, int y, int z,
                           const std::vector<int>& dirs) {
    const std::string& growthName = context.registry.type(growth).name;
    for (const int dir : dirs) {
        const GrowthFace& face = kGrowthFaces[dir];
        const int sx = x + face.dx, sy = y + face.dy, sz = z + face.dz;
        const Block support = context.world.get(sx, sy, sz);
        bool allowed = false;
        for (const std::string& name : canBePlacedOn) allowed = allowed || context.registry.type(support).name == name;
        if (!allowed) continue;
        const Block here = context.world.get(x, y, z);
        Block state = growth;
        if (context.registry.type(here).name == growthName) {
            state = here;  // (an existing patch keeps its faces)
        } else if (context.registry.state(here).has(kStateWater)) {
            state = context.registry.with(growth, "waterlogged", "true");
        }
        // MultifaceBlock.isValidStateForPlacement: the neighbour must have a full face toward this position. This port
        // reads that as a full collision cube (a slab or stairs would answer differently for some faces).
        if (!context.registry.state(support).has(kStateFullCollision)) return false;
        context.world.set(x, y, z, context.registry.with(state, face.property, "true"));
        // MultifaceGrowthFeature then spreads a patch from the new growth with chance_of_spreading (0.5): that spread
        // (MultifaceSpreader: its own direction shuffles and its own placements) is not ported yet, so a glow lichen is
        // one block here where the game grows a patch. The roll is still drawn so this feature's later draws are close.
        (void)context.random.nextFloat();
        return true;
    }
    return false;
}

bool placeMultifaceGrowth(Context& context, const nlohmann::json& config, int x, int y, int z) {
    if (!isAirOrWater(context, context.world.get(x, y, z))) return false;
    const std::string blockName = config.value("block", std::string());
    const Block growth = blockName.empty() ? Block::Air : context.registry.parse(blockName).value_or(Block::Air);
    if (growth == Block::Air) return false;
    std::vector<std::string> canBePlacedOn;
    if (const auto list = config.find("can_be_placed_on"); list != config.end() && list->is_array()) {
        for (const auto& entry : *list) {
            if (entry.is_string()) {
                std::string name = entry.get<std::string>();
                if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
                canBePlacedOn.push_back(name);
            }
        }
    }
    if (canBePlacedOn.empty()) return false;
    const int searchRange = std::clamp(intOf(config, "search_range", 10), 1, 64);
    // MultifaceGrowthFeature.validDirections: the ceiling, then the floor, then the four walls in the plane's order.
    std::vector<int> dirs;
    if (config.value("can_place_on_ceiling", true)) dirs.push_back(1);
    if (config.value("can_place_on_floor", true)) dirs.push_back(0);
    if (config.value("can_place_on_wall", true)) {
        dirs.push_back(2);
        dirs.push_back(5);
        dirs.push_back(3);
        dirs.push_back(4);
    }
    if (dirs.empty()) return false;
    shuffleDirections(dirs, context.random);
    if (placeGrowthIfPossible(context, growth, canBePlacedOn, x, y, z, dirs)) return true;
    const std::string& growthName = context.registry.type(growth).name;
    for (const int dir : dirs) {
        const GrowthFace& face = kGrowthFaces[dir];
        // getShuffledDirectionsExcept(random, direction.getOpposite()): (DOWN/UP, NORTH/SOUTH, WEST/EAST differ in the
        // low bit, so the opposite is the neighbour in this table).
        std::vector<int> except;
        for (const int other : dirs) {
            if (other != (dir ^ 1)) except.push_back(other);
        }
        shuffleDirections(except, context.random);
        for (int step = 0; step < searchRange; ++step) {
            // (the game sets the position from the origin on every step rather than walking on; copied as it is)
            const int px = x + face.dx, py = y + face.dy, pz = z + face.dz;
            const Block there = context.world.get(px, py, pz);
            if (!isAirOrWater(context, there) && context.registry.type(there).name != growthName) break;
            if (placeGrowthIfPossible(context, growth, canBePlacedOn, px, py, pz, except)) return true;
        }
    }
    return false;
}

}  // namespace

bool placeConfiguredType(Context& context, std::string_view type, const nlohmann::json& doc, int x, int y, int z) {
    if (type == "minecraft:tree") return placeTree(context, doc, x, y, z);
    if (type == "minecraft:simple_block") return placeSimpleBlock(context, doc, x, y, z);
    if (type == "minecraft:block_column") return placeBlockColumn(context, doc, x, y, z);
    if (type == "minecraft:block_pile") return placeBlockPile(context, doc, x, y, z);
    if (type == "minecraft:disk") return placeDisk(context, doc, x, y, z);
    if (type == "minecraft:spring_feature") return placeSpring(context, doc, x, y, z);
    if (type == "minecraft:huge_brown_mushroom") return placeHugeMushroom(context, doc, x, y, z, false);
    if (type == "minecraft:huge_red_mushroom") return placeHugeMushroom(context, doc, x, y, z, true);
    if (type == "minecraft:block_blob") return placeBlockBlob(context, doc, x, y, z);
    if (type == "minecraft:freeze_top_layer") return placeFreezeTopLayer(context, x >> 4, z >> 4);
    if (type == "minecraft:root_system") return placeRootSystem(context, doc, x, y, z);
    if (type == "minecraft:bamboo") return placeBamboo(context, x, y, z);
    if (type == "minecraft:ore") return placeOre(context, doc, x, y, z);
    if (type == "minecraft:scattered_ore") return placeScatteredOre(context, doc, x, y, z);
    if (type == "minecraft:multiface_growth") return placeMultifaceGrowth(context, doc, x, y, z);
    if (type == "minecraft:no_op") return false;
    if (type == "minecraft:random_selector") {
        // RandomSelectorFeature: one roll, then the entries in order against their chances, else the default.
        float roll = context.random.nextFloat();
        const auto features = doc.find("features");
        if (features != doc.end() && features->is_array()) {
            for (const auto& entry : *features) {
                const float chance = entry.value("chance", 0.0f);
                if (roll < chance) {
                    const auto feature = entry.find("feature");
                    return feature != entry.end() && placeInline(context, *feature, x, y, z);
                }
                roll -= chance;
            }
        }
        const auto fallback = doc.find("default");
        return fallback != doc.end() && placeInline(context, *fallback, x, y, z);
    }
    if (type == "minecraft:weighted_random_selector") {
        // WeightedRandomSelectorFeature: one entry picked by weight (Util.getRandom over the weighted list).
        const auto features = doc.find("features");
        if (features == doc.end() || !features->is_array() || features->empty()) return false;
        int total = 0;
        for (const auto& entry : *features) total += std::max(1, entry.value("weight", 1));
        int pick = context.random.nextInt(total);
        for (const auto& entry : *features) {
            pick -= std::max(1, entry.value("weight", 1));
            if (pick < 0) {
                const auto data = entry.find("data");
                return data != entry.end() && placeInline(context, *data, x, y, z);
            }
        }
        return false;
    }
    if (type == "minecraft:simple_random_selector") {
        const auto features = doc.find("features");
        if (features == doc.end() || !features->is_array() || features->empty()) return false;
        const std::size_t pick = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(features->size())));
        return placeInline(context, (*features)[pick], x, y, z);
    }
    if (type == "minecraft:random_boolean_selector") {
        const auto feature = doc.find(doc.value("value", true) ? "feature_true" : "feature_false");
        return feature != doc.end() && placeInline(context, *feature, x, y, z);
    }
    if (type == "minecraft:sequence") {
        bool any = false;
        const auto features = doc.find("features");
        if (features != doc.end() && features->is_array()) {
            for (const auto& entry : *features) any = placeInline(context, entry, x, y, z) || any;
        }
        return any;
    }
    return false;
}

bool placeConfigured(Context& context, const ConfiguredFeature& feature, int x, int y, int z) {
    if (!feature.supported || !feature.doc) return false;
    return placeConfiguredType(context, feature.type, *feature.doc, x, y, z);
}

}  // namespace features
}  // namespace falcon
