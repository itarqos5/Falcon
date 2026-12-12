#include "features_internal.hpp"

#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace falcon {
namespace features {
namespace {

int intOf(const nlohmann::json& j, const char* key, int fallback) {
    const auto it = j.find(key);
    return it == j.end() || !it->is_number() ? fallback : it->get<int>();
}
bool boolOf(const nlohmann::json& j, const char* key, bool fallback) {
    const auto it = j.find(key);
    return it == j.end() || !it->is_boolean() ? fallback : it->get<bool>();
}

IntProvider providerAt(const nlohmann::json& j, const char* key, int fallback = 0) {
    const auto it = j.find(key);
    if (it == j.end()) {
        IntProvider constant;
        constant.min = constant.max = fallback;
        return constant;
    }
    if (it->is_number()) {
        IntProvider constant;
        constant.min = constant.max = it->get<int>();
        return constant;
    }
    return parseIntProvider(*it);
}

struct Attachment {
    int x = 0, y = 0, z = 0;
    int radiusOffset = 0;
    bool doubleTrunk = false;
};

enum class Foliage : std::uint8_t { Blob, Fancy, Acacia, DarkOak, Jungle, Spruce, Pine, MegaPine, Bush, RandomSpread };

struct Tree {
    Context& context;
    const nlohmann::json& config;
    Block trunk = Block::Air, foliage = Block::Air;
    bool ignoreVines = true;
    int minClipped = -1;  // -1: the size has no minimum clipped height
    std::vector<std::array<int, 3>> logs{}, leaves{};  // what was written (the decorators read them)

