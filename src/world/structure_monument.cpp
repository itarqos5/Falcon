// The ocean monument: a port of 26.3's OceanMonumentPieces (MonumentBuilding, its grid of rooms, the room fitters and every room) and
// of OceanMonumentStructure's rule for where one may stand. The names and the order of the random draws are the game's. In the boxes
// below G is prismarine, L prismarine bricks, D dark prismarine.

#include "structure_piece.hpp"

#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_place.hpp"  // positionSeed

#include <algorithm>
#include <array>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace falcon {
namespace {

// Direction.values(), which is also the order of the 3D data values; the opposite of d is d ^ 1.
enum Side { Down, Up, North, South, West, East };
constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};

struct Room {
    int index = 0;
    std::array<Room*, 6> next{};
    std::array<bool, 6> open{};
    bool claimed = false, source = false;
    int scan = 0;

    void connect(int side, Room* other) {
        next[static_cast<std::size_t>(side)] = other;
        other->next[static_cast<std::size_t>(side ^ 1)] = this;
    }
    bool findSource(int mark) {
        if (source) return true;
        scan = mark;
        for (int i = 0; i < 6; ++i) {
            if (next[i] && open[i] && next[i]->scan != mark && next[i]->findSource(mark)) return true;
        }
        return false;
    }
    [[nodiscard]] int openings() const { return static_cast<int>(std::count(open.begin(), open.end(), true)); }
    [[nodiscard]] bool free(int side) const { return open[side] && !next[side]->claimed; }
};

constexpr int roomIndex(int x, int y, int z) { return y * 25 + z * 5 + x; }

enum class RoomKind { Entry, Core, DoubleX, DoubleXY, DoubleY, DoubleYZ, DoubleZ, Simple, SimpleTop };

struct Child {
    RoomKind kind;
    Room* room;
    int design = 0;
};

struct Graph {
    std::deque<Room> store;  // (a deque: the rooms point at each other)
    std::vector<Child> children;
    int wingRandom = 0;
};

// MonumentBuilding.generateRoomGraph and the fitting loop of its constructor.
Graph planRooms(worldgen::JavaRandom& random) {
    Graph graph;
    std::array<Room*, 75> grid{};
    const auto make = [&](int index) {
        graph.store.push_back(Room{});
        graph.store.back().index = index;
        return &graph.store.back();
    };
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 5; ++x) {
            for (int z = 0; z < 4; ++z) grid[roomIndex(x, y, z)] = make(roomIndex(x, y, z));
        }
    }
    for (int x = 1; x < 4; ++x) {
        for (int z = 0; z < 2; ++z) grid[roomIndex(x, 2, z)] = make(roomIndex(x, 2, z));
    }
    for (int x = 0; x < 5; ++x) {
        for (int z = 0; z < 5; ++z) {
            for (int y = 0; y < 3; ++y) {
                Room* room = grid[roomIndex(x, y, z)];
                if (!room) continue;
                for (int d = 0; d < 6; ++d) {
                    const int nx = x + kStep[d][0], ny = y + kStep[d][1], nz = z + kStep[d][2];
                    if (nx < 0 || nx >= 5 || nz < 0 || nz >= 5 || ny < 0 || ny >= 3) continue;
                    if (Room* other = grid[roomIndex(nx, ny, nz)]) room->connect(nz == z ? d : d ^ 1, other);
                }
            }
        }
    }
    Room* roof = make(1003);
    Room* leftWing = make(1001);
    Room* rightWing = make(1002);
    grid[roomIndex(2, 2, 0)]->connect(Up, roof);
    grid[roomIndex(0, 1, 0)]->connect(South, leftWing);
    grid[roomIndex(4, 1, 0)]->connect(South, rightWing);
    roof->claimed = leftWing->claimed = rightWing->claimed = true;
    Room* entry = grid[roomIndex(2, 0, 0)];
    entry->source = true;
    Room* core = grid[roomIndex(random.nextInt(4), 0, 2)];
    for (Room* base : {core, core->next[Up]}) {
        base->claimed = true;
        base->next[East]->claimed = true;
        base->next[North]->claimed = true;
        base->next[East]->next[North]->claimed = true;
    }
    std::vector<Room*> order;
    const auto openAll = [](Room* room) {
        for (int i = 0; i < 6; ++i) room->open[i] = room->next[i] != nullptr;
    };
    for (Room* room : grid) {
        if (!room) continue;
        openAll(room);
        order.push_back(room);
    }
    openAll(roof);
    for (std::size_t i = order.size(); i > 1; --i) std::swap(order[i - 1], order[static_cast<std::size_t>(random.nextInt(static_cast<int>(i)))]);
    int mark = 1;
    for (Room* room : order) {
        int closed = 0, tries = 0;
        while (closed < 2 && tries < 5) {
            ++tries;
            const int side = random.nextInt(6);
            if (!room->open[side]) continue;
            room->open[side] = false;
            room->next[side]->open[side ^ 1] = false;
            if (room->findSource(mark++) && room->next[side]->findSource(mark++)) {
                ++closed;
            } else {
                room->open[side] = true;
                room->next[side]->open[side ^ 1] = true;
            }
        }
    }
    entry->claimed = true;
    graph.children.push_back({RoomKind::Entry, entry});
    graph.children.push_back({RoomKind::Core, core});
    for (Room* room : order) {
        if (room->claimed) continue;
        const auto claim = [&](std::initializer_list<Room*> rooms) {
            for (Room* each : rooms) each->claimed = true;
        };
        if (room->free(East) && room->free(Up) && room->next[East]->free(Up)) {
            claim({room, room->next[East], room->next[Up], room->next[East]->next[Up]});
            graph.children.push_back({RoomKind::DoubleXY, room});
        } else if (room->free(North) && room->free(Up) && room->next[North]->free(Up)) {
            claim({room, room->next[North], room->next[Up], room->next[North]->next[Up]});
            graph.children.push_back({RoomKind::DoubleYZ, room});
        } else if (room->free(North)) {
            claim({room, room->next[North]});
            graph.children.push_back({RoomKind::DoubleZ, room});
        } else if (room->free(East)) {
            claim({room, room->next[East]});
            graph.children.push_back({RoomKind::DoubleX, room});
        } else if (room->free(Up)) {
            claim({room, room->next[Up]});
            graph.children.push_back({RoomKind::DoubleY, room});
        } else if (!room->open[West] && !room->open[East] && !room->open[North] && !room->open[South] && !room->open[Up]) {
            claim({room});
            graph.children.push_back({RoomKind::SimpleTop, room});
        } else {
            claim({room});
            graph.children.push_back({RoomKind::Simple, room, random.nextInt(3)});
        }
    }
    graph.wingRandom = random.nextInt();
    return graph;
}

