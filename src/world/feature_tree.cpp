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

enum class Foliage : std::uint8_t { Blob, Fancy, Acacia, DarkOak, Jungle, Spruce, Pine, MegaPine, Bush, RandomSpread };

struct Attachment {
    int x = 0, y = 0, z = 0;
    int radiusOffset = 0;
    bool doubleTrunk = false;
    int branchBase = 0;  // FancyTrunkPlacer: the y the branch base starts at (FoliageCoords.getBranchBase)
};

enum class LogAxis : std::uint8_t { Keep, X, Y, Z };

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
    // TrunkPlacer.placeLog with a RotatedPillarBlock.AXIS modifier: a side branch of the big oak lies along its axis.
    bool placeLogAxis(int x, int y, int z, LogAxis axis) {
        if (!valid(x, y, z)) return false;
        Block state = trunk;
        if (axis == LogAxis::X) state = context.registry.with(trunk, "axis", "x");
        else if (axis == LogAxis::Y) state = context.registry.with(trunk, "axis", "y");
        else if (axis == LogAxis::Z) state = context.registry.with(trunk, "axis", "z");
        context.world.set(x, y, z, state);
        logs.push_back({x, y, z});
        return true;
    }
    bool placeLog(int x, int y, int z) { return placeLogAxis(x, y, z, LogAxis::Keep); }
    bool placeLogIfFree(int x, int y, int z) {
        if (!isFree(x, y, z)) return false;
        return placeLog(x, y, z);
    }
    // TreeDecorator.Context.isSet: a leaf this tree placed.
    [[nodiscard]] bool leafAt(int x, int y, int z) const {
        for (const auto& leaf : leaves) {
            if (leaf[0] == x && leaf[1] == y && leaf[2] == z) return true;
        }
        return false;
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

// CherryFoliagePlacer.shouldSkipLocation: the bottom layer keeps its corners only past a roll, and a wide crown has a
// hole at each corner (and, on its diagonal, sometimes another).
bool cherrySkip(DecorationRandom& random, int dx, int yOffset, int dz, int radius, float wideBottomHoleChance, float cornerHoleChance) {
    if (yOffset == -1 && (dx == radius || dz == radius) && random.nextFloat() < wideBottomHoleChance) return true;
    const bool corner = dx == radius && dz == radius;
    if (radius > 2) {
        if (corner) return true;
        return dx + dz > radius * 2 - 2 && random.nextFloat() < cornerHoleChance;
    }
    return corner && random.nextFloat() < cornerHoleChance;
}

void placeCherryRow(Tree& tree, int x, int y, int z, int radius, int yOffset, float wideBottomHoleChance, float cornerHoleChance) {
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            if (cherrySkip(tree.random(), std::abs(dx), yOffset, std::abs(dz), radius, wideBottomHoleChance, cornerHoleChance)) continue;
            tree.tryPlaceLeaf(x + dx, y + yOffset, z + dz);
        }
    }
}

// FoliagePlacer.tryPlaceExtension: a hanging leaf below the row, within seven blocks of it and past the chance roll.
bool tryPlaceExtension(Tree& tree, float chance, int belowX, int belowY, int belowZ, int x, int y, int z) {
    const int distance = std::abs(x - belowX) + std::abs(y - belowY) + std::abs(z - belowZ);
    if (distance >= 7) return false;
    if (tree.random().nextFloat() <= chance) return tree.tryPlaceLeaf(x, y, z);
    return false;
}

