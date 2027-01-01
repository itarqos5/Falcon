// The woodland mansion: a port of 26.3's WoodlandMansionPieces (MansionGrid lays out the floors, MansionPiecePlacer stacks the game's
// own templates over the layout) and of WoodlandMansionStructure's site rule and cobblestone foundation. Names and the order of the
// random draws are the game's.

#include "falcon/world/structures.hpp"

#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"  // the template library

#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon {
namespace {

// Horizontal directions in Direction.Plane.HORIZONTAL's order, plus up and none.
enum Way { N = 0, E = 1, S = 2, W = 3, Up = 4, None = -1 };
constexpr int kStepX[4] = {0, 1, 0, -1};
constexpr int kStepZ[4] = {-1, 0, 1, 0};
constexpr Way kFrom2D[4] = {S, W, N, E};
constexpr Way cw(int d) { return static_cast<Way>((d + 1) % 4); }
constexpr Way ccw(int d) { return static_cast<Way>((d + 3) % 4); }
constexpr Way opposite(int d) { return static_cast<Way>((d + 2) % 4); }

enum Mirrored { kNoMirror = 0, kLeftRight = 1, kFrontBack = 2 };

struct Pos {
    int x = 0, y = 0, z = 0;
    [[nodiscard]] Pos step(int way, int n) const { return {x + kStepX[way] * n, y, z + kStepZ[way] * n}; }
    [[nodiscard]] Pos above(int n) const { return {x, y + n, z}; }
};

struct Placed {
    std::string name;
    Pos at;
    int rotation = 0;
    int mirror = kNoMirror;
};

struct SimpleGrid {
    int cells[11][11]{};
    int outside = 5;
    void set(int x, int y, int value) {
        if (x >= 0 && x < 11 && y >= 0 && y < 11) cells[x][y] = value;
    }
    void set(int x0, int y0, int x1, int y1, int value) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) set(x, y, value);
        }
    }
    [[nodiscard]] int get(int x, int y) const { return x >= 0 && x < 11 && y >= 0 && y < 11 ? cells[x][y] : outside; }
    void setif(int x, int y, int ifValue, int value) {
        if (get(x, y) == ifValue) set(x, y, value);
    }
    [[nodiscard]] bool edgesTo(int x, int y, int value) const {
        return get(x - 1, y) == value || get(x + 1, y) == value || get(x, y + 1) == value || get(x, y - 1) == value;
    }
};

constexpr int k1x1 = 65536, k1x2 = 131072, k2x2 = 262144;
constexpr int kOrigin = 1048576, kDoor = 2097152, kStairs = 4194304, kCorridorFlag = 8388608;
constexpr int kTypeMask = 983040, kIdMask = 65535;
constexpr int kEntranceX = 7, kEntranceY = 4;

[[nodiscard]] bool isHouse(const SimpleGrid& grid, int x, int y) {
    const int value = grid.get(x, y);
    return value >= 1 && value <= 4;
}

// MansionGrid
struct Grid {
    worldgen::JavaRandom& random;
    SimpleGrid base, third;
    std::array<SimpleGrid, 3> rooms;

    explicit Grid(worldgen::JavaRandom& r) : random(r) {
        const int x = kEntranceX, y = kEntranceY;
        base.set(x, y, x + 1, y + 1, 3);
        base.set(x - 1, y, x - 1, y + 1, 2);
        base.set(x + 2, y - 2, x + 3, y + 3, 5);
        base.set(x + 1, y - 2, x + 1, y - 1, 1);
        base.set(x + 1, y + 2, x + 1, y + 3, 1);
        base.set(x - 1, y - 1, 1);
        base.set(x - 1, y + 2, 1);
        base.set(0, 0, 11, 1, 5);
        base.set(0, 9, 11, 11, 5);
        corridor(base, x, y - 2, W, 6);
        corridor(base, x, y + 3, W, 6);
        corridor(base, x - 2, y - 1, W, 3);
        corridor(base, x - 2, y + 2, W, 3);
        while (cleanEdges(base)) {
        }
        identify(base, rooms[0]);
        identify(base, rooms[1]);
        rooms[0].set(x + 1, y, x + 1, y + 1, kCorridorFlag);
        rooms[1].set(x + 1, y, x + 1, y + 1, kCorridorFlag);
        thirdFloor();
        identify(third, rooms[2]);
    }