using Piece = Structures::GamePiece;

struct Palette {
    Block gray, light, dark, lantern, gold, water, sponge;
};

// OceanMonumentPiece's own helpers.
struct Hall {
    Piece& p;
    const Palette& c;

    void G(int x0, int y0, int z0, int x1, int y1, int z1) const { p.box(x0, y0, z0, x1, y1, z1, c.gray); }
    void L(int x0, int y0, int z0, int x1, int y1, int z1) const { p.box(x0, y0, z0, x1, y1, z1, c.light); }
    void D(int x0, int y0, int z0, int x1, int y1, int z1) const { p.box(x0, y0, z0, x1, y1, z1, c.dark); }
    void g(int x, int y, int z) const { p.place(c.gray, x, y, z); }
    void l(int x, int y, int z) const { p.place(c.light, x, y, z); }
    void d(int x, int y, int z) const { p.place(c.dark, x, y, z); }
    void lamp(int x, int y, int z) const { p.place(c.lantern, x, y, z); }
    // generateWaterBox: water below the sea, air above it; ice and water stay.
    void water(int x0, int y0, int z0, int x1, int y1, int z1) const {
        for (int y = y0; y <= y1; ++y) {
            const Block fill = p.worldY(y) >= 63 ? Block::Air : c.water;
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    const int wx = p.worldX(x, z), wz = p.worldZ(x, z);
                    if (!p.inChunk(wx, p.worldY(y), wz)) continue;
                    const std::string& name = p.registry.type(p.getWorld(wx, p.worldY(y), wz)).name;
                    if (name == "water" || name == "ice" || name == "packed_ice" || name == "blue_ice") continue;
                    p.setWorld(wx, p.worldY(y), wz, fill);
                }
            }
        }
    }
    // generateBoxOnFillOnly
    void onWater(int x0, int y0, int z0, int x1, int y1, int z1) const {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    if (p.get(x, y, z) == c.water) g(x, y, z);
                }
            }
        }
    }
    void floor(int xo, int zo, bool downOpen) const {
        if (!downOpen) {
            G(xo, 0, zo, xo + 7, 0, zo + 7);
            return;
        }
        G(xo, 0, zo, xo + 2, 0, zo + 7);
        G(xo + 5, 0, zo, xo + 7, 0, zo + 7);
        G(xo + 3, 0, zo, xo + 4, 0, zo + 2);
        G(xo + 3, 0, zo + 5, xo + 4, 0, zo + 7);
        L(xo + 3, 0, zo + 2, xo + 4, 0, zo + 2);
        L(xo + 3, 0, zo + 5, xo + 4, 0, zo + 5);
        L(xo + 2, 0, zo + 3, xo + 2, 0, zo + 4);
        L(xo + 5, 0, zo + 3, xo + 5, 0, zo + 4);
    }
};

// ---- the rooms ----

void entryRoom(const Hall& h, const Room& room) {
    h.L(0, 3, 0, 2, 3, 7);
    h.L(5, 3, 0, 7, 3, 7);
    h.L(0, 2, 0, 1, 2, 7);
    h.L(6, 2, 0, 7, 2, 7);
    h.L(0, 1, 0, 0, 1, 7);
    h.L(7, 1, 0, 7, 1, 7);
    h.L(0, 1, 7, 7, 3, 7);
    h.L(1, 1, 0, 2, 3, 0);
    h.L(5, 1, 0, 6, 3, 0);
    if (room.open[North]) h.water(3, 1, 7, 4, 2, 7);
    if (room.open[West]) h.water(0, 1, 3, 1, 2, 4);
    if (room.open[East]) h.water(6, 1, 3, 7, 2, 4);
}

void coreRoom(const Hall& h) {
    h.onWater(1, 8, 0, 14, 8, 14);
    h.L(0, 7, 0, 0, 7, 15);
    h.L(15, 7, 0, 15, 7, 15);
    h.L(1, 7, 0, 15, 7, 0);
    h.L(1, 7, 15, 14, 7, 15);
    for (int y = 1; y <= 6; ++y) {
        const Block block = y == 2 || y == 6 ? h.c.gray : h.c.light;
        for (int x = 0; x <= 15; x += 15) {
            h.p.box(x, y, 0, x, y, 1, block);
            h.p.box(x, y, 6, x, y, 9, block);
            h.p.box(x, y, 14, x, y, 15, block);
        }
        h.p.box(1, y, 0, 1, y, 0, block);
        h.p.box(6, y, 0, 9, y, 0, block);
        h.p.box(14, y, 0, 14, y, 0, block);
        h.p.box(1, y, 15, 14, y, 15, block);
    }
    h.D(6, 3, 6, 9, 6, 9);
    h.p.box(7, 4, 7, 8, 5, 8, h.c.gold);
    for (int y = 3; y <= 6; y += 3) {
        for (int x = 6; x <= 9; x += 3) {
            h.lamp(x, y, 6);
            h.lamp(x, y, 9);
        }
    }
    for (const int x : {5, 10}) {
        h.L(x, 1, 6, x, 2, 6);
        h.L(x, 1, 9, x, 2, 9);
    }
    for (const int x : {6, 9}) {
        h.L(x, 1, 5, x, 2, 5);
        h.L(x, 1, 10, x, 2, 10);
    }
    for (const int x : {5, 10}) {
        h.L(x, 2, 5, x, 6, 5);
        h.L(x, 2, 10, x, 6, 10);
        h.L(x, 7, 1, x, 7, 6);
        h.L(x, 7, 9, x, 7, 14);
    }
    for (const int z : {5, 10}) {
        h.L(1, 7, z, 6, 7, z);
        h.L(9, 7, z, 14, 7, z);
    }
    h.L(2, 1, 2, 2, 1, 3);
    h.L(3, 1, 2, 3, 1, 2);
    h.L(13, 1, 2, 13, 1, 3);
    h.L(12, 1, 2, 12, 1, 2);
    h.L(2, 1, 12, 2, 1, 13);
    h.L(3, 1, 13, 3, 1, 13);
    h.L(13, 1, 12, 13, 1, 13);
    h.L(12, 1, 13, 12, 1, 13);
}

