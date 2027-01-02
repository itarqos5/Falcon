#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_mineshaft.hpp"  // (rotateStructureState: BlockState.mirror and rotate)

#include "features_internal.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// The nether fortress: a port of NetherFortressStructure and NetherFortressPieces (26.4 bytecode). The layout is the game's
// random walk from the start piece, draw for draw, and every piece's postProcess is its own list of boxes; what is here
// writes them into one chunk at a time, as StructureStart.placeInChunk does.

namespace falcon {
namespace {

enum class Part : std::uint8_t {
    Straight, Crossing, EndFiller, Room, Stairs, Throne, Entrance,
    Corridor, CorridorCrossing, RightTurn, LeftTurn, CorridorStairs, Balcony, StalkRoom,
};

// Direction as this file's four: NORTH, SOUTH, WEST, EAST.
enum Dir : std::uint8_t { North, South, West, East };

struct Box {
    int x0, y0, z0, x1, y1, z1;
    [[nodiscard]] bool intersects(const Box& o) const { return x1 >= o.x0 && x0 <= o.x1 && z1 >= o.z0 && z0 <= o.z1 && y1 >= o.y0 && y0 <= o.y1; }
    [[nodiscard]] bool contains(int x, int y, int z) const { return x >= x0 && x <= x1 && y >= y0 && y <= y1 && z >= z0 && z <= z1; }
};

struct Piece {
    Part part;
    Box box;
    Dir dir;
    int depth = 0;
    bool chest = false;  // the two turning corridors: one chest in three
    int selfSeed = 0;    // BridgeEndFiller
};

using Layout = std::vector<Piece>;

// Each piece's createPiece: where its box starts from the doorway it grows out of, and its size.
struct Shape {
    int offX, offY, offZ, width, height, depth;
};
constexpr Shape kShapes[] = {
    {-1, -3, 0, 5, 10, 19},  {-8, -3, 0, 19, 10, 19}, {-1, -3, 0, 5, 10, 8},   {-2, 0, 0, 7, 9, 7},   {-2, 0, 0, 7, 11, 7},
    {-2, 0, 0, 7, 8, 9},     {-5, -3, 0, 13, 14, 13}, {-1, 0, 0, 5, 7, 5},     {-1, 0, 0, 5, 7, 5},   {-1, 0, 0, 5, 7, 5},
    {-1, 0, 0, 5, 7, 5},     {-1, -7, 0, 5, 14, 10},  {-3, 0, 0, 9, 7, 9},     {-5, -3, 0, 13, 14, 13},
};

// BoundingBox.orientBox.
Box orientBox(int x, int y, int z, const Shape& s, Dir dir) {
    const int ly = y + s.offY, hy = y + s.height - 1 + s.offY;
    switch (dir) {
        case North: return {x + s.offX, ly, z - s.depth + 1 + s.offZ, x + s.width - 1 + s.offX, hy, z + s.offZ};
        case West: return {x - s.depth + 1 + s.offZ, ly, z + s.offX, x + s.offZ, hy, z + s.width - 1 + s.offX};
        case East: return {x + s.offZ, ly, z + s.offX, x + s.depth - 1 + s.offZ, hy, z + s.width - 1 + s.offX};
        default: return {x + s.offX, ly, z + s.offZ, x + s.width - 1 + s.offX, hy, z + s.depth - 1 + s.offZ};
    }
}

struct Weight {
    Part part;
    int weight;
    int maxCount;  // 0: any number
    bool inRow;
    int count = 0;
};

class Builder {
public:
    Builder(std::int64_t seed, int chunkX, int chunkZ) {
        random_.setLargeFeatureSeed(seed, chunkX, chunkZ);
        bridge_ = {{Part::Straight, 30, 0, true}, {Part::Crossing, 10, 4, false}, {Part::Room, 10, 4, false},
                   {Part::Stairs, 10, 3, false},  {Part::Throne, 5, 2, false},    {Part::Entrance, 5, 1, false}};
        castle_ = {{Part::Corridor, 25, 0, true},  {Part::CorridorCrossing, 15, 5, false}, {Part::RightTurn, 5, 10, false}, {Part::LeftTurn, 5, 10, false},
                   {Part::CorridorStairs, 10, 3, true}, {Part::Balcony, 7, 2, false},        {Part::StalkRoom, 5, 2, false}};
        // StartPiece: a bridge crossing at y 64, its corner two blocks into the start chunk, facing a random way
        // (Direction.Plane.HORIZONTAL: north, east, south, west).
        static constexpr Dir kHorizontal[4] = {North, East, South, West};
        const Dir dir = kHorizontal[random_.nextInt(4)];
        const int x = chunkX * 16 + 2, z = chunkZ * 16 + 2;
        pieces_.push_back({Part::Crossing, {x, 64, z, x + 18, 73, z + 18}, dir, 0, false, 0});
        startX_ = x;
        startZ_ = z;
        children(0);
        while (!pending_.empty()) {
            const int pick = random_.nextInt(static_cast<int>(pending_.size()));
            const std::size_t index = pending_[static_cast<std::size_t>(pick)];
            pending_.erase(pending_.begin() + pick);
            children(index);
        }
        // StructurePiecesBuilder.moveInsideHeights(random, 48, 70).
        int low = pieces_.front().box.y0, high = pieces_.front().box.y1;
        for (const Piece& p : pieces_) low = std::min(low, p.box.y0), high = std::max(high, p.box.y1);
        const int room = 70 - 48 + 1 - (high - low + 1);
        const int to = room > 1 ? 48 + random_.nextInt(room) : 48;
        for (Piece& p : pieces_) p.box.y0 += to - low, p.box.y1 += to - low;
    }
    [[nodiscard]] Layout take() { return std::move(pieces_); }

private:
    [[nodiscard]] bool collides(const Box& box) const {
        return std::any_of(pieces_.begin(), pieces_.end(), [&](const Piece& p) { return p.box.intersects(box); });
    }