    [[nodiscard]] bool isRoom(int x, int y, int floor, int id) const { return (rooms[floor].get(x, y) & kIdMask) == id; }
    [[nodiscard]] Way roomDirection(int x, int y, int floor, int id) const {
        for (int d = 0; d < 4; ++d) {
            if (isRoom(x + kStepX[d], y + kStepZ[d], floor, id)) return static_cast<Way>(d);
        }
        return None;
    }

    void corridor(SimpleGrid& grid, int x, int y, Way heading, int depth) {
        if (depth <= 0) return;
        grid.set(x, y, 1);
        grid.setif(x + kStepX[heading], y + kStepZ[heading], 0, 1);
        for (int attempt = 0; attempt < 8; ++attempt) {
            const Way next = kFrom2D[random.nextInt(4)];
            if (next == opposite(heading) || (next == E && random.nextBoolean())) continue;
            const int nx = x + kStepX[heading], ny = y + kStepZ[heading];
            if (grid.get(nx + kStepX[next], ny + kStepZ[next]) == 0 && grid.get(nx + kStepX[next] * 2, ny + kStepZ[next] * 2) == 0) {
                corridor(grid, nx + kStepX[next], ny + kStepZ[next], next, depth - 1);
                break;
            }
        }
        const Way a = cw(heading), b = ccw(heading);
        grid.setif(x + kStepX[a], y + kStepZ[a], 0, 2);
        grid.setif(x + kStepX[b], y + kStepZ[b], 0, 2);
        grid.setif(x + kStepX[heading] + kStepX[a], y + kStepZ[heading] + kStepZ[a], 0, 2);
        grid.setif(x + kStepX[heading] + kStepX[b], y + kStepZ[heading] + kStepZ[b], 0, 2);
        grid.setif(x + kStepX[heading] * 2, y + kStepZ[heading] * 2, 0, 2);
        grid.setif(x + kStepX[a] * 2, y + kStepZ[a] * 2, 0, 2);
        grid.setif(x + kStepX[b] * 2, y + kStepZ[b] * 2, 0, 2);
    }

    static bool cleanEdges(SimpleGrid& grid) {
        bool touched = false;
        for (int y = 0; y < 11; ++y) {
            for (int x = 0; x < 11; ++x) {
                if (grid.get(x, y) != 0) continue;
                const int direct = isHouse(grid, x + 1, y) + isHouse(grid, x - 1, y) + isHouse(grid, x, y + 1) + isHouse(grid, x, y - 1);
                const int corners = isHouse(grid, x + 1, y + 1) + isHouse(grid, x - 1, y + 1) + isHouse(grid, x + 1, y - 1) +
                                    isHouse(grid, x - 1, y - 1);
                if (direct >= 3 || (direct == 2 && corners <= 1)) {
                    grid.set(x, y, 2);
                    touched = true;
                }
            }
        }
        return touched;
    }

    void shuffle(std::vector<std::pair<int, int>>& list) {
        for (std::size_t i = list.size(); i > 1; --i) std::swap(list[i - 1], list[static_cast<std::size_t>(random.nextInt(static_cast<int>(i)))]);
    }