void doubleX(const Hall& h, const Room& west) {
    const Room& east = *west.next[East];
    if (west.index / 25 > 0) {
        h.floor(8, 0, east.open[Down]);
        h.floor(0, 0, west.open[Down]);
    }
    if (!west.next[Up]) h.onWater(1, 4, 1, 7, 4, 6);
    if (!east.next[Up]) h.onWater(8, 4, 1, 14, 4, 6);
    for (int y = 3; y >= 1; --y) {
        const Block block = y == 2 ? h.c.gray : h.c.light;
        h.p.box(0, y, 0, 0, y, 7, block);
        h.p.box(15, y, 0, 15, y, 7, block);
        h.p.box(1, y, 0, 15, y, 0, block);
        h.p.box(1, y, 7, 14, y, 7, block);
    }
    h.L(5, 1, 0, 10, 1, 4);
    h.G(6, 2, 0, 9, 2, 3);
    h.L(5, 3, 0, 10, 3, 4);
    h.lamp(6, 2, 3);
    h.lamp(9, 2, 3);
    if (west.open[South]) h.water(3, 1, 0, 4, 2, 0);
    if (west.open[North]) h.water(3, 1, 7, 4, 2, 7);
    if (west.open[West]) h.water(0, 1, 3, 0, 2, 4);
    if (east.open[South]) h.water(11, 1, 0, 12, 2, 0);
    if (east.open[North]) h.water(11, 1, 7, 12, 2, 7);
    if (east.open[East]) h.water(15, 1, 3, 15, 2, 4);
}

void doubleXY(const Hall& h, const Room& west) {
    const Room& east = *west.next[East];
    const Room& westUp = *west.next[Up];
    const Room& eastUp = *east.next[Up];
    if (west.index / 25 > 0) {
        h.floor(8, 0, east.open[Down]);
        h.floor(0, 0, west.open[Down]);
    }
    if (!westUp.next[Up]) h.onWater(1, 8, 1, 7, 8, 6);
    if (!eastUp.next[Up]) h.onWater(8, 8, 1, 14, 8, 6);
    for (int y = 1; y <= 7; ++y) {
        const Block block = y == 2 || y == 6 ? h.c.gray : h.c.light;
        h.p.box(0, y, 0, 0, y, 7, block);
        h.p.box(15, y, 0, 15, y, 7, block);
        h.p.box(1, y, 0, 15, y, 0, block);
        h.p.box(1, y, 7, 14, y, 7, block);
    }
    h.L(2, 1, 3, 2, 7, 4);
    h.L(3, 1, 2, 4, 7, 2);
    h.L(3, 1, 5, 4, 7, 5);
    h.L(13, 1, 3, 13, 7, 4);
    h.L(11, 1, 2, 12, 7, 2);
    h.L(11, 1, 5, 12, 7, 5);
    h.L(5, 1, 3, 5, 3, 4);
    h.L(10, 1, 3, 10, 3, 4);
    h.L(5, 7, 2, 10, 7, 5);
    for (const int x : {5, 10}) {
        h.L(x, 5, 2, x, 7, 2);
        h.L(x, 5, 5, x, 7, 5);
    }
    h.l(6, 6, 2);
    h.l(9, 6, 2);
    h.l(6, 6, 5);
    h.l(9, 6, 5);
    h.L(5, 4, 3, 6, 4, 4);
    h.L(9, 4, 3, 10, 4, 4);
    h.lamp(5, 4, 2);
    h.lamp(5, 4, 5);
    h.lamp(10, 4, 2);
    h.lamp(10, 4, 5);
    for (int storey = 0; storey < 2; ++storey) {
        const Room& w = storey == 0 ? west : westUp;
        const Room& e = storey == 0 ? east : eastUp;
        const int lo = 1 + storey * 4, hi = lo + 1;
        if (w.open[South]) h.water(3, lo, 0, 4, hi, 0);
        if (w.open[North]) h.water(3, lo, 7, 4, hi, 7);
        if (w.open[West]) h.water(0, lo, 3, 0, hi, 4);
        if (e.open[South]) h.water(11, lo, 0, 12, hi, 0);
        if (e.open[North]) h.water(11, lo, 7, 12, hi, 7);
        if (e.open[East]) h.water(15, lo, 3, 15, hi, 4);
    }
}

void doubleY(const Hall& h, const Room& room) {
    if (room.index / 25 > 0) h.floor(0, 0, room.open[Down]);
    const Room& above = *room.next[Up];
    if (!above.next[Up]) h.onWater(1, 8, 1, 6, 8, 6);
    h.L(0, 4, 0, 0, 4, 7);
    h.L(7, 4, 0, 7, 4, 7);
    h.L(1, 4, 0, 6, 4, 0);
    h.L(1, 4, 7, 6, 4, 7);
    h.L(2, 4, 1, 2, 4, 2);
    h.L(1, 4, 2, 1, 4, 2);
    h.L(5, 4, 1, 5, 4, 2);
    h.L(6, 4, 2, 6, 4, 2);
    h.L(2, 4, 5, 2, 4, 6);
    h.L(1, 4, 5, 1, 4, 5);
    h.L(5, 4, 5, 5, 4, 6);
    h.L(6, 4, 5, 6, 4, 5);
    const Room* here = &room;
    for (int y = 1; y <= 5; y += 4) {
        for (int pass = 0; pass < 2; ++pass) {
            const int z = pass * 7;
            if (here->open[pass == 0 ? South : North]) {
                h.L(2, y, z, 2, y + 2, z);
                h.L(5, y, z, 5, y + 2, z);
                h.L(3, y + 2, z, 4, y + 2, z);
            } else {
                h.L(0, y, z, 7, y + 2, z);
                h.G(0, y + 1, z, 7, y + 1, z);
            }
        }
        for (int pass = 0; pass < 2; ++pass) {
            const int x = pass * 7;
            if (here->open[pass == 0 ? West : East]) {
                h.L(x, y, 2, x, y + 2, 2);
                h.L(x, y, 5, x, y + 2, 5);
                h.L(x, y + 2, 3, x, y + 2, 4);
            } else {
                h.L(x, y, 0, x, y + 2, 7);
                h.G(x, y + 1, 0, x, y + 1, 7);
            }
        }
        here = &above;
    }
}