// FoliagePlacer.placeLeavesRowWithHangingLeavesBelow (the cherry's hanging leaves): the row, then under its outer ring
// a leaf where the block above is a leaf of this tree, and one more below that past the second roll.
void placeCherryRowWithHangingLeaves(Tree& tree, int x, int y, int z, int radius, int yOffset, bool doubleTrunk, float hangingChance,
                                     float extensionChance, float wideBottomHoleChance, float cornerHoleChance) {
    placeCherryRow(tree, x, y, z, radius, yOffset, wideBottomHoleChance, cornerHoleChance);
    const int extra = doubleTrunk ? 1 : 0;
    const int belowX = x, belowY = y - 1, belowZ = z;  // (center.below(): the row's own base, not the row below)
    static constexpr int kHorizontal[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // NORTH, EAST, SOUTH, WEST
    // getClockWise moves on to the next of these four; its axis direction is positive for EAST and SOUTH.
    static constexpr bool kClockwisePositive[4] = {true, true, false, false};
    for (int dir = 0; dir < 4; ++dir) {
        const int cw = (dir + 1) % 4;
        const int w = kClockwisePositive[dir] ? radius + extra : radius;
        int cx = x + kHorizontal[cw][0] * w - kHorizontal[dir][0] * radius;
        int cy = y + yOffset - 1;
        int cz = z + kHorizontal[cw][1] * w - kHorizontal[dir][1] * radius;
        for (int k = -radius; k < radius + extra; ++k) {
            const bool above = tree.leafAt(cx, cy + 1, cz);  // (cursor.move(UP), undo below)
            if (above && tryPlaceExtension(tree, hangingChance, belowX, belowY, belowZ, cx, cy, cz)) {
                --cy;
                tryPlaceExtension(tree, extensionChance, belowX, belowY, belowZ, cx, cy, cz);
                ++cy;
            }
            cx += kHorizontal[dir][0];
            cz += kHorizontal[dir][1];
        }
    }
}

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
    if (type == "minecraft:cherry_foliage_placer") {
        // CherryFoliagePlacer.createFoliage: the four narrow rows at the top, the wide body below them, and the hanging
        // leaves under the two bottom layers.
        const auto chanceOf = [&placer](const char* key) { return placer.value(key, 0.0f); };
        const float hangingChance = chanceOf("hanging_leaves_chance");
        const float extensionChance = chanceOf("hanging_leaves_extension_chance");
        const float wideBottomHoleChance = chanceOf("wide_bottom_layer_hole_chance");
        const float cornerHoleChance = chanceOf("corner_hole_chance");
        const int bodyRadius = radius + attachment.radiusOffset - 1;
        const int bodyHeight = foliageHeight + foliageOffset;
        placeCherryRow(tree, ax, ay, az, bodyRadius - 2, bodyHeight - 3, wideBottomHoleChance, cornerHoleChance);
        placeCherryRow(tree, ax, ay, az, bodyRadius - 1, bodyHeight - 4, wideBottomHoleChance, cornerHoleChance);
        for (int i = bodyHeight - 5; i >= 0; --i) placeCherryRow(tree, ax, ay, az, bodyRadius, i, wideBottomHoleChance, cornerHoleChance);
        placeCherryRowWithHangingLeaves(tree, ax, ay, az, bodyRadius, -1, attachment.doubleTrunk, hangingChance, extensionChance, wideBottomHoleChance,
                                        cornerHoleChance);
        placeCherryRowWithHangingLeaves(tree, ax, ay, az, bodyRadius - 1, -2, attachment.doubleTrunk, hangingChance, extensionChance, wideBottomHoleChance,
                                        cornerHoleChance);
        return;
    }
    // poplar_foliage_placer, and the placers this port does not have: the five-row crown without the hanging leaves.
    for (int layer = 0; layer >= -(foliageHeight + foliageOffset); --layer) {
        const int r = radius + attachment.radiusOffset - 1 - layer;
        placeLeavesRow(tree, Foliage::Blob, ax, ay, az, r, layer, attachment.doubleTrunk);
    }
}

// TrunkPlacer.placeBelowTrunkBlock: the block a tree stands on becomes soil. 26.3 gives every tree a
// `below_trunk_provider` (minecraft:soil_beneath_tree: dirt unless the block is already dirt, mud, moss or podzol), so a
// trunk on grass leaves a patch of dirt under it.
void placeBelowTrunk(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto provider = config.find("below_trunk_provider");
    if (provider == config.end()) return;
    if (provider->is_string()) {
        if (const auto state = context.registry.parse(provider->get<std::string>())) context.world.set(x, y, z, *state);
        return;
    }
    if (!provider->is_object()) return;
    // A rule_based block state provider: the first rule whose predicate holds gives the block (BlockStateProvider.
    // getOptionalState; no rule means no block).
    const std::string type = provider->value("type", std::string());
    if (type != "minecraft:rule_based") return;
    const auto rules = provider->find("rules");
    if (rules == provider->end() || !rules->is_array()) return;
    for (const auto& rule : *rules) {
        const auto ifTrue = rule.find("if_true");
        if (ifTrue != rule.end()) {
            BlockPredicate predicate = parsePredicate(*ifTrue);
            resolvePredicateStates(predicate, context.registry);
            if (predicate.kind != BlockPredicate::Kind::Unsupported && !testPredicate(predicate, context, x, y, z)) continue;
        }
        const auto thenState = rule.find("then");
        if (thenState != rule.end()) {
            const Block state = stateOf(*thenState, context.registry, context.random);
            if (state != Block::Air) context.world.set(x, y, z, state);
        }
        return;
    }
}