    void identify(const SimpleGrid& from, SimpleGrid& out) {
        std::vector<std::pair<int, int>> cells;
        for (int y = 0; y < 11; ++y) {
            for (int x = 0; x < 11; ++x) {
                if (from.get(x, y) == 2) cells.emplace_back(x, y);
            }
        }
        shuffle(cells);
        int id = 10;
        for (const auto& [x, y] : cells) {
            if (out.get(x, y) != 0) continue;
            int x0 = x, x1 = x, y0 = y, y1 = y, type = k1x1;
            const auto open = [&](int a, int b) { return out.get(a, b) == 0 && from.get(a, b) == 2; };
            if (open(x + 1, y) && open(x, y + 1) && open(x + 1, y + 1)) {
                x1 = x + 1;
                y1 = y + 1;
                type = k2x2;
            } else if (open(x - 1, y) && open(x, y + 1) && open(x - 1, y + 1)) {
                x0 = x - 1;
                y1 = y + 1;
                type = k2x2;
            } else if (open(x - 1, y) && open(x, y - 1) && open(x - 1, y - 1)) {
                x0 = x - 1;
                y0 = y - 1;
                type = k2x2;
            } else if (open(x + 1, y)) {
                x1 = x + 1;
                type = k1x2;
            } else if (open(x, y + 1)) {
                y1 = y + 1;
                type = k1x2;
            } else if (open(x - 1, y)) {
                x0 = x - 1;
                type = k1x2;
            } else if (open(x, y - 1)) {
                y0 = y - 1;
                type = k1x2;
            }
            int doorX = random.nextBoolean() ? x0 : x1;
            int doorY = random.nextBoolean() ? y0 : y1;
            int door = kDoor;
            if (!from.edgesTo(doorX, doorY, 1)) {
                doorX = doorX == x0 ? x1 : x0;
                doorY = doorY == y0 ? y1 : y0;
                if (!from.edgesTo(doorX, doorY, 1)) {
                    doorY = doorY == y0 ? y1 : y0;
                    if (!from.edgesTo(doorX, doorY, 1)) {
                        doorX = doorX == x0 ? x1 : x0;
                        doorY = doorY == y0 ? y1 : y0;
                        if (!from.edgesTo(doorX, doorY, 1)) {
                            door = 0;
                            doorX = x0;
                            doorY = y0;
                        }
                    }
                }
            }
            for (int ry = y0; ry <= y1; ++ry) {
                for (int rx = x0; rx <= x1; ++rx) out.set(rx, ry, (rx == doorX && ry == doorY ? kOrigin | door : 0) | type | id);
            }
            ++id;
        }
    }

    void thirdFloor() {
        std::vector<std::pair<int, int>> stairRooms;
        SimpleGrid& floor = rooms[1];
        for (int y = 0; y < 11; ++y) {
            for (int x = 0; x < 11; ++x) {
                const int data = floor.get(x, y);
                if ((data & kTypeMask) == k1x2 && (data & kDoor) == kDoor) stairRooms.emplace_back(x, y);
            }
        }
        if (stairRooms.empty()) {
            third.set(0, 0, 11, 11, 5);
            return;
        }
        const auto [px, py] = stairRooms[static_cast<std::size_t>(random.nextInt(static_cast<int>(stairRooms.size())))];
        const int data = floor.get(px, py);
        floor.set(px, py, data | kStairs);
        const Way way = roomDirection(px, py, 1, data & kIdMask);
        if (way == None) return;
        const int endX = px + kStepX[way], endY = py + kStepZ[way];
        for (int y = 0; y < 11; ++y) {
            for (int x = 0; x < 11; ++x) {
                if (!isHouse(base, x, y)) {
                    third.set(x, y, 5);
                } else if (x == px && y == py) {
                    third.set(x, y, 3);
                } else if (x == endX && y == endY) {
                    third.set(x, y, 3);
                    rooms[2].set(x, y, kCorridorFlag);
                }
            }
        }
        std::vector<Way> ways;
        for (int d = 0; d < 4; ++d) {
            if (third.get(endX + kStepX[d], endY + kStepZ[d]) == 0) ways.push_back(static_cast<Way>(d));
        }
        if (ways.empty()) {
            third.set(0, 0, 11, 11, 5);
            floor.set(px, py, data);
            return;
        }
        const Way start = ways[static_cast<std::size_t>(random.nextInt(static_cast<int>(ways.size())))];
        corridor(third, endX + kStepX[start], endY + kStepZ[start], start, 4);
        while (cleanEdges(third)) {
        }
    }
};

// MansionPiecePlacer
struct Builder {
    worldgen::JavaRandom& random;
    std::vector<Placed> pieces;
    int startX = kEntranceX + 1, startY = kEntranceY + 1;

    struct Walk {
        int rotation = 0;
        Pos at;
        const char* wall = "wall_flat";
    };