void doubleYZ(const Hall& h, const Room& south) {
    const Room& north = *south.next[North];
    const Room& northUp = *north.next[Up];
    const Room& southUp = *south.next[Up];
    if (south.index / 25 > 0) {
        h.floor(0, 8, north.open[Down]);
        h.floor(0, 0, south.open[Down]);
    }
    if (!southUp.next[Up]) h.onWater(1, 8, 1, 6, 8, 7);
    if (!northUp.next[Up]) h.onWater(1, 8, 8, 6, 8, 14);
    for (int y = 1; y <= 7; ++y) {
        const Block block = y == 2 || y == 6 ? h.c.gray : h.c.light;
        h.p.box(0, y, 0, 0, y, 15, block);
        h.p.box(7, y, 0, 7, y, 15, block);
        h.p.box(1, y, 0, 6, y, 0, block);
        h.p.box(1, y, 15, 6, y, 15, block);
    }
    for (int y = 1; y <= 7; ++y) h.p.box(3, y, 7, 4, y, 8, y == 2 || y == 6 ? h.c.lantern : h.c.dark);
    if (south.open[South]) h.water(3, 1, 0, 4, 2, 0);
    if (south.open[East]) h.water(7, 1, 3, 7, 2, 4);
    if (south.open[West]) h.water(0, 1, 3, 0, 2, 4);
    if (north.open[North]) h.water(3, 1, 15, 4, 2, 15);
    if (north.open[West]) h.water(0, 1, 11, 0, 2, 12);
    if (north.open[East]) h.water(7, 1, 11, 7, 2, 12);
    if (southUp.open[South]) h.water(3, 5, 0, 4, 6, 0);
    if (southUp.open[East]) {
        h.water(7, 5, 3, 7, 6, 4);
        h.L(5, 4, 2, 6, 4, 5);
        h.L(6, 1, 2, 6, 3, 2);
        h.L(6, 1, 5, 6, 3, 5);
    }
    if (southUp.open[West]) {
        h.water(0, 5, 3, 0, 6, 4);
        h.L(1, 4, 2, 2, 4, 5);
        h.L(1, 1, 2, 1, 3, 2);
        h.L(1, 1, 5, 1, 3, 5);
    }
    if (northUp.open[North]) h.water(3, 5, 15, 4, 6, 15);
    if (northUp.open[West]) {
        h.water(0, 5, 11, 0, 6, 12);
        h.L(1, 4, 10, 2, 4, 13);
        h.L(1, 1, 10, 1, 3, 10);
        h.L(1, 1, 13, 1, 3, 13);
    }
    if (northUp.open[East]) {
        h.water(7, 5, 11, 7, 6, 12);
        h.L(5, 4, 10, 6, 4, 13);
        h.L(6, 1, 10, 6, 3, 10);
        h.L(6, 1, 13, 6, 3, 13);
    }
}

void doubleZ(const Hall& h, const Room& south) {
    const Room& north = *south.next[North];
    if (south.index / 25 > 0) {
        h.floor(0, 8, north.open[Down]);
        h.floor(0, 0, south.open[Down]);
    }
    if (!south.next[Up]) h.onWater(1, 4, 1, 6, 4, 7);
    if (!north.next[Up]) h.onWater(1, 4, 8, 6, 4, 14);
    for (int y = 3; y >= 1; --y) {
        const Block block = y == 2 ? h.c.gray : h.c.light;
        h.p.box(0, y, 0, 0, y, 15, block);
        h.p.box(7, y, 0, 7, y, 15, block);
        h.p.box(1, y, 0, 7, y, 0, block);
        h.p.box(1, y, 15, 6, y, 15, block);
    }
    for (const int x : {1, 6}) {
        h.L(x, 1, 1, x, 1, 2);
        h.L(x, 3, 1, x, 3, 2);
        h.L(x, 1, 13, x, 1, 14);
        h.L(x, 3, 13, x, 3, 14);
    }
    for (const int x : {2, 5}) {
        h.L(x, 1, 6, x, 3, 6);
        h.L(x, 1, 9, x, 3, 9);
    }
    h.L(3, 2, 6, 4, 2, 6);
    h.L(3, 2, 9, 4, 2, 9);
    h.L(2, 2, 7, 2, 2, 8);
    h.L(5, 2, 7, 5, 2, 8);
    for (const int x : {2, 5}) {
        for (const int z : {5, 10}) {
            h.lamp(x, 2, z);
            h.l(x, 3, z);
        }
    }
    if (south.open[South]) h.water(3, 1, 0, 4, 2, 0);
    if (south.open[East]) h.water(7, 1, 3, 7, 2, 4);
    if (south.open[West]) h.water(0, 1, 3, 0, 2, 4);
    if (north.open[North]) h.water(3, 1, 15, 4, 2, 15);
    if (north.open[West]) h.water(0, 1, 11, 0, 2, 12);
    if (north.open[East]) h.water(7, 1, 11, 7, 2, 12);
}

// The walls the third design of the simple room and the top room share: light, dark, light, with dark doorways.
void bandedWalls(const Hall& h) {
    for (int y = 1; y <= 3; ++y) {
        const Block block = y == 2 ? h.c.dark : h.c.light;
        h.p.box(0, y, 0, 0, y, 7, block);
        h.p.box(7, y, 0, 7, y, 7, block);
        h.p.box(1, y, 0, 6, y, 0, block);
        h.p.box(1, y, 7, 6, y, 7, block);
    }
    h.D(0, 1, 3, 0, 2, 4);
    h.D(7, 1, 3, 7, 2, 4);
    h.D(3, 1, 0, 4, 2, 0);
    h.D(3, 1, 7, 4, 2, 7);
}

