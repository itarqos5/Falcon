// The sculk spreader of a sculk catalyst (SculkSpreader, SculkCatalystBlockEntity and its CatalystListener, SculkCatalystBlock), with the
// three behaviours its cursors call (SculkBlock, SculkVeinBlock and SculkBehaviour.DEFAULT) and the MultifaceSpreader the veins spread by.
// A mob that dies within eight blocks of a catalyst makes the nearest one bloom and gives its spreader the mob's experience as charge;
// every game tick each catalyst moves its cursors on: a sculk block grows a sculk sensor or a shrieker above itself, a vein spreads veins
// and sculk, and anything else only carries the charge along. Its particles and sounds are LevelEventHandler's 3006.
//
// The world is read through SculkWorld, which the session builds from its own blocks, tags, sound and random numbers.
// Approximations: a sturdy face and a full collision cube are read as the same thing (the convention of this port's other files);
// Block.pushEntitiesUp is not done; a charge particle does not turn to its face (ParticleOptions carries no roll); and the session
// reports only the deaths of mobs a player killed (entityDied), so a mob that dies some other way does not bloom a catalyst.

#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

// What the sculk spreader needs of the world: the blocks and their registry, the block tags, and the sound, level event and random
// numbers of the session.
struct SculkWorld {
    const BlockRegistry* registry = nullptr;
    const BlockTags* tags = nullptr;
    std::function<Block(int, int, int)> block;
    std::function<void(int, int, int, Block)> place;  // Level.setBlockAndUpdate
    std::function<void(const char*, int, int, int, float, float)> sound;  // a sound at the middle of the block
    std::function<void(int, int, int, int)> levelEvent;  // levelEvent 3006 with its data
    std::function<int(int)> randomInt;  // [0, bound)
    std::function<float()> randomFloat;  // [0, 1)
};

namespace {

// Direction.values() order (DOWN, UP, NORTH, SOUTH, WEST, EAST). A face's bit in MultifaceBlock.pack is its index here.
constexpr int kSculkDown = 0, kSculkUp = 1, kSculkNorth = 2, kSculkSouth = 3, kSculkWest = 4, kSculkEast = 5;
constexpr int kSculkStepX[6] = {0, 0, 0, 0, -1, 1};
constexpr int kSculkStepY[6] = {-1, 1, 0, 0, 0, 0};
constexpr int kSculkStepZ[6] = {0, 0, -1, 1, 0, 0};
constexpr const char* kSculkFace[6] = {"down", "up", "north", "south", "west", "east"};  // the face properties of the vein

int sculkOpposite(int face) { return face ^ 1; }
// Direction.Axis of a face: 0 x, 1 y, 2 z
int sculkAxis(int face) { return face < 2 ? 1 : (face < 4 ? 2 : 0); }

// SculkSpreader.createLevelSpreader: SCULK_REPLACEABLE, growthSpawnCost 10, noGrowthRadius 4, chargeDecayRate 10, additionalDecayRate 5.
constexpr int kSculkGrowthSpawnCost = 10;
constexpr int kSculkNoGrowthRadius = 4;
constexpr int kSculkChargeDecayRate = 10;
constexpr int kSculkAdditionalDecayRate = 5;
constexpr int kSculkMaxCharge = 1000;         // SculkSpreader.MAX_CHARGE
constexpr std::size_t kSculkMaxCursors = 32;  // SculkSpreader.MAX_CURSORS
constexpr int kSculkMaxCursorDistance = 1024;  // SculkSpreader.MAX_CURSOR_DISTANCE (chessboard)
constexpr int kSculkInhibitorRange = 4;       // SculkBlock.canPlaceGrowth: findBlocksIn four blocks out in x and z, two up
constexpr int kSculkMaxInhibitors = 2;        // atMostMatched(2)

// ChargeCursor.NON_CORNER_NEIGHBOURS: the 18 offsets of the 3 x 3 x 3 box that are neither a corner nor the centre, in BlockPos.betweenClosed order.
constexpr int kSculkNeighbours[18][3] = {
    {-1, -1, 0}, {-1, 0, -1}, {-1, 0, 0}, {-1, 0, 1}, {-1, 1, 0}, {0, -1, -1}, {0, -1, 0}, {0, -1, 1}, {0, 0, -1},
    {0, 0, 1},   {0, 1, -1},  {0, 1, 0},  {0, 1, 1},  {1, -1, 0}, {1, 0, -1}, {1, 0, 0},  {1, 0, 1},  {1, 1, 0},
};

// MultifaceSpreader.SpreadType: where a face may spread to (the same position, the same plane, round the corner).
enum class SculkSpreadType : std::uint8_t { SamePosition, SamePlane, WrapAround };
// MultifaceSpreader.DEFAULT_SPREAD_ORDER (the vein spreader) and SculkVeinBlock's same-space spreader (one type only).
constexpr SculkSpreadType kSculkVeinOrder[3] = {SculkSpreadType::SamePosition, SculkSpreadType::SamePlane, SculkSpreadType::WrapAround};
constexpr SculkSpreadType kSculkSameSpaceOrder[1] = {SculkSpreadType::SamePosition};

// MultifaceSpreader.SpreadPos: a block and the face of it that is to be filled.
struct SculkSpreadPos {
    std::array<int, 3> pos{};
    int face = 0;
};

// SculkBehaviour: SculkBlock and SculkVeinBlock implement it; every other block answers SculkBehaviour.DEFAULT.
enum class SculkKind : std::uint8_t { Default, Sculk, Vein };

// Util.shuffle: Fisher-Yates from the end, one nextInt per step.
template <std::size_t N>
void sculkShuffle(std::array<int, N>& items, const SculkWorld& world) {
    for (std::size_t i = N; i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(world.randomInt(static_cast<int>(i)));
        std::swap(items[i - 1], items[j]);
    }
}

int sculkManhattan(const std::array<int, 3>& a, const std::array<int, 3>& b) {
    return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]);
}