    void add(std::string name, Pos at, int rotation, int mirror = kNoMirror) {
        pieces.push_back({std::move(name), at, rotation & 3, mirror});
    }
    // "#" after a name stands for a draw from 1 to `count`.
    [[nodiscard]] std::string pick(const char* name, int count) { return name + std::to_string(random.nextInt(count) + 1); }

    // ---- the three room collections ----
    std::string room1x1(int floor) { return pick(floor == 0 ? "1x1_a" : "1x1_b", 5); }
    std::string room1x1Secret() { return pick("1x1_as", 4); }
    std::string room1x2Side(int floor, bool stairs) {
        if (floor == 0) return pick("1x2_a", 9);
        return stairs ? std::string("1x2_c_stairs") : pick("1x2_c", 4);
    }
    std::string room1x2Front(int floor, bool stairs) {
        if (floor == 0) return pick("1x2_b", 5);
        return stairs ? std::string("1x2_d_stairs") : pick("1x2_d", 5);
    }
    std::string room1x2Secret(int floor) { return floor == 0 ? pick("1x2_s", 2) : pick("1x2_se", 1); }
    std::string room2x2(int floor) { return floor == 0 ? pick("2x2_a", 4) : pick("2x2_b", 5); }

    void wall(Walk& walk) {
        add(walk.wall, walk.at.step((walk.rotation + E) % 4, 7), walk.rotation);
        walk.at = walk.at.step((walk.rotation + S) % 4, 8);
    }
    void turn(Walk& walk) {
        walk.at = walk.at.step((walk.rotation + S) % 4, -1);
        add("wall_corner", walk.at, walk.rotation);
        walk.at = walk.at.step((walk.rotation + S) % 4, -7);
        walk.at = walk.at.step((walk.rotation + W) % 4, -6);
        walk.rotation = (walk.rotation + 1) % 4;
    }
    void innerTurn(Walk& walk) {
        walk.at = walk.at.step((walk.rotation + S) % 4, 6);
        walk.at = walk.at.step((walk.rotation + E) % 4, 8);
        walk.rotation = (walk.rotation + 3) % 4;
    }
    void outerWalls(Walk& walk, const SimpleGrid& grid, Way heading, int x, int y, int endX, int endY) {
        const Way start = heading;
        int guard = 0;
        do {
            if (!isHouse(grid, x + kStepX[heading], y + kStepZ[heading])) {
                turn(walk);
                heading = cw(heading);
                if (x != endX || y != endY || start != heading) wall(walk);
            } else if (isHouse(grid, x + kStepX[heading] + kStepX[ccw(heading)], y + kStepZ[heading] + kStepZ[ccw(heading)])) {
                innerTurn(walk);
                x += kStepX[heading];
                y += kStepZ[heading];
                heading = ccw(heading);
            } else {
                x += kStepX[heading];
                y += kStepZ[heading];
                if (x != endX || y != endY || start != heading) wall(walk);
            }
        } while ((x != endX || y != endY || start != heading) && ++guard < 512);
    }

    [[nodiscard]] Pos cell(Pos origin, int rotation, int x, int y) const {
        return origin.step((rotation + S) % 4, 8 + (y - startY) * 8).step((rotation + E) % 4, (x - startX) * 8);
    }