    // createPiece: the piece if it fits, with whatever its constructor draws.
    [[nodiscard]] bool create(Part part, int x, int y, int z, Dir dir, int depth, Piece& out) {
        const Box box = orientBox(x, y, z, kShapes[static_cast<int>(part)], dir);
        if (box.y0 <= 10 || collides(box)) return false;
        out = {part, box, dir, depth, false, 0};
        if (part == Part::RightTurn || part == Part::LeftTurn) out.chest = random_.nextInt(3) == 0;
        if (part == Part::EndFiller) out.selfSeed = random_.nextInt();
        return true;
    }

    // NetherBridgePiece.generatePiece.
    [[nodiscard]] bool generate(std::vector<Weight>& weights, int x, int y, int z, Dir dir, int depth, Piece& out) {
        int total = 0;
        bool limited = false;
        for (const Weight& w : weights) {
            limited = limited || (w.maxCount > 0 && w.count < w.maxCount);
            total += w.weight;
        }
        if (limited && total > 0 && depth <= 30) {
            for (int attempt = 0; attempt < 5; ++attempt) {
                int roll = random_.nextInt(total);
                for (std::size_t i = 0; i < weights.size(); ++i) {
                    Weight& w = weights[i];
                    roll -= w.weight;
                    if (roll >= 0) continue;
                    if ((w.maxCount != 0 && w.count >= w.maxCount) || (static_cast<int>(w.part) == previous_ && !w.inRow)) break;
                    if (!create(w.part, x, y, z, dir, depth, out)) continue;  // (the roll stays below zero: the next one is tried)
                    ++w.count;
                    previous_ = static_cast<int>(w.part);
                    if (w.maxCount != 0 && w.count >= w.maxCount) weights.erase(weights.begin() + static_cast<std::ptrdiff_t>(i));
                    return true;
                }
            }
        }
        return create(Part::EndFiller, x, y, z, dir, depth, out);
    }

    // generateAndAddPiece: beyond 112 blocks of the start only an end filler is made, and it is not kept.
    void grow(int x, int y, int z, Dir dir, int parentDepth, bool castle) {
        Piece made{Part::EndFiller, {}, dir};
        if (std::abs(x - startX_) > 112 || std::abs(z - startZ_) > 112) {
            (void)create(Part::EndFiller, x, y, z, dir, parentDepth, made);
            return;
        }
        if (!generate(castle ? castle_ : bridge_, x, y, z, dir, parentDepth + 1, made)) return;
        pieces_.push_back(made);
        pending_.push_back(pieces_.size() - 1);
    }

    void forward(const Piece& p, int across, int up, bool castle) {
        const Box& b = p.box;
        switch (p.dir) {
            case North: return grow(b.x0 + across, b.y0 + up, b.z0 - 1, p.dir, p.depth, castle);
            case South: return grow(b.x0 + across, b.y0 + up, b.z1 + 1, p.dir, p.depth, castle);
            case West: return grow(b.x0 - 1, b.y0 + up, b.z0 + across, p.dir, p.depth, castle);
            case East: return grow(b.x1 + 1, b.y0 + up, b.z0 + across, p.dir, p.depth, castle);
        }
    }
    void left(const Piece& p, int up, int along, bool castle) {
        const Box& b = p.box;
        if (p.dir == North || p.dir == South) return grow(b.x0 - 1, b.y0 + up, b.z0 + along, West, p.depth, castle);
        return grow(b.x0 + along, b.y0 + up, b.z0 - 1, North, p.depth, castle);
    }
    void right(const Piece& p, int up, int along, bool castle) {
        const Box& b = p.box;
        if (p.dir == North || p.dir == South) return grow(b.x1 + 1, b.y0 + up, b.z0 + along, East, p.depth, castle);
        return grow(b.x0 + along, b.y0 + up, b.z1 + 1, South, p.depth, castle);
    }

    void children(std::size_t index) {
        const Piece p = pieces_[index];  // (a copy: the list grows)
        switch (p.part) {
            case Part::Straight: forward(p, 1, 3, false); break;
            case Part::Crossing:
                forward(p, 8, 3, false);
                left(p, 3, 8, false);
                right(p, 3, 8, false);
                break;
            case Part::Room:
                forward(p, 2, 0, false);
                left(p, 0, 2, false);
                right(p, 0, 2, false);
                break;
            case Part::Stairs: right(p, 6, 2, false); break;
            case Part::Entrance: forward(p, 5, 3, true); break;
            case Part::Corridor:
            case Part::CorridorStairs: forward(p, 1, 0, true); break;
            case Part::CorridorCrossing:
                forward(p, 1, 0, true);
                left(p, 0, 1, true);
                right(p, 0, 1, true);
                break;
            case Part::RightTurn: right(p, 0, 1, true); break;
            case Part::LeftTurn: left(p, 0, 1, true); break;
            case Part::Balcony: {
                const int along = p.dir == West || p.dir == North ? 5 : 1;
                left(p, 0, along, random_.nextInt(8) > 0);
                right(p, 0, along, random_.nextInt(8) > 0);
                break;
            }
            case Part::StalkRoom:
                forward(p, 5, 3, true);
                forward(p, 5, 11, true);
                break;
            default: break;
        }
    }