double sculkDistSqr(const std::array<int, 3>& a, const std::array<int, 3>& b) {
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

std::array<int, 3> sculkStep(const std::array<int, 3>& p, int face) {
    return {p[0] + kSculkStepX[face], p[1] + kSculkStepY[face], p[2] + kSculkStepZ[face]};
}

// SculkSpreader.updateCursors, ChargeCursor.update and the three behaviours, on one catalyst's cursors.
class SculkSpread {
public:
    explicit SculkSpread(const SculkWorld& world) : w_(world) {}

    // SculkSpreader.updateCursors: every cursor takes its turn, cursors that meet on one block merge (up to 1000 charge together), and a
    // cursor that has run out is dropped. The charge that leaves a block is levelEvent 3006 with the faces it leaves from.
    void updateCursors(std::vector<SculkChargeCursor>& cursors, const std::array<int, 3>& origin, bool spreadVeins);

private:
    [[nodiscard]] Block at(const std::array<int, 3>& p) const { return w_.block(p[0], p[1], p[2]); }
    [[nodiscard]] std::string_view name(Block b) const { return w_.registry->type(b).name; }
    [[nodiscard]] Block find(std::string_view blockName) const { return w_.registry->find(blockName).value_or(Block::Air); }
    [[nodiscard]] bool isAir(Block b) const { return w_.registry->isAir(b); }
    [[nodiscard]] bool isSculk(Block b) const { return name(b) == "sculk"; }
    [[nodiscard]] bool isVein(Block b) const { return name(b) == "sculk_vein"; }
    [[nodiscard]] bool hasFace(Block b, int face) const { return w_.registry->get(b, kSculkFace[face]) == "true"; }
    [[nodiscard]] bool hasAnyFace(Block b) const {
        for (int face = 0; face < 6; ++face) {
            if (hasFace(b, face)) return true;
        }
        return false;
    }
    // A full block: the face toward a neighbour is sturdy (MultifaceBlock.canAttachTo, BlockStateBase.isFaceSturdy).
    [[nodiscard]] bool fullCube(Block b) const { return w_.registry->state(b).has(kStateFullCollision); }
    [[nodiscard]] bool waterlogged(Block b) const { return w_.registry->get(b, "waterlogged") == "true"; }
    // FluidState.is(WATER): the water block at any level, or a block that holds water.
    [[nodiscard]] bool waterFluid(Block b) const { return name(b) == "water" || waterlogged(b); }
    [[nodiscard]] bool fluidNonEmpty(Block b) const { return waterFluid(b) || name(b) == "lava"; }
    // FluidState.isSourceOfType(WATER): a water source, or a block that holds one.
    [[nodiscard]] bool waterSource(Block b) const { return (name(b) == "water" && w_.registry->state(b).fluidLevel == 0) || waterlogged(b); }
    // BlockState.canBeReplaced (air, water, the plants that give way, a vein).
    [[nodiscard]] bool canBeReplaced(Block b) const {
        return w_.registry->state(b).has(kStateReplaceable) || isAir(b) || isVein(b) || (name(b) == "water" && w_.registry->state(b).fluidLevel == 0);
    }
    [[nodiscard]] bool inTag(std::string_view tag, Block b) const { return w_.tags->contains(tag, static_cast<std::size_t>(w_.registry->state(b).block)); }

    [[nodiscard]] SculkKind kindOf(Block b) const {
        if (isSculk(b)) return SculkKind::Sculk;
        if (isVein(b)) return SculkKind::Vein;
        return SculkKind::Default;
    }

    // ---- ChargeCursor
    [[nodiscard]] static bool unreasonable(const std::array<int, 3>& pos, const std::array<int, 3>& origin) {
        return std::max({std::abs(pos[0] - origin[0]), std::abs(pos[1] - origin[1]), std::abs(pos[2] - origin[2])}) > kSculkMaxCursorDistance;
    }
    void update(SculkChargeCursor& cursor, const std::array<int, 3>& origin, bool spreadVeins);
    [[nodiscard]] bool validMovementPos(const SculkChargeCursor& cursor, std::array<int, 3>& out);
    [[nodiscard]] bool isMovementUnobstructed(const std::array<int, 3>& from, const std::array<int, 3>& to) const;
    [[nodiscard]] bool unobstructed(const std::array<int, 3>& from, int face) const { return !fullCube(at(sculkStep(from, face))); }
    [[nodiscard]] bool hasSubstrateAccess(Block state, const std::array<int, 3>& pos) const;
    [[nodiscard]] int availableFaces(Block state) const {
        int faces = 0;
        for (int face = 0; face < 6; ++face) {
            if (hasFace(state, face)) faces |= 1 << face;
        }
        return faces;
    }
    [[nodiscard]] static int updateDecayDelay(int decayDelay, SculkKind kind) { return kind == SculkKind::Default ? std::max(decayDelay - 1, 0) : 1; }

    // ---- SculkBehaviour, by kind
    [[nodiscard]] bool attemptSpreadVein(Block state, SculkKind kind, const SculkChargeCursor& cursor);
    [[nodiscard]] int attemptUseCharge(SculkChargeCursor& cursor, const std::array<int, 3>& origin, bool spreadVeins, SculkKind kind);
    void onDischarged(Block state, const std::array<int, 3>& pos);

    // ---- SculkBlock
    [[nodiscard]] int sculkUseCharge(const SculkChargeCursor& cursor, const std::array<int, 3>& origin);
    [[nodiscard]] bool canPlaceGrowth(const std::array<int, 3>& pos) const;
    [[nodiscard]] Block randomGrowthState(const std::array<int, 3>& pos);
    [[nodiscard]] static int decayPenalty(const std::array<int, 3>& pos, const std::array<int, 3>& origin, int charge);

    // ---- SculkVeinBlock
    [[nodiscard]] int veinUseCharge(SculkChargeCursor& cursor, bool spreadVeins);
    [[nodiscard]] bool attemptPlaceSculk(const std::array<int, 3>& pos);
    [[nodiscard]] bool regrow(const std::array<int, 3>& pos, Block existing, int faces);

    // ---- MultifaceSpreader, with SculkVeinBlock's SculkVeinSpreaderConfig
    long spreadAll(Block state, const std::array<int, 3>& pos, bool sameSpaceOnly);
    [[nodiscard]] bool spreadFromFaceTowardDirection(Block state, const std::array<int, 3>& pos, int fromFace, int toward, bool sameSpaceOnly);
    [[nodiscard]] std::optional<SculkSpreadPos> getSpreadFromFaceTowardDirection(Block state, const std::array<int, 3>& pos, int startingFace,
                                                                                int spreadDirection, bool sameSpaceOnly) const;
    [[nodiscard]] static SculkSpreadPos spreadPosFor(SculkSpreadType type, const std::array<int, 3>& pos, int spreadDirection, int fromFace);
    [[nodiscard]] bool canSpreadFrom(Block state, int face) const { return !isVein(state) || hasFace(state, face); }
    [[nodiscard]] bool canSpreadInto(const std::array<int, 3>& source, const SculkSpreadPos& target) const;
    [[nodiscard]] bool stateCanBeReplaced(const std::array<int, 3>& source, const SculkSpreadPos& target, Block existing) const;
    [[nodiscard]] bool isValidStateForPlacement(Block oldState, const SculkSpreadPos& target) const;
    [[nodiscard]] std::optional<Block> stateForPlacement(Block oldState, const SculkSpreadPos& target) const;
    bool placeBlock(const SculkSpreadPos& target);

    const SculkWorld& w_;
};

void SculkSpread::updateCursors(std::vector<SculkChargeCursor>& cursors, const std::array<int, 3>& origin, bool spreadVeins) {
    if (cursors.empty()) return;
    std::vector<SculkChargeCursor> processed;
    std::map<std::array<int, 3>, std::size_t> mergeable;  // where -> the processed cursor that takes the charge there
    std::map<std::array<int, 3>, int> chargeMap;          // where -> the charge that arrives there this tick
    for (SculkChargeCursor cursor : cursors) {
        if (unreasonable(cursor.pos, origin)) continue;  // ChargeCursor.isPosUnreasonable: the cursor is dropped
        update(cursor, origin, spreadVeins);
        if (cursor.charge <= 0) {
            w_.levelEvent(cursor.pos[0], cursor.pos[1], cursor.pos[2], 0);  // levelEvent 3006 with no data: the pop of a spent cursor
            continue;
        }
        chargeMap[cursor.pos] += cursor.charge;
        const auto found = mergeable.find(cursor.pos);
        if (found == mergeable.end()) {
            mergeable[cursor.pos] = processed.size();
            processed.push_back(cursor);
        } else if (cursor.charge + processed[found->second].charge <= kSculkMaxCharge) {
            // ChargeCursor.mergeWith: the charge is added to the cursor already there, which waits the shorter of the two delays
            SculkChargeCursor& existing = processed[found->second];
            existing.charge += cursor.charge;
            existing.updateDelay = std::min(existing.updateDelay, cursor.updateDelay);
        } else {
            processed.push_back(cursor);
            if (cursor.charge < processed[found->second].charge) found->second = processed.size() - 1;
        }
    }
    for (const auto& [where, charge] : chargeMap) {
        const auto found = mergeable.find(where);
        if (charge <= 0 || found == mergeable.end()) continue;
        const SculkChargeCursor& cursor = processed[found->second];
        if (!cursor.hasFacings) continue;  // a cursor that never stood on sculk has no faces to leave from
        // SculkSpreader.updateCursors: the particles grow with the charge (log1p) and carry the faces the cursor stands on
        const int numParticles = static_cast<int>(std::log1p(static_cast<double>(charge)) / static_cast<double>(2.3f)) + 1;
        w_.levelEvent(where[0], where[1], where[2], (numParticles << 6) + cursor.faces);
    }
    cursors = std::move(processed);
}

// ChargeCursor.update: the cursor waits out its delay, spends or spreads its charge on the block it stands on, then moves to a neighbour.
void SculkSpread::update(SculkChargeCursor& cursor, const std::array<int, 3>& origin, bool spreadVeins) {
    if (cursor.charge <= 0) return;  // ChargeCursor.shouldUpdate (the origin's chunk is loaded: the session checks it)
    if (cursor.updateDelay > 0) {
        --cursor.updateDelay;
        return;
    }
    Block state = at(cursor.pos);
    SculkKind kind = kindOf(state);
    if (spreadVeins && attemptSpreadVein(state, kind, cursor)) {
        if (kind != SculkKind::Sculk) {  // SculkBehaviour.canChangeBlockStateOnSpread: sculk keeps its state
            state = at(cursor.pos);
            kind = kindOf(state);
        }
        w_.sound("block.sculk.spread", cursor.pos[0], cursor.pos[1], cursor.pos[2], 1.0f, 1.0f);  // SoundEvents.SCULK_BLOCK_SPREAD
    }
    cursor.charge = attemptUseCharge(cursor, origin, spreadVeins, kind);
    if (cursor.charge <= 0) {
        onDischarged(state, cursor.pos);
        return;
    }
    std::array<int, 3> target{};
    if (validMovementPos(cursor, target)) {
        onDischarged(state, cursor.pos);
        cursor.pos = target;
        state = at(target);
    }
    // (the faces and the decay are those of the block the charge is on now, but the delay and the decay rule are the behaviour it had before it moved)
    if (kindOf(state) != SculkKind::Default) {
        cursor.faces = availableFaces(state);
        cursor.hasFacings = true;
    }
    cursor.decayDelay = updateDecayDelay(cursor.decayDelay, kind);
    cursor.updateDelay = 1;  // SculkBehaviour.getSculkSpreadDelay
}

// ChargeCursor.getValidMovementPos: the first neighbour (in a shuffled order) that is a sculk block or a vein the charge can move into, and
// that has a way in; one with substrate to spread onto ends the search.
bool SculkSpread::validMovementPos(const SculkChargeCursor& cursor, std::array<int, 3>& out) {
    std::array<int, 18> order{};
    std::iota(order.begin(), order.end(), 0);
    sculkShuffle(order, w_);
    std::array<int, 3> chosen = cursor.pos;
    for (const int k : order) {
        const std::array<int, 3> neighbour = {cursor.pos[0] + kSculkNeighbours[k][0], cursor.pos[1] + kSculkNeighbours[k][1], cursor.pos[2] + kSculkNeighbours[k][2]};
        const Block transferee = at(neighbour);
        if (kindOf(transferee) != SculkKind::Default && isMovementUnobstructed(cursor.pos, neighbour)) {
            chosen = neighbour;
            if (hasSubstrateAccess(transferee, neighbour)) break;
        }
    }
    if (chosen == cursor.pos) return false;
    out = chosen;
    return true;
}

// ChargeCursor.isMovementUnobstructed: a step that is not a single face needs a clear way round it, through one of the two faces it does not use.
bool SculkSpread::isMovementUnobstructed(const std::array<int, 3>& from, const std::array<int, 3>& to) const {
    if (sculkManhattan(from, to) == 1) return true;
    const int dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
    const int dirX = dx < 0 ? kSculkWest : kSculkEast;
    const int dirY = dy < 0 ? kSculkDown : kSculkUp;
    const int dirZ = dz < 0 ? kSculkNorth : kSculkSouth;
    if (dx == 0) return unobstructed(from, dirY) || unobstructed(from, dirZ);
    return dy == 0 ? (unobstructed(from, dirX) || unobstructed(from, dirZ)) : (unobstructed(from, dirX) || unobstructed(from, dirY));
}

// SculkVeinBlock.hasSubstrateAccess: a vein with a face toward a block the sculk may replace.
bool SculkSpread::hasSubstrateAccess(Block state, const std::array<int, 3>& pos) const {
    if (!isVein(state)) return false;
    for (int face = 0; face < 6; ++face) {
        if (hasFace(state, face) && inTag("#minecraft:sculk_replaceable", at(sculkStep(pos, face)))) return true;
    }
    return false;
}

// SculkBehaviour.attemptSpreadVein: sculk and a vein spread through the vein spreader; anything else either fills its own position with
// veins (no faces yet), regrows a vein where it is (it has faces), or spreads through the vein spreader.
bool SculkSpread::attemptSpreadVein(Block state, SculkKind kind, const SculkChargeCursor& cursor) {
    if (kind != SculkKind::Default) return spreadAll(state, cursor.pos, false) > 0;
    if (!cursor.hasFacings) return spreadAll(state, cursor.pos, true) > 0;  // SculkVeinBlock.sameSpaceSpreader
    if (cursor.faces != 0) {  // SculkBehaviour.DEFAULT: air or water only, and a vein regrown there
        if (!isAir(state) && !waterFluid(state)) return false;
        return regrow(cursor.pos, state, cursor.faces);
    }
    return spreadAll(state, cursor.pos, false) > 0;
}

// SculkBehaviour.attemptUseCharge, by kind.
int SculkSpread::attemptUseCharge(SculkChargeCursor& cursor, const std::array<int, 3>& origin, bool spreadVeins, SculkKind kind) {
    switch (kind) {
        case SculkKind::Sculk: return sculkUseCharge(cursor, origin);
        case SculkKind::Vein: return veinUseCharge(cursor, spreadVeins);
        case SculkKind::Default: break;
    }
    return cursor.decayDelay > 0 ? cursor.charge : 0;  // SculkBehaviour.DEFAULT
}

// SculkBehaviour.onDischarged: a vein takes back the faces that look at sculk, and goes to air (or water) when nothing holds it.
void SculkSpread::onDischarged(Block state, const std::array<int, 3>& pos) {
    if (!isVein(state)) return;
    for (int face = 0; face < 6; ++face) {
        if (hasFace(state, face) && isSculk(at(sculkStep(pos, face)))) state = w_.registry->with(state, kSculkFace[face], "false");
    }
    if (!hasAnyFace(state)) state = fluidNonEmpty(at(pos)) ? find("water") : Block::Air;
    w_.place(pos[0], pos[1], pos[2], state);
}

// SculkBlock.attemptUseCharge: one time in chargeDecayRate the charge grows a sensor or a shrieker above the block (where that can be),
// paying the growth's cost; where it cannot, it loses a little charge, more the further it is from the catalyst.
int SculkSpread::sculkUseCharge(const SculkChargeCursor& cursor, const std::array<int, 3>& origin) {
    const int charge = cursor.charge;
    if (charge == 0 || w_.randomInt(kSculkChargeDecayRate) != 0) return charge;
    const std::array<int, 3>& where = cursor.pos;
    // BlockPos.closerThan: the squared distance is below the radius squared
    const bool close = sculkDistSqr(where, origin) < static_cast<double>(kSculkNoGrowthRadius * kSculkNoGrowthRadius);
    if (!close && canPlaceGrowth(where)) {
        if (w_.randomInt(kSculkGrowthSpawnCost) < charge) {
            const std::array<int, 3> above = sculkStep(where, kSculkUp);
            const Block growth = randomGrowthState(above);
            w_.place(above[0], above[1], above[2], growth);
            w_.sound(name(growth) == "sculk_shrieker" ? "block.sculk_shrieker.place" : "block.sculk_sensor.place", where[0], where[1], where[2], 1.0f, 1.0f);
        }
        return std::max(0, charge - kSculkGrowthSpawnCost);
    }
    return w_.randomInt(kSculkAdditionalDecayRate) != 0 ? charge : charge - (close ? 1 : decayPenalty(where, origin, charge));
}

// SculkBlock.getDecayPenalty: the charge lost grows with the square of the distance past the no-growth radius, and is at most half.
int SculkSpread::decayPenalty(const std::array<int, 3>& pos, const std::array<int, 3>& origin, int charge) {
    const float outerDistance = static_cast<float>(std::sqrt(sculkDistSqr(pos, origin))) - static_cast<float>(kSculkNoGrowthRadius);
    const float outerDistanceSquared = outerDistance * outerDistance;
    const int maxReachSquared = (24 - kSculkNoGrowthRadius) * (24 - kSculkNoGrowthRadius);
    const float distanceFactor = std::min(1.0f, outerDistanceSquared / static_cast<float>(maxReachSquared));
    return std::max(1, static_cast<int>(static_cast<float>(charge) * distanceFactor * 0.5f));
}

// SculkBlock.canPlaceGrowth: the block above is open (air or water), and there are at most two growth inhibitors in the box around.
bool SculkSpread::canPlaceGrowth(const std::array<int, 3>& pos) const {
    const Block above = at(sculkStep(pos, kSculkUp));
    if (!(isAir(above) || name(above) == "water")) return false;
    int inhibitors = 0;
    for (int x = pos[0] - kSculkInhibitorRange; x <= pos[0] + kSculkInhibitorRange; ++x) {
        for (int y = pos[1]; y <= pos[1] + 2; ++y) {
            for (int z = pos[2] - kSculkInhibitorRange; z <= pos[2] + kSculkInhibitorRange; ++z) {
                if (inTag("#minecraft:sculk_growth_inhibitors", at({x, y, z}))) ++inhibitors;
            }
        }
    }
    return inhibitors <= kSculkMaxInhibitors;
}

// SculkBlock.getRandomGrowthState: a shrieker one time in eleven (one that cannot summon: it is not in a world generation), else a sensor;
// waterlogged where the block it takes the place of is water.
Block SculkSpread::randomGrowthState(const std::array<int, 3>& pos) {
    Block state = Block::Air;
    if (w_.randomInt(11) == 0) {
        state = w_.registry->with(find("sculk_shrieker"), "can_summon", "false");
    } else {
        state = find("sculk_sensor");
    }
    if (!w_.registry->get(state, "waterlogged").empty() && fluidNonEmpty(at(pos))) state = w_.registry->with(state, "waterlogged", "true");
    return state;
}

// SculkVeinBlock.attemptUseCharge: a vein leaves sculk where it can and pays a charge for it; otherwise one time in chargeDecayRate it
// loses half its charge.
int SculkSpread::veinUseCharge(SculkChargeCursor& cursor, bool spreadVeins) {
    if (spreadVeins && attemptPlaceSculk(cursor.pos)) return cursor.charge - 1;
    return w_.randomInt(kSculkChargeDecayRate) == 0 ? static_cast<int>(std::floor(static_cast<float>(cursor.charge) * 0.5f)) : cursor.charge;
}

// SculkVeinBlock.attemptPlaceSculk: the first face (in a shuffled order) that looks at a block the sculk may replace gets sculk there; the
// new sculk spreads its veins and the veins beside it are discharged.
bool SculkSpread::attemptPlaceSculk(const std::array<int, 3>& pos) {
    const Block state = at(pos);
    std::array<int, 6> order{};
    std::iota(order.begin(), order.end(), 0);
    sculkShuffle(order, w_);
    for (const int support : order) {
        if (!hasFace(state, support)) continue;
        const std::array<int, 3> supportPos = sculkStep(pos, support);
        if (!inTag("#minecraft:sculk_replaceable", at(supportPos))) continue;
        const Block sculk = find("sculk");
        w_.place(supportPos[0], supportPos[1], supportPos[2], sculk);
        w_.sound("block.sculk.spread", supportPos[0], supportPos[1], supportPos[2], 1.0f, 1.0f);
        spreadAll(sculk, supportPos, false);
        const int skip = sculkOpposite(support);
        for (int face = 0; face < 6; ++face) {
            if (face == skip) continue;
            const std::array<int, 3> veinPos = sculkStep(supportPos, face);
            const Block possible = at(veinPos);
            if (isVein(possible)) onDischarged(possible, veinPos);
        }
        return true;
    }
    return false;
}

// SculkVeinBlock.regrow: a vein with the faces that have something to hold them, waterlogged where there was fluid.
bool SculkSpread::regrow(const std::array<int, 3>& pos, Block existing, int faces) {
    Block next = find("sculk_vein");
    bool any = false;
    for (int face = 0; face < 6; ++face) {
        if ((faces & (1 << face)) == 0) continue;
        if (fullCube(at(sculkStep(pos, face)))) {  // MultifaceBlock.canAttachTo
            next = w_.registry->with(next, kSculkFace[face], "true");
            any = true;
        }
    }
    if (!any) return false;
    if (fluidNonEmpty(existing)) next = w_.registry->with(next, "waterlogged", "true");
    w_.place(pos[0], pos[1], pos[2], next);
    return true;
}

// MultifaceSpreader.spreadAll: every face the state can spread from, toward every direction, with the target the spread type gives.
long SculkSpread::spreadAll(Block state, const std::array<int, 3>& pos, bool sameSpaceOnly) {
    long count = 0;
    for (int face = 0; face < 6; ++face) {
        if (!canSpreadFrom(state, face)) continue;
        for (int toward = 0; toward < 6; ++toward) {
            if (spreadFromFaceTowardDirection(state, pos, face, toward, sameSpaceOnly)) ++count;
        }
    }
    return count;
}

// MultifaceSpreader.spreadFromFaceTowardDirection: the target, if there is one, gets its face.
bool SculkSpread::spreadFromFaceTowardDirection(Block state, const std::array<int, 3>& pos, int fromFace, int toward, bool sameSpaceOnly) {
    const std::optional<SculkSpreadPos> target = getSpreadFromFaceTowardDirection(state, pos, fromFace, toward, sameSpaceOnly);
    return target && placeBlock(*target);
}

// MultifaceSpreader.getSpreadFromFaceTowardDirection: the first spread type whose target can take the face.
std::optional<SculkSpreadPos> SculkSpread::getSpreadFromFaceTowardDirection(Block state, const std::array<int, 3>& pos, int startingFace, int spreadDirection,
                                                                            bool sameSpaceOnly) const {
    if (sculkAxis(spreadDirection) == sculkAxis(startingFace)) return std::nullopt;
    // isOtherBlockValidAsSource: anything but a vein is a source of every face; a vein only of the faces it has
    if (!(!isVein(state) || (hasFace(state, startingFace) && !hasFace(state, spreadDirection)))) return std::nullopt;
    const SculkSpreadType* order = sameSpaceOnly ? kSculkSameSpaceOrder : kSculkVeinOrder;
    const std::size_t count = sameSpaceOnly ? 1 : 3;
    for (std::size_t i = 0; i < count; ++i) {
        const SculkSpreadPos candidate = spreadPosFor(order[i], pos, spreadDirection, startingFace);
        if (canSpreadInto(pos, candidate)) return candidate;
    }
    return std::nullopt;
}

// SpreadType.getSpreadPos: the same position; the same plane (the block the face looks along); round the corner.
SculkSpreadPos SculkSpread::spreadPosFor(SculkSpreadType type, const std::array<int, 3>& pos, int spreadDirection, int fromFace) {
    switch (type) {
        case SculkSpreadType::SamePosition: return {pos, spreadDirection};
        case SculkSpreadType::SamePlane: return {sculkStep(pos, spreadDirection), fromFace};
        case SculkSpreadType::WrapAround: break;
    }
    return {sculkStep(sculkStep(pos, spreadDirection), fromFace), sculkOpposite(spreadDirection)};
}

// MultifaceSpreader.DefaultSpreaderConfig.canSpreadInto (the vein's own config overrides the first half).
bool SculkSpread::canSpreadInto(const std::array<int, 3>& source, const SculkSpreadPos& target) const {
    const Block existing = at(target.pos);
    return stateCanBeReplaced(source, target, existing) && isValidStateForPlacement(existing, target);
}

// SculkVeinSpreaderConfig.stateCanBeReplaced: not against sculk, a catalyst or a moving piston; not two blocks from the source past a sturdy
// face; no fluid but water; and something that can be replaced.
bool SculkSpread::stateCanBeReplaced(const std::array<int, 3>& source, const SculkSpreadPos& target, Block existing) const {
    const std::string_view against = name(at(sculkStep(target.pos, target.face)));
    if (against == "sculk" || against == "sculk_catalyst" || against == "moving_piston") return false;
    if (sculkManhattan(source, target.pos) == 2) {
        const std::array<int, 3> neighbour = sculkStep(source, sculkOpposite(target.face));
        if (fullCube(at(neighbour))) return false;
    }
    if (fluidNonEmpty(existing) && !waterFluid(existing)) return false;
    const std::string_view here = name(existing);
    if (here == "fire" || here == "soul_fire") return false;
    return canBeReplaced(existing);
}

// MultifaceBlock.isValidStateForPlacement: the face is free, and a full block stands against it.
bool SculkSpread::isValidStateForPlacement(Block oldState, const SculkSpreadPos& target) const {
    if (isVein(oldState) && hasFace(oldState, target.face)) return false;
    return fullCube(at(sculkStep(target.pos, target.face)));
}

// SpreadConfig.getStateForPlacement: a vein with the face set, waterlogged where the block it replaces was water.
std::optional<Block> SculkSpread::stateForPlacement(Block oldState, const SculkSpreadPos& target) const {
    if (!isValidStateForPlacement(oldState, target)) return std::nullopt;
    Block next = find("sculk_vein");
    if (isVein(oldState)) {
        next = oldState;
    } else if (waterSource(oldState)) {
        next = w_.registry->with(next, "waterlogged", "true");
    }
    return w_.registry->with(next, kSculkFace[target.face], "true");
}

// SpreadConfig.placeBlock
bool SculkSpread::placeBlock(const SculkSpreadPos& target) {
    const std::optional<Block> placed = stateForPlacement(at(target.pos), target);
    if (!placed) return false;
    w_.place(target.pos[0], target.pos[1], target.pos[2], *placed);
    return true;
}

}  // namespace