    void roof(Pos origin, int rotation, const SimpleGrid& grid, const SimpleGrid* above) {
        const Way north = static_cast<Way>((rotation + N) % 4), east = static_cast<Way>((rotation + E) % 4);
        const Way south = static_cast<Way>((rotation + S) % 4), west = static_cast<Way>((rotation + W) % 4);
        const auto house = [&](int x, int y) { return isHouse(grid, x, y); };
        const auto covered = [&](int x, int y) { return above && isHouse(*above, x, y); };
        for (int y = 0; y < 11; ++y) {
            for (int x = 0; x < 11; ++x) {
                const Pos p = cell(origin, rotation, x, y);
                if (!house(x, y) || covered(x, y)) continue;
                add("roof", p.above(3), rotation);
                if (!house(x + 1, y)) add("roof_front", p.step(east, 6), rotation);
                if (!house(x - 1, y)) add("roof_front", p.step(south, 7), rotation + 2);
                if (!house(x, y - 1)) add("roof_front", p.step(west, 1), rotation + 3);
                if (!house(x, y + 1)) add("roof_front", p.step(east, 6).step(south, 6), rotation + 1);
            }
        }
        if (above) {
            for (int y = 0; y < 11; ++y) {
                for (int x = 0; x < 11; ++x) {
                    const Pos p = cell(origin, rotation, x, y);
                    if (!house(x, y) || !covered(x, y)) continue;
                    if (!house(x + 1, y)) add("small_wall", p.step(east, 7), rotation);
                    if (!house(x - 1, y)) add("small_wall", p.step(west, 1).step(south, 6), rotation + 2);
                    if (!house(x, y - 1)) add("small_wall", p.step(north, 1), rotation + 3);
                    if (!house(x, y + 1)) add("small_wall", p.step(east, 6).step(south, 7), rotation + 1);
                    if (!house(x + 1, y)) {
                        if (!house(x, y - 1)) add("small_wall_corner", p.step(east, 7).step(north, 2), rotation);
                        if (!house(x, y + 1)) add("small_wall_corner", p.step(east, 8).step(south, 7), rotation + 1);
                    }
                    if (!house(x - 1, y)) {
                        if (!house(x, y - 1)) add("small_wall_corner", p.step(west, 2).step(north, 1), rotation + 3);
                        if (!house(x, y + 1)) add("small_wall_corner", p.step(west, 1).step(south, 8), rotation + 2);
                    }
                }
            }
        }
        for (int y = 0; y < 11; ++y) {
            for (int x = 0; x < 11; ++x) {
                const Pos p = cell(origin, rotation, x, y);
                if (!house(x, y) || covered(x, y)) continue;
                if (!house(x + 1, y)) {
                    const Pos edge = p.step(east, 6);
                    if (!house(x, y + 1)) add("roof_corner", edge.step(south, 6), rotation);
                    else if (house(x + 1, y + 1)) add("roof_inner_corner", edge.step(south, 5), rotation);
                    if (!house(x, y - 1)) add("roof_corner", edge, rotation + 3);
                    else if (house(x + 1, y - 1)) add("roof_inner_corner", p.step(east, 9).step(north, 2), rotation + 1);
                }
                if (!house(x - 1, y)) {
                    if (!house(x, y + 1)) add("roof_corner", p.step(south, 6), rotation + 1);
                    else if (house(x - 1, y + 1)) add("roof_inner_corner", p.step(south, 8).step(west, 3), rotation + 3);
                    if (!house(x, y - 1)) add("roof_corner", p, rotation + 2);
                    else if (house(x - 1, y - 1)) add("roof_inner_corner", p.step(south, 1), rotation + 2);
                }
            }
        }
    }

    void add1x1(Pos room, int rotation, Way door, int floor) {
        int turned = 0;
        std::string name = room1x1(floor);
        if (door != E) {
            if (door == N) turned = 3;
            else if (door == W) turned = 2;
            else if (door == S) turned = 1;
            else name = room1x1Secret();
        }
        // StructureTemplate.getZeroPositionWithTransform((1, 0, 0), NONE, turned, 7, 7), then turned with the mansion.
        static constexpr int kZero[4][2] = {{1, 0}, {7, 0}, {7, 6}, {1, 6}};
        int x = kZero[turned][0], z = kZero[turned][1];
        for (int i = 0; i < (rotation & 3); ++i) {
            const int was = x;
            x = -z;
            z = was;
        }
        add(std::move(name), {room.x + x, room.y, room.z + z}, turned + rotation);
    }