    worldgen::JavaRandom random_;
    Layout pieces_;
    std::vector<std::size_t> pending_;
    std::vector<Weight> bridge_, castle_;
    int previous_ = -1;
    int startX_ = 0, startZ_ = 0;
};

std::shared_ptr<const Layout> layoutOf(std::int64_t seed, int chunkX, int chunkZ) {
    static std::mutex mutex;
    static std::map<std::pair<std::int64_t, std::pair<int, int>>, std::shared_ptr<const Layout>> cache;
    const std::lock_guard<std::mutex> lock(mutex);
    if (cache.size() > 64) cache.clear();
    auto& entry = cache[{seed, {chunkX, chunkZ}}];
    if (!entry) entry = std::make_shared<const Layout>(Builder(seed, chunkX, chunkZ).take());
    return entry;
}

enum Side : unsigned { N = 1, S = 2, W = 4, E = 8 };

struct Palette {
    Block bricks, fence, stairs, soulSand, wart, lava, chest, spawner;
};

// What the game generates after a fortress (its plants and its glowstone) but this client's decorated chunk already holds: a
// column of bricks goes through it and a fence does not reach for it.
bool grownLater(const std::string& name) {
    static constexpr const char* kPlants[] = {"warped_wart_block", "nether_wart_block", "warped_stem",    "crimson_stem",   "shroomlight",
                                              "glowstone",         "warped_roots",      "crimson_roots",  "nether_sprouts", "warped_fungus",
                                              "crimson_fungus",    "twisting_vines",    "twisting_vines_plant", "weeping_vines", "weeping_vines_plant"};
    return std::any_of(std::begin(kPlants), std::end(kPlants), [&](const char* plant) { return name == plant; });
}

// The chunk being built, and one block of margin round it so that a fence on its edge knows what stands beside it.
struct Canvas {
    const BlockRegistry& registry;
    const Chunk& chunk;
    int chunkX, chunkZ;
    std::unordered_map<std::uint64_t, Block> written;

    static std::uint64_t key(int x, int y, int z) {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x) & 0x3FFFFFF) << 38) | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0x3FFFFFF) << 12) |
               static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + 2048) & 0xFFF);
    }
    [[nodiscard]] bool inChunk(int x, int z) const { return (x >> 4) == chunkX && (z >> 4) == chunkZ; }
    [[nodiscard]] Box area() const { return {chunkX * 16 - 1, 1, chunkZ * 16 - 1, chunkX * 16 + 16, 254, chunkZ * 16 + 16}; }
    [[nodiscard]] Block at(int x, int y, int z) const {
        if (const auto it = written.find(key(x, y, z)); it != written.end()) return it->second;
        return inChunk(x, z) && y >= kMinY && y < kMaxY ? chunk.at(x & 15, y, z & 15) : Block::Air;
    }
    void set(int x, int y, int z, Block b) { written[key(x, y, z)] = b; }
};

// StructurePiece's local coordinates and writes, for one piece.
struct Pen {
    Canvas& canvas;
    const Piece& piece;
    const Palette& blocks;

    [[nodiscard]] std::array<int, 3> world(int x, int y, int z) const {
        const Box& b = piece.box;
        switch (piece.dir) {
            case North: return {b.x0 + x, b.y0 + y, b.z1 - z};
            case South: return {b.x0 + x, b.y0 + y, b.z0 + z};
            case West: return {b.x1 - z, b.y0 + y, b.z0 + x};
            default: return {b.x0 + z, b.y0 + y, b.z0 + x};
        }
    }
    [[nodiscard]] Block turned(Block state) const {
        const bool mirrorZ = piece.dir == South || piece.dir == West;
        const int rotation = piece.dir == West || piece.dir == East ? 1 : 0;
        if (!mirrorZ && rotation == 0) return state;
        return worldgen::rotateStructureState(canvas.registry, state, rotation, mirrorZ);
    }
    void place(Block state, int x, int y, int z) const {
        const auto p = world(x, y, z);
        if (canvas.area().contains(p[0], p[1], p[2])) canvas.set(p[0], p[1], p[2], turned(state));
    }
    void box(Block state, int x0, int y0, int z0, int x1, int y1, int z1) const {
        const Block out = turned(state);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    const auto p = world(x, y, z);
                    if (canvas.area().contains(p[0], p[1], p[2])) canvas.set(p[0], p[1], p[2], out);
                }
            }
        }
    }
    void bricks(int x0, int y0, int z0, int x1, int y1, int z1) const { box(blocks.bricks, x0, y0, z0, x1, y1, z1); }
    void air(int x0, int y0, int z0, int x1, int y1, int z1) const { box(Block::Air, x0, y0, z0, x1, y1, z1); }
    void brick(int x, int y, int z) const { place(blocks.bricks, x, y, z); }
    [[nodiscard]] Block fenceState(unsigned sides) const {
        Block b = blocks.fence;
        if (sides & N) b = canvas.registry.with(b, "north", "true");
        if (sides & S) b = canvas.registry.with(b, "south", "true");
        if (sides & W) b = canvas.registry.with(b, "west", "true");
        if (sides & E) b = canvas.registry.with(b, "east", "true");
        return b;
    }
    void fence(unsigned sides, int x0, int y0, int z0, int x1, int y1, int z1) const { box(fenceState(sides), x0, y0, z0, x1, y1, z1); }
    void post(unsigned sides, int x, int y, int z) const { place(fenceState(sides), x, y, z); }
    [[nodiscard]] Block stair(const char* facing) const { return canvas.registry.with(blocks.stairs, "facing", facing); }

    // fillColumnDown: through air, liquid, glow lichen and seagrass, down to what stands.
    void support(int x, int y, int z) const {
        const auto p = world(x, y, z);
        if (!canvas.inChunk(p[0], p[2]) || !canvas.area().contains(p[0], p[1], p[2])) return;
        for (int yy = p[1]; yy > 1; --yy) {
            const Block there = canvas.at(p[0], yy, p[2]);
            if (!canvas.registry.isAir(there)) {
                const std::string& name = canvas.registry.type(there).name;
                if (name != "lava" && name != "water" && name != "glow_lichen" && name != "seagrass" && name != "tall_seagrass" && !grownLater(name)) return;
            }
            canvas.set(p[0], yy, p[2], blocks.bricks);
        }
    }
    void supports(int x0, int x1, int z0, int z1) const {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) support(x, -1, z);
        }
    }
};