// SculkCatalystBlockEntity.CatalystListener.handleGameEvent (ENTITY_DIE). The listeners in range are called nearest first, and the first one
// takes the mob's experience (Mob.skipDropExperience), so only the nearest catalyst within eight blocks blooms and takes the charge.
void GameSession::catalystDied(double x, double y, double z, int experience) {
    const int cx = static_cast<int>(std::floor(x)), cy = static_cast<int>(std::floor(y)), cz = static_cast<int>(std::floor(z));
    std::optional<std::array<int, 3>> nearest;
    double nearestDistance = 0.0;
    for (int dy = -8; dy <= 8; ++dy) {
        for (int dz = -8; dz <= 8; ++dz) {
            for (int dx = -8; dx <= 8; ++dx) {
                const int bx = cx + dx, by = cy + dy, bz = cz + dz;
                const double ex = bx + 0.5 - x, ey = by + 0.5 - y, ez = bz + 0.5 - z;
                const double distance = ex * ex + ey * ey + ez * ez;
                if (distance > 64.0) continue;
                if (registry_->type(renderer_.level().block(bx, by, bz)).name != "sculk_catalyst") continue;
                if (!nearest || distance < nearestDistance) {
                    nearest = std::array<int, 3>{bx, by, bz};
                    nearestDistance = distance;
                }
            }
        }
    }
    if (!nearest) return;
    const std::array<int, 3> where = *nearest;
    if (experience > 0) {
        // SculkSpreader.addCursors: a cursor for each thousand of charge, at most 32 cursors in all. They start where the mob died, half a
        // block up (BlockPos.containing(sourcePosition.relative(UP, 0.5))).
        std::vector<SculkChargeCursor>& cursors = sculkCursors_[where];
        const std::array<int, 3> start = {cx, static_cast<int>(std::floor(y + 0.5)), cz};
        for (int charge = experience; charge > 0;) {
            const int amount = std::min(charge, 1000);
            if (cursors.size() < 32) {
                SculkChargeCursor cursor;
                cursor.pos = start;
                cursor.charge = amount;
                cursors.push_back(cursor);
            }
            charge -= amount;
        }
        // CatalystListener.tryAwardItSpreadsAdvancement: a kill by a player (the only deaths the session reports)
        advancementEvent("kill_mob_near_sculk_catalyst");
    }
    // CatalystListener.bloom: the pulse (it ends eight ticks on), two sculk souls out of the top, and the bloom sound at volume 2
    const int bx = where[0], by = where[1], bz = where[2];
    setBlock(bx, by, bz, registry_->with(renderer_.level().block(bx, by, bz), "bloom", "true"));
    bloomingCatalysts_.push_back({where, gameTime_ + 8});
    for (int i = 0; i < 2; ++i) {
        particles_.spawnNamed("sculk_soul", bx + 0.5 + (randomFloat() * 2.0 - 1.0) * 0.2, by + 1.15, bz + 0.5 + (randomFloat() * 2.0 - 1.0) * 0.2, 0.0, 0.0, 0.0);
    }
    const std::array<double, 3> centre = {bx + 0.5, by + 0.5, bz + 0.5};
    playWorldSound("block.sculk_catalyst.bloom", SoundSource::Blocks, 2.0f, 0.6f + randomFloat() * 0.4f, &centre);
}