void simpleRoom(const Hall& h, const Room& room, int design, worldgen::JavaRandom& random) {
    if (room.index / 25 > 0) h.floor(0, 0, room.open[Down]);
    if (!room.next[Up]) h.onWater(1, 4, 1, 6, 4, 6);
    const bool pillar = design != 0 && random.nextBoolean() && !room.open[Down] && !room.open[Up] && room.openings() > 1;
    if (design == 0) {
        for (const int x : {0, 5}) {
            for (const int z : {0, 5}) {
                const int outerX = x == 0 ? 0 : 7, outerZ = z == 0 ? 0 : 7;
                h.L(x, 1, z, x + 2, 1, z + 2);
                h.L(x, 3, z, x + 2, 3, z + 2);
                h.G(outerX, 2, z, outerX, 2, z + 2);
                h.G(x == 0 ? 1 : 5, 2, outerZ, x == 0 ? 2 : 6, 2, outerZ);
                h.lamp(x == 0 ? 1 : 6, 2, z == 0 ? 1 : 6);
            }
        }
        if (room.open[South]) {
            h.L(3, 3, 0, 4, 3, 0);
        } else {
            h.L(3, 3, 0, 4, 3, 1);
            h.G(3, 2, 0, 4, 2, 0);
            h.L(3, 1, 0, 4, 1, 1);
        }
        if (room.open[North]) {
            h.L(3, 3, 7, 4, 3, 7);
        } else {
            h.L(3, 3, 6, 4, 3, 7);
            h.G(3, 2, 7, 4, 2, 7);
            h.L(3, 1, 6, 4, 1, 7);
        }
        if (room.open[West]) {
            h.L(0, 3, 3, 0, 3, 4);
        } else {
            h.L(0, 3, 3, 1, 3, 4);
            h.G(0, 2, 3, 0, 2, 4);
            h.L(0, 1, 3, 1, 1, 4);
        }
        if (room.open[East]) {
            h.L(7, 3, 3, 7, 3, 4);
        } else {
            h.L(6, 3, 3, 7, 3, 4);
            h.G(7, 2, 3, 7, 2, 4);
            h.L(6, 1, 3, 7, 1, 4);
        }
    } else if (design == 1) {
        for (const int x : {2, 5}) {
            for (const int z : {2, 5}) {
                h.L(x, 1, z, x, 3, z);
                h.lamp(x, 2, z);
            }
        }
        for (const int z : {0, 7}) {
            const int in = z == 0 ? 1 : 6;
            h.L(0, 1, z, 1, 3, z);
            h.L(0, 1, in, 0, 3, in);
            h.L(6, 1, z, 7, 3, z);
            h.L(7, 1, in, 7, 3, in);
            h.g(1, 2, z);
            h.g(0, 2, in);
            h.g(6, 2, z);
            h.g(7, 2, in);
        }
        for (int y = 3; y >= 1; --y) {
            const Block block = y == 2 ? h.c.gray : h.c.light;
            if (!room.open[South]) h.p.box(1, y, 0, 6, y, 0, block);
            if (!room.open[North]) h.p.box(1, y, 7, 6, y, 7, block);
            if (!room.open[West]) h.p.box(0, y, 1, 0, y, 6, block);
            if (!room.open[East]) h.p.box(7, y, 1, 7, y, 6, block);
        }
    } else {
        bandedWalls(h);
        if (room.open[South]) h.water(3, 1, 0, 4, 2, 0);
        if (room.open[North]) h.water(3, 1, 7, 4, 2, 7);
        if (room.open[West]) h.water(0, 1, 3, 0, 2, 4);
        if (room.open[East]) h.water(7, 1, 3, 7, 2, 4);
    }
    if (pillar) {
        h.L(3, 1, 3, 4, 1, 4);
        h.G(3, 2, 3, 4, 2, 4);
        h.L(3, 3, 3, 4, 3, 4);
    }
}

void simpleTop(const Hall& h, const Room& room, worldgen::JavaRandom& random) {
    if (room.index / 25 > 0) h.floor(0, 0, room.open[Down]);
    if (!room.next[Up]) h.onWater(1, 4, 1, 6, 4, 6);
    for (int x = 1; x <= 6; ++x) {
        for (int z = 1; z <= 6; ++z) {
            if (random.nextInt(3) == 0) continue;
            const int from = 2 + (random.nextInt(4) == 0 ? 0 : 1);
            h.p.box(x, from, z, x, 3, z, h.c.sponge);
        }
    }
    bandedWalls(h);
    if (room.open[South]) h.water(3, 1, 0, 4, 2, 0);
}

void elder(const Hall& h, int x, int y, int z) {  // OceanMonumentPiece.spawnElder
    h.p.at.mobAt("elder_guardian", h.p.worldX(x, z), h.p.worldY(y), h.p.worldZ(x, z));
}
void wingRoom(const Hall& h, int design) {
    if (design == 0) {
        elder(h, 11, 2, 16);
        for (int i = 0; i < 4; ++i) h.L(10 - i, 3 - i, 20 - i, 12 + i, 3 - i, 20);
        h.L(7, 0, 6, 15, 0, 16);
        h.L(6, 0, 6, 6, 3, 20);
        h.L(16, 0, 6, 16, 3, 20);
        h.L(7, 1, 7, 7, 1, 20);
        h.L(15, 1, 7, 15, 1, 20);
        h.L(7, 1, 6, 9, 3, 6);
        h.L(13, 1, 6, 15, 3, 6);
        h.L(8, 1, 7, 9, 1, 7);
        h.L(13, 1, 7, 14, 1, 7);
        h.L(9, 0, 5, 13, 0, 5);
        h.D(10, 0, 7, 12, 0, 7);
        h.D(8, 0, 10, 8, 0, 12);
        h.D(14, 0, 10, 14, 0, 12);
        for (int z = 18; z >= 7; z -= 3) {
            h.lamp(6, 3, z);
            h.lamp(16, 3, z);
        }
        for (const int x : {10, 12}) {
            h.lamp(x, 0, 10);
            h.lamp(x, 0, 12);
        }
        h.lamp(8, 3, 6);
        h.lamp(14, 3, 6);
        for (const int x : {4, 18}) {
            for (const int z : {4, 18}) {
                h.l(x, 2, z);
                h.lamp(x, 1, z);
                h.l(x, 0, z);
            }
        }
        h.l(9, 7, 20);
        h.l(13, 7, 20);
        h.L(6, 0, 21, 7, 4, 21);
        h.L(15, 0, 21, 16, 4, 21);
    } else {
        elder(h, 11, 5, 13);
        h.L(9, 3, 18, 13, 3, 20);
        h.L(9, 0, 18, 9, 2, 18);
        h.L(13, 0, 18, 13, 2, 18);
        for (const int x : {9, 13}) {
            h.l(x, 6, 20);
            h.lamp(x, 5, 20);
            h.l(x, 4, 20);
        }
        h.L(7, 3, 7, 15, 3, 14);
        for (const int x : {10, 12}) {
            h.L(x, 0, 10, x, 6, 10);
            h.L(x, 0, 12, x, 6, 12);
            h.lamp(x, 0, 10);
            h.lamp(x, 0, 12);
            h.lamp(x, 4, 10);
            h.lamp(x, 4, 12);
        }
        for (const int x : {8, 14}) {
            h.L(x, 0, 7, x, 2, 7);
            h.L(x, 0, 14, x, 2, 14);
        }
        h.D(8, 3, 8, 8, 3, 13);
        h.D(14, 3, 8, 14, 3, 13);
    }
}