// The crenellated top the two big rooms share (CastleEntrance and CastleStalkRoom).
void battlements(const Pen& pen) {
    const Block bricks = pen.blocks.bricks;
    for (int i = 1; i <= 11; i += 2) {
        pen.fence(W | E, i, 10, 0, i, 11, 0);
        pen.fence(W | E, i, 10, 12, i, 11, 12);
        pen.fence(N | S, 0, 10, i, 0, 11, i);
        pen.fence(N | S, 12, 10, i, 12, 11, i);
        pen.place(bricks, i, 13, 0);
        pen.place(bricks, i, 13, 12);
        pen.place(bricks, 0, 13, i);
        pen.place(bricks, 12, 13, i);
        if (i != 11) {
            pen.post(W | E, i + 1, 13, 0);
            pen.post(W | E, i + 1, 13, 12);
            pen.post(N | S, 0, 13, i + 1);
            pen.post(N | S, 12, 13, i + 1);
        }
    }
    pen.post(N | E, 0, 13, 0);
    pen.post(S | E, 0, 13, 12);
    pen.post(S | W, 12, 13, 12);
    pen.post(N | W, 12, 13, 0);
}

// The shell the two big rooms share.
void greatHall(const Pen& pen) {
    pen.bricks(0, 3, 0, 12, 4, 12);
    pen.air(0, 5, 0, 12, 13, 12);
    pen.bricks(0, 5, 0, 1, 12, 12);
    pen.bricks(11, 5, 0, 12, 12, 12);
    pen.bricks(2, 5, 11, 4, 12, 12);
    pen.bricks(8, 5, 11, 10, 12, 12);
    pen.bricks(5, 9, 11, 7, 12, 12);
    pen.bricks(2, 5, 0, 4, 12, 1);
    pen.bricks(8, 5, 0, 10, 12, 1);
    pen.bricks(5, 9, 0, 7, 12, 1);
    pen.bricks(2, 11, 2, 10, 12, 10);
}

void greatFloor(const Pen& pen) {
    pen.bricks(4, 2, 0, 8, 2, 12);
    pen.bricks(0, 2, 4, 12, 2, 8);
    pen.bricks(4, 0, 0, 8, 1, 3);
    pen.bricks(4, 0, 9, 8, 1, 12);
    pen.bricks(0, 0, 4, 3, 1, 8);
    pen.bricks(9, 0, 4, 12, 1, 8);
    for (int x = 4; x <= 8; ++x) {
        for (int z = 0; z <= 2; ++z) {
            pen.support(x, -1, z);
            pen.support(x, -1, 12 - z);
        }
    }
    for (int x = 0; x <= 2; ++x) {
        for (int z = 4; z <= 8; ++z) {
            pen.support(x, -1, z);
            pen.support(12 - x, -1, z);
        }
    }
}