    void add1x2(Pos room, int rotation, Way way, Way door, int floor, bool stairs) {
        const auto east = [&](Pos p, int n) { return p.step((rotation + E) % 4, n); };
        const auto south = [&](Pos p, int n) { return p.step((rotation + S) % 4, n); };
        const int r = rotation;
        if (door == E && way == S) add(room1x2Side(floor, stairs), east(room, 1), r);
        else if (door == E && way == N) add(room1x2Side(floor, stairs), south(east(room, 1), 6), r, kLeftRight);
        else if (door == W && way == N) add(room1x2Side(floor, stairs), south(east(room, 7), 6), r + 2);
        else if (door == W && way == S) add(room1x2Side(floor, stairs), east(room, 7), r, kFrontBack);
        else if (door == S && way == E) add(room1x2Side(floor, stairs), east(room, 1), r + 1, kLeftRight);
        else if (door == S && way == W) add(room1x2Side(floor, stairs), east(room, 7), r + 1);
        else if (door == N && way == W) add(room1x2Side(floor, stairs), south(east(room, 7), 6), r + 1, kFrontBack);
        else if (door == N && way == E) add(room1x2Side(floor, stairs), south(east(room, 1), 6), r + 3);
        else if (door == S && way == N) add(room1x2Front(floor, stairs), south(east(room, 1), -8), r);
        else if (door == N && way == S) add(room1x2Front(floor, stairs), south(east(room, 7), 14), r + 2);
        else if (door == W && way == E) add(room1x2Front(floor, stairs), east(room, 15), r + 1);
        else if (door == E && way == W) add(room1x2Front(floor, stairs), south(east(room, -7), 6), r + 3);
        else if (door == Up && way == E) add(room1x2Secret(floor), east(room, 15), r + 1);
        else if (door == Up && way == S) add(room1x2Secret(floor), east(room, 1), r);
    }

    void add2x2(Pos room, int rotation, Way way, Way door, int floor) {
        int east = 0, south = 0, turned = rotation, mirror = kNoMirror;
        if (door == E && way == S) {
            east = -7;
        } else if (door == E && way == N) {
            east = -7;
            south = 6;
            mirror = kLeftRight;
        } else if (door == N && way == E) {
            east = 1;
            south = 14;
            turned = rotation + 3;
        } else if (door == N && way == W) {
            east = 7;
            south = 14;
            turned = rotation + 3;
            mirror = kLeftRight;
        } else if (door == S && way == W) {
            east = 7;
            south = -8;
            turned = rotation + 1;
        } else if (door == S && way == E) {
            east = 1;
            south = -8;
            turned = rotation + 1;
            mirror = kLeftRight;
        } else if (door == W && way == N) {
            east = 15;
            south = 6;
            turned = rotation + 2;
        } else if (door == W && way == S) {
            east = 15;
            mirror = kFrontBack;
        }
        add(room2x2(floor), room.step((rotation + E) % 4, east).step((rotation + S) % 4, south), turned, mirror);
    }