void penthouse(const Hall& h) {
    elder(h, 6, 1, 6);
    h.L(2, -1, 2, 11, -1, 11);
    h.G(0, -1, 0, 1, -1, 11);
    h.G(12, -1, 0, 13, -1, 11);
    h.G(2, -1, 0, 11, -1, 1);
    h.G(2, -1, 12, 11, -1, 13);
    h.L(0, 0, 0, 0, 0, 13);
    h.L(13, 0, 0, 13, 0, 13);
    h.L(1, 0, 0, 12, 0, 0);
    h.L(1, 0, 13, 12, 0, 13);
    for (int i = 2; i <= 11; i += 3) {
        h.lamp(0, 0, i);
        h.lamp(13, 0, i);
        h.lamp(i, 0, 0);
    }
    h.L(2, 0, 3, 4, 0, 9);
    h.L(9, 0, 3, 11, 0, 9);
    h.L(4, 0, 9, 9, 0, 11);
    h.l(5, 0, 8);
    h.l(8, 0, 8);
    h.l(10, 0, 10);
    h.l(3, 0, 10);
    h.D(3, 0, 3, 3, 0, 7);
    h.D(10, 0, 3, 10, 0, 7);
    h.D(6, 0, 10, 7, 0, 10);
    for (const int x : {3, 10}) {
        for (int z = 2; z <= 8; z += 3) h.L(x, 0, z, x, 2, z);
    }
    h.L(5, 0, 10, 5, 2, 10);
    h.L(8, 0, 10, 8, 2, 10);
    h.D(6, -1, 7, 7, -1, 8);
    h.water(6, -1, 3, 7, -1, 4);
}

// ---- the shell ----

void wing(const Hall& h, bool flipped, int x) {
    h.G(x, 0, 0, x + 24, 0, 20);
    h.water(x, 1, 0, x + 24, 10, 20);
    for (int i = 0; i < 4; ++i) {
        h.L(x + i, i + 1, i, x + i, i + 1, 20);
        h.L(x + i + 7, i + 5, i + 7, x + i + 7, i + 5, 20);
        h.L(x + 17 - i, i + 5, i + 7, x + 17 - i, i + 5, 20);
        h.L(x + 24 - i, i + 1, i, x + 24 - i, i + 1, 20);
        h.L(x + i + 1, i + 1, i, x + 23 - i, i + 1, i);
        h.L(x + i + 8, i + 5, i + 7, x + 16 - i, i + 5, i + 7);
    }
    h.G(x + 4, 4, 4, x + 6, 4, 20);
    h.G(x + 7, 4, 4, x + 17, 4, 6);
    h.G(x + 18, 4, 4, x + 20, 4, 20);
    h.G(x + 11, 8, 11, x + 13, 8, 20);
    h.l(x + 12, 9, 12);
    h.l(x + 12, 9, 15);
    h.l(x + 12, 9, 18);
    const int left = x + (flipped ? 19 : 5), right = x + (flipped ? 5 : 19);
    for (int z = 20; z >= 5; z -= 3) h.l(left, 5, z);
    for (int z = 19; z >= 7; z -= 3) h.l(right, 5, z);
    for (int i = 0; i < 4; ++i) h.l(flipped ? x + 24 - (17 - i * 3) : x + 17 - i * 3, 5, 5);
    h.l(right, 5, 5);
    h.G(x + 11, 1, 12, x + 13, 7, 12);
    h.G(x + 12, 1, 11, x + 12, 7, 13);
}