// Each piece's postProcess. `loot` is called for a chest that lands in this chunk.
template <typename Loot>
void draw(const Pen& pen, const Loot& loot) {
    const Palette& b = pen.blocks;
    const auto chestAt = [&](int x, int y, int z) {
        const auto p = pen.world(x, y, z);
        if (!pen.piece.chest || !pen.canvas.inChunk(p[0], p[2])) return;
        // StructurePiece.reorient: the chest turns its back to the one solid block beside it.
        const BlockRegistry& registry = pen.canvas.registry;
        static constexpr const char* kName[4] = {"north", "east", "south", "west"};
        static constexpr int kStep[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        const auto solid = [&](int d) { return registry.state(pen.canvas.at(p[0] + kStep[d][0], p[1], p[2] + kStep[d][1])).has(kStateFullCollision); };
        int only = -1, count = 0;
        for (int d = 0; d < 4; ++d) {
            if (solid(d)) only = d, ++count;
        }
        int facing = 0;
        if (count == 1) {
            facing = (only + 2) % 4;
        } else {
            if (solid(facing)) facing = (facing + 2) % 4;
            if (solid(facing)) facing = (facing + 1) % 4;
            if (solid(facing)) facing = (facing + 2) % 4;
        }
        pen.canvas.set(p[0], p[1], p[2], registry.with(b.chest, "facing", kName[facing]));
        loot(p[0], p[1], p[2]);
    };

    switch (pen.piece.part) {
        case Part::Straight:
            pen.bricks(0, 3, 0, 4, 4, 18);
            pen.air(1, 5, 0, 3, 7, 18);
            pen.bricks(0, 5, 0, 0, 5, 18);
            pen.bricks(4, 5, 0, 4, 5, 18);
            pen.bricks(0, 2, 0, 4, 2, 5);
            pen.bricks(0, 2, 13, 4, 2, 18);
            pen.bricks(0, 0, 0, 4, 1, 3);
            pen.bricks(0, 0, 15, 4, 1, 18);
            for (int x = 0; x <= 4; ++x) {
                for (int z = 0; z <= 2; ++z) {
                    pen.support(x, -1, z);
                    pen.support(x, -1, 18 - z);
                }
            }
            pen.fence(N | S | E, 0, 1, 1, 0, 4, 1);
            pen.fence(N | S | E, 0, 3, 4, 0, 4, 4);
            pen.fence(N | S | E, 0, 3, 14, 0, 4, 14);
            pen.fence(N | S | E, 0, 1, 17, 0, 4, 17);
            pen.fence(N | S | W, 4, 1, 1, 4, 4, 1);
            pen.fence(N | S | W, 4, 3, 4, 4, 4, 4);
            pen.fence(N | S | W, 4, 3, 14, 4, 4, 14);
            pen.fence(N | S | W, 4, 1, 17, 4, 4, 17);
            break;
        case Part::Crossing:
            pen.bricks(7, 3, 0, 11, 4, 18);
            pen.bricks(0, 3, 7, 18, 4, 11);
            pen.air(8, 5, 0, 10, 7, 18);
            pen.air(0, 5, 8, 18, 7, 10);
            pen.bricks(7, 5, 0, 7, 5, 7);
            pen.bricks(7, 5, 11, 7, 5, 18);
            pen.bricks(11, 5, 0, 11, 5, 7);
            pen.bricks(11, 5, 11, 11, 5, 18);
            pen.bricks(0, 5, 7, 7, 5, 7);
            pen.bricks(11, 5, 7, 18, 5, 7);
            pen.bricks(0, 5, 11, 7, 5, 11);
            pen.bricks(11, 5, 11, 18, 5, 11);
            pen.bricks(7, 2, 0, 11, 2, 5);
            pen.bricks(7, 2, 13, 11, 2, 18);
            pen.bricks(7, 0, 0, 11, 1, 3);
            pen.bricks(7, 0, 15, 11, 1, 18);
            for (int x = 7; x <= 11; ++x) {
                for (int z = 0; z <= 2; ++z) {
                    pen.support(x, -1, z);
                    pen.support(x, -1, 18 - z);
                }
            }
            pen.bricks(0, 2, 7, 5, 2, 11);
            pen.bricks(13, 2, 7, 18, 2, 11);
            pen.bricks(0, 0, 7, 3, 1, 11);
            pen.bricks(15, 0, 7, 18, 1, 11);
            for (int x = 0; x <= 2; ++x) {
                for (int z = 7; z <= 11; ++z) {
                    pen.support(x, -1, z);
                    pen.support(18 - x, -1, z);
                }
            }
            break;
        case Part::EndFiller: {
            worldgen::JavaRandom random;
            random.setSeed(pen.piece.selfSeed);
            for (int x = 0; x <= 4; ++x) {
                for (int y = 3; y <= 4; ++y) pen.bricks(x, y, 0, x, y, random.nextInt(8));
            }
            pen.bricks(0, 5, 0, 0, 5, random.nextInt(8));
            pen.bricks(4, 5, 0, 4, 5, random.nextInt(8));
            for (int x = 0; x <= 4; ++x) pen.bricks(x, 2, 0, x, 2, random.nextInt(5));
            for (int x = 0; x <= 4; ++x) {
                for (int y = 0; y <= 1; ++y) pen.bricks(x, y, 0, x, y, random.nextInt(3));
            }
            break;
        }
        case Part::Room:
            pen.bricks(0, 0, 0, 6, 1, 6);
            pen.air(0, 2, 0, 6, 7, 6);
            pen.bricks(0, 2, 0, 1, 6, 0);
            pen.bricks(0, 2, 6, 1, 6, 6);
            pen.bricks(5, 2, 0, 6, 6, 0);
            pen.bricks(5, 2, 6, 6, 6, 6);
            pen.bricks(0, 2, 0, 0, 6, 1);
            pen.bricks(0, 2, 5, 0, 6, 6);
            pen.bricks(6, 2, 0, 6, 6, 1);
            pen.bricks(6, 2, 5, 6, 6, 6);
            pen.bricks(2, 6, 0, 4, 6, 0);
            pen.fence(W | E, 2, 5, 0, 4, 5, 0);
            pen.bricks(2, 6, 6, 4, 6, 6);
            pen.fence(W | E, 2, 5, 6, 4, 5, 6);
            pen.bricks(0, 6, 2, 0, 6, 4);
            pen.fence(N | S, 0, 5, 2, 0, 5, 4);
            pen.bricks(6, 6, 2, 6, 6, 4);
            pen.fence(N | S, 6, 5, 2, 6, 5, 4);
            pen.supports(0, 6, 0, 6);
            break;
        case Part::Stairs:
            pen.bricks(0, 0, 0, 6, 1, 6);
            pen.air(0, 2, 0, 6, 10, 6);
            pen.bricks(0, 2, 0, 1, 8, 0);
            pen.bricks(5, 2, 0, 6, 8, 0);
            pen.bricks(0, 2, 1, 0, 8, 6);
            pen.bricks(6, 2, 1, 6, 8, 6);
            pen.bricks(1, 2, 6, 5, 8, 6);
            pen.fence(N | S, 0, 3, 2, 0, 5, 4);
            pen.fence(N | S, 6, 3, 2, 6, 5, 2);
            pen.fence(N | S, 6, 3, 4, 6, 5, 4);
            pen.brick(5, 2, 5);
            pen.bricks(4, 2, 5, 4, 3, 5);
            pen.bricks(3, 2, 5, 3, 4, 5);
            pen.bricks(2, 2, 5, 2, 5, 5);
            pen.bricks(1, 2, 5, 1, 6, 5);
            pen.bricks(1, 7, 1, 5, 7, 4);
            pen.air(6, 8, 2, 6, 8, 4);
            pen.bricks(2, 6, 0, 4, 8, 0);
            pen.fence(W | E, 2, 5, 0, 4, 5, 0);
            pen.supports(0, 6, 0, 6);
            break;
        case Part::Throne:
            pen.air(0, 2, 0, 6, 7, 7);
            pen.bricks(1, 0, 0, 5, 1, 7);
            pen.bricks(1, 2, 1, 5, 2, 7);
            pen.bricks(1, 3, 2, 5, 3, 7);
            pen.bricks(1, 4, 3, 5, 4, 7);
            pen.bricks(1, 2, 0, 1, 4, 2);
            pen.bricks(5, 2, 0, 5, 4, 2);
            pen.bricks(1, 5, 2, 1, 5, 3);
            pen.bricks(5, 5, 2, 5, 5, 3);
            pen.bricks(0, 5, 3, 0, 5, 8);
            pen.bricks(6, 5, 3, 6, 5, 8);
            pen.bricks(1, 5, 8, 5, 5, 8);
            pen.post(W, 1, 6, 3);
            pen.post(E, 5, 6, 3);
            pen.post(E | N, 0, 6, 3);
            pen.post(W | N, 6, 6, 3);
            pen.fence(N | S, 0, 6, 4, 0, 6, 7);
            pen.fence(N | S, 6, 6, 4, 6, 6, 7);
            pen.post(E | S, 0, 6, 8);
            pen.post(W | S, 6, 6, 8);
            pen.fence(W | E, 1, 6, 8, 5, 6, 8);
            pen.post(E, 1, 7, 8);
            pen.fence(W | E, 2, 7, 8, 4, 7, 8);
            pen.post(W, 5, 7, 8);
            pen.post(E, 2, 8, 8);
            pen.post(W | E, 3, 8, 8);
            pen.post(W, 4, 8, 8);
            pen.place(b.spawner, 3, 5, 5);  // (the blaze's: GameSession::defaultSpawnerMob names it)
            pen.supports(0, 6, 0, 6);
            break;
        case Part::Entrance: {
            greatHall(pen);
            pen.fence(0, 5, 8, 0, 7, 8, 0);
            battlements(pen);
            for (int z = 3; z <= 9; z += 2) {
                pen.fence(N | S | W, 1, 7, z, 1, 8, z);
                pen.fence(N | S | E, 11, 7, z, 11, 8, z);
            }
            greatFloor(pen);
            pen.bricks(5, 5, 5, 7, 5, 7);
            pen.air(6, 1, 6, 6, 4, 6);
            pen.brick(6, 0, 6);
            pen.place(b.lava, 6, 5, 6);
            // (the game schedules the well's first tick and the lava falls: the column it makes is written here)
            pen.box(pen.canvas.registry.with(b.lava, "level", "8"), 6, 1, 6, 6, 4, 6);
            break;
        }
        case Part::CorridorStairs:
            for (int z = 0; z <= 9; ++z) {
                const int floor = std::max(1, 7 - z);
                const int roof = std::min(std::max(floor + 5, 14 - z), 13);
                pen.bricks(0, 0, z, 4, floor, z);
                pen.air(1, floor + 1, z, 3, roof - 1, z);
                if (z <= 6) {
                    for (int x = 1; x <= 3; ++x) pen.place(pen.stair("south"), x, floor + 1, z);
                }
                pen.bricks(0, roof, z, 4, roof, z);
                pen.bricks(0, floor + 1, z, 0, roof - 1, z);
                pen.bricks(4, floor + 1, z, 4, roof - 1, z);
                if ((z & 1) == 0) {
                    pen.fence(N | S, 0, floor + 2, z, 0, floor + 3, z);
                    pen.fence(N | S, 4, floor + 2, z, 4, floor + 3, z);
                }
                for (int x = 0; x <= 4; ++x) pen.support(x, -1, z);
            }
            break;
        case Part::Balcony:
            pen.bricks(0, 0, 0, 8, 1, 8);
            pen.air(0, 2, 0, 8, 5, 8);
            pen.bricks(0, 6, 0, 8, 6, 5);
            pen.bricks(0, 2, 0, 2, 5, 0);
            pen.bricks(6, 2, 0, 8, 5, 0);
            pen.fence(W | E, 1, 3, 0, 1, 4, 0);
            pen.fence(W | E, 7, 3, 0, 7, 4, 0);
            pen.bricks(0, 2, 4, 8, 2, 8);
            pen.air(1, 1, 4, 2, 2, 4);
            pen.air(6, 1, 4, 7, 2, 4);
            pen.fence(W | E, 1, 3, 8, 7, 3, 8);
            pen.post(E | S, 0, 3, 8);
            pen.post(W | S, 8, 3, 8);
            pen.fence(N | S, 0, 3, 6, 0, 3, 7);
            pen.fence(N | S, 8, 3, 6, 8, 3, 7);
            pen.bricks(0, 3, 4, 0, 5, 5);
            pen.bricks(8, 3, 4, 8, 5, 5);
            pen.bricks(1, 3, 5, 2, 5, 5);
            pen.bricks(6, 3, 5, 7, 5, 5);
            pen.fence(W | E, 1, 4, 5, 1, 5, 5);
            pen.fence(W | E, 7, 4, 5, 7, 5, 5);
            pen.supports(0, 8, 0, 5);
            break;
        case Part::Corridor:
        case Part::CorridorCrossing:
        case Part::RightTurn:
        case Part::LeftTurn:
            pen.bricks(0, 0, 0, 4, 1, 4);
            pen.air(0, 2, 0, 4, 5, 4);
            if (pen.piece.part == Part::Corridor) {
                pen.bricks(0, 2, 0, 0, 5, 4);
                pen.bricks(4, 2, 0, 4, 5, 4);
                pen.fence(N | S, 0, 3, 1, 0, 4, 1);
                pen.fence(N | S, 0, 3, 3, 0, 4, 3);
                pen.fence(N | S, 4, 3, 1, 4, 4, 1);
                pen.fence(N | S, 4, 3, 3, 4, 4, 3);
            } else if (pen.piece.part == Part::CorridorCrossing) {
                pen.bricks(0, 2, 0, 0, 5, 0);
                pen.bricks(4, 2, 0, 4, 5, 0);
                pen.bricks(0, 2, 4, 0, 5, 4);
                pen.bricks(4, 2, 4, 4, 5, 4);
            } else if (pen.piece.part == Part::LeftTurn) {
                pen.bricks(4, 2, 0, 4, 5, 4);
                pen.fence(N | S, 4, 3, 1, 4, 4, 1);
                pen.fence(N | S, 4, 3, 3, 4, 4, 3);
                pen.bricks(0, 2, 0, 0, 5, 0);
                pen.bricks(0, 2, 4, 3, 5, 4);
                pen.fence(W | E, 1, 3, 4, 1, 4, 4);
                pen.fence(W | E, 3, 3, 4, 3, 4, 4);
                chestAt(3, 2, 3);
            } else {
                pen.bricks(0, 2, 0, 0, 5, 4);
                pen.fence(N | S, 0, 3, 1, 0, 4, 1);
                pen.fence(N | S, 0, 3, 3, 0, 4, 3);
                pen.bricks(4, 2, 0, 4, 5, 0);
                pen.bricks(1, 2, 4, 4, 5, 4);
                pen.fence(W | E, 1, 3, 4, 1, 4, 4);
                pen.fence(W | E, 3, 3, 4, 3, 4, 4);
                chestAt(1, 2, 3);
            }
            pen.bricks(0, 6, 0, 4, 6, 4);
            pen.supports(0, 4, 0, 4);
            break;
        case Part::StalkRoom: {
            greatHall(pen);
            battlements(pen);
            for (int z = 3; z <= 9; z += 2) {
                pen.fence(N | S | W, 1, 7, z, 1, 8, z);
                pen.fence(N | S | E, 11, 7, z, 11, 8, z);
            }
            // The stair up the middle to the upper door.
            const Block north = pen.stair("north");
            for (int i = 0; i <= 6; ++i) {
                const int z = i + 4;
                for (int x = 5; x <= 7; ++x) pen.place(north, x, 5 + i, z);
                if (z >= 5 && z <= 8) {
                    pen.bricks(5, 5, z, 7, i + 4, z);
                } else if (z >= 9 && z <= 10) {
                    pen.bricks(5, 8, z, 7, i + 4, z);
                }
                if (i >= 1) pen.air(5, 6 + i, z, 7, 9 + i, z);
            }
            for (int x = 5; x <= 7; ++x) pen.place(north, x, 12, 11);
            pen.fence(N | S | E, 5, 6, 7, 5, 7, 7);
            pen.fence(N | S | W, 7, 6, 7, 7, 7, 7);
            pen.air(5, 13, 12, 7, 13, 12);
            // The two wart beds, walled, with a step up to each corner.
            pen.bricks(2, 5, 2, 3, 5, 3);
            pen.bricks(2, 5, 9, 3, 5, 10);
            pen.bricks(2, 5, 4, 2, 5, 8);
            pen.bricks(9, 5, 2, 10, 5, 3);
            pen.bricks(9, 5, 9, 10, 5, 10);
            pen.bricks(10, 5, 4, 10, 5, 8);
            for (const int z : {2, 3, 9, 10}) {
                pen.place(pen.stair("west"), 4, 5, z);
                pen.place(pen.stair("east"), 8, 5, z);
            }
            pen.box(b.soulSand, 3, 4, 4, 4, 4, 8);
            pen.box(b.soulSand, 8, 4, 4, 9, 4, 8);
            pen.box(b.wart, 3, 5, 4, 4, 5, 8);
            pen.box(b.wart, 8, 5, 4, 9, 5, 8);
            greatFloor(pen);
            break;
        }
    }
}

}  // namespace

