#include "features_internal.hpp"

#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>

namespace falcon {
namespace features {

bool inBlockSet(Context& context, const nlohmann::json& set, Block block);  // feature_helpers.cpp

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

// FoliagePlacer.FoliageAttachment: pos, radiusOffsetXZ, foliageHeightOffset, and the trunk's size in x/z (2 x 2 is what
// `doubleTrunk` means: `doubleTrunk()` is sizeX == 2 && sizeZ == 2).
struct Attachment {
    int x = 0, y = 0, z = 0;
    int radiusOffset = 0;
    int heightOffset = 0;  // FoliageAttachment.foliageHeightOffset: a placer adds it to its own foliage height
    bool doubleTrunk = false;
    int branchBase = 0;  // FancyTrunkPlacer: the y the branch base starts at (FoliageCoords.getBranchBase)
};

enum class LogAxis : std::uint8_t { Keep, X, Y, Z };

// Which class's shouldSkipLocation a row is asked for (the per-class overrides of FoliagePlacer.shouldSkipLocation).
enum class Foliage : std::uint8_t { Blob, Fancy, Acacia, DarkOak, Jungle, Spruce, Pine, MegaPine, Bush, RandomSpread };

// Direction.Plane.HORIZONTAL, in the game's order (NORTH, EAST, SOUTH, WEST): getRandomDirection draws an index into it,
// and getOpposite is the entry two along, which is what these two facts are used for.
static constexpr int kHorizontal[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};

struct Tree {
    Context& context;
    const nlohmann::json& config;
    const nlohmann::json* trunkProvider = nullptr;   // the JSON the game's BlockStateProvider calls read
    const nlohmann::json* foliageProvider = nullptr;
    bool ignoreVines = true;
    int minClipped = -1;  // -1: the size has no minimum clipped height
    std::vector<std::array<int, 3>> logs{}, leaves{};  // what was written (the decorators read them)
    std::vector<std::array<int, 3>> decorated{};       // what a decorator added (TreeFeature's own fourth set)

