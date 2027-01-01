#include "structure_piece.hpp"

#include "falcon/worldgen/structure_jigsaw.hpp"  // rotateBlockState

#include <algorithm>
#include <climits>
#include <string>

namespace falcon {

Block orientedState(const BlockRegistry& registry, Block state, Facing facing) {
    if (facing == Facing::South || facing == Facing::West) {  // Mirror.LEFT_RIGHT: north and south change places
        const std::string_view looks = registry.get(state, "facing");
        const std::string_view shape = registry.get(state, "shape");
        if (looks == "north" || looks == "south") {
            state = registry.with(state, "facing", looks == "north" ? "south" : "north");
            // (a stair facing across the mirror keeps its shape: StairBlock.mirror only swaps the ones facing into it)
            if (shape == "inner_left") state = registry.with(state, "shape", "inner_right");
            else if (shape == "inner_right") state = registry.with(state, "shape", "inner_left");
            else if (shape == "outer_left") state = registry.with(state, "shape", "outer_right");
            else if (shape == "outer_right") state = registry.with(state, "shape", "outer_left");
        }
        const std::string north(registry.get(state, "north")), south(registry.get(state, "south"));
        if (!north.empty() && !south.empty()) {
            state = registry.with(state, "north", south);
            state = registry.with(state, "south", north);
        }
    }
    if (facing == Facing::East || facing == Facing::West) state = worldgen::rotateBlockState(registry, state, 1);
    return state;
}

void Structures::GamePiece::stand(int west, int floor, int north, Facing direction, int width, int height, int depth) {
    facing = direction;
    const bool alongZ = direction == Facing::North || direction == Facing::South;
    minX = west;
    minY = floor;
    minZ = north;
    maxX = west + (alongZ ? width : depth) - 1;
    maxY = floor + height - 1;
    maxZ = north + (alongZ ? depth : width) - 1;
}

Block Structures::GamePiece::named(std::string_view name) const { return registry.parse(name).value_or(Block::Air); }

int Structures::GamePiece::worldX(int x, int z) const {
    if (facing == Facing::West) return maxX - z;
    if (facing == Facing::East) return minX + z;
    return minX + x;
}

int Structures::GamePiece::worldZ(int x, int z) const {
    if (facing == Facing::North) return maxZ - z;
    if (facing == Facing::South) return minZ + z;
    return minZ + x;
}

bool Structures::GamePiece::inChunk(int x, int y, int z) const {
    const int lx = x - at.chunkX * 16, lz = z - at.chunkZ * 16;
    return lx >= 0 && lx < 16 && lz >= 0 && lz < 16 && y >= kMinY && y < kMaxY;
}

namespace {
std::uint64_t cellKey(int x, int y, int z) {
    return (static_cast<std::uint64_t>(x & 15) << 24) | (static_cast<std::uint64_t>(z & 15) << 16) | static_cast<std::uint64_t>(y - kMinY);
}
}  // namespace

Block Structures::GamePiece::getWorld(int x, int y, int z) const {
    if (!inChunk(x, y, z)) return Block::Air;
    if (const auto found = written.find(cellKey(x, y, z)); found != written.end()) return found->second;
    return at.chunk.at(x - at.chunkX * 16, y, z - at.chunkZ * 16);
}

void Structures::GamePiece::setWorld(int x, int y, int z, Block state) {
    if (!inChunk(x, y, z)) return;
    written[cellKey(x, y, z)] = state;
    at.put(x - at.ox, y, z - at.oz, state);
}

void Structures::GamePiece::place(Block state, int x, int y, int z) {
    const int wx = worldX(x, z), wy = worldY(y), wz = worldZ(x, z);
    if (!inChunk(wx, wy, wz)) return;
    setWorld(wx, wy, wz, orientedState(registry, state, facing));
}

void Structures::GamePiece::box(int x0, int y0, int z0, int x1, int y1, int z1, Block edge, Block fill, bool skipAir) {
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) {
                if (skipAir && registry.isAir(get(x, y, z))) continue;
                const bool onEdge = y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1;
                place(onEdge ? edge : fill, x, y, z);
            }
        }
    }
}

void Structures::GamePiece::columnDown(Block state, int x, int y, int z) {
    const int wx = worldX(x, z), wz = worldZ(x, z);
    int wy = worldY(y);
    if (!inChunk(wx, wy, wz)) return;
    while (wy > kMinY + 1) {
        const Block here = getWorld(wx, wy, wz);
        const std::string& name = registry.type(here).name;
        if (!registry.isAir(here) && name != "water" && name != "lava" && name != "glow_lichen" && name != "seagrass" && name != "tall_seagrass") break;
        setWorld(wx, wy, wz, state);
        --wy;
    }
}

void Structures::GamePiece::chestAtWorld(int x, int y, int z, const char* lootTable) {
    if (!inChunk(x, y, z)) return;
    // Direction.Plane.HORIZONTAL: NORTH, EAST, SOUTH, WEST.
    static constexpr int kStep[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
    static constexpr const char* kName[4] = {"north", "east", "south", "west"};
    const auto solid = [&](int direction) {
        return registry.state(getWorld(x + kStep[direction][0], y, z + kStep[direction][1])).has(kStateOpaqueCube);
    };
    int only = -1, walls = 0;
    for (int d = 0; d < 4; ++d) {
        if (solid(d)) {
            only = d;
            ++walls;
        }
    }
    int face = 0;  // (the chest's default facing, north)
    if (walls == 1) {
        face = (only + 2) & 3;
    } else {
        if (solid(face)) face = (face + 2) & 3;
        if (solid(face)) face = (face + 1) & 3;
        if (solid(face)) face = (face + 2) & 3;
    }
    setWorld(x, y, z, registry.with(named("chest"), "facing", kName[face]));
    at.lootAtWorld(x, y, z, lootTable);
}

void Structures::GamePiece::chest(int x, int y, int z, const char* lootTable) { chestAtWorld(worldX(x, z), worldY(y), worldZ(x, z), lootTable); }

void Structures::GamePiece::sitOnLowestGround(int offset) {
    int lowest = INT_MAX;
    for (int z = minZ; z <= maxZ; ++z) {
        for (int x = minX; x <= maxX; ++x) lowest = std::min(lowest, at.self.topOccupiedAt(x, z));
    }
    const int shift = lowest - minY + offset;
    minY += shift;
    maxY += shift;
}

void Structures::GamePiece::sitOnAverageGround(int offset) {
    // (the game averages over the part inside the first chunk that draws it; the whole box keeps every chunk agreeing)
    long long total = 0;
    int count = 0;
    for (int z = minZ; z <= maxZ; ++z) {
        for (int x = minX; x <= maxX; ++x) {
            total += at.self.topOccupiedAt(x, z);
            ++count;
        }
    }
    const int shift = static_cast<int>(total / std::max(1, count)) - minY + offset;
    minY += shift;
    maxY += shift;
}

}  // namespace falcon