// What the spreader reads and does in this session (the blocks, tags, sound, levelEvent 3006 and the random numbers).
SculkWorld GameSession::sculkWorld() {
    SculkWorld world;
    world.registry = registry_.get();
    world.tags = blockTags_.get();
    world.block = [this](int x, int y, int z) { return renderer_.level().block(x, y, z); };
    world.place = [this](int x, int y, int z, Block b) { setBlock(x, y, z, b); };
    world.sound = [this](const char* event, int x, int y, int z, float volume, float pitch) {
        const std::array<double, 3> centre = {x + 0.5, y + 0.5, z + 0.5};
        playWorldSound(event, SoundSource::Blocks, volume, pitch, &centre);
    };
    world.levelEvent = [this](int x, int y, int z, int data) { levelEventParticles(3006, x, y, z, data); };
    world.randomInt = [this](int bound) { return randomInt(bound); };
    world.randomFloat = [this] { return randomFloat(); };
    return world;
}

// SculkCatalystBlockEntity.serverTick, for every catalyst that has cursors: a catalyst whose chunk is not loaded does not tick, and one that has
// been broken takes its cursors with it.
void GameSession::tickCatalystSpreaders() {
    const SculkWorld world = sculkWorld();
    SculkSpread spread(world);
    for (auto it = sculkCursors_.begin(); it != sculkCursors_.end();) {
        const std::array<int, 3> where = it->first;
        if (renderer_.level().chunk({chunkOf(where[0]), chunkOf(where[2])}) == nullptr) {
            ++it;
            continue;
        }
        if (registry_->type(renderer_.level().block(where[0], where[1], where[2])).name != "sculk_catalyst") {
            it = sculkCursors_.erase(it);
            continue;
        }
        spread.updateCursors(it->second, where, true);
        it = it->second.empty() ? sculkCursors_.erase(it) : std::next(it);
    }
}