    [[nodiscard]] DecorationRandom& random() { return context.random; }
    [[nodiscard]] bool valid(int x, int y, int z) const {
        // TreeFeature.validTreePos: air or replaceable by trees.
        const Block block = context.world.get(x, y, z);
        if (context.registry.isAir(block)) return true;
        return context.tags.contains("minecraft:replaceable_by_trees", context.registry.state(block).block);
    }
    [[nodiscard]] bool isFree(int x, int y, int z) const {
        // TrunkPlacer.isFree: a tree position, or a log (a trunk may pass through another tree's logs).
        if (valid(x, y, z)) return true;
        const Block block = context.world.get(x, y, z);
        return context.tags.contains("minecraft:logs", context.registry.state(block).block);
    }
    [[nodiscard]] bool isVine(int x, int y, int z) const {
        const Block block = context.world.get(x, y, z);
        return context.registry.type(block).name == "vine";
    }
    bool placeLog(int x, int y, int z) {
        if (!valid(x, y, z)) return false;
        context.world.set(x, y, z, trunk);
        logs.push_back({x, y, z});
        return true;
    }
    bool placeLogIfFree(int x, int y, int z) {
        if (!isFree(x, y, z)) return false;
        return placeLog(x, y, z);
    }
    // FoliagePlacer.tryPlaceLeaf: not on a leaf that is kept by hand, then a tree position.
    bool tryPlaceLeaf(int x, int y, int z) {
        const Block here = context.world.get(x, y, z);
        if (context.registry.get(here, "persistent") == "true") return false;
        if (!valid(x, y, z)) return false;
        context.world.set(x, y, z, foliage);
        leaves.push_back({x, y, z});
        return true;
    }
    // FeatureSize.getSizeAtHeight
    [[nodiscard]] int sizeAtHeight(int height, int current) const {
        const auto& min = config.contains("minimum_size") ? config["minimum_size"] : config;
        const std::string type = min.value("type", std::string("minecraft:two_layers_feature_size"));
        if (type == "minecraft:three_layers_feature_size") {
            const int limit = intOf(min, "limit", 1);
            const int upperLimit = intOf(min, "upper_limit", 1);
            if (current < limit) return intOf(min, "lower_size", 0);
            if (current >= height - upperLimit) return intOf(min, "upper_size", 1);
            return intOf(min, "middle_size", 1);
        }
        const int limit = intOf(min, "limit", 1);
        return current < limit ? intOf(min, "lower_size", 0) : intOf(min, "upper_size", 1);
    }
    // TreeFeature.getMaxFreeTreeHeight
    [[nodiscard]] int maxFreeHeight(int height, int x, int y, int z) const {
        for (int dy = 0; dy <= height + 1; ++dy) {
            const int size = sizeAtHeight(height, dy);
            for (int dx = -size; dx <= size; ++dx) {
                for (int dz = -size; dz <= size; ++dz) {
                    const int px = x + dx, py = y + dy, pz = z + dz;
                    if (!isFree(px, py, pz) || (!ignoreVines && isVine(px, py, pz))) return dy - 2;
                }
            }
        }
        return height;
    }
};

// FoliagePlacer.shouldSkipLocation (through shouldSkipLocationSigned: a 2 x 2 trunk folds the negative side in).
bool skipLocation(Foliage kind, DecorationRandom& random, int dx, int y, int dz, int radius, bool doubleTrunk) {
    const int adx = doubleTrunk ? std::min(std::abs(dx), std::abs(dx - 1)) : std::abs(dx);
    const int adz = doubleTrunk ? std::min(std::abs(dz), std::abs(dz - 1)) : std::abs(dz);
    (void)y;
    switch (kind) {
        case Foliage::Blob:  // BlobFoliagePlacer: the four corners, at random (and always radius 1)
            return adx == radius && adz == radius && (radius == 1 || random.nextInt(2) == 0);
        case Foliage::Fancy:  // FancyFoliagePlacer: a circle
            return std::pow(static_cast<float>(adx) + 0.5f, 2.0f) + std::pow(static_cast<float>(adz) + 0.5f, 2.0f) > static_cast<float>(radius * radius);
        case Foliage::Acacia:  // AcaciaFoliagePlacer: at the layer of the trunk, wide; on the layers below, the corners
            if (y == 0) return (adx > 1 || adz > 1) && (adx != 0 && adz != 0);
            return adx == radius && adz == radius && radius > 0;
        case Foliage::DarkOak:  // DarkOakFoliagePlacer
            if (y == -1) return adx == radius && adz == radius;
            if (y == 1) return adx + adz > radius * 2 - 2;
            return false;
        case Foliage::Jungle:  // MegaJungleFoliagePlacer: a rounded square
        case Foliage::MegaPine:
            return adx + adz >= 7 || adx * adx + adz * adz > radius * radius;
        case Foliage::Spruce:  // SpruceFoliagePlacer / PineFoliagePlacer: the corners of a square
        case Foliage::Pine:
            return adx == radius && adz == radius && radius > 0;
        case Foliage::Bush:  // BushFoliagePlacer: a cross that widens downward
            return adx == radius && adz == radius;
        case Foliage::RandomSpread:
            return false;  // (not used: the leaves are scattered, not laid in rows)
    }
    return false;
}

// FoliagePlacer.placeLeavesRow
void placeLeavesRow(Tree& tree, Foliage kind, int x, int y, int z, int radius, int yOffset, bool doubleTrunk) {
    const int extra = doubleTrunk ? 1 : 0;
    for (int dz = -radius; dz <= radius + extra; ++dz) {
        for (int dx = -radius; dx <= radius + extra; ++dx) {
            if (skipLocation(kind, tree.random(), dx, yOffset, dz, radius, doubleTrunk)) continue;
            tree.tryPlaceLeaf(x + dx, y + yOffset, z + dz);
        }
    }
}

// The foliage placers. Each one reads its own numbers out of the tree's `foliage_placer` and draws them in the game's
// order (the round of draws matters: the next tree of the chunk follows).
void createFoliage(Tree& tree, const Attachment& attachment, int foliageHeight, int radius) {
    const auto& config = tree.config;
    const auto& placer = config.contains("foliage_placer") ? config["foliage_placer"] : config;
    const std::string type = placer.value("type", std::string("minecraft:blob_foliage_placer"));
    const int offset = providerAt(placer, "offset", 0).sample(tree.random());
    const int foliageOffset = 0;  // (the attachment's own; none of this data uses one)
    (void)foliageOffset;
    const int ax = attachment.x, ay = attachment.y + offset, az = attachment.z;
    if (type == "minecraft:blob_foliage_placer") {
        const int layers = foliageHeight;
        for (int layer = 0; layer >= -layers; --layer) {
            const int r = std::max(0, radius + attachment.radiusOffset - 1 - layer / 2);
            placeLeavesRow(tree, Foliage::Blob, ax, ay, az, r, layer, attachment.doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:fancy_foliage_placer") {
        for (int layer = 0; layer >= -foliageHeight; --layer) {
            const int r = radius + ((layer != 0 && layer != -foliageHeight) ? 1 : 0);
            placeLeavesRow(tree, Foliage::Fancy, ax, ay, az, r, layer, attachment.doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:acacia_foliage_placer") {
        placeLeavesRow(tree, Foliage::Acacia, ax, ay, az, radius + attachment.radiusOffset - 1, -1 - foliageHeight, attachment.doubleTrunk);
        placeLeavesRow(tree, Foliage::Acacia, ax, ay, az, std::max(0, radius - 1), -foliageHeight, attachment.doubleTrunk);
        placeLeavesRow(tree, Foliage::Acacia, ax, ay, az, radius + attachment.radiusOffset - 1, 0, attachment.doubleTrunk);
        return;
    }
    if (type == "minecraft:dark_oak_foliage_placer") {
        if (attachment.doubleTrunk) {
            placeLeavesRow(tree, Foliage::DarkOak, ax, ay, az, radius + 2, -1, true);
            placeLeavesRow(tree, Foliage::DarkOak, ax, ay, az, radius + 3, 0, true);
            placeLeavesRow(tree, Foliage::DarkOak, ax, ay, az, radius + 2, 1, true);
            if (tree.random().nextBoolean()) placeLeavesRow(tree, Foliage::DarkOak, ax, ay, az, radius + 2, -2, true);
        } else {
            placeLeavesRow(tree, Foliage::DarkOak, ax, ay, az, radius + 2, -1, false);
            placeLeavesRow(tree, Foliage::DarkOak, ax, ay, az, radius + 1, 0, false);
        }
        return;
    }
    if (type == "minecraft:jungle_foliage_placer") {
        const int height = attachment.doubleTrunk ? foliageHeight : 1 + tree.random().nextInt(2);
        for (int layer = 0; layer >= -(height + foliageOffset); --layer) {
            const int r = radius + attachment.radiusOffset + 1 - layer;
            placeLeavesRow(tree, Foliage::Jungle, ax, ay, az, r, layer, attachment.doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:spruce_foliage_placer") {
        int r = tree.random().nextInt(2);
        int current = 1;
        int last = 0;
        for (int layer = 0; layer >= -(foliageHeight + foliageOffset); --layer) {
            placeLeavesRow(tree, Foliage::Spruce, ax, ay, az, r, layer, attachment.doubleTrunk);
            if (r >= current) {
                r = last;
                last = 1;
                current = std::min(current + 1, radius + attachment.radiusOffset);
            } else {
                ++r;
            }
        }
        return;
    }
    if (type == "minecraft:pine_foliage_placer") {
        int r = 0;
        for (int layer = 0; layer >= -(foliageHeight + foliageOffset); --layer) {
            placeLeavesRow(tree, Foliage::Pine, ax, ay, az, r, layer, attachment.doubleTrunk);
            if (r >= 1 && layer == -(foliageHeight + foliageOffset) + 1) {
                --r;
            } else if (r < radius + attachment.radiusOffset) {
                ++r;
            }
        }
        return;
    }
    if (type == "minecraft:mega_pine_foliage_placer") {
        int last = 0;
        const int span = std::max(1, foliageHeight + foliageOffset);
        for (int y = ay - span; y <= ay; ++y) {
            const int fromTop = ay - y;
            const int r = radius + attachment.radiusOffset + static_cast<int>(std::floor(static_cast<float>(fromTop) / static_cast<float>(span) * 3.5f));
            const int use = (fromTop > 0 && r == last && (y & 1) == 0) ? r + 1 : r;
            placeLeavesRow(tree, Foliage::MegaPine, ax, y, az, use, 0, attachment.doubleTrunk);
            last = r;
        }
        return;
    }
    if (type == "minecraft:bush_foliage_placer") {
        for (int layer = 0; layer >= -(foliageHeight + foliageOffset); --layer) {
            const int r = radius + attachment.radiusOffset - 1 - layer;
            placeLeavesRow(tree, Foliage::Bush, ax, ay, az, r, layer, attachment.doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:random_spread_foliage_placer") {
        const int attempts = intOf(placer, "leaf_placement_attempts", 0);
        for (int i = 0; i < attempts; ++i) {
            const int dx = tree.random().nextInt(radius) - tree.random().nextInt(radius);
            const int dy = tree.random().nextInt(foliageHeight) - tree.random().nextInt(foliageHeight);
            const int dz = tree.random().nextInt(radius) - tree.random().nextInt(radius);
            tree.tryPlaceLeaf(attachment.x + dx, attachment.y + dy, attachment.z + dz);
        }
        return;
    }
    // cherry_foliage_placer and poplar_foliage_placer: the five-row crown without the hanging leaves they add.
    for (int layer = 0; layer >= -(foliageHeight + foliageOffset); --layer) {
        const int r = radius + attachment.radiusOffset - 1 - layer;
        placeLeavesRow(tree, Foliage::Blob, ax, ay, az, r, layer, attachment.doubleTrunk);
    }
}

}  // namespace

bool placeTree(Context& context, const nlohmann::json& config, int x, int y, int z) {
    Tree tree{context, config};
    const auto trunkProvider = config.find("trunk_provider");
    const auto foliageProvider = config.find("foliage_provider");
    if (trunkProvider == config.end() || foliageProvider == config.end()) return false;
    tree.trunk = stateOf(*trunkProvider, context.registry, context.random);
    tree.foliage = stateOf(*foliageProvider, context.registry, context.random);
    static const bool trace = std::getenv("FALCON_FEATURE_TRACE") != nullptr;
    if (trace && !context.nearOnly) {
        std::fprintf(stderr, "[tree] at %d,%d,%d trunk %s foliage %s\n", x, y, z, context.registry.describe(tree.trunk).c_str(), context.registry.describe(tree.foliage).c_str());
    }
    if (tree.trunk == Block::Air || tree.foliage == Block::Air) return false;
    tree.ignoreVines = boolOf(config, "ignore_vines", false);
    if (config.contains("minimum_size") && config["minimum_size"].contains("min_clipped_height")) {
        tree.minClipped = config["minimum_size"]["min_clipped_height"].get<int>();
    }
    const auto& trunkPlacer = config.contains("trunk_placer") ? config["trunk_placer"] : config;
    const auto& foliagePlacer = config.contains("foliage_placer") ? config["foliage_placer"] : config;
    const std::string trunkType = trunkPlacer.value("type", std::string("minecraft:straight_trunk_placer"));
    const std::string foliageType = foliagePlacer.value("type", std::string("minecraft:blob_foliage_placer"));

    // TrunkPlacer.getTreeHeight
    const int baseHeight = intOf(trunkPlacer, "base_height", 0);
    const int heightRandA = intOf(trunkPlacer, "height_rand_a", 0);
    const int heightRandB = intOf(trunkPlacer, "height_rand_b", 0);
    int height = baseHeight + context.random.nextInt(heightRandA + 1) + context.random.nextInt(heightRandB + 1);
    // FoliagePlacer.foliageHeight (each placer reads its own; the draws happen in this order).
    int foliageHeight = 0;
    if (foliageType == "minecraft:spruce_foliage_placer") {
        foliageHeight = std::max(4, height - providerAt(foliagePlacer, "trunk_height", 1).sample(context.random));
    } else if (foliageType == "minecraft:pine_foliage_placer") {
        foliageHeight = providerAt(foliagePlacer, "height", 3).sample(context.random);
    } else if (foliageType == "minecraft:mega_pine_foliage_placer") {
        foliageHeight = providerAt(foliagePlacer, "crown_height", 5).sample(context.random);
    } else if (foliageType == "minecraft:acacia_foliage_placer") {
        foliageHeight = 0;
    } else if (foliageType == "minecraft:dark_oak_foliage_placer") {
        foliageHeight = 4;
    } else if (foliageType == "minecraft:random_spread_foliage_placer") {
        foliageHeight = intOf(foliagePlacer, "foliage_height", 2);
    } else {
        foliageHeight = intOf(foliagePlacer, "height", 3);
    }
    if (foliageHeight > height) foliageHeight = height;
    const int trunkHeight = height - foliageHeight;
    (void)trunkHeight;  // (the placers of this data do not read it)
    int radius = providerAt(foliagePlacer, "radius", 0).sample(context.random);
    if (radius < 0) radius = 0;

    const int minY = y, maxY = y + height + 1;
    if (minY < kMinY + 1 || maxY > kMaxY + 1) return false;
    const int free = tree.maxFreeHeight(height, x, y, z);
    if (free < height && (tree.minClipped < 0 || free < tree.minClipped)) return false;
    height = free;

    std::vector<Attachment> attachments;
    // ---- TrunkPlacer.placeTrunk ----
    if (trunkType == "minecraft:dark_oak_trunk_placer") {
        // DarkOakTrunkPlacer: a 2 x 2 trunk that leans one block over its top third, with a wide flat crown and side
        // branches on a ring two blocks out.
        const int ax = x, az = z;
        const int lean = height - context.random.nextInt(4);
        int steps = 2 - context.random.nextInt(3);
        // Direction.Plane.HORIZONTAL.getRandomDirection: the four horizontals in order, one roll.
        static constexpr int kDirs[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
        const int dirIndex = context.random.nextInt(4);
        const int stepX = kDirs[dirIndex][0], stepZ = kDirs[dirIndex][1];
        int cx = ax, cz = az;
        const int top = y + height - 1;
        for (int k = 0; k < height; ++k) {
            if (k >= lean && steps > 0) {
                cx += stepX;
                cz += stepZ;
                --steps;
            }
            const int yy = y + k;
            if (!tree.isFree(cx, yy, cz)) continue;
            tree.placeLog(cx, yy, cz);
            tree.placeLog(cx + 1, yy, cz);
            tree.placeLog(cx, yy, cz + 1);
            tree.placeLog(cx + 1, yy, cz + 1);
        }
        attachments.push_back({cx, top, cz, 0, true});
        for (int dx = -1; dx <= 2; ++dx) {
            for (int dz = -1; dz <= 2; ++dz) {
                const bool inside = dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1;
                if (inside || context.random.nextInt(3) > 0) continue;
                const int branchHeight = context.random.nextInt(3) + 2;
                for (int l = 0; l < branchHeight; ++l) tree.placeLog(ax + dx, top - l - 1, az + dz);
                attachments.push_back({ax + dx, top, az + dz, 0, false});
            }
        }
    } else if (trunkType == "minecraft:giant_trunk_placer" || trunkType == "minecraft:mega_jungle_trunk_placer") {
        // GiantTrunkPlacer: a 2 x 2 trunk whose corners stop one block below the top.
        for (int k = 0; k < height; ++k) {
            tree.placeLogIfFree(x, y + k, z);
            if (k < height - 1) {
                tree.placeLogIfFree(x + 1, y + k, z);
                tree.placeLogIfFree(x + 1, y + k, z + 1);
                tree.placeLogIfFree(x, y + k, z + 1);
            }
        }
        attachments.push_back({x, y + height, z, 0, true});
        if (trunkType == "minecraft:mega_jungle_trunk_placer") {
            // MegaJungleTrunkPlacer: branches in a ring, their ends carrying a crown of their own.
            int branchY = height - 2 - context.random.nextInt(4);
            while (branchY > height / 2) {
                const float angle = context.random.nextFloat() * 6.2831855f;
                int bx = 0, bz = 0;
                for (int k = 0; k < 5; ++k) {
                    bx = static_cast<int>(1.5f + static_cast<float>(std::cos(static_cast<double>(angle))) * static_cast<float>(k));
                    bz = static_cast<int>(1.5f + static_cast<float>(std::sin(static_cast<double>(angle))) * static_cast<float>(k));
                    tree.placeLog(x + bx, y + branchY - 3 + k / 2, z + bz);
                }
                attachments.push_back({x + bx, y + branchY, z + bz, -2, false});
                branchY -= 2 + context.random.nextInt(4);
            }
        }
    } else if (trunkType == "minecraft:forking_trunk_placer") {
        // ForkingTrunkPlacer (the acacia): a trunk that leans for its top `3 - nextInt(3)` blocks and forks in two.
        static constexpr int kDirs[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
        const int firstDir = context.random.nextInt(4);
        const int lean = height - context.random.nextInt(4) - 1;
        int steps = 3 - context.random.nextInt(3);
        int cx = x, cz = z;
        int lastLog = -1;
        for (int k = 0; k < height; ++k) {
            if (k >= lean && steps > 0) {
                cx += kDirs[firstDir][0];
                cz += kDirs[firstDir][1];
                --steps;
            }
            if (tree.placeLog(cx, y + k, cz)) lastLog = y + k + 1;
        }
        if (lastLog >= 0) attachments.push_back({cx, lastLog, cz, 1, false});
        // The second fork, going another way.
        int fx = x, fz = z;
        int secondDir = context.random.nextInt(4);
        if (secondDir == firstDir) secondDir = (secondDir + 1) % 4;
        int forkLean = lean - context.random.nextInt(2) - 1;
        int forkSteps = 1 + context.random.nextInt(3);
        lastLog = -1;
        for (int k = forkLean; k < height && forkSteps > 0; ++k) {
            if (k >= 1) {
                fx += kDirs[secondDir][0];
                fz += kDirs[secondDir][1];
                --forkSteps;
                if (tree.placeLog(fx, y + k, fz)) lastLog = y + k + 1;
            }
        }
        if (lastLog >= 0) attachments.push_back({fx, lastLog, fz, 1, false});
    } else {
        // StraightTrunkPlacer, and the placers this port draws as a straight trunk (fancy, upwards_branching, cherry,
        // bending, poplar): their side branches, roots and hanging leaves are not ported yet.
        for (int k = 0; k < height; ++k) tree.placeLog(x, y + k, z);
        attachments.push_back({x, y + height, z, 0, false});
    }
    // ---- the foliage ----
    for (const Attachment& attachment : attachments) {
        createFoliage(tree, attachment, foliageHeight, radius);
    }
    // ---- the decorators (the ones that change how a tree looks) ----
    const auto decorators = config.find("decorators");
    if (decorators != config.end() && decorators->is_array() && !tree.logs.empty() && !tree.leaves.empty()) {
        for (const auto& decorator : *decorators) {
            const std::string type = decorator.value("type", std::string());
            if (type == "minecraft:trunk_vine" || type == "minecraft:leave_vine") {
                // TrunkVineDecorator / LeaveVineDecorator: a vine hanging under a leaf or beside a log, a quarter of the time
                // (the trunk: a third), down to a random length.
                const auto& positions = type == "minecraft:trunk_vine" ? tree.logs : tree.leaves;
                static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                for (const auto& pos : positions) {
                    if (type == "minecraft:leaf_vine" && context.random.nextInt(4) != 0) continue;
                    if (type == "minecraft:trunk_vine" && context.random.nextInt(3) != 0) continue;
                    for (const auto& side : kSides) {
                        const int vx = pos[0] + side[0], vz = pos[2] + side[1];
                        if (!context.registry.isAir(context.world.get(vx, pos[1], vz))) continue;
                        int length = 1 + context.random.nextInt(4);
                        for (int k = 0; k < length; ++k) {
                            const int vy = pos[1] - 1 - k;
                            if (!context.registry.isAir(context.world.get(vx, vy, vz))) break;
                            context.world.set(vx, vy, vz, context.registry.parse("vine").value_or(Block::Air));
                        }
                    }
                }
            } else if (type == "minecraft:place_on_ground") {
                // PlaceOnGroundTreeDecorator: grass under the crown, on the ground.
                const auto provider = decorator.find("provider");
                if (provider == decorator.end()) continue;
                const Block state = stateOf(*provider, context.registry, context.random);
                if (state == Block::Air) continue;
                for (const auto& pos : tree.logs) {
                    const int surface = context.world.height(FeatureWorld::MotionBlocking, pos[0], pos[2]) - 1;
                    if (surface < kMinY || surface + 1 >= kMaxY) continue;
                    const Block ground = context.world.get(pos[0], surface, pos[2]);
                    if (!context.registry.state(ground).has(kStateFullCollision)) continue;
                    if (!context.registry.isAir(context.world.get(pos[0], surface + 1, pos[2]))) continue;
                    context.world.set(pos[0], surface + 1, pos[2], state);
                }
            } else if (type == "minecraft:alter_ground") {
                // AlterGroundTreeDecorator: podzol under the tree, a 3 x 3 cone.
                const auto provider = decorator.find("provider");
                if (provider == decorator.end()) continue;
                const Block state = stateOf(*provider, context.registry, context.random);
                if (state == Block::Air) continue;
                for (const auto& pos : tree.logs) {
                    const int surface = context.world.height(FeatureWorld::MotionBlocking, pos[0], pos[2]) - 1;
                    if (surface < kMinY || surface >= kMaxY) continue;
                    if (!context.registry.state(context.world.get(pos[0], surface, pos[2])).has(kStateFullCollision)) continue;
                    context.world.set(pos[0], surface, pos[2], state);
                    for (int dx = -1; dx <= 1; ++dx) {
                        for (int dz = -1; dz <= 1; ++dz) {
                            const int s = context.world.height(FeatureWorld::MotionBlocking, pos[0] + dx, pos[2] + dz) - 1;
                            if (s < kMinY || s >= kMaxY) continue;
                            if (!context.registry.state(context.world.get(pos[0] + dx, s, pos[2] + dz)).has(kStateFullCollision)) continue;
                            context.world.set(pos[0] + dx, s, pos[2] + dz, state);
                        }
                    }
                }
            }
            // The rest (beehives, cocoa, pale moss, shelf mushrooms, the creaking heart) need block entities or their own
            // shapes and are not drawn yet.
        }
    }
    return true;
}

}  // namespace features
}  // namespace falcon