bool Structures::fortressAt(int chunkX, int chunkZ) const {
    // Structure.isValidBiome at the stub's position: the start chunk's low corner at y 64.
    for (const Group& group : groups_) {
        for (const Kind& kind : group.kinds) {
            if (kind.name != "fortress") continue;
            const auto id = generator_.quartBiomeAt(chunkX * 4, 16, chunkZ * 4);
            return id < kind.allowed.size() && kind.allowed[id];
        }
    }
    return false;
}

void Structures::fortressBoxes(int chunkX, int chunkZ, std::vector<std::array<int, 6>>& out) const {
    // (the same layout fortressChunk draws from, so a box here is the piece that is drawn)
    const auto layout = layoutOf(seed_, chunkX, chunkZ);
    for (const Piece& piece : *layout) out.push_back({piece.box.x0, piece.box.y0, piece.box.z0, piece.box.x1, piece.box.y1, piece.box.z1});
}

void Structures::fortressChunk(Chunk& chunk, int chunkX, int chunkZ, bool lod, const Forced* forced) const {
    const Group* group = nullptr;
    const Kind* fortress = nullptr;
    for (const Group& entry : groups_) {
        for (const Kind& kind : entry.kinds) {
            if (kind.name == "fortress") group = &entry, fortress = &kind;
        }
    }
    if (group == nullptr) return;

    Palette blocks;
    const auto find = [this](const char* name) { return registry_.parse(name).value_or(Block::Air); };
    blocks = {find("nether_bricks"), find("nether_brick_fence"), find("nether_brick_stairs"), find("soul_sand"),
              find("nether_wart"),   find("lava"),               find("chest"),               find("spawner")};
    if (blocks.bricks == Block::Air) return;

    Canvas canvas{registry_, chunk, chunkX, chunkZ, {}};
    features::DecorationRandom random(0);
    const std::int64_t decorationSeed = random.setDecorationSeed(seed_, chunkX * 16, chunkZ * 16);
    random.setFeatureSeed(decorationSeed, fortress->stepIndex, fortress->step);
    const auto loot = [&](int x, int y, int z) {
        const std::int64_t seed = random.nextLong();
        if (!lod) chunk.pendingLoot.push_back(PendingLoot{x, y, z, "chests/nether_bridge", seed, true});
    };

    constexpr int kReach = 9;  // (112 blocks from the start piece, and a piece beyond it)
    const Box area = canvas.area();
    const int spacing = group->placement.spacing;
    const auto cellOf = [spacing](int c) { return c >= 0 ? c / spacing : -((-c + spacing - 1) / spacing); };
    const int firstX = forced != nullptr ? 0 : cellOf(chunkX - kReach), lastX = forced != nullptr ? 0 : cellOf(chunkX + kReach);
    const int firstZ = forced != nullptr ? 0 : cellOf(chunkZ - kReach), lastZ = forced != nullptr ? 0 : cellOf(chunkZ + kReach);
    for (int cellX = firstX; cellX <= lastX; ++cellX) {
        for (int cellZ = firstZ; cellZ <= lastZ; ++cellZ) {
            std::array<int, 2> place = worldgen::potentialStructureChunk(group->placement, seed_, cellX, cellZ);
            if (forced != nullptr) place = {forced->chunkX, forced->chunkZ};
            const int sx = place[0], sz = place[1];
            if (std::abs(sx - chunkX) > kReach || std::abs(sz - chunkZ) > kReach) continue;
            if (forced == nullptr && !worldgen::structureRolls(group->placement, seed_, sx, sz)) continue;
            // The set's weighted draw, as ChunkGenerator.createStructures makes it: a structure that does not fit is dropped
            // and the draw made again among the rest.
            std::vector<const Kind*> left;
            for (const Kind& kind : group->kinds) left.push_back(&kind);
            worldgen::JavaRandom pick;
            pick.setLargeFeatureSeed(seed_, sx, sz);
            bool here = forced != nullptr;
            while (!here && !left.empty()) {
                int total = 0;
                for (const Kind* kind : left) total += std::max(1, kind->weight);
                int roll = pick.nextInt(total);
                std::size_t i = 0;
                for (; i + 1 < left.size(); ++i) {
                    roll -= std::max(1, left[i]->weight);
                    if (roll < 0) break;
                }
                if (left[i] == fortress) {
                    if (fortressAt(sx, sz)) {
                        here = true;
                        break;
                    }
                } else {
                    const auto id = generator_.quartBiomeAt(sx * 4 + 2, 16, sz * 4 + 2);
                    if (id < left[i]->allowed.size() && left[i]->allowed[id]) break;
                }
                left.erase(left.begin() + static_cast<std::ptrdiff_t>(i));
            }
            if (!here) continue;
            const auto layout = layoutOf(seed_, sx, sz);
            for (const Piece& piece : *layout) {
                if (!piece.box.intersects({area.x0, piece.box.y0, area.z0, area.x1, piece.box.y1, area.z1})) continue;
                draw(Pen{canvas, piece, blocks}, loot);
            }
            if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr && !lod) {
                const Piece& start = layout->front();
                falcon::log::line("[structure] fortress of %zu pieces, start at %d %d %d\n", layout->size(), start.box.x0, start.box.y0, start.box.z0);
            }
        }
    }
    if (canvas.written.empty()) return;

    // The fences take their arms from what stands beside them once everything is down (the game marks them for that).
    std::string error;
    static std::mutex supportMutex;
    static std::unordered_map<const BlockRegistry*, std::shared_ptr<const BlockSupport>> supports;
    std::shared_ptr<const BlockSupport> support;
    {
        const std::lock_guard<std::mutex> lock(supportMutex);
        auto& entry = supports[&registry_];
        if (!entry) entry = BlockSupport::loadFromGameData(root_, registry_, error);
        support = entry;
    }
    const auto at = [this, &canvas](int x, int y, int z) {
        const Block there = canvas.at(x, y, z);
        const bool own = canvas.written.count(Canvas::key(x, y, z)) != 0;
        return !own && grownLater(registry_.type(there).name) ? Block::Air : there;
    };
    std::array<std::vector<std::pair<int, Block>>, 24> sections;
    for (const auto& [key, block] : canvas.written) {
        int x = static_cast<int>(key >> 38), z = static_cast<int>((key >> 12) & 0x3FFFFFF);
        const int y = static_cast<int>(key & 0xFFF) - 2048;
        x = (x << 6) >> 6;  // (26 bits back to signed)
        z = (z << 6) >> 6;
        if (!canvas.inChunk(x, z) || y < kMinY || y >= kMaxY) continue;
        Block state = block;
        if (support && state != Block::Air && registry_.state(state).block == registry_.state(blocks.fence).block) state = support->connectedState(state, x, y, z, at);
        const int local = (x & 15) | ((z & 15) << 4) | (((y - kMinY) & 15) << 8);
        sections[static_cast<std::size_t>((y - kMinY) >> 4)].emplace_back(local, state);
    }
    for (std::size_t s = 0; s < sections.size(); ++s) {
        if (sections[s].empty()) continue;
        SectionBuilder builder;
        builder.load(chunk.sections[s]);
        for (const auto& [local, state] : sections[s]) builder.set(local & 15, (local >> 8) & 15, (local >> 4) & 15, state);
        chunk.sections[s] = builder.build();
    }
}

}  // namespace falcon