// LevelEventHandler 3006 (PARTICLES_SCULK_CHARGE). With data: the charge a block lets go of, data >> 6 particles on each of the faces the low
// six bits name (all six when they are 0). With no data: the pop of a cursor that has run out, where the block is solid it is larger.
void GameSession::sculkChargeParticles(int x, int y, int z, int data) {
    const int count = data >> 6;
    const std::array<double, 3> centre = {x + 0.5, y + 0.5, z + 0.5};
    if (count <= 0) {
        playWorldSound("block.sculk.charge", SoundSource::Blocks, 1.0f, 1.0f, &centre);
        const bool solid = registry_->state(renderer_.level().block(x, y, z)).has(kStateFullCollision);
        const int n = solid ? 40 : 20;
        const double spread = solid ? 0.45 : 0.25;
        for (int i = 0; i < n; ++i) {
            const double vx = 2.0 * randomFloat() - 1.0, vy = 2.0 * randomFloat() - 1.0, vz = 2.0 * randomFloat() - 1.0;
            particles_.spawnNamed("sculk_charge_pop", centre[0] + vx * spread, centre[1] + vy * spread, centre[2] + vz * spread, vx * 0.07, vy * 0.07, vz * 0.07);
        }
        return;
    }
    if (randomFloat() < 0.3f + static_cast<float>(count) * 0.1f) {  // the chirp: the more charge, the likelier and louder
        const float volume = 0.15f + 0.02f * static_cast<float>(count * count) * randomFloat();
        const float pitch = 0.4f + 0.3f * static_cast<float>(count) * randomFloat();
        playWorldSound("block.sculk.charge", SoundSource::Blocks, volume, pitch, &centre);
    }
    const int faces = data & 63;
    // ParticleUtils.spawnParticlesOnBlockFace: a random number of particles (UniformInt 0 to count) out of one face, each with a speed of its
    // own and a position on the face (the face's own axis is the face's distance out; the other two are spread over the block).
    const auto spawnOnFace = [&](int face, double factor) {
        const int repetitions = randomInt(count + 1);
        for (int i = 0; i < repetitions; ++i) {
            const double speed[3] = {-0.005 + 0.01 * randomFloat(), -0.005 + 0.01 * randomFloat(), -0.005 + 0.01 * randomFloat()};
            const int step[3] = {kSculkStepX[face], kSculkStepY[face], kSculkStepZ[face]};
            double at3[3] = {centre[0], centre[1], centre[2]};
            double motion[3] = {0.0, 0.0, 0.0};
            for (int a = 0; a < 3; ++a) {
                if (step[a] == 0) {
                    at3[a] += -0.5 + randomFloat();
                    motion[a] = speed[a];
                } else {
                    at3[a] += step[a] * factor;
                }
            }
            particles_.spawnNamed("sculk_charge", at3[0], at3[1], at3[2], motion[0], motion[1], motion[2]);
        }
    };
    if (faces == 0) {
        for (int face = 0; face < 6; ++face) spawnOnFace(face, sculkAxis(face) == 1 ? 0.65 : 0.57);
    } else {
        for (int face = 0; face < 6; ++face) {
            if ((faces >> face) & 1) spawnOnFace(face, 0.35);
        }
    }
}