void shell(const Hall& h) {
    wing(h, false, 0);
    wing(h, true, 33);
    // generateEntranceArchs
    h.water(25, 0, 0, 32, 8, 20);
    for (int i = 0; i < 4; ++i) {
        const int z = 5 + i * 4;
        h.L(24, 2, z, 24, 4, z);
        h.L(22, 4, z, 23, 4, z);
        h.l(25, 5, z);
        h.l(26, 6, z);
        h.lamp(26, 5, z);
        h.L(33, 2, z, 33, 4, z);
        h.L(34, 4, z, 35, 4, z);
        h.l(32, 5, z);
        h.l(31, 6, z);
        h.lamp(31, 5, z);
        h.G(27, 6, z, 30, 6, z);
    }
    // generateEntranceWall: the gray courses, as (x0, x1, y)
    h.G(15, 0, 21, 42, 0, 21);
    h.water(26, 1, 21, 31, 3, 21);
    static constexpr int kCourses[][3] = {{21, 36, 12}, {17, 40, 11}, {16, 41, 10}, {16, 41, 6}, {17, 40, 5}, {21, 36, 4},
                                          {22, 26, 3},  {31, 35, 3},  {23, 25, 2},  {32, 34, 2}};
    for (const auto& c : kCourses) h.G(c[0], c[2], 21, c[1], c[2], 21);
    h.G(15, 7, 21, 42, 9, 21);
    h.L(28, 4, 20, 29, 4, 21);
    static constexpr int kSteps[][2] = {{27, 3}, {30, 3}, {26, 2}, {31, 2}, {25, 1}, {32, 1}};
    for (const auto& s : kSteps) h.l(s[0], s[1], 21);
    for (int i = 0; i < 7; ++i) {
        h.d(28 - i, 6 + i, 21);
        h.d(29 + i, 6 + i, 21);
    }
    for (int i = 0; i < 4; ++i) {
        h.d(28 - i, 9 + i, 21);
        h.d(29 + i, 9 + i, 21);
    }
    h.d(28, 12, 21);
    h.d(29, 12, 21);
    for (int i = 0; i < 3; ++i) {
        h.d(22 - i * 2, 8, 21);
        h.d(22 - i * 2, 9, 21);
        h.d(35 + i * 2, 8, 21);
        h.d(35 + i * 2, 9, 21);
    }
    h.water(15, 13, 21, 42, 15, 21);
    static constexpr int kGaps[][3] = {{15, 15, 6}, {16, 16, 5}, {17, 20, 4}, {21, 21, 3}, {22, 22, 2}, {23, 24, 1},
                                       {42, 42, 6}, {41, 41, 5}, {37, 40, 4}, {36, 36, 3}, {33, 34, 1}, {35, 35, 2}};
    for (const auto& g : kGaps) h.water(g[0], 1, 21, g[1], g[2], 21);
    // generateRoofPiece
    h.G(21, 0, 22, 36, 0, 36);
    h.water(21, 1, 22, 36, 23, 36);
    for (int i = 0; i < 4; ++i) {
        h.L(21 + i, 13 + i, 21 + i, 36 - i, 13 + i, 21 + i);
        h.L(21 + i, 13 + i, 36 - i, 36 - i, 13 + i, 36 - i);
        h.L(21 + i, 13 + i, 22 + i, 21 + i, 13 + i, 35 - i);
        h.L(36 - i, 13 + i, 22 + i, 36 - i, 13 + i, 35 - i);
    }
    h.G(25, 16, 25, 32, 16, 32);
    for (const int x : {25, 32}) {
        h.L(x, 17, 25, x, 19, 25);
        h.L(x, 17, 32, x, 19, 32);
    }
    static constexpr int kCaps[][4] = {{26, 26, 27, 27}, {26, 31, 27, 30}, {31, 31, 30, 30}, {31, 26, 30, 27}};
    for (const auto& c : kCaps) {
        h.l(c[0], 20, c[1]);
        h.l(c[2], 21, c[3]);
        h.lamp(c[2], 20, c[3]);
    }
    h.G(28, 21, 27, 29, 21, 27);
    h.G(27, 21, 28, 27, 21, 29);
    h.G(28, 21, 30, 29, 21, 30);
    h.G(30, 21, 28, 30, 21, 29);
    // generateLowerWall
    h.G(0, 0, 21, 6, 0, 57);
    h.water(0, 1, 21, 6, 7, 57);
    h.G(4, 4, 21, 6, 4, 53);
    for (int i = 0; i < 4; ++i) h.L(i, i + 1, 21, i, i + 1, 57 - i);
    for (int z = 23; z < 53; z += 3) h.l(5, 5, z);
    h.l(5, 5, 52);
    h.G(4, 1, 52, 6, 3, 52);
    h.G(5, 1, 51, 5, 3, 53);
    h.G(51, 0, 21, 57, 0, 57);
    h.water(51, 1, 21, 57, 7, 57);
    h.G(51, 4, 21, 53, 4, 53);
    for (int i = 0; i < 4; ++i) h.L(57 - i, i + 1, 21, 57 - i, i + 1, 57 - i);
    for (int z = 23; z < 53; z += 3) h.l(52, 5, z);
    h.l(52, 5, 52);
    h.G(51, 1, 52, 53, 3, 52);
    h.G(52, 1, 51, 52, 3, 53);
    h.G(7, 0, 51, 50, 0, 57);
    h.water(7, 1, 51, 50, 10, 57);
    for (int i = 0; i < 4; ++i) h.L(i + 1, i + 1, 57 - i, 56 - i, i + 1, 57 - i);
    // generateMiddleWall
    h.G(7, 0, 21, 13, 0, 50);
    h.water(7, 1, 21, 13, 10, 50);
    h.G(11, 8, 21, 13, 8, 53);
    for (int i = 0; i < 4; ++i) h.L(i + 7, i + 5, 21, i + 7, i + 5, 54);
    for (int z = 21; z <= 45; z += 3) h.l(12, 9, z);
    h.G(44, 0, 21, 50, 0, 50);
    h.water(44, 1, 21, 50, 10, 50);
    h.G(44, 8, 21, 46, 8, 53);
    for (int i = 0; i < 4; ++i) h.L(50 - i, i + 5, 21, 50 - i, i + 5, 54);
    for (int z = 21; z <= 45; z += 3) h.l(45, 9, z);
    h.G(14, 0, 44, 43, 0, 50);
    h.water(14, 1, 44, 43, 10, 50);
    for (int x = 12; x <= 45; x += 3) {
        h.l(x, 9, 45);
        h.l(x, 9, 52);
        if (x != 12 && x != 18 && x != 24 && x != 33 && x != 39 && x != 45) continue;
        h.l(x, 9, 47);
        h.l(x, 9, 50);
        h.l(x, 10, 45);
        h.l(x, 10, 46);
        h.l(x, 10, 51);
        h.l(x, 10, 52);
        h.l(x, 11, 47);
        h.l(x, 11, 50);
        h.l(x, 12, 48);
        h.l(x, 12, 49);
    }
    for (int i = 0; i < 3; ++i) h.G(8 + i, 5 + i, 54, 49 - i, 5 + i, 54);
    h.L(11, 8, 54, 46, 8, 54);
    h.G(14, 8, 44, 43, 8, 53);
    // generateUpperWall
    h.G(14, 0, 21, 20, 0, 43);
    h.water(14, 1, 22, 20, 14, 43);
    h.G(18, 12, 22, 20, 12, 39);
    h.L(18, 12, 21, 20, 12, 21);
    for (int i = 0; i < 4; ++i) h.L(i + 14, i + 9, 21, i + 14, i + 9, 43 - i);
    for (int z = 23; z <= 39; z += 3) h.l(19, 13, z);
    h.G(37, 0, 21, 43, 0, 43);
    h.water(37, 1, 22, 43, 14, 43);
    h.G(37, 12, 22, 39, 12, 39);
    h.L(37, 12, 21, 39, 12, 21);
    for (int i = 0; i < 4; ++i) h.L(43 - i, i + 9, 21, 43 - i, i + 9, 43 - i);
    for (int z = 23; z <= 39; z += 3) h.l(38, 13, z);
    h.G(21, 0, 37, 36, 0, 43);
    h.water(21, 1, 37, 36, 14, 43);
    h.G(21, 12, 37, 36, 12, 39);
    for (int i = 0; i < 4; ++i) h.L(15 + i, i + 9, 43 - i, 42 - i, i + 9, 43 - i);
    for (int x = 21; x <= 36; x += 3) h.l(x, 13, 38);
    // the feet of the pillars
    for (int px = 0; px < 7; ++px) {
        for (int pz = 0; pz < 7;) {
            if (pz == 0 && px == 3) pz = 6;
            const int bx = px * 9, bz = pz * 9;
            for (int w = 0; w < 4; ++w) {
                for (int d = 0; d < 4; ++d) {
                    h.l(bx + w, 0, bz + d);
                    h.p.columnDown(h.c.light, bx + w, -1, bz + d);
                }
            }
            pz += px != 0 && px != 6 ? 6 : 1;
        }
    }
    for (int i = 0; i < 5; ++i) {
        h.water(-1 - i, i * 2, -1 - i, -1 - i, 23, 58 + i);
        h.water(58 + i, i * 2, -1 - i, 58 + i, 23, 58 + i);
        h.water(-i, i * 2, -1 - i, 57 + i, 23, -1 - i);
        h.water(-i, i * 2, 58 + i, 57 + i, 23, 58 + i);
    }
}

}  // namespace