    // createMansion
    void build(Pos origin, int rotation, const Grid& grid) {
        Walk first{rotation, origin, "wall_flat"};
        add("entrance", first.at.step((rotation + W) % 4, 9), rotation);
        first.at = first.at.step((rotation + S) % 4, 16);
        Walk second{rotation, first.at.above(8), "wall_window"};
        const int endX = kEntranceX + 1, endY = kEntranceY;
        outerWalls(first, grid.base, S, startX, startY, endX, endY);
        outerWalls(second, grid.base, S, startX, startY, endX, endY);
        Walk top{first.rotation, first.at.above(19), "wall_window"};
        bool done = false;
        for (int y = 0; y < 11 && !done; ++y) {
            for (int x = 10; x >= 0 && !done; --x) {
                if (!isHouse(grid.third, x, y)) continue;
                top.at = top.at.step((rotation + S) % 4, 8 + (y - startY) * 8).step((rotation + E) % 4, (x - startX) * 8);
                wall(top);
                outerWalls(top, grid.third, S, x, y, x, y);
                done = true;
            }
        }
        roof(origin.above(16), rotation, grid.base, &grid.third);
        roof(origin.above(27), rotation, grid.third, nullptr);

        const Way north = static_cast<Way>((rotation + N) % 4), east = static_cast<Way>((rotation + E) % 4);
        const Way south = static_cast<Way>((rotation + S) % 4), west = static_cast<Way>((rotation + W) % 4);
        for (int floor = 0; floor < 3; ++floor) {
            const Pos floorAt = origin.above(8 * floor + (floor == 2 ? 3 : 0));
            const SimpleGrid& rooms = grid.rooms[floor];
            const SimpleGrid& plan = floor == 2 ? grid.third : grid.base;
            const char* southCarpet = floor == 0 ? "carpet_south_1" : "carpet_south_2";
            const char* westCarpet = floor == 0 ? "carpet_west_1" : "carpet_west_2";
            for (int y = 0; y < 11; ++y) {
                for (int x = 0; x < 11; ++x) {
                    if (plan.get(x, y) != 1) continue;
                    const Pos p = cell(floorAt, rotation, x, y);
                    const auto joins = [&](int a, int b) { return plan.get(a, b) == 1 || (rooms.get(a, b) & kCorridorFlag) == kCorridorFlag; };
                    add("corridor_floor", p, rotation);
                    if (joins(x, y - 1)) add("carpet_north", p.step(east, 1).above(1), rotation);
                    if (joins(x + 1, y)) add("carpet_east", p.step(south, 1).step(east, 5).above(1), rotation);
                    if (joins(x, y + 1)) add(southCarpet, p.step(south, 5).step(west, 1), rotation);
                    if (joins(x - 1, y)) add(westCarpet, p.step(west, 1).step(north, 1), rotation);
                }
            }
            const char* wallPiece = floor == 0 ? "indoors_wall_1" : "indoors_wall_2";
            const char* doorPiece = floor == 0 ? "indoors_door_1" : "indoors_door_2";
            for (int y = 0; y < 11; ++y) {
                for (int x = 0; x < 11; ++x) {
                    bool stairStart = floor == 2 && plan.get(x, y) == 3;
                    if (plan.get(x, y) != 2 && !stairStart) continue;
                    const int data = rooms.get(x, y);
                    const int type = data & kTypeMask, id = data & kIdMask;
                    stairStart = stairStart && (data & kCorridorFlag) == kCorridorFlag;
                    std::vector<Way> doors;
                    if ((data & kDoor) == kDoor) {
                        for (int d = 0; d < 4; ++d) {
                            if (plan.get(x + kStepX[d], y + kStepZ[d]) == 1) doors.push_back(static_cast<Way>(d));
                        }
                    }
                    Way door = None;
                    if (!doors.empty()) door = doors[static_cast<std::size_t>(random.nextInt(static_cast<int>(doors.size())))];
                    else if ((data & kOrigin) == kOrigin) door = Up;
                    const Pos room = floorAt.step(south, 8 + (y - startY) * 8).step(east, -1 + (x - startX) * 8);
                    if (isHouse(plan, x - 1, y) && !grid.isRoom(x - 1, y, floor, id)) add(door == W ? doorPiece : wallPiece, room, rotation);
                    if (plan.get(x + 1, y) == 1 && !stairStart) add(door == E ? doorPiece : wallPiece, room.step(east, 8), rotation);
                    if (isHouse(plan, x, y + 1) && !grid.isRoom(x, y + 1, floor, id)) {
                        add(door == S ? doorPiece : wallPiece, room.step(south, 7).step(east, 7), rotation + 1);
                    }
                    if (plan.get(x, y - 1) == 1 && !stairStart) {
                        add(door == N ? doorPiece : wallPiece, room.step(north, 1).step(east, 7), rotation + 1);
                    }
                    if (type == k1x1) {
                        add1x1(room, rotation, door, floor);
                    } else if (type == k1x2 && door != None) {
                        add1x2(room, rotation, grid.roomDirection(x, y, floor, id), door, floor, (data & kStairs) == kStairs);
                    } else if (type == k2x2 && door != None && door != Up) {
                        Way way = cw(door);
                        if (!grid.isRoom(x + kStepX[way], y + kStepZ[way], floor, id)) way = opposite(way);
                        add2x2(room, rotation, way, door, floor);
                    } else if (type == k2x2 && door == Up) {
                        add("2x2_s1", room.step(east, 1), rotation);
                    }
                }
            }
        }
    }
};

}  // namespace