// SculkCatalystBlockEntity.saveAdditional (SculkSpreader.save, "cursors"): the charges walking out from each catalyst, so one that was spreading
// goes on where it stopped. Falcon's own keys: x, y, z and the list "cursors" per catalyst; per cursor px, py, pz, charge, update_delay,
// decay_delay, faces and has_facings (the game's pos, charge, update_delay, decay_delay and facings).
NbtTag session::sculkCursorsToNbt(const SculkCatalystCursors& catalysts) {
    const auto number = [](int v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    std::vector<NbtTag> entries;
    for (const auto& [where, cursors] : catalysts) {
        if (cursors.empty()) continue;
        std::vector<NbtTag> saved;
        for (const SculkChargeCursor& c : cursors) {
            NbtTag t = NbtTag::compound();
            t.put("px", number(c.pos[0])).put("py", number(c.pos[1])).put("pz", number(c.pos[2]));
            t.put("charge", number(c.charge)).put("update_delay", number(c.updateDelay)).put("decay_delay", number(c.decayDelay));
            t.put("faces", number(c.faces)).put("has_facings", NbtTag::ofBool(c.hasFacings));
            saved.push_back(std::move(t));
        }
        NbtTag entry = NbtTag::compound();
        entry.put("x", number(where[0])).put("y", number(where[1])).put("z", number(where[2]));
        entry.put("cursors", NbtTag::ofList(std::move(saved)));
        entries.push_back(std::move(entry));
    }
    return entries.empty() ? NbtTag{} : NbtTag::ofList(std::move(entries));
}

// SculkSpreader.load: the cursors of each catalyst come back, at most 32 of them and with the game's ranges (charge 0 to 1000, decay delay 0 or 1).
void session::sculkCursorsFromNbt(const NbtTag& list, SculkCatalystCursors& catalysts) {
    catalysts.clear();
    if (list.type != NbtTag::Type::List) return;
    for (const NbtTag& entry : list.items) {
        const std::array<int, 3> where = {static_cast<int>(entry.getInt("x")), static_cast<int>(entry.getInt("y")), static_cast<int>(entry.getInt("z"))};
        const NbtTag* cursors = entry.get("cursors");
        if (cursors == nullptr || cursors->type != NbtTag::Type::List) continue;
        std::vector<SculkChargeCursor>& out = catalysts[where];
        for (const NbtTag& t : cursors->items) {
            if (out.size() >= 32) break;  // SculkSpreader.MAX_CURSORS
            SculkChargeCursor c;
            c.pos = {static_cast<int>(t.getInt("px")), static_cast<int>(t.getInt("py")), static_cast<int>(t.getInt("pz"))};
            c.charge = std::clamp(static_cast<int>(t.getInt("charge")), 0, 1000);
            c.updateDelay = std::max(0, static_cast<int>(t.getInt("update_delay")));
            c.decayDelay = std::clamp(static_cast<int>(t.getInt("decay_delay", 1)), 0, 1);
            c.faces = static_cast<int>(t.getInt("faces"));
            c.hasFacings = t.getInt("has_facings") != 0;
            out.push_back(c);
        }
        if (out.empty()) catalysts.erase(where);
    }
}

}  // namespace falcon