void Structures::monument(Placer& at) const {
    const int chunkX = at.ox >> 4, chunkZ = at.oz >> 4;
    // OceanMonumentStructure.findGenerationPoint: nothing but ocean and river within twenty-nine blocks.
    if (!at.anyBiome) {
        const int centreX = chunkX * 16 + 9, centreZ = chunkZ * 16 + 9;
        for (int dx = -29; dx <= 29 + 3; dx += 4) {
            for (int dz = -29; dz <= 29 + 3; dz += 4) {
                const auto id = generator_.biomeAt(centreX + std::min(dx, 29), generator_.seaLevel(), centreZ + std::min(dz, 29));
                const std::string name(generator_.biomes().name(id));
                if (name.find("ocean") == std::string::npos && name.find("river") == std::string::npos) return;
            }
        }
    }
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, chunkX, chunkZ);
    const auto facing = static_cast<Facing>(random.nextInt(4));
    const Graph graph = planRooms(random);

    const GamePiece building0{at, registry_};
    const Palette palette{building0.named("prismarine"), building0.named("prismarine_bricks"), building0.named("dark_prismarine"),
                          building0.named("sea_lantern"), building0.named("gold_block"),      building0.named("water"),
                          building0.named("wet_sponge")};
    Piece building{at, registry_};
    building.stand(chunkX * 16 - 29, 39, chunkZ * 16 - 29, facing, 58, 23, 58);
    shell(Hall{building, palette});

    const int baseX = building.worldX(9, 22), baseY = building.worldY(0), baseZ = building.worldZ(9, 22);
    for (const Child& child : graph.children) {
        const int index = child.room->index, roomX = index % 5, roomZ = index / 5 % 5, roomY = index / 25;
        int width = 1, height = 1, depth = 1;
        if (child.kind == RoomKind::Core) width = height = depth = 2;
        if (child.kind == RoomKind::DoubleX || child.kind == RoomKind::DoubleXY) width = 2;
        if (child.kind == RoomKind::DoubleY || child.kind == RoomKind::DoubleXY || child.kind == RoomKind::DoubleYZ) height = 2;
        if (child.kind == RoomKind::DoubleZ || child.kind == RoomKind::DoubleYZ) depth = 2;
        int x = roomX * 8, z = -(roomZ + depth) * 8 + 1;
        if (facing == Facing::South) z = roomZ * 8;
        if (facing == Facing::West) {
            x = -(roomZ + depth) * 8 + 1;
            z = roomX * 8;
        }
        if (facing == Facing::East) {
            x = roomZ * 8;
            z = roomX * 8;
        }
        Piece piece{at, registry_};
        piece.stand(baseX + x, baseY + roomY * 4, baseZ + z, facing, width * 8, height * 4, depth * 8);
        // (a room with nothing in this chunk draws nothing)
        if (piece.maxX < at.chunkX * 16 || piece.minX > at.chunkX * 16 + 15 || piece.maxZ < at.chunkZ * 16 || piece.minZ > at.chunkZ * 16 + 15) continue;
        const Hall hall{piece, palette};
        // (the game draws these from the chunk's decoration random; here from the room's own place)
        worldgen::JavaRandom own(worldgen::positionSeed(piece.minX, piece.minY, piece.minZ) ^ seed_);
        const Room& room = *child.room;
        switch (child.kind) {
            case RoomKind::Entry: entryRoom(hall, room); break;
            case RoomKind::Core: coreRoom(hall); break;
            case RoomKind::DoubleX: doubleX(hall, room); break;
            case RoomKind::DoubleXY: doubleXY(hall, room); break;
            case RoomKind::DoubleY: doubleY(hall, room); break;
            case RoomKind::DoubleYZ: doubleYZ(hall, room); break;
            case RoomKind::DoubleZ: doubleZ(hall, room); break;
            case RoomKind::Simple: simpleRoom(hall, room, child.design, own); break;
            case RoomKind::SimpleTop: simpleTop(hall, room, own); break;
        }
    }
    // The two wings and the room under the roof: boxes taken from corners of the building.
    const auto fromCorners = [&](int x0, int y0, int z0, int x1, int y1, int z1) {
        Piece piece{at, registry_};
        const int ax = building.worldX(x0, z0), az = building.worldZ(x0, z0), bx = building.worldX(x1, z1), bz = building.worldZ(x1, z1);
        piece.facing = facing;
        piece.minX = std::min(ax, bx);
        piece.maxX = std::max(ax, bx);
        piece.minY = building.worldY(y0);
        piece.maxY = building.worldY(y1);
        piece.minZ = std::min(az, bz);
        piece.maxZ = std::max(az, bz);
        return piece;
    };
    Piece left = fromCorners(1, 1, 1, 23, 8, 21), right = fromCorners(34, 1, 1, 56, 8, 21), top = fromCorners(22, 13, 22, 35, 17, 35);
    wingRoom(Hall{left, palette}, graph.wingRandom & 1);
    wingRoom(Hall{right, palette}, (graph.wingRandom + 1) & 1);
    penthouse(Hall{top, palette});
}

}  // namespace falcon