void Structures::mansion(Placer& at) const {
    const int chunkX = at.ox >> 4, chunkZ = at.oz >> 4;
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, chunkX, chunkZ);
    const int rotation = random.nextInt(4);
    // getLowestYIn5by5Box: the lowest top block of the four corners, which has to reach y 60.
    const int baseX = chunkX * 16 + 7, baseZ = chunkZ * 16 + 7;
    const int dx = rotation == 1 || rotation == 2 ? -5 : 5, dz = rotation == 2 || rotation == 3 ? -5 : 5;
    const int floor = std::min({topOccupiedAt(baseX, baseZ), topOccupiedAt(baseX, baseZ + dz), topOccupiedAt(baseX + dx, baseZ),
                                topOccupiedAt(baseX + dx, baseZ + dz)}) -
                      1;
    if (floor < 60 && !at.anyBiome) return;

    const Grid grid(random);
    Builder builder{random, {}};
    builder.build({baseX, floor, baseZ}, rotation, grid);

    const int west = at.chunkX * 16, north = at.chunkZ * 16;  // the chunk being drawn
    std::array<bool, 256> inside{};   // columns with a piece over the ground floor's level
    std::array<int, 256> bottom{};    // what stands at that level: -1 unwritten, 0 air, 1 a block
    bottom.fill(-1);
    for (const Placed& piece : builder.pieces) {
        const std::string name = "woodland_mansion/" + piece.name;
        const auto templ = worldgen::templateLibrary(root_.string()).get(name);
        if (!templ) continue;
        // The box: the two far corners of the template, mirrored and turned about its position.
        const auto turned = [&](int x, int z) {
            if (piece.mirror == kLeftRight) z = -z;
            if (piece.mirror == kFrontBack) x = -x;
            for (int i = 0; i < piece.rotation; ++i) {
                const int was = x;
                x = -z;
                z = was;
            }
            return std::pair{piece.at.x + x, piece.at.z + z};
        };
        const auto [ax, az] = turned(0, 0);
        const auto [bx, bz] = turned(templ->size[0] - 1, templ->size[2] - 1);
        const int minX = std::min(ax, bx), maxX = std::max(ax, bx), minZ = std::min(az, bz), maxZ = std::max(az, bz);
        if (maxX < west || minX > west + 15 || maxZ < north || minZ > north + 15) continue;
        if (piece.at.y <= floor && piece.at.y + templ->size[1] > floor) {
            for (int x = std::max(minX, west); x <= std::min(maxX, west + 15); ++x) {
                for (int z = std::max(minZ, north); z <= std::min(maxZ, north + 15); ++z) inside[(x - west) * 16 + (z - north)] = true;
            }
        }
        TemplatePiece stamp;
        stamp.name = name;
        stamp.rotation = piece.rotation;
        stamp.mirror = piece.mirror == kFrontBack;
        stamp.leftRight = piece.mirror == kLeftRight;
        stamp.x = piece.at.x;
        stamp.y = piece.at.y;
        stamp.z = piece.at.z;
        for (const auto& [where, state] : stampPiece(at, stamp)) {
            const int lx = where[0] - west, lz = where[2] - north;
            if (where[1] == floor && lx >= 0 && lx < 16 && lz >= 0 && lz < 16) bottom[lx * 16 + lz] = registry_.isAir(state) ? 0 : 1;
        }
    }
    // WoodlandMansionStructure.afterPlace: cobblestone down to the ground under the ground floor.
    const Block cobble = registry_.parse("cobblestone").value_or(Block::Air);
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            if (!inside[x * 16 + z]) continue;
            const int here = bottom[x * 16 + z];
            if (here == 0 || (here < 0 && registry_.isAir(at.chunk.at(x, floor, z)))) continue;
            for (int y = floor - 1; y > kMinY; --y) {
                const Block under = at.chunk.at(x, y, z);
                const std::string& underName = registry_.type(under).name;
                if (!registry_.isAir(under) && underName != "water" && underName != "lava") break;
                at.put(west + x - at.ox, y, north + z - at.oz, cobble);
            }
        }
    }
}

}  // namespace falcon