    [[nodiscard]] DecorationRandom& random() { return context.random; }
    // TrunkPlacer.getLogState: the trunk provider's state for one log. BlockStateProvider.getState draws when the
    // provider is a weighted one (azalea trees), so it is asked per log, as the game does.
    [[nodiscard]] Block logState() const {
        return trunkProvider == nullptr ? Block::Air : stateOf(*trunkProvider, context.registry, context.random);
    }
    [[nodiscard]] bool valid(int x, int y, int z) const {
        // TreeFeature.validTreePos: air or replaceable by trees.
        const Block block = context.world.get(x, y, z);
        if (context.registry.isAir(block)) return true;
        return context.tags.contains("minecraft:replaceable_by_trees", context.registry.state(block).block);
    }
    // TreeFeature.isAirOrLeaves: the dark oak's trunk walks through air and other trees' leaves, and stops at anything
    // else (a log of its own neighbour stops it too: it is not air and not a leaf).
    [[nodiscard]] bool isAirOrLeaves(int x, int y, int z) const {
        const Block block = context.world.get(x, y, z);
        if (context.registry.isAir(block)) return true;
        return context.tags.contains("minecraft:leaves", context.registry.state(block).block);
    }
    // UpwardsBranchingTrunkPlacer.validTreePos also takes its own `can_grow_through` (the mangrove's roots and mud).
    const nlohmann::json* growThrough = nullptr;
    [[nodiscard]] bool trunkValid(int x, int y, int z) const {
        return valid(x, y, z) || (growThrough != nullptr && inBlockSet(context, *growThrough, context.world.get(x, y, z)));
    }
    [[nodiscard]] bool isFree(int x, int y, int z) const {
        // TrunkPlacer.isFree: a tree position, or a log (a trunk may pass through another tree's logs).
        if (trunkValid(x, y, z)) return true;
        const Block block = context.world.get(x, y, z);
        return context.tags.contains("minecraft:logs", context.registry.state(block).block);
    }
    [[nodiscard]] bool isVine(int x, int y, int z) const {
        const Block block = context.world.get(x, y, z);
        return context.registry.type(block).name == "vine";
    }
    // TrunkPlacer.placeLog with a Function<BlockState, BlockState> on the state: a side branch of the big oak lies along
    // its axis. The axis is that of the step from the limb's START to THIS block (FancyTrunkPlacer.getLogAxis(from, p)),
    // not of the whole limb: a limb that goes up first and out later is upright at its foot.
    bool placeLogAxis(int x, int y, int z, LogAxis axis) {
        if (!trunkValid(x, y, z)) return false;
        Block state = logState();
        if (state == Block::Air) return false;  // (a provider this port cannot read: write nothing rather than erase a block)
        if (axis == LogAxis::X) state = context.registry.with(state, "axis", "x");
        else if (axis == LogAxis::Y) state = context.registry.with(state, "axis", "y");
        else if (axis == LogAxis::Z) state = context.registry.with(state, "axis", "z");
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
        Block state = foliageProvider == nullptr ? Block::Air : stateOf(*foliageProvider, context.registry, context.random);
        if (state == Block::Air) return false;
        // A leaf is a waterlogged block: grown where the fluid is water, it is written waterlogged (TreeFeature's
        // tryPlaceLeaf sets BlockStateProperties.WATERLOGGED from isFluidAtPosition(pos, WATER source)).
        if (!context.registry.get(state, "waterlogged").empty()) {
            const bool water = context.registry.state(context.world.get(x, y, z)).has(kStateLiquid) &&
                               context.registry.type(context.world.get(x, y, z)).name == "water";
            state = context.registry.with(state, "waterlogged", water ? "true" : "false");
        }
        context.world.set(x, y, z, state);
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

// FoliagePlacer.shouldSkipLocationSigned: the signed offsets are folded for a 2 x 2 trunk (a corner at -radius and one at
// radius + 1 are the same corner of the 2 x 2 shape), then shouldSkipLocation is asked. Every placer's own override is
// in the switch; the folded values are what it sees, except DarkOakFoliagePlacer, which overrides the SIGNED form and
// therefore reads the raw offsets on its own row -- that is why the signed ones come in here.
bool skipLocation(Foliage kind, DecorationRandom& random, int dx, int y, int dz, int radius, bool doubleTrunk) {
    if (kind == Foliage::DarkOak && y == 0 && doubleTrunk) {
        // DarkOakFoliagePlacer.shouldSkipLocationSigned: the corners of the widest row go.
        if ((dx <= -radius || dx >= radius) && (dz <= -radius || dz >= radius)) return true;
    }
    const int adx = doubleTrunk ? std::min(std::abs(dx), std::abs(dx - 1)) : std::abs(dx);
    const int adz = doubleTrunk ? std::min(std::abs(dz), std::abs(dz - 1)) : std::abs(dz);
    switch (kind) {
        case Foliage::Blob:  // BlobFoliagePlacer: the four corners of a row, a coin toss each -- drawn at every corner,
                             // including the trunk row's (whose toss decides nothing, but is still drawn)
            return adx == radius && adz == radius && (random.nextInt(2) == 0 || y == 0);
        case Foliage::Fancy:  // FancyFoliagePlacer: a circle
            return std::pow(static_cast<float>(adx) + 0.5f, 2.0f) + std::pow(static_cast<float>(adz) + 0.5f, 2.0f) > static_cast<float>(radius * radius);
        case Foliage::Acacia:  // AcaciaFoliagePlacer: at the layer of the trunk, wide; on the layers below, the corners
            if (y == 0) return (adx > 1 || adz > 1) && (adx != 0 && adz != 0);
            return adx == radius && adz == radius && radius > 0;
        case Foliage::DarkOak:  // DarkOakFoliagePlacer (the corners of the widest row are cut above, signed)
            if (y == -1) return !doubleTrunk && adx == radius && adz == radius;
            if (y == 1) return adx + adz > radius * 2 - 2;
            return false;
        case Foliage::Jungle:  // MegaJungleFoliagePlacer: a rounded square
        case Foliage::MegaPine:
            return adx + adz >= 7 || adx * adx + adz * adz > radius * radius;
        case Foliage::Spruce:  // SpruceFoliagePlacer / PineFoliagePlacer: the corners of a square
        case Foliage::Pine:
            return adx == radius && adz == radius && radius > 0;
        case Foliage::Bush:  // BushFoliagePlacer: half the corners go, by a coin toss (drawn at every corner)
            return adx == radius && adz == radius && random.nextInt(2) == 0;
        case Foliage::RandomSpread:
            return false;  // (not used: the leaves are scattered, not laid in rows)
    }
    return false;
}

// FoliagePlacer.placeLeavesRow: the row is walked x first, then z (the order the corner coin tosses are drawn in).
void placeLeavesRow(Tree& tree, Foliage kind, int x, int y, int z, int radius, int yOffset, bool doubleTrunk) {
    const int extra = doubleTrunk ? 1 : 0;
    for (int dx = -radius; dx <= radius + extra; ++dx) {
        for (int dz = -radius; dz <= radius + extra; ++dz) {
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
    for (int dx = -radius; dx <= radius; ++dx) {
        for (int dz = -radius; dz <= radius; ++dz) {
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
    // (getClockWise moves on to the next of the game's four horizontals; its axis direction is positive for EAST and SOUTH.)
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

// PoplarFoliagePlacer (26.4's dappled forest): a rhombus crown whose two diagonals are cut by different amounts (the
// `flipRhombusShape` coin toss picks which), narrower rows above and below the wide body, and a cross of sideways logs
// through the wide row near the bottom. Its own placeLeavesRow/shouldSkipLocation take the signed dx/dz and the whole
// crown's height, and roll the side hole only for cells the row does not already cut.
bool poplarPartialRow(int foliageHeight, int y) { return foliageHeight - 1 == y || foliageHeight - 2 == y; }

int poplarCornerCut(int dx, int dz, int radius, bool partial, bool flip) {
    const bool smallCorner = flip ? ((dx > 0 && dz > 0) || (dz < 0 && dx < 0)) : ((dx > 0 && dz < 0) || (dz > 0 && dx < 0));
    return smallCorner ? radius - 1 : (partial ? radius + 1 : radius);
}

bool poplarInRhombus(int radius, int adx, int adz, int cut, int additional) {
    return adx + adz <= radius * 2 - (cut + additional);
}

bool poplarSkip(DecorationRandom& random, int dx, int y, int dz, int radius, int foliageHeight, bool flip, float sideHoleChance) {
    const bool partial = poplarPartialRow(foliageHeight, y);
    const int cut = poplarCornerCut(dx, dz, radius, partial, flip);
    const int adx = std::abs(dx), adz = std::abs(dz);
    if (partial && (adx == radius || adz == radius)) return true;  // (no roll for a cut edge block)
    const int additional = random.nextFloat() <= sideHoleChance ? 1 : 0;
    return !poplarInRhombus(radius, adx, adz, cut, additional);
}

void placePoplarRow(Tree& tree, int x, int y, int z, int radius, int yOffset, bool doubleTrunk, int foliageHeight, bool flip,
                    float sideHoleChance) {
    const int extra = doubleTrunk ? 1 : 0;
    for (int dx = -radius; dx <= radius + extra; ++dx) {
        for (int dz = -radius; dz <= radius + extra; ++dz) {
            if (poplarSkip(tree.random(), dx, yOffset, dz, radius, foliageHeight, flip, sideHoleChance)) continue;
            tree.tryPlaceLeaf(x + dx, y + yOffset, z + dz);
        }
    }
}

// PoplarFoliagePlacer.replaceLeavesWithLog: the leaf blocks along both axes of the wide row (within radius - 4 of the
// centre) become sideways poplar logs -- only where this tree's own leaf was written (the leaf state is asked again).
void poplarReplaceLeavesWithLog(Tree& tree, int x, int y, int z, int radius, int yOffset, bool doubleTrunk, int foliageHeight, bool flip) {
    const int extra = doubleTrunk ? 1 : 0;
    const bool partial = poplarPartialRow(foliageHeight, yOffset);
    for (int dx = -radius; dx <= radius + extra; ++dx) {
        for (int dz = -radius; dz <= radius + extra; ++dz) {
            const int adx = std::abs(dx), adz = std::abs(dz);
            const int cut = poplarCornerCut(dx, dz, radius, partial, flip);
            if (!poplarInRhombus(radius, adx, adz, cut, 2)) continue;
            if (!((adz == 0 && radius - adx >= 4) || (adx == 0 && radius - adz >= 4))) continue;
            const int px = x + dx, py = y + yOffset, pz = z + dz;
            const Block leaf = stateOf(*tree.foliageProvider, tree.context.registry, tree.context.random);
            if (tree.context.world.get(px, py, pz) != leaf) continue;
            Block log = tree.logState();
            if (log == Block::Air) continue;
            log = tree.context.registry.with(log, "axis", adz == 0 ? "x" : "z");
            tree.context.world.set(px, py, pz, log);
            tree.leaves.push_back({px, py, pz});  // (the foliage setter: the game files it under foliage, not the trunk)
        }
    }
}

// Mth.floor(float)
int mthFloorFloat(float value) { return worldgen::javaD2I(std::floor(static_cast<double>(value))); }

// FoliagePlacer.createFoliage, one branch per class of 26.3. The shape of the call matters as much as the numbers:
// every placer draws its own `offset` first (FoliagePlacer.createFoliage, the private offset(random)), and every placer
// walks its rows in its own code, most of them counting from that offset rather than from the crown's base -- which is
// why a crown is not simply "rows 0..-n" whenever the offset is not zero (spruce, whose offset is a uniform 0..2, and
// the jungle bush and pine, whose offset is 1).
//
// The parameters are the game's: `height` (doPlace's free height) is not read by any placer; `foliageHeight` is what
// foliageHeight(random, height, feature) answered, and `radius` what foliageRadius(random, height - foliageHeight) did.
void createFoliage(Tree& tree, const Attachment& attachment, int foliageHeight, int radius) {
    const auto& config = tree.config;
    const auto& placer = config.contains("foliage_placer") ? config["foliage_placer"] : config;
    const std::string type = placer.value("type", std::string("minecraft:blob_foliage_placer"));
    const int offset = providerAt(placer, "offset", 0).sample(tree.random());
    const int attachRadius = attachment.radiusOffset;
    const int attachHeight = attachment.heightOffset;
    const bool doubleTrunk = attachment.doubleTrunk;
    const int px = attachment.x, py = attachment.y, pz = attachment.z;
    if (type == "minecraft:blob_foliage_placer") {
        const int height = foliageHeight + attachHeight;
        for (int y = offset; y >= offset - height; --y) {
            const int r = std::max(0, radius + attachRadius - 1 - y / 2);  // (Java's `/` truncates toward zero too)
            placeLeavesRow(tree, Foliage::Blob, px, py, pz, r, y, doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:fancy_foliage_placer") {
        for (int y = offset; y >= offset - foliageHeight; --y) {
            const int r = radius + ((y != offset && y != offset - foliageHeight) ? 1 : 0);
            placeLeavesRow(tree, Foliage::Fancy, px, py, pz, r, y, doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:acacia_foliage_placer") {
        const int bx = px, by = py + offset, bz = pz;
        const int height = foliageHeight + attachHeight;
        placeLeavesRow(tree, Foliage::Acacia, bx, by, bz, radius + attachRadius, -1 - height, doubleTrunk);
        placeLeavesRow(tree, Foliage::Acacia, bx, by, bz, radius - 1, -height, doubleTrunk);
        placeLeavesRow(tree, Foliage::Acacia, bx, by, bz, radius + attachRadius - 1, 0, doubleTrunk);
        return;
    }
    if (type == "minecraft:dark_oak_foliage_placer") {
        const int bx = px, by = py + offset, bz = pz;
        if (doubleTrunk) {
            placeLeavesRow(tree, Foliage::DarkOak, bx, by, bz, radius + 2, -1, true);
            placeLeavesRow(tree, Foliage::DarkOak, bx, by, bz, radius + 3, 0, true);
            placeLeavesRow(tree, Foliage::DarkOak, bx, by, bz, radius + 2, 1, true);
            if (tree.random().nextBoolean()) placeLeavesRow(tree, Foliage::DarkOak, bx, by, bz, radius + 2, -2, true);
        } else {
            placeLeavesRow(tree, Foliage::DarkOak, bx, by, bz, radius + 2, -1, false);
            placeLeavesRow(tree, Foliage::DarkOak, bx, by, bz, radius + 1, 0, false);
        }
        return;
    }
    if (type == "minecraft:jungle_foliage_placer") {  // (the registry's name for MegaJungleFoliagePlacer)
        const int height = (doubleTrunk ? foliageHeight : 1 + tree.random().nextInt(2)) + attachHeight;
        for (int y = offset; y >= offset - height; --y) {
            const int r = radius + attachRadius + 1 - y;
            placeLeavesRow(tree, Foliage::Jungle, px, py, pz, r, y, doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:spruce_foliage_placer") {
        int r = tree.random().nextInt(2);
        int current = 1;
        int last = 0;
        const int height = foliageHeight + attachHeight;
        for (int y = offset; y >= -height; --y) {
            placeLeavesRow(tree, Foliage::Spruce, px, py, pz, r, y, doubleTrunk);
            if (r >= current) {
                r = last;
                last = 1;
                current = std::min(current + 1, radius + attachRadius);
            } else {
                ++r;
            }
        }
        return;
    }
    if (type == "minecraft:pine_foliage_placer") {
        int r = 0;
        const int height = foliageHeight + attachHeight;
        for (int y = offset; y >= offset - height; --y) {
            placeLeavesRow(tree, Foliage::Pine, px, py, pz, r, y, doubleTrunk);
            if (r >= 1 && y == offset - height + 1) {
                --r;
            } else if (r < radius + attachRadius) {
                ++r;
            }
        }
        return;
    }
    if (type == "minecraft:mega_pine_foliage_placer") {
        int last = 0;
        const int height = foliageHeight + attachHeight;
        const int top = py + offset;
        for (int y = py - height + offset; y <= top; ++y) {
            const int fromTop = py - y;
            const int r = radius + attachRadius +
                          mthFloorFloat(static_cast<float>(fromTop) / static_cast<float>(height) * 3.5f);
            const int use = (fromTop > 0 && r == last && (y & 1) == 0) ? r + 1 : r;
            placeLeavesRow(tree, Foliage::MegaPine, px, y, pz, use, 0, doubleTrunk);  // (the row's y is its own offset)
            last = r;
        }
        return;
    }
    if (type == "minecraft:bush_foliage_placer") {
        const int height = foliageHeight + attachHeight;
        for (int y = offset; y >= offset - height; --y) {
            const int r = radius + attachRadius - 1 - y;
            placeLeavesRow(tree, Foliage::Bush, px, py, pz, r, y, doubleTrunk);
        }
        return;
    }
    if (type == "minecraft:random_spread_foliage_placer") {
        const int attempts = intOf(placer, "leaf_placement_attempts", 0);
        for (int i = 0; i < attempts; ++i) {
            const int dx = tree.random().nextInt(radius) - tree.random().nextInt(radius);
            const int dy = tree.random().nextInt(foliageHeight) - tree.random().nextInt(foliageHeight);
            const int dz = tree.random().nextInt(radius) - tree.random().nextInt(radius);
            tree.tryPlaceLeaf(px + dx, py + dy, pz + dz);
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
        const int bx = px, by = py + offset, bz = pz;
        const int bodyRadius = radius + attachRadius - 1;
        const int bodyHeight = foliageHeight + attachHeight;
        placeCherryRow(tree, bx, by, bz, bodyRadius - 2, bodyHeight - 3, wideBottomHoleChance, cornerHoleChance);
        placeCherryRow(tree, bx, by, bz, bodyRadius - 1, bodyHeight - 4, wideBottomHoleChance, cornerHoleChance);
        for (int i = bodyHeight - 5; i >= 0; --i) placeCherryRow(tree, bx, by, bz, bodyRadius, i, wideBottomHoleChance, cornerHoleChance);
        placeCherryRowWithHangingLeaves(tree, bx, by, bz, bodyRadius, -1, doubleTrunk, hangingChance, extensionChance, wideBottomHoleChance,
                                        cornerHoleChance);
        placeCherryRowWithHangingLeaves(tree, bx, by, bz, bodyRadius - 1, -2, doubleTrunk, hangingChance, extensionChance, wideBottomHoleChance,
                                        cornerHoleChance);
        return;
    }
    if (type == "minecraft:poplar_foliage_placer") {
        // PoplarFoliagePlacer.createFoliage: flip the rhombus, then the narrow top rows, the wide body, the log cross
        // through the body's bottom row, and the two narrow bottom rows.
        const float sideHoleChance = placer.value("side_hole_chance", 0.0f);
        const int bx = px, by = py + offset, bz = pz;
        const int currentRadius = radius + attachRadius - 1;
        const bool flip = tree.random().nextBoolean();
        const int crownHeight = foliageHeight + attachHeight;
        placePoplarRow(tree, bx, by, bz, currentRadius - 2, crownHeight - 1, doubleTrunk, crownHeight, flip, sideHoleChance);
        placePoplarRow(tree, bx, by, bz, currentRadius - 1, crownHeight - 2, doubleTrunk, crownHeight, flip, sideHoleChance);
        placePoplarRow(tree, bx, by, bz, currentRadius - 1, crownHeight - 3, doubleTrunk, crownHeight, flip, sideHoleChance);
        for (int y = crownHeight - 4; y >= 1; --y) {
            placePoplarRow(tree, bx, by, bz, currentRadius, y, doubleTrunk, crownHeight, flip, sideHoleChance);
        }
        poplarReplaceLeavesWithLog(tree, bx, by, bz, currentRadius, crownHeight - 4, doubleTrunk, crownHeight, flip);
        placePoplarRow(tree, bx, by, bz, currentRadius - 1, 0, doubleTrunk, crownHeight, flip, sideHoleChance);
        placePoplarRow(tree, bx, by, bz, std::clamp(currentRadius - 2, 1, 2), -1, doubleTrunk, crownHeight, flip, sideHoleChance);
        return;
    }
    // (a placer this port does not know: draw a round crown of the same size, as the old fallback did)
    for (int y = offset; y >= offset - (foliageHeight + attachHeight); --y) {
        const int r = radius + attachRadius - 1 - y;
        placeLeavesRow(tree, Foliage::Blob, px, py, pz, r, y, doubleTrunk);
    }
}

// TrunkPlacer.placeBelowTrunkBlock: the block a tree stands on becomes soil. 26.3 gives every tree a
// `below_trunk_provider` (minecraft:soil_beneath_tree: dirt unless the block is already dirt, mud, moss or podzol), so a
// trunk on grass leaves a patch of dirt under it. It is written through the TRUNK setter, so the game counts it as one of
// the tree's "logs" -- a decorator's box is measured from it (getLowestTrunkOrRootOfTree), which is why a leaf litter
// spreads one block lower than the trunk.
void placeBelowTrunk(Context& context, const nlohmann::json& config, int x, int y, int z, std::vector<std::array<int, 3>>& logs) {
    const auto provider = config.find("below_trunk_provider");
    if (provider == config.end()) return;
    if (provider->is_string()) {
        if (const auto state = context.registry.parse(provider->get<std::string>())) {
            context.world.set(x, y, z, *state);
            logs.push_back({x, y, z});
        }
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
            if (state != Block::Air) {
                context.world.set(x, y, z, state);
                logs.push_back({x, y, z});
            }
        }
        return;
    }
}

// RootPlacer.getPotentiallyWaterloggedState: a root grown in water keeps the water.
void setRoot(Tree& tree, Block state, int x, int y, int z) {
    Context& context = tree.context;
    if (state == Block::Air) return;
    if (!context.registry.get(state, "waterlogged").empty()) {
        const bool water = context.registry.type(context.world.get(x, y, z)).name == "water";
        state = context.registry.with(state, "waterlogged", water ? "true" : "false");
    }
    context.world.set(x, y, z, state);
    tree.decorated.push_back({x, y, z});  // (updateLeaves measures its box over the roots too)
}

// MangroveRootPlacer: the stilts from the raised trunk down to the ground. The four walks are simulated first and
// nothing is written unless every one of them ends inside the allowed length.
bool placeMangroveRoots(Tree& tree, const nlohmann::json& placer, int x, int y, int z, int trunkY) {
    Context& context = tree.context;
    const auto placement = placer.find("mangrove_root_placement");
    const auto provider = placer.find("root_provider");
    if (placement == placer.end() || provider == placer.end()) return false;
    const auto through = placement->find("can_grow_through");
    const int maxLength = intOf(*placement, "max_root_length", 15);
    const int maxWidth = intOf(*placement, "max_root_width", 8);
    const float skew = placement->value("random_skew_chance", 0.2f);
    const auto canPlace = [&](const std::array<int, 3>& at) {
        if (tree.valid(at[0], at[1], at[2])) return true;
        return through != placement->end() && inBlockSet(context, *through, context.world.get(at[0], at[1], at[2]));
    };
    for (int cursor = y; cursor < trunkY; ++cursor) {
        if (!canPlace({x, cursor, z})) return false;
    }
    std::vector<std::array<int, 3>> roots = {{x, trunkY - 1, z}};
    for (const auto& direction : kHorizontal) {
        const int dx = direction[0], dz = direction[1];
        std::vector<std::array<int, 3>> walk;
        const std::function<bool(std::array<int, 3>, int)> simulate = [&](std::array<int, 3> at, int length) {
            if (length == maxLength || static_cast<int>(walk.size()) > maxLength) return false;
            const std::array<int, 3> below = {at[0], at[1] - 1, at[2]};
            const std::array<int, 3> side = {at[0] + dx, at[1], at[2] + dz};
            const int distance = std::abs(at[0] - x) + std::abs(at[1] - trunkY) + std::abs(at[2] - z);
            std::array<std::array<int, 3>, 2> next{};
            int count = 1;
            next[0] = below;
            if (distance > maxWidth - 3 && distance <= maxWidth) {
                if (context.random.nextFloat() < skew) {
                    next[1] = {side[0], side[1] - 1, side[2]};
                    count = 2;
                }
            } else if (distance <= maxWidth && !(context.random.nextFloat() < skew) && context.random.nextBoolean()) {
                next[0] = side;
            }
            for (int i = 0; i < count; ++i) {
                const std::array<int, 3> step = next[static_cast<std::size_t>(i)];
                if (!canPlace(step)) continue;
                walk.push_back(step);
                if (!simulate(step, length + 1)) return false;
            }
            return true;
        };
        if (!simulate({x + dx, trunkY, z + dz}, 0)) return false;
        roots.insert(roots.end(), walk.begin(), walk.end());
        roots.push_back({x + dx, trunkY, z + dz});
    }
    const auto muddyIn = placement->find("muddy_roots_in");
    const auto muddy = placement->find("muddy_roots_provider");
    const auto above = placer.find("above_root_placement");
    for (const auto& root : roots) {
        const int rx = root[0], ry = root[1], rz = root[2];
        if (muddyIn != placement->end() && muddy != placement->end() && inBlockSet(context, *muddyIn, context.world.get(rx, ry, rz))) {
            setRoot(tree, stateOf(*muddy, context.registry, context.random), rx, ry, rz);
            continue;
        }
        if (!canPlace(root)) continue;
        setRoot(tree, stateOf(*provider, context.registry, context.random), rx, ry, rz);
        if (above == placer.end() || !(context.random.nextFloat() < above->value("above_root_placement_chance", 0.0f))) continue;
        const auto moss = above->find("above_root_provider");
        if (moss != above->end() && context.registry.isAir(context.world.get(rx, ry + 1, rz))) {
            setRoot(tree, stateOf(*moss, context.registry, context.random), rx, ry + 1, rz);
        }
    }
    return true;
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

// Direction.Plane.HORIZONTAL.getRandomDirection: nextInt(4) over {NORTH, EAST, SOUTH, WEST}.
int randomHorizontal(DecorationRandom& random) { return random.nextInt(4); }

// FancyTrunkPlacer.getLogAxis: the axis a step runs along, from the limb's start to the block just written.
LogAxis limbAxis(int sx, int sz, int px, int pz) {
    const int adx = std::abs(px - sx), adz = std::abs(pz - sz);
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
    for (int j = 0; j <= steps; ++j) {
        const int px = sx + mthFloorFloat(0.5f + static_cast<float>(j) * fx);
        const int py = sy + mthFloorFloat(0.5f + static_cast<float>(j) * fy);
        const int pz = sz + mthFloorFloat(0.5f + static_cast<float>(j) * fz);
        if (placeBlock) tree.placeLogAxis(px, py, pz, limbAxis(sx, sz, px, pz));
        else if (!tree.isFree(px, py, pz)) return false;
    }
    return true;
}

// TreeFeature.updateLeaves: the `distance` every leaf is saved with. It is not decoration the tree writes as it grows:
// at the end of each tree the game walks out from its logs, a block at a time, and writes the step it took into the
// leaves it reaches (1 next to a log, 2 next to those, ...), over the box the tree's own blocks and its decorators make
// and over any leaf of a neighbour that falls in it. A leaf no log reaches within six steps keeps the 7 the data's
// foliage provider gives it. Only this pass makes a leaf's state the game's: writing 7 everywhere is 0.05 % of a world.
void updateLeafDistances(Tree& tree) {
    if (tree.logs.empty()) return;
    Context& context = tree.context;
    // TreeFeature.place: BoundingBox.encapsulatingPositions over the trunk, the leaves, the roots (none here) and what the
    // decorators wrote. No inflation: a leaf outside it is left alone, which is how two trees stay apart.
    int minX = tree.logs.front()[0], maxX = minX, minY = tree.logs.front()[1], maxY = minY;
    int minZ = tree.logs.front()[2], maxZ = minZ;
    const auto grow = [&](const std::vector<std::array<int, 3>>& positions) {
        for (const auto& p : positions) {
            minX = std::min(minX, p[0]);
            maxX = std::max(maxX, p[0]);
            minY = std::min(minY, p[1]);
            maxY = std::max(maxY, p[1]);
            minZ = std::min(minZ, p[2]);
            maxZ = std::max(maxZ, p[2]);
        }
    };
    grow(tree.leaves);
    grow(tree.decorated);
    const int spanX = maxX - minX + 1, spanY = maxY - minY + 1, spanZ = maxZ - minZ + 1;
    const auto inside = [&](int x, int y, int z) { return x >= minX && x <= maxX && y >= minY && y <= maxY && z >= minZ && z <= maxZ; };
    const auto cell = [&](int x, int y, int z) {
        return static_cast<std::size_t>((static_cast<std::size_t>(y - minY) * spanZ + static_cast<std::size_t>(z - minZ)) * spanX + (x - minX));
    };
    // The shape that has been reached: what the decorators put down is full from the start (a leaf never grows into it),
    // and every position the walk handles is filled as it goes. (The leaves are NOT filled here: the walk is what finds
    // them, and one it never reaches keeps its own distance -- that of the neighbour tree that owns it.)
    std::vector<char> filled(static_cast<std::size_t>(spanX) * static_cast<std::size_t>(spanY) * static_cast<std::size_t>(spanZ), 0);
    for (const auto& p : tree.decorated) filled[cell(p[0], p[1], p[2])] = 1;
    // LeavesBlock.getOptionalDistanceAt: a log is a 0, a leaf is whatever distance it holds now, anything else has none.
    const auto distanceOf = [&](Block block) {
        if (context.tags.contains("minecraft:logs", context.registry.state(block).block)) return 0;
        const std::string_view held = context.registry.get(block, "distance");
        return held.empty() ? -1 : std::atoi(std::string(held).c_str());
    };
    // Seven buckets, one per distance: the game's walk hands a leaf to the bucket of the distance it found, and only
    // distances under 7 are ever handed on.
    std::array<std::vector<std::array<int, 3>>, 7> buckets{};
    // The game's buckets are SETS: a position waits in one only once. As plain lists a dense crown queued the same leaf from
    // every side at every level, which multiplied into millions of entries (seconds for one tree).
    std::vector<std::uint8_t> queued(filled.size(), 0);
    for (const auto& p : tree.logs) buckets[0].push_back(p);
    static constexpr int kDirections[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    int distance = 0;
    while (distance < 7 && buckets[distance].empty()) ++distance;
    while (distance < 7) {
        // (the game drains the set it is iterating; what the walk adds to an earlier bucket is handled by the step back
        // below, which is why the level is taken out first)
        std::vector<std::array<int, 3>> level = std::move(buckets[distance]);
        buckets[distance].clear();
        const int levelAt = distance;
        for (const auto& p : level) {
            if (!inside(p[0], p[1], p[2])) continue;
            if (distance != 0) {
                context.world.set(p[0], p[1], p[2], context.registry.with(context.world.get(p[0], p[1], p[2]), "distance", std::to_string(distance)));
            }
            filled[cell(p[0], p[1], p[2])] = 1;
            queued[cell(p[0], p[1], p[2])] &= static_cast<std::uint8_t>(~(1u << levelAt));
            for (const auto& dir : kDirections) {
                const int nx = p[0] + dir[0], ny = p[1] + dir[1], nz = p[2] + dir[2];
                if (!inside(nx, ny, nz)) continue;
                if (filled[cell(nx, ny, nz)] != 0) continue;
                const int held = distanceOf(context.world.get(nx, ny, nz));
                if (held < 0) continue;
                const int next = std::min(held, distance + 1);
                if (next < 7 && (queued[cell(nx, ny, nz)] & (1u << next)) == 0) {
                    queued[cell(nx, ny, nz)] |= static_cast<std::uint8_t>(1u << next);
                    buckets[static_cast<std::size_t>(next)].push_back({nx, ny, nz});
                }
                distance = std::min(distance, next);  // (a leaf nearer than this level steps the walk back)
            }
        }
        while (distance < 7 && buckets[distance].empty()) ++distance;
    }
}

}  // namespace

// The tree decorators of 26.3 that change how a tree looks, each ported from its own class: TreeFeature.place hands them
// a TreeDecorator.Context (the logs and the leaves of the tree, and a setter), and FallenTreeFeature hands them its stump
// or its fallen log with an empty leaf and root set, so this runs for both. The draws belong to the feature's stream: a
// decorator that rolls and finds nothing still advances it, and the next feature of the pass is seeded from there.
void runDecorators(Context& context, const nlohmann::json& decorators, TreeDecoratorLists& lists) {
    // The game hands a decorator its lists SORTED BY Y (TreeDecorator.Context's constructor). A stable sort by y is what
    // this reproduces; the order of two positions at the same y is the game's HashSet order there, which this port does
    // not reproduce -- it only shows in the order the vine decorators roll for their sides.
    std::stable_sort(lists.logs.begin(), lists.logs.end(), [](const std::array<int, 3>& a, const std::array<int, 3>& b) { return a[1] < b[1]; });
    std::stable_sort(lists.leaves.begin(), lists.leaves.end(), [](const std::array<int, 3>& a, const std::array<int, 3>& b) { return a[1] < b[1]; });
    const auto lowestY = [](const std::vector<std::array<int, 3>>& positions) {
        int lowest = 0;
        bool any = false;
        for (const auto& p : positions) {
            lowest = any ? std::min(lowest, p[1]) : p[1];
            any = true;
        }
        return lowest;
    };
    const auto vineState = [&context](int x, int y, int z, const char* face) {
        // TreeDecorator.Context.placeVine: VineBlock.defaultBlockState() with only that face true.
        const auto vine = context.registry.parse(std::string("vine[") + face + "=true]");
        if (vine) context.world.set(x, y, z, *vine);
    };
    for (const auto& decorator : decorators) {
        const std::string type = decorator.value("type", std::string());
        if (type == "minecraft:trunk_vine") {
            // TrunkVineDecorator: four rolls per log, one per side, each a third: a vine on that side of the log if the
            // block there is air (a single block: this decorator does not hang).
            for (const auto& pos : lists.logs) {
                if (context.random.nextInt(3) == 0 && context.registry.isAir(context.world.get(pos[0] - 1, pos[1], pos[2]))) {
                    vineState(pos[0] - 1, pos[1], pos[2], "east");  // (west of the log: its own east face)
                }
                if (context.random.nextInt(3) == 0 && context.registry.isAir(context.world.get(pos[0] + 1, pos[1], pos[2]))) {
                    vineState(pos[0] + 1, pos[1], pos[2], "west");
                }
                if (context.random.nextInt(3) == 0 && context.registry.isAir(context.world.get(pos[0], pos[1], pos[2] - 1))) {
                    vineState(pos[0], pos[1], pos[2] - 1, "south");
                }
                if (context.random.nextInt(3) == 0 && context.registry.isAir(context.world.get(pos[0], pos[1], pos[2] + 1))) {
                    vineState(pos[0], pos[1], pos[2] + 1, "north");
                }
            }
        } else if (type == "minecraft:leave_vine") {
            // LeaveVineDecorator: the same four sides per leaf, each under its own `probability` roll, and where one
            // holds a vine hangs up to four more below it (addHangingVine).
            const float probability = decorator.value("probability", 0.0f);
            const auto hanging = [&](int x, int y, int z, const char* face) {
                vineState(x, y, z, face);
                int left = 4;
                int by = y - 1;
                while (context.registry.isAir(context.world.get(x, by, z)) && left > 0) {
                    vineState(x, by, z, face);
                    --by;
                    --left;
                }
            };
            for (const auto& pos : lists.leaves) {
                if (context.random.nextFloat() < probability && context.registry.isAir(context.world.get(pos[0] - 1, pos[1], pos[2]))) {
                    hanging(pos[0] - 1, pos[1], pos[2], "east");
                }
                if (context.random.nextFloat() < probability && context.registry.isAir(context.world.get(pos[0] + 1, pos[1], pos[2]))) {
                    hanging(pos[0] + 1, pos[1], pos[2], "west");
                }
                if (context.random.nextFloat() < probability && context.registry.isAir(context.world.get(pos[0], pos[1], pos[2] - 1))) {
                    hanging(pos[0], pos[1], pos[2] - 1, "south");
                }
                if (context.random.nextFloat() < probability && context.registry.isAir(context.world.get(pos[0], pos[1], pos[2] + 1))) {
                    hanging(pos[0], pos[1], pos[2] + 1, "north");
                }
            }
        } else if (type == "minecraft:attached_to_leaves") {
            // AttachedToLeavesDecorator (the mangrove's propagules): the leaves shuffled, each trying one neighbour and
            // keeping other propagules out of a box round its own.
            const auto directions = decorator.find("directions");
            const auto provider = decorator.find("block_provider");
            if (directions == decorator.end() || !directions->is_array() || directions->empty() || provider == decorator.end()) continue;
            const float probability = decorator.value("probability", 0.0f);
            const int radiusXZ = intOf(decorator, "exclusion_radius_xz", 0);
            const int radiusY = intOf(decorator, "exclusion_radius_y", 0);
            const int required = intOf(decorator, "required_empty_blocks", 1);
            std::set<std::array<int, 3>> excluded;
            std::vector<std::array<int, 3>> shuffled = lists.leaves;
            for (std::size_t i = shuffled.size(); i > 1; --i) {
                std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(i)))]);
            }
            for (const auto& leaf : shuffled) {
                const auto pick = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(directions->size())));
                const std::string name = (*directions)[pick].get<std::string>();
                const int dx = name == "east" ? 1 : (name == "west" ? -1 : 0);
                const int dy = name == "up" ? 1 : (name == "down" ? -1 : 0);
                const int dz = name == "south" ? 1 : (name == "north" ? -1 : 0);
                const std::array<int, 3> at = {leaf[0] + dx, leaf[1] + dy, leaf[2] + dz};
                if (excluded.count(at) != 0 || !(context.random.nextFloat() < probability)) continue;
                bool empty = true;
                for (int step = 1; empty && step <= required; ++step) {
                    empty = context.registry.isAir(context.world.get(leaf[0] + dx * step, leaf[1] + dy * step, leaf[2] + dz * step));
                }
                if (!empty) continue;
                for (int ox = -radiusXZ; ox <= radiusXZ; ++ox) {
                    for (int oy = -radiusY; oy <= radiusY; ++oy) {
                        for (int oz = -radiusXZ; oz <= radiusXZ; ++oz) excluded.insert({at[0] + ox, at[1] + oy, at[2] + oz});
                    }
                }
                const Block state = stateOf(*provider, context.registry, context.random);
                if (state == Block::Air) continue;
                context.world.set(at[0], at[1], at[2], state);
                lists.decorated.push_back(at);
            }
        } else if (type == "minecraft:pale_moss") {
            // PaleMossDecorator: a moss patch on the ground under the tree now and then, and moss hanging under its
            // logs and leaves, each strand growing on a coin toss.
            if (lists.logs.empty()) continue;
            std::vector<std::array<int, 3>> shuffled = lists.logs;
            for (std::size_t i = shuffled.size(); i > 1; --i) {
                std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(i)))]);
            }
            std::array<int, 3> lowest = shuffled.front();
            for (const auto& log : shuffled) {
                if (log[1] < lowest[1]) lowest = log;
            }
            if (context.random.nextFloat() < decorator.value("ground_probability", 0.0f)) {
                (void)placeInline(context, nlohmann::json("minecraft:pale_moss_patch"), lowest[0], lowest[1] + 1, lowest[2]);
            }
            const auto hang = [&](const std::vector<std::array<int, 3>>& from, float probability) {
                for (const auto& pos : from) {
                    if (!(context.random.nextFloat() < probability)) continue;
                    int y = pos[1] - 1;
                    if (!context.registry.isAir(context.world.get(pos[0], y, pos[2]))) continue;
                    while (context.registry.isAir(context.world.get(pos[0], y - 1, pos[2])) && !(context.random.nextFloat() < 0.5f)) {
                        if (const auto moss = context.registry.parse("pale_hanging_moss[tip=false]")) context.world.set(pos[0], y, pos[2], *moss);
                        lists.decorated.push_back({pos[0], y, pos[2]});
                        --y;
                    }
                    if (const auto tip = context.registry.parse("pale_hanging_moss[tip=true]")) context.world.set(pos[0], y, pos[2], *tip);
                    lists.decorated.push_back({pos[0], y, pos[2]});
                }
            };
            hang(lists.logs, decorator.value("trunk_probability", 0.0f));
            hang(lists.leaves, decorator.value("leaves_probability", 0.0f));
        } else if (type == "minecraft:creaking_heart") {
            // CreakingHeartDecorator: the first log, in a shuffled order, with a log on all six sides of it.
            if (lists.logs.empty() || !(context.random.nextFloat() < decorator.value("probability", 0.0f))) continue;
            std::vector<std::array<int, 3>> shuffled = lists.logs;
            for (std::size_t i = shuffled.size(); i > 1; --i) {
                std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(i)))]);
            }
            for (const auto& log : shuffled) {
                bool buried = true;
                static constexpr int kSides[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
                for (const auto& d : kSides) {
                    const Block block = context.world.get(log[0] + d[0], log[1] + d[1], log[2] + d[2]);
                    if (!context.tags.contains("minecraft:logs", context.registry.state(block).block)) {
                        buried = false;
                        break;
                    }
                }
                if (!buried) continue;
                if (const auto heart = context.registry.parse("creaking_heart[creaking_heart_state=dormant,natural=true]")) {
                    context.world.set(log[0], log[1], log[2], *heart);
                    lists.decorated.push_back(log);
                }
                break;
            }
        } else if (type == "minecraft:attached_to_logs") {
            // AttachedToLogsDecorator: the logs in a shuffled order, and for each one a drawn direction (the data's list,
            // usually just "up"), a roll under `probability`, and the provider's block in the air there.
            const auto directions = decorator.find("directions");
            const auto provider = decorator.find("block_provider");
            if (directions == decorator.end() || !directions->is_array() || directions->empty() || provider == decorator.end()) continue;
            const float probability = decorator.value("probability", 0.0f);
            // The data names a Direction; its step in x/y/z is Direction's own (DOWN, UP, NORTH, SOUTH, WEST, EAST).
            static constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            const auto directionAt = [](const std::string& name) {
                if (name == "up") return 1;
                if (name == "down") return 0;
                if (name == "north") return 2;
                if (name == "south") return 3;
                if (name == "west") return 4;
                return 5;  // east
            };
            std::vector<std::array<int, 3>> shuffled = lists.logs;  // Util.shuffledCopy
            for (std::size_t i = shuffled.size(); i > 1; --i) {     // (Util.shuffle: one nextInt per element past the first)
                const std::size_t j = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(i)));
                std::swap(shuffled[i - 1], shuffled[j]);
            }
            for (const auto& log : shuffled) {
                // Util.getRandom(list, random): one draw over the list, whether or not it can be used.
                const std::size_t pick = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(directions->size())));
                const std::string name = (*directions)[pick].is_string() ? (*directions)[pick].get<std::string>() : std::string("up");
                const int dir = directionAt(name);
                const int tx = log[0] + kStep[dir][0], ty = log[1] + kStep[dir][1], tz = log[2] + kStep[dir][2];
                if (!(context.random.nextFloat() <= probability)) continue;
                if (!context.registry.isAir(context.world.get(tx, ty, tz))) continue;
                Block state = Block::Air;
                if (!stateOptional(context, *provider, tx, ty, tz, state)) continue;
                if (state == Block::Air) continue;
                context.world.set(tx, ty, tz, state);
                lists.decorated.push_back({tx, ty, tz});
            }
        } else if (type == "minecraft:place_on_ground") {
            // PlaceOnGroundDecorator: the leaf litter under a tree of 26.3. A box around the tree's lowest trunk blocks,
            // inflated by `radius` sideways and `height` up and down; `tries` random positions in it, each one putting the
            // provider's block on top of a solid one that is under the ground's own surface. Its three draws a try are part
            // of the tree's stream, so they happen even when nothing is placed -- they are what the rest of the pass is
            // seeded from.
            const int tries = intOf(decorator, "tries", 128);
            const int boxRadius = intOf(decorator, "radius", 2);
            const int boxHeight = intOf(decorator, "height", 1);
            const auto provider = decorator.find("block_state_provider");
            if (provider == decorator.end() || lists.logs.empty()) continue;
            // TreeFeature.getLowestTrunkOrRootOfTree: this port's trees have no roots, and the context holds its logs
            // sorted by y, so the lowest one names the layer to spread from (the box below then spans every log of it).
            const int lowest = lowestY(lists.logs);
            int minX = lists.logs.front()[0], maxX = minX, minZ = lists.logs.front()[2], maxZ = minZ;
            for (const auto& log : lists.logs) {
                if (log[1] != lowest) continue;
                minX = std::min(minX, log[0]);
                maxX = std::max(maxX, log[0]);
                minZ = std::min(minZ, log[2]);
                maxZ = std::max(maxZ, log[2]);
            }
            const int x0 = minX - boxRadius, x1 = maxX + boxRadius;
            const int y0 = lowest - boxHeight, y1 = lowest + boxHeight;
            const int z0 = minZ - boxRadius, z1 = maxZ + boxRadius;
            for (int i = 0; i < tries; ++i) {
                // RandomSource.nextIntBetweenInclusive, three times (a nextInt(1) still draws).
                const int px = context.random.nextInt(x1 - x0 + 1) + x0;
                const int py = context.random.nextInt(y1 - y0 + 1) + y0;
                const int pz = context.random.nextInt(z1 - z0 + 1) + z0;
                const Block above = context.world.get(px, py + 1, pz);
                // FALCON_LITTER_TRACE=x,y,z: every try of this decorator over one column, with what each of the game's
                // three checks saw. A tree whose litter stands one block off in one place is read from this line.
                static const char* litterTrace = std::getenv("FALCON_LITTER_TRACE");
                static int traceAt[3] = {-1000000, -1000000, -1000000};
                static const bool tracing = [&] {
                    return litterTrace != nullptr && std::sscanf(litterTrace, "%d,%d,%d", &traceAt[0], &traceAt[1], &traceAt[2]) == 3;
                }();
                const bool traceHere = tracing && traceAt[0] == px && traceAt[2] == pz;
                if (traceHere) {
                    std::fprintf(stderr, "[litter] try %d at %d,%d,%d above %s solid %d hmap %d\n", i, px, py, pz, context.registry.type(above).name.c_str(),
                                 int(context.registry.state(context.world.get(px, py, pz)).has(kStateOpaqueCube)),
                                 context.world.height(FeatureWorld::MotionBlockingNoLeaves, px, pz));
                }
                if (!context.registry.isAir(above) && context.registry.type(above).name != "vine") continue;
                // BlockStateBase.isSolidRender: canOcclude and a full occlusion shape, on the block below.
                if (!context.registry.state(context.world.get(px, py, pz)).has(kStateOpaqueCube)) continue;
                // (the heightmap the game asks for is the one leaves do not count in)
                if (context.world.height(FeatureWorld::MotionBlockingNoLeaves, px, pz) > py + 1) continue;
                Block state = Block::Air;
                if (!stateOptional(context, *provider, px, py + 1, pz, state)) continue;
                if (state == Block::Air) continue;
                context.world.set(px, py + 1, pz, state);
                lists.decorated.push_back({px, py + 1, pz});
            }
        } else if (type == "minecraft:alter_ground") {
            // AlterGroundTreeDecorator: podzol under the tree, a 3 x 3 cone.
            const auto provider = decorator.find("provider");
            if (provider == decorator.end()) continue;
            const Block state = stateOf(*provider, context.registry, context.random);
            if (state == Block::Air) continue;
            for (const auto& pos : lists.logs) {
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
            // BeehiveDecorator (26.3): one bee nest on the trunk, high enough for the crown to be over it, facing south.
            // Its bees (the block entity's occupants) are not part of this port.
            const float probability = decorator.value("probability", 0.0f);
            if (lists.logs.empty() || !(context.random.nextFloat() < probability)) continue;
            const int lowestLeaf = lowestY(lists.leaves);
            const int lowestLog = lists.logs.front()[1];  // (sorted by y)
            const int highestLog = lists.logs.back()[1];
            int nestY;
            if (!lists.leaves.empty()) {
                nestY = std::max(lowestLeaf - 1, lowestLog + 1);
            } else {
                nestY = std::min(lowestLog + 1 + context.random.nextInt(3), highestLog);
            }
            // SPAWN_DIRECTIONS: Direction.Plane.HORIZONTAL without the opposite of the nest's facing (south): EAST,
            // SOUTH, WEST.
            static constexpr int kSpawn[3][2] = {{1, 0}, {0, 1}, {-1, 0}};
            std::vector<std::array<int, 3>> candidates;
            for (const auto& log : lists.logs) {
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
            static constexpr const char* kFacing[4] = {"north", "east", "south", "west"};
            const float probability = decorator.value("probability", 0.0f);
            if (lists.logs.empty() || !(context.random.nextFloat() < probability)) continue;
            const int lowest = lists.logs.front()[1];
            for (const auto& log : lists.logs) {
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
        } else if (type == "minecraft:shelf_mushroom") {
            // ShelfMushroomDecorator: one roll for the tree, then either a standing tree (two perpendicular horizontal
            // directions drawn once, the logs from 1 to 4 above the lowest -- the below-trunk soil is a trunk block, so
            // it counts as the lowest -- each direction in turn rolled at a quarter; the first that places wins and
            // skips the second roll), or a fallen log (both sides of its cross-section, every log, no break). A
            // mushroom goes in a replaceable spot that is not water and has no water on any side, and standing has no
            // shelf mushroom directly under it; its age is drawn only when it is actually placed.
            const float probability = decorator.value("probability", 0.0f);
            if (!(context.random.nextFloat() >= probability) && !lists.logs.empty()) {
                static constexpr const char* kFacing[4] = {"north", "east", "south", "west"};
                const auto isShelfMushroom = [&context](int x, int y, int z) {
                    return context.registry.type(context.world.get(x, y, z)).name == "shelf_mushroom";
                };
                const auto isWater = [&context](int x, int y, int z) {
                    return context.registry.type(context.world.get(x, y, z)).name == "water";
                };
                const auto waterNearby = [&](int x, int y, int z) {
                    return isWater(x, y, z) || isWater(x + 1, y, z) || isWater(x - 1, y, z) || isWater(x, y, z - 1) ||
                           isWater(x, y, z + 1);
                };
                // TreeDecorator.Context.isReplaceable: BlockState.canBeReplaced -- air, a replaceable block, or a fluid.
                const auto isReplaceable = [&context](int x, int y, int z) {
                    const StateInfo& info = context.registry.state(context.world.get(x, y, z));
                    return info.has(kStateAir) || info.has(kStateReplaceable) || info.has(kStateLiquid);
                };
                const auto placeMushroom = [&](int x, int y, int z, int dir) {
                    const int age = context.random.nextInt(2);
                    const auto state = context.registry.parse(std::string("shelf_mushroom[age=") + std::to_string(age) +
                                                              ",facing=" + kFacing[dir] + "]");
                    if (!state) return false;
                    context.world.set(x, y, z, *state);
                    lists.decorated.push_back({x, y, z});
                    return true;
                };
                const bool fallen = lists.logs.front()[1] == lists.logs.back()[1];  // (logs are sorted by y)
                int dirs[2];
                if (fallen) {
                    // perpendicularToFallenLog: NORTH/SOUTH across a log that runs along X, EAST/WEST across one along Z.
                    if (lists.logs.front()[0] != lists.logs.back()[0]) {
                        dirs[0] = 0;
                        dirs[1] = 2;
                    } else {
                        dirs[0] = 1;
                        dirs[1] = 3;
                    }
                } else {
                    dirs[0] = context.random.nextInt(4);  // Direction.Plane.HORIZONTAL.getRandomDirection
                    dirs[1] = (dirs[0] + 1) & 3;          // getClockWise: N->E->S->W
                }
                const int baseY = lists.logs.front()[1];
                for (const auto& log : lists.logs) {
                    const int dy = log[1] - baseY;
                    if (!fallen && (dy < 1 || dy > 4)) continue;
                    for (int d = 0; d < 2; ++d) {
                        if (context.random.nextFloat() > 0.25f) continue;
                        const int mx = log[0] + kHorizontal[dirs[d]][0], mz = log[2] + kHorizontal[dirs[d]][1];
                        if (!isReplaceable(mx, log[1], mz) || waterNearby(mx, log[1], mz)) continue;
                        if (fallen) {
                            bool touching = false;
                            for (int h = 0; h < 4 && !touching; ++h) {
                                touching = isShelfMushroom(mx + kHorizontal[h][0], log[1], mz + kHorizontal[h][1]) ||
                                           isShelfMushroom(log[0] + kHorizontal[h][0], log[1], log[2] + kHorizontal[h][1]);
                            }
                            if (!touching) placeMushroom(mx, log[1], mz, dirs[d]);
                        } else {
                            if (isShelfMushroom(mx, log[1] - 1, mz)) continue;
                            if (placeMushroom(mx, log[1], mz, dirs[d])) break;
                        }
                    }
                }
            }
        }
        // The pale moss and the creaking heart are not drawn yet: one is a placed feature (the pale moss's patch is a
        // vegetation_patch) and the other needs a block entity, which this port does not have.
    }
}

bool placeTree(Context& context, const nlohmann::json& config, int x, int y, int z) {
    Tree tree{context, config};
    const auto trunkProvider = config.find("trunk_provider");
    const auto foliageProvider = config.find("foliage_provider");
    if (trunkProvider == config.end() || foliageProvider == config.end()) return false;
    tree.trunkProvider = &*trunkProvider;
    tree.foliageProvider = &*foliageProvider;
    static const bool trace = std::getenv("FALCON_FEATURE_TRACE") != nullptr;
    if (trace && !context.nearOnly) {
        const auto nameOf = [](const nlohmann::json& provider) {
            if (provider.is_string()) return provider.get<std::string>();
            return provider.value("id", provider.value("Name", std::string("?")));
        };
        std::fprintf(stderr, "[%d,%d] [tree] at %d,%d,%d trunk %s foliage %s\n", context.world.chunkX(), context.world.chunkZ(), x, y, z,
                     nameOf(*trunkProvider).c_str(), nameOf(*foliageProvider).c_str());
    }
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
    const int height = baseHeight + context.random.nextInt(heightRandA + 1) + context.random.nextInt(heightRandB + 1);
    // FoliagePlacer.foliageHeight (each placer reads its own; the draws happen in this order).
    int foliageHeight = 0;
    if (foliageType == "minecraft:spruce_foliage_placer") {
        foliageHeight = std::max(4, height - providerAt(foliagePlacer, "trunk_height", 1).sample(context.random));
    } else if (foliageType == "minecraft:pine_foliage_placer") {
        foliageHeight = providerAt(foliagePlacer, "height", 3).sample(context.random);
    } else if (foliageType == "minecraft:mega_pine_foliage_placer") {
        foliageHeight = providerAt(foliagePlacer, "crown_height", 5).sample(context.random);
    } else if (foliageType == "minecraft:cherry_foliage_placer") {
        foliageHeight = providerAt(foliagePlacer, "height", 4).sample(context.random);
    } else if (foliageType == "minecraft:poplar_foliage_placer") {
        foliageHeight = providerAt(foliagePlacer, "height", 5).sample(context.random);
    } else if (foliageType == "minecraft:random_spread_foliage_placer") {
        foliageHeight = providerAt(foliagePlacer, "foliage_height", 2).sample(context.random);
    } else if (foliageType == "minecraft:acacia_foliage_placer") {
        foliageHeight = 0;
    } else if (foliageType == "minecraft:dark_oak_foliage_placer") {
        foliageHeight = 4;
    } else {
        foliageHeight = intOf(foliagePlacer, "height", 3);  // blob, fancy, bush, jungle: a plain int, no draw
    }
    // FoliagePlacer.foliageRadius(random, height - foliageHeight). PineFoliagePlacer overrides it: one more draw, over
    // max(1, trunkHeight + 1), which is why a pine's crown is wider than the data's radius says.
    const int trunkHeight = height - foliageHeight;
    int radius = providerAt(foliagePlacer, "radius", 0).sample(context.random);
    if (foliageType == "minecraft:pine_foliage_placer") radius += context.random.nextInt(std::max(1, trunkHeight + 1));

    // RootPlacer.getTrunkOrigin: a rooted tree's trunk starts above the position, on roots.
    const auto rootPlacer = config.find("root_placer");
    const int rootY = y;
    if (rootPlacer != config.end()) {
        y += providerAt(*rootPlacer, "trunk_offset_y", 1).sample(context.random);
        if (const auto through = trunkPlacer.find("can_grow_through"); through != trunkPlacer.end()) tree.growThrough = &*through;
    }
    const int minY = std::min(rootY, y), maxY = std::max(rootY, y) + height + 1;
    if (minY < kMinY + 1 || maxY > kMaxY + 1) return false;
    const int free = tree.maxFreeHeight(height, x, y, z);
    if (trace && !context.nearOnly) {
        std::fprintf(stderr, "[%d,%d] [shape] at %d,%d,%d height %d free %d foliage %d radius %d\n", context.world.chunkX(), context.world.chunkZ(), x, y, z,
                     height, free, foliageHeight, radius);
    }
    if (free < height && (tree.minClipped < 0 || free < tree.minClipped)) return false;

    if (rootPlacer != config.end() && !placeMangroveRoots(tree, *rootPlacer, x, rootY, z, y)) return false;

    std::vector<Attachment> attachments;
    // ---- TrunkPlacer.placeTrunk ----
    // Every placer starts by giving the block under the trunk its soil (placeBelowTrunkBlock), which draws nothing --
    // except where the game asks for the direction it will lean in first (dark oak, forking, bending).
    if (trunkType == "minecraft:fancy_trunk_placer") {
        // FancyTrunkPlacer (the big oak): a straight trunk up to 0.618 of the height, and from the branches' base upward
        // a ring of side branches whose ends each carry a crown of their own, at the height the branch's length allows.
        const int trunkTo = free + 2;
        const int topOffset = worldgen::javaFloor(static_cast<double>(trunkTo) * 0.618);
        const int branchesPerLayer = std::min(1, worldgen::javaFloor(1.382 + std::pow(1.0 * static_cast<double>(trunkTo) / 13.0, 2.0)));
        const int topY = y + topOffset;
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        struct Limb {
            int x, y, z, base;
        };
        std::vector<Limb> limbs;
        limbs.push_back({x, y + trunkTo - 5, z, topOffset});  // (the crown on the trunk itself, added first)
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
        makeLimb(tree, x, y, z, x, y + topOffset, z, true);
        for (const Limb& limb : limbs) {
            // makeBranches: every crown that is not on the trunk gets a branch drawn to it.
            if (limb.x == x && limb.z == z && limb.base == limb.y) continue;  // (the crown on the trunk itself)
            if (!(static_cast<double>(limb.base - y) >= static_cast<double>(trunkTo) * 0.2)) continue;
            makeLimb(tree, x, limb.base, z, limb.x, limb.y, limb.z, true);
        }
        for (const Limb& limb : limbs) {
            if (!(static_cast<double>(limb.base - y) >= static_cast<double>(trunkTo) * 0.2)) continue;
            attachments.push_back({limb.x, limb.y, limb.z, 0, 0, false, limb.base});
        }
    } else if (trunkType == "minecraft:bending_trunk_placer") {
        // BendingTrunkPlacer: a trunk that bends over in its last blocks, with a crown on every log above
        // min_height_for_leaves and one more on each block of the bend.
        const int dir = randomHorizontal(context.random);  // (drawn before the soil, and before the bend start)
        const int bendStart = free - 1;
        int cx = x, cz = z;
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        for (int j = 0; j <= bendStart; ++j) {
            if (j + 1 >= bendStart + context.random.nextInt(2)) {
                cx += kHorizontal[dir][0];
                cz += kHorizontal[dir][1];
            }
            if (tree.valid(cx, y + j, cz)) tree.placeLog(cx, y + j, cz);
            if (j >= intOf(trunkPlacer, "min_height_for_leaves", 1)) attachments.push_back({cx, y + j, cz, 0, 0, false});
        }
        const int bend = providerAt(trunkPlacer, "bend_length", 1).sample(context.random);
        for (int l = 0; l <= bend; ++l) {
            if (tree.valid(cx, y + bendStart + 1 + l, cz)) tree.placeLog(cx, y + bendStart + 1 + l, cz);
            attachments.push_back({cx, y + bendStart + 1 + l, cz, 0, 0, false});
            cx += kHorizontal[dir][0];
            cz += kHorizontal[dir][1];
        }
    } else if (trunkType == "minecraft:cherry_trunk_placer") {
        // CherryTrunkPlacer: one or two side branches out of the upper trunk, each drawn as a walk that leans up and out,
        // and a crown on the top of the trunk when there are three branches.
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        const IntProvider firstStarts = providerAt(trunkPlacer, "branch_start_offset_from_top", 0);
        IntProvider secondStarts = firstStarts;
        secondStarts.max = secondStarts.max - 1;  // UniformInt.of(min, max - 1), as the constructor builds it
        const int firstBase = std::max(0, free - 1 + firstStarts.sample(context.random));
        int secondBase = std::max(0, free - 1 + secondStarts.sample(context.random));
        if (secondBase >= firstBase) ++secondBase;
        const int branchCount = providerAt(trunkPlacer, "branch_count", 1).sample(context.random);
        const bool threeBranches = branchCount == 3;
        const bool twoOrMore = branchCount >= 2;
        const int trunkTop = threeBranches ? free : (twoOrMore ? std::max(firstBase, secondBase) + 1 : firstBase + 1);
        for (int i = 0; i < trunkTop; ++i) tree.placeLog(x, y + i, z);
        if (threeBranches) attachments.push_back({x, y + trunkTop, z, 0, 0, false});
        const int dir = randomHorizontal(context.random);
        const LogAxis axis = kHorizontal[dir][0] != 0 ? LogAxis::X : LogAxis::Z;  // the branch direction's own axis
        const auto branch = [&](int branchDir, int startOffset, bool cutShort) {
            // CherryTrunkPlacer.generateBranch
            int cx = x, cy = y + startOffset, cz = z;
            const int endHeight = free - 1 + providerAt(trunkPlacer, "branch_end_offset_from_top", 0).sample(context.random);
            const bool bend = cutShort || endHeight < startOffset;
            const int length = providerAt(trunkPlacer, "branch_horizontal_length", 2).sample(context.random) + (bend ? 1 : 0);
            const int ex = x + kHorizontal[branchDir][0] * length, ey = y + endHeight, ez = z + kHorizontal[branchDir][1] * length;
            for (int i = 0; i < (bend ? 2 : 1); ++i) {
                cx += kHorizontal[branchDir][0];
                cz += kHorizontal[branchDir][1];
                tree.placeLogAxis(cx, cy, cz, axis);
            }
            // Up if the branch ends above the cursor, down if it ends below it (Direction.UP or DOWN, chosen once).
            const int vertical = ey > cy ? 1 : -1;
            while (true) {
                const int distance = std::abs(cx - ex) + std::abs(cy - ey) + std::abs(cz - ez);
                if (distance == 0) {
                    attachments.push_back({ex, ey + 1, ez, 0, 0, false});
                    return;
                }
                const float ratio = static_cast<float>(std::abs(ey - cy)) / static_cast<float>(distance);
                const bool upward = context.random.nextFloat() < ratio;
                if (upward) {
                    cy += vertical;
                } else {
                    cx += kHorizontal[branchDir][0];
                    cz += kHorizontal[branchDir][1];
                }
                tree.placeLogAxis(cx, cy, cz, upward ? LogAxis::Keep : axis);
            }
        };
        branch(dir, firstBase, firstBase < trunkTop - 1);
        if (twoOrMore) branch(dir ^ 2, secondBase, secondBase < trunkTop - 1);  // getOpposite: N<->S and E<->W
    } else if (trunkType == "minecraft:upwards_branching_trunk_placer") {
        // UpwardsBranchingTrunkPlacer (the mangrove): a straight trunk whose every log may grow a branch that walks up
        // and out, with a crown at its end and one two blocks below it.
        const float branchChance = static_cast<float>(trunkPlacer.value("place_branch_per_log_probability", 0.0));
        for (int i = 0; i < free; ++i) {
            const int logY = y + i;
            if (tree.placeLog(x, logY, z)) {
                if (i < free - 1 && context.random.nextFloat() < branchChance) {
                    const int dir = randomHorizontal(context.random);
                    const int reach = providerAt(trunkPlacer, "extra_branch_length", 0).sample(context.random);
                    const int start = std::max(0, reach - providerAt(trunkPlacer, "extra_branch_length", 0).sample(context.random) - 1);
                    int steps = providerAt(trunkPlacer, "extra_branch_steps", 1).sample(context.random);
                    int bx = x, bz = z, by = logY + start;
                    for (int l = start; l < free && steps > 0; ++l, --steps) {
                        if (l >= 1) {
                            const int wy = logY + l;
                            bx += kHorizontal[dir][0];
                            bz += kHorizontal[dir][1];
                            by = wy;
                            if (tree.placeLog(bx, wy, bz)) ++by;
                            attachments.push_back({bx, wy, bz, 0, 0, false});
                        }
                    }
                    if (by - logY > 1) {
                        attachments.push_back({bx, by, bz, 0, 0, false});
                        attachments.push_back({bx, by - 2, bz, 0, 0, false});
                    }
                }
            }
            if (i == free - 1) attachments.push_back({x, logY + 1, z, 0, 0, false});
        }
    } else if (trunkType == "minecraft:dark_oak_trunk_placer") {
        // DarkOakTrunkPlacer: a 2 x 2 trunk that leans one block over its top third, with a wide flat crown and side
        // branches on a ring two blocks out. Its soil is a 2 x 2 patch, written through the trunk setter like the logs
        // (four placeBelowTrunkBlock calls), and its lean is drawn AFTER the direction it leans in.
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        placeBelowTrunk(context, config, x + 1, y - 1, z, tree.logs);
        placeBelowTrunk(context, config, x, y - 1, z + 1, tree.logs);
        placeBelowTrunk(context, config, x + 1, y - 1, z + 1, tree.logs);
        const int dir = randomHorizontal(context.random);
        const int lean = free - context.random.nextInt(4);
        int steps = 2 - context.random.nextInt(3);
        int cx = x, cz = z;
        const int top = y + free - 1;
        for (int k = 0; k < free; ++k) {
            if (k >= lean && steps > 0) {
                cx += kHorizontal[dir][0];
                cz += kHorizontal[dir][1];
                --steps;
            }
            const int yy = y + k;
            if (!tree.isAirOrLeaves(cx, yy, cz)) continue;
            tree.placeLog(cx, yy, cz);
            tree.placeLog(cx + 1, yy, cz);
            tree.placeLog(cx, yy, cz + 1);
            tree.placeLog(cx + 1, yy, cz + 1);
        }
        attachments.push_back({cx, top, cz, 0, 0, true});
        for (int dx = -1; dx <= 2; ++dx) {
            for (int dz = -1; dz <= 2; ++dz) {
                const bool inside = dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1;
                if (inside || context.random.nextInt(3) > 0) continue;
                const int branchHeight = context.random.nextInt(3) + 2;
                for (int l = 0; l < branchHeight; ++l) tree.placeLog(x + dx, top - l - 1, z + dz);
                attachments.push_back({x + dx, top, z + dz, 0, 0, false});
            }
        }
    } else if (trunkType == "minecraft:giant_trunk_placer" || trunkType == "minecraft:mega_jungle_trunk_placer") {
        // GiantTrunkPlacer: a 2 x 2 trunk whose corners stop one block below the top, on a 2 x 2 patch of soil.
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        placeBelowTrunk(context, config, x + 1, y - 1, z, tree.logs);
        placeBelowTrunk(context, config, x, y - 1, z + 1, tree.logs);
        placeBelowTrunk(context, config, x + 1, y - 1, z + 1, tree.logs);
        for (int k = 0; k < free; ++k) {
            tree.placeLogIfFree(x, y + k, z);
            if (k < free - 1) {
                tree.placeLogIfFree(x + 1, y + k, z);
                tree.placeLogIfFree(x + 1, y + k, z + 1);
                tree.placeLogIfFree(x, y + k, z + 1);
            }
        }
        attachments.push_back({x, y + free, z, 0, 0, true});
        if (trunkType == "minecraft:mega_jungle_trunk_placer") {
            // MegaJungleTrunkPlacer: branches in a ring, their ends carrying a crown of their own.
            int branchY = free - 2 - context.random.nextInt(4);
            while (branchY > free / 2) {
                const float angle = context.random.nextFloat() * 6.2831855f;
                int bx = 0, bz = 0;
                for (int k = 0; k < 5; ++k) {
                    bx = static_cast<int>(1.5f + static_cast<float>(std::cos(static_cast<double>(angle))) * static_cast<float>(k));
                    bz = static_cast<int>(1.5f + static_cast<float>(std::sin(static_cast<double>(angle))) * static_cast<float>(k));
                    tree.placeLog(x + bx, y + branchY - 3 + k / 2, z + bz);
                }
                attachments.push_back({x + bx, y + branchY, z + bz, -2, 0, false});
                branchY -= 2 + context.random.nextInt(4);
            }
        }
    } else if (trunkType == "minecraft:forking_trunk_placer") {
        // ForkingTrunkPlacer (the acacia): a trunk that leans for its top `3 - nextInt(3)` blocks and forks in two. The
        // second fork only happens when the second direction it draws differs from the first; a repeat returns the
        // trunk as it stands (that is the game's own early return, not a re-roll).
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        const int dir = randomHorizontal(context.random);
        const int lean = free - context.random.nextInt(4) - 1;
        int steps = 3 - context.random.nextInt(3);
        int cx = x, cz = z;
        int lastLog = -1;
        for (int k = 0; k < free; ++k) {
            if (k >= lean && steps > 0) {
                cx += kHorizontal[dir][0];
                cz += kHorizontal[dir][1];
                --steps;
            }
            if (tree.placeLog(cx, y + k, cz)) lastLog = y + k + 1;
        }
        if (lastLog >= 0) attachments.push_back({cx, lastLog, cz, 1, 0, false});
        const int dir2 = randomHorizontal(context.random);
        // A second fork that draws the same direction is no fork at all: the game returns its list as it stands (the
        // draws of the trunk happen either way, which is why this is not a re-roll).
        int forkLean = 0, forkSteps = 0;
        const bool fork = dir2 != dir;
        if (fork) {
            forkLean = lean - context.random.nextInt(2) - 1;
            forkSteps = 1 + context.random.nextInt(3);
        }
        int fx = x, fz = z;
        lastLog = -1;
        for (int k = forkLean; fork && k < free && forkSteps > 0; ++k, --forkSteps) {
            if (k < 1) continue;
            fx += kHorizontal[dir2][0];
            fz += kHorizontal[dir2][1];
            if (tree.placeLog(fx, y + k, fz)) lastLog = y + k + 1;
        }
        if (lastLog >= 0) attachments.push_back({fx, lastLog, fz, 0, 0, false});
    } else if (trunkType == "minecraft:poplar_trunk_placer") {
        // PoplarTrunkPlacer: a straight trunk with side branches jutting out one block at the layer below the crown's
        // base, and the crown on the top of the branch zone. The direction shuffle runs at every trunk block, branch
        // layer or not, and the branch amount is drawn only at the branch layer after that block's shuffle.
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        const int aboveBranches = providerAt(trunkPlacer, "trunk_height_above_branches", 0).sample(context.random);
        const int branchBase = free - aboveBranches;
        // Direction.values(): DOWN, UP, NORTH, SOUTH, WEST, EAST. The two vertical ones are filtered out after the
        // shuffle of all six (their places in the shuffle do not change the horizontal order).
        static constexpr int kAllDirectionXZ[6][2] = {{0, 0}, {0, 0}, {0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (int k = 0; k < free; ++k) {
            tree.placeLog(x, y + k, z);
            std::array<int, 6> shuffled = {0, 1, 2, 3, 4, 5};
            for (int i = 6; i > 1; --i) {
                std::swap(shuffled[static_cast<std::size_t>(i - 1)], shuffled[static_cast<std::size_t>(context.random.nextInt(i))]);
            }
            int branches[4] = {0, 0, 0, 0};
            int branchCount = 0;
            for (const int dir : shuffled) {
                if (dir >= 2) branches[branchCount++] = dir;
            }
            if (branchBase - 1 == k) {
                const int amount = providerAt(trunkPlacer, "branch_amount", 0).sample(context.random);
                for (int b = 0; b < amount && b < 4; ++b) {
                    const int dir = branches[b];
                    tree.placeLogAxis(x + kAllDirectionXZ[dir][0], y + k, z + kAllDirectionXZ[dir][1],
                                      kAllDirectionXZ[dir][1] != 0 ? LogAxis::Z : LogAxis::X);
                }
            }
        }
        attachments.push_back({x, y + branchBase, z, 0, 0, false});
    } else {
        // StraightTrunkPlacer: a straight trunk up to the free height.
        placeBelowTrunk(context, config, x, y - 1, z, tree.logs);
        for (int k = 0; k < free; ++k) tree.placeLog(x, y + k, z);
        attachments.push_back({x, y + free, z, 0, 0, false});
    }
    // ---- the foliage ----
    for (const Attachment& attachment : attachments) {
        createFoliage(tree, attachment, foliageHeight, radius);
    }
    // ---- the decorators (the ones that change how a tree looks) ----
    // (TreeFeature.place runs them unless the tree wrote nothing at all: a trunk without a crown still gets its vines)
    const auto decorators = config.find("decorators");
    if (decorators != config.end() && decorators->is_array() && !(tree.logs.empty() && tree.leaves.empty())) {
        TreeDecoratorLists lists;
        lists.logs = tree.logs;
        lists.leaves = tree.leaves;
        lists.decorated = tree.decorated;
        runDecorators(context, *decorators, lists);
        tree.decorated = std::move(lists.decorated);  // (updateLeaves measures its box over it)
    }
    // ---- TreeFeature.updateLeaves: the `distance` a leaf is saved with ----
    updateLeafDistances(tree);
    return true;
}

}  // namespace features
}  // namespace falcon