// FancyTrunkPlacer.treeShape: how wide the big oak's crown is at a height.
float fancyTreeShape(int height, int depth) {
    if (static_cast<float>(depth) < static_cast<float>(height) * 0.3f) return -1.0f;
    const float half = static_cast<float>(height) / 2.0f;
    const float rest = half - static_cast<float>(depth);
    float reach = static_cast<float>(std::sqrt(static_cast<double>(half * half - rest * rest)));  // Mth.sqrt(float)
    if (rest == 0.0f) reach = half;
    else if (std::abs(rest) >= half) return 0.0f;
    return reach * 0.5f;
}

// Mth.floor(float)
int mthFloorFloat(float value) { return worldgen::javaD2I(std::floor(static_cast<double>(value))); }

// TrunkPlacer.getLogAxis (FancyTrunkPlacer's own): the axis a branch between two positions runs along.
LogAxis limbAxis(int sx, int sz, int ex, int ez) {
    const int adx = std::abs(ex - sx), adz = std::abs(ez - sz);
    const int longest = std::max(adx, adz);
    if (longest > 0) return adx == longest ? LogAxis::X : LogAxis::Z;
    return LogAxis::Y;
}

// FancyTrunkPlacer.makeLimb: a straight walk from start to end, a log at every step (or only a check that the way is
// free). Steps are the largest axis distance, and every step is floored from a float: the game's own block.
bool makeLimb(Tree& tree, int sx, int sy, int sz, int ex, int ey, int ez, bool placeBlock) {
    if (!placeBlock && sx == ex && sy == ey && sz == ez) return true;
    const int dx = ex - sx, dy = ey - sy, dz = ez - sz;
    const int steps = std::max(std::abs(dx), std::max(std::abs(dy), std::abs(dz)));
    const float fx = steps == 0 ? 0.0f : static_cast<float>(dx) / static_cast<float>(steps);
    const float fy = steps == 0 ? 0.0f : static_cast<float>(dy) / static_cast<float>(steps);
    const float fz = steps == 0 ? 0.0f : static_cast<float>(dz) / static_cast<float>(steps);
    const LogAxis axis = limbAxis(sx, sz, ex, ez);
    for (int j = 0; j <= steps; ++j) {
        const int px = sx + mthFloorFloat(0.5f + static_cast<float>(j) * fx);
        const int py = sy + mthFloorFloat(0.5f + static_cast<float>(j) * fy);
        const int pz = sz + mthFloorFloat(0.5f + static_cast<float>(j) * fz);
        if (placeBlock) tree.placeLogAxis(px, py, pz, axis);
        else if (!tree.isFree(px, py, pz)) return false;
    }
    return true;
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
    // Every placer starts by giving the block under the trunk its soil (placeBelowTrunkBlock), which draws nothing.
    placeBelowTrunk(context, config, x, y - 1, z);
    if (trunkType == "minecraft:fancy_trunk_placer") {
        // FancyTrunkPlacer (the big oak): a straight trunk up to 0.618 of the height, and from the branches' base upward
        // a ring of side branches whose ends each carry a crown of their own, at the height the branch's length allows.
        const int trunkTo = height + 2;
        const int topOffset = worldgen::javaFloor(static_cast<double>(trunkTo) * 0.618);
        const int branchesPerLayer = std::min(1, worldgen::javaFloor(1.382 + std::pow(1.0 * static_cast<double>(trunkTo) / 13.0, 2.0)));
        const int topY = y + topOffset;
        struct Limb {
            int x, y, z, base;
        };
        std::vector<Limb> limbs;
        for (int depth = trunkTo - 5; depth >= 0; --depth) {
            const float shape = fancyTreeShape(trunkTo, depth);
            if (shape < 0.0f) continue;
            for (int i = 0; i < branchesPerLayer; ++i) {
                const double reach = 1.0 * static_cast<double>(shape) * (static_cast<double>(context.random.nextFloat()) + 0.328);
                const double angle = static_cast<double>(context.random.nextFloat()) * 2.0 * 3.141592653589793;
                const int bx = x + worldgen::javaFloor(reach * std::sin(angle) + 0.5);
                const int by = y + depth - 1;
                const int bz = z + worldgen::javaFloor(reach * std::cos(angle) + 0.5);
                if (!makeLimb(tree, bx, by, bz, bx, by + 5, bz, false)) continue;
                const int backX = x - bx, backZ = z - bz;
                const double drop = static_cast<double>(by) - std::sqrt(static_cast<double>(backX * backX + backZ * backZ)) * 0.381;
                const int base = drop > static_cast<double>(topY) ? topY : worldgen::javaD2I(drop);
                if (!makeLimb(tree, x, base, z, bx, by, bz, false)) continue;
                limbs.push_back({bx, by, bz, base});
            }
        }
        // (the first crown sits on the trunk itself, at the branches' own base height)
        limbs.insert(limbs.begin(), {x, y + trunkTo - 5, z, topOffset});
        makeLimb(tree, x, y, z, x, y + topOffset, z, true);
        for (const Limb& limb : limbs) {
            // makeBranches: every crown that is not on the trunk gets a branch drawn to it.
            if (limb.x == x && limb.z == z && limb.y == limb.base) continue;  // (the crown on the trunk itself)
            if (!(static_cast<double>(limb.base - y) >= static_cast<double>(trunkTo) * 0.2)) continue;
            makeLimb(tree, x, limb.base, z, limb.x, limb.y, limb.z, true);
        }
        for (const Limb& limb : limbs) {
            if (!(static_cast<double>(limb.base - y) >= static_cast<double>(trunkTo) * 0.2)) continue;
            attachments.push_back({limb.x, limb.y, limb.z, 0, false, limb.base});
        }
    } else if (trunkType == "minecraft:bending_trunk_placer") {
        // BendingTrunkPlacer: a trunk that bends over in its last blocks, with a crown on every log above
        // min_height_for_leaves and one more on each block of the bend.
        static constexpr int kDirs[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // NORTH, EAST, SOUTH, WEST
        const int dir = context.random.nextInt(4);
        const int bendStart = height - 1;
        int cx = x, cz = z;
        for (int j = 0; j <= bendStart; ++j) {
            if (j + 1 >= bendStart + context.random.nextInt(2)) {
                cx += kDirs[dir][0];
                cz += kDirs[dir][1];
            }
            if (tree.valid(cx, y + j, cz)) tree.placeLog(cx, y + j, cz);
            if (j >= intOf(trunkPlacer, "min_height_for_leaves", 1)) attachments.push_back({cx, y + j, cz, 0, false});
        }
        const int bend = providerAt(trunkPlacer, "bend_length", 1).sample(context.random);
        for (int l = 0; l <= bend; ++l) {
            if (tree.valid(cx, y + bendStart + 1 + l, cz)) tree.placeLog(cx, y + bendStart + 1 + l, cz);
            attachments.push_back({cx, y + bendStart + 1 + l, cz, 0, false});
            cx += kDirs[dir][0];
            cz += kDirs[dir][1];
        }
    } else if (trunkType == "minecraft:cherry_trunk_placer") {
        // CherryTrunkPlacer: one or two side branches out of the upper trunk, each drawn as a walk that leans up and out,
        // and a crown on the top of the trunk when there are three branches.
        static constexpr int kDirs[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // NORTH, EAST, SOUTH, WEST
        const IntProvider firstStarts = providerAt(trunkPlacer, "branch_start_offset_from_top", 0);
        IntProvider secondStarts = firstStarts;
        secondStarts.max = secondStarts.max - 1;  // UniformInt.of(min, max - 1), as the constructor builds it
        const int firstBase = std::max(0, height - 1 + firstStarts.sample(context.random));
        int secondBase = std::max(0, height - 1 + secondStarts.sample(context.random));
        if (secondBase >= firstBase) ++secondBase;
        const int branchCount = providerAt(trunkPlacer, "branch_count", 1).sample(context.random);
        const bool threeBranches = branchCount == 3;
        const bool twoOrMore = branchCount >= 2;
        const int trunkTop = threeBranches ? height : (twoOrMore ? std::max(firstBase, secondBase) + 1 : firstBase + 1);
        for (int i = 0; i < trunkTop; ++i) tree.placeLog(x, y + i, z);
        if (threeBranches) attachments.push_back({x, y + trunkTop, z, 0, false});
        const int dir = context.random.nextInt(4);
        const LogAxis axis = kDirs[dir][0] != 0 ? LogAxis::X : LogAxis::Z;  // the branch direction's own axis
        const auto branch = [&](int branchDir, int startOffset, bool cutShort) {
            // CherryTrunkPlacer.generateBranch
            int cx = x, cy = y + startOffset, cz = z;
            const int endHeight = height - 1 + providerAt(trunkPlacer, "branch_end_offset_from_top", 0).sample(context.random);
            const bool bend = cutShort || endHeight < startOffset;
            const int length = providerAt(trunkPlacer, "branch_horizontal_length", 2).sample(context.random) + (bend ? 1 : 0);
            const int ex = x + kDirs[branchDir][0] * length, ey = y + endHeight, ez = z + kDirs[branchDir][1] * length;
            for (int i = 0; i < (bend ? 2 : 1); ++i) {
                cx += kDirs[branchDir][0];
                cz += kDirs[branchDir][1];
                tree.placeLogAxis(cx, cy, cz, axis);
            }
            while (true) {
                const int distance = std::abs(cx - ex) + std::abs(cy - ey) + std::abs(cz - ez);
                if (distance == 0) {
                    attachments.push_back({ex, ey + 1, ez, 0, false});
                    return;
                }
                const float ratio = static_cast<float>(std::abs(ey - cy)) / static_cast<float>(distance);
                const bool upward = context.random.nextFloat() < ratio;
                if (upward) {
                    ++cy;
                } else {
                    cx += kDirs[branchDir][0];
                    cz += kDirs[branchDir][1];
                }
                tree.placeLogAxis(cx, cy, cz, upward ? LogAxis::Keep : axis);
            }
        };
        branch(dir, firstBase, firstBase < trunkTop - 1);
        if (twoOrMore) branch(dir ^ 2, secondBase, secondBase < trunkTop - 1);  // (N/S and E/W differ in the high bit here)
    } else if (trunkType == "minecraft:upwards_branching_trunk_placer") {
        // UpwardsBranchingTrunkPlacer (the mangrove): a straight trunk whose every log may grow a branch that walks up
        // and out, with a crown at its end and one two blocks below it.
        static constexpr int kDirs[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // NORTH, EAST, SOUTH, WEST
        const float branchChance = static_cast<float>(trunkPlacer.value("place_branch_per_log_probability", 0.0));
        for (int i = 0; i < height; ++i) {
            const int logY = y + i;
            if (tree.placeLog(x, logY, z)) {
                if (i < height - 1 && context.random.nextFloat() < branchChance) {
                    const int dir = context.random.nextInt(4);
                    const int reach = providerAt(trunkPlacer, "extra_branch_length", 0).sample(context.random);
                    const int start = std::max(0, reach - providerAt(trunkPlacer, "extra_branch_length", 0).sample(context.random) - 1);
                    int steps = providerAt(trunkPlacer, "extra_branch_steps", 1).sample(context.random);
                    int bx = x, bz = z, by = logY + start;
                    for (int l = start; l < height && steps > 0; ++l, --steps) {
                        if (l >= 1) {
                            const int wy = logY + l;
                            bx += kDirs[dir][0];
                            bz += kDirs[dir][1];
                            by = wy;
                            if (tree.placeLog(bx, wy, bz)) ++by;
                            attachments.push_back({bx, wy, bz, 0, false});
                        }
                    }
                    if (by - logY > 1) {
                        attachments.push_back({bx, by, bz, 0, false});
                        attachments.push_back({bx, by - 2, bz, 0, false});
                    }
                }
            }
            if (i == height - 1) attachments.push_back({x, logY + 1, z, 0, false});
        }
    } else if (trunkType == "minecraft:dark_oak_trunk_placer") {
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
        // StraightTrunkPlacer, and poplar_trunk_placer (its branches are drawn but its poplar_foliage_placer crown is
        // not ported yet, so a poplar is still a straight trunk with a round crown).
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
            } else if (type == "minecraft:beehive") {
                // BeehiveDecorator (26.3): one bee nest on the trunk, high enough for the crown to be over it, facing
                // south. Its bees (the block entity's occupants) are not part of this port.
                const float probability = decorator.value("probability", 0.0f);
                if (tree.logs.empty() || !(context.random.nextFloat() < probability)) continue;
                int nestY;
                if (!tree.leaves.empty()) {
                    nestY = std::max(tree.leaves.front()[1] - 1, tree.logs.front()[1] + 1);
                } else {
                    nestY = std::min(tree.logs.front()[1] + 1 + context.random.nextInt(3), tree.logs.back()[1]);
                }
                // SPAWN_DIRECTIONS: Direction.Plane.HORIZONTAL without the opposite of the nest's facing (south): EAST,
                // SOUTH, WEST.
                static constexpr int kSpawn[3][2] = {{1, 0}, {0, 1}, {-1, 0}};
                std::vector<std::array<int, 3>> candidates;
                for (const auto& log : tree.logs) {
                    if (log[1] != nestY) continue;
                    for (const auto& dir : kSpawn) candidates.push_back({log[0] + dir[0], log[1], log[2] + dir[1]});
                }
                if (candidates.empty()) continue;
                for (std::size_t i = candidates.size(); i > 1; --i) {  // Util.shuffle
                    const std::size_t j = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(i)));
                    std::swap(candidates[i - 1], candidates[j]);
                }
                for (const auto& candidate : candidates) {
                    if (!context.registry.isAir(context.world.get(candidate[0], candidate[1], candidate[2]))) continue;
                    if (!context.registry.isAir(context.world.get(candidate[0], candidate[1], candidate[2] + 1))) continue;  // (the block south of it)
                    const auto nest = context.registry.parse("bee_nest[facing=south]");
                    if (nest) context.world.set(candidate[0], candidate[1], candidate[2], *nest);
                    break;
                }
            } else if (type == "minecraft:cocoa") {
                // CocoaDecorator: on the trunk's lowest three blocks, a quarter chance per side for a cocoa pod on it.
                static constexpr int kHorizontal[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // NORTH, EAST, SOUTH, WEST
                static constexpr const char* kFacing[4] = {"north", "east", "south", "west"};
                const float probability = decorator.value("probability", 0.0f);
                if (tree.logs.empty() || !(context.random.nextFloat() < probability)) continue;
                const int lowest = tree.logs.front()[1];
                for (const auto& log : tree.logs) {
                    if (log[1] - lowest > 2) continue;
                    for (int dir = 0; dir < 4; ++dir) {
                        if (!(context.random.nextFloat() <= 0.25f)) continue;
                        const int tx = log[0] - kHorizontal[dir][0], tz = log[2] - kHorizontal[dir][1];
                        if (!context.registry.isAir(context.world.get(tx, log[1], tz))) continue;
                        const int age = context.random.nextInt(3);
                        const auto pod = context.registry.parse("cocoa[age=" + std::to_string(age) + ",facing=" + kFacing[dir] + "]");
                        if (pod) context.world.set(tx, log[1], tz, *pod);
                    }
                }
            }
            // The pale moss, the shelf mushroom and the creaking heart are not drawn yet: each needs a block entity (the
            // creaking heart) or another placed feature (the pale moss's patch is a vegetation_patch), which this port
            // does not have.
        }
    }
    return true;
}

}  // namespace features
}  // namespace falcon
