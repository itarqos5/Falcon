#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"
#include "falcon/worldgen/structure_template.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

// The two structures of the other dimensions: the nether fortress and the end city (and its ship).
//
// What is a port and what is not:
//  - The END CITY is a port: the game's templates (data/minecraft/structure/end_city/*.nbt, read by worldgen/structure_template.hpp)
//    put together as EndCityStructure and EndCityPieces do it. Not made: the loot of its chests, its shulkers and the elytra in its frame.
//  - The NETHER FORTRESS is an approximation, not a port: it has no templates either (NetherFortressPieces is code), so the two
//    crossing bridges, the rooms at their ends, the fences and the blaze spawners below are the game's kind of building in the game's
//    materials, laid out by this client. It is labelled as an approximation in docs/GAMEPLAY.md.

namespace falcon {
namespace {

std::uint64_t mix64(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

Block named(const BlockRegistry& registry, const char* name) { return registry.parse(name).value_or(Block::Air); }

// The game's templates, read once. A city covers some thirty chunks and every one of them lays the same few pieces out again, so the
// files are kept here instead of being read and parsed thirty times. The entries are shared pointers: a caller stamping a piece keeps
// it alive even if another chunk's read has just pushed it out of the cache.
std::shared_ptr<const worldgen::StructureTemplate> cachedTemplate(const std::string& dataRoot, const std::string& name) {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::shared_ptr<const worldgen::StructureTemplate>> cache;
    static std::deque<std::string> order;
    const std::string key = dataRoot + '|' + name;
    std::lock_guard<std::mutex> lock(mutex);
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    std::shared_ptr<const worldgen::StructureTemplate> templ;
    if (const std::optional<worldgen::StructureTemplate> read = worldgen::StructureTemplate::readFile(dataRoot, "structure/" + name + ".nbt")) {
        templ = std::make_shared<const worldgen::StructureTemplate>(*read);
    } else {
        templ = std::make_shared<const worldgen::StructureTemplate>();  // (a data set without the file: remembered as empty)
    }
    cache.emplace(key, templ);
    order.push_back(key);
    while (order.size() > 24) {
        cache.erase(order.front());
        order.pop_front();
    }
    return templ;
}

}  // namespace

bool Structures::placeTemplate(Placer& at, const char* name, int dx, int dy, int dz, int rotation, std::array<int, 3>& size, bool air) const {
    const std::shared_ptr<const worldgen::StructureTemplate> templ = cachedTemplate(root_.string(), name);
    size = templ->size;
    if (templ->empty()) return false;
    const int quarter = rotation & 3;
    const std::array<int, 3> turned = worldgen::rotatedTemplateSize(templ->size, quarter);
    // A chunk of a city only pays for the pieces that reach into it.
    if (!at.touches(dx, dz, dx + turned[0] - 1, dz + turned[2] - 1)) return true;
    for (const worldgen::StructureTemplate::Block& block : templ->blocks) {
        int lx = block.x, lz = block.z;
        const int ly = block.y;
        worldgen::rotateTemplatePosition(lx, lz, templ->size, quarter);
        const std::string& stateText = templ->palette[block.palette];
        // A data marker is not a block of the template (BlockIgnoreProcessor): the chest it speaks of is the block under it, already there.
        if (stateText.rfind("minecraft:structure_block", 0) == 0) continue;
        const Block state = worldgen::rotateBlockState(registry_, registry_.parse(stateText).value_or(Block::Air), quarter);
        // The templates list their air as well (a city's rooms are cut out with it), so air is written as a hole.
        if (!registry_.isAir(state)) at.put(dx + lx, dy + ly, dz + lz, state);
        else if (air) at.clear(dx + lx, dy + ly, dz + lz);
    }
    return true;
}

// ---- the end city -----------------------------------------------------------------------------------------------------------------
// EndCityStructure and EndCityPieces, ported from 26.3: the same draws from the start chunk's random, the same pieces at the same places.
namespace {

struct CityPiece {
    const char* name = "";
    std::array<int, 3> at{};  // the template position: its own (0, 0, 0) in the world
    int rotation = 0;         // Rotation: none, clockwise 90, 180, counterclockwise 90
    bool overwrite = true;    // false: the template's air is left as the world has it (BlockIgnoreProcessor.STRUCTURE_AND_AIR)
    int depth = 0;            // StructurePiece.genDepth: which section made it
    std::array<int, 3> low{}, high{};
};

struct CityOffset {
    int rotation, x, y, z;
};

class CityBuilder {
public:
    enum class Section { HouseTower, Tower, Bridge, FatTower };

    CityBuilder(const std::string& root, worldgen::JavaRandom& random) : root_(root), random_(random) {}

    // EndCityPieces.startHouseTower
    void start(const std::array<int, 3>& at, int rotation, std::vector<CityPiece>& pieces) {
        ship_ = false;
        CityPiece piece = make("base_floor", at, rotation, true);
        pieces.push_back(piece);
        piece = add(pieces, piece, -1, 0, -1, "second_floor_1", rotation, false);
        piece = add(pieces, piece, -1, 4, -1, "third_floor_1", rotation, false);
        piece = add(pieces, piece, -1, 8, -1, "third_roof", rotation, true);
        (void)children(Section::Tower, 1, piece, {0, 0, 0}, pieces);
    }

private:
    static std::array<int, 3> turn(const std::array<int, 3>& p, int rotation) {
        switch (rotation & 3) {
            case 1: return {-p[2], p[1], p[0]};
            case 2: return {-p[0], p[1], -p[2]};
            case 3: return {p[2], p[1], -p[0]};
            default: return p;
        }
    }

    CityPiece make(const char* name, const std::array<int, 3>& at, int rotation, bool overwrite) const {
        CityPiece piece{name, at, rotation & 3, overwrite, 0, at, at};
        const std::shared_ptr<const worldgen::StructureTemplate> templ = cachedTemplate(root_, std::string("end_city/") + name);
        const std::array<int, 3> corner = turn({templ->size[0] - 1, templ->size[1] - 1, templ->size[2] - 1}, piece.rotation);
        for (std::size_t i = 0; i < 3; ++i) {
            piece.low[i] = std::min(at[i], at[i] + corner[i]);
            piece.high[i] = std::max(at[i], at[i] + corner[i]);
        }
        return piece;
    }

    // EndCityPieces.addPiece: the offset is turned as the parent is.
    CityPiece add(std::vector<CityPiece>& pieces, const CityPiece& parent, int x, int y, int z, const char* name, int rotation, bool overwrite) const {
        const std::array<int, 3> offset = turn({x, y, z}, parent.rotation);
        CityPiece piece = make(name, {parent.at[0] + offset[0], parent.at[1] + offset[1], parent.at[2] + offset[2]}, rotation, overwrite);
        pieces.push_back(piece);
        return piece;
    }

    // EndCityPieces.recursiveChildren: a section is kept only if none of its pieces runs into one that is not of its parent's section.
    bool children(Section section, int depth, const CityPiece& parent, const std::array<int, 3>& offset, std::vector<CityPiece>& pieces) {
        if (depth > 8) return false;
        std::vector<CityPiece> made;
        if (!generate(section, depth, parent, offset, made)) return false;
        const int mark = random_.nextInt();
        for (CityPiece& piece : made) {
            piece.depth = mark;
            for (const CityPiece& other : pieces) {
                bool apart = false;
                for (std::size_t i = 0; i < 3; ++i) apart = apart || other.high[i] < piece.low[i] || other.low[i] > piece.high[i];
                if (apart) continue;
                if (other.depth != parent.depth) return false;
                break;  // (only the first piece it meets is asked: StructurePiece.findCollisionPiece)
            }
        }
        pieces.insert(pieces.end(), made.begin(), made.end());
        return true;
    }

    bool generate(Section section, int depth, const CityPiece& parent, const std::array<int, 3>& offset, std::vector<CityPiece>& list) {
        const int rotation = parent.rotation;
        static constexpr CityOffset kTowerBridges[4] = {{0, 1, -1, 0}, {1, 6, -1, 1}, {3, 0, -1, 5}, {2, 5, -1, 6}};
        static constexpr CityOffset kFatBridges[4] = {{0, 4, -1, 0}, {1, 12, -1, 4}, {3, 0, -1, 8}, {2, 8, -1, 12}};
        switch (section) {
            case Section::HouseTower: {
                if (depth > 8) return false;
                CityPiece piece = add(list, parent, offset[0], offset[1], offset[2], "base_floor", rotation, true);
                const int kind = random_.nextInt(3);
                if (kind == 0) {
                    add(list, piece, -1, 4, -1, "base_roof", rotation, true);
                } else if (kind == 1) {
                    piece = add(list, piece, -1, 0, -1, "second_floor_2", rotation, false);
                    piece = add(list, piece, -1, 8, -1, "second_roof", rotation, false);
                    (void)children(Section::Tower, depth + 1, piece, {0, 0, 0}, list);
                } else {
                    piece = add(list, piece, -1, 0, -1, "second_floor_2", rotation, false);
                    piece = add(list, piece, -1, 4, -1, "third_floor_2", rotation, false);
                    piece = add(list, piece, -1, 8, -1, "third_roof", rotation, true);
                    (void)children(Section::Tower, depth + 1, piece, {0, 0, 0}, list);
                }
                return true;
            }
            case Section::Tower: {
                const int x = 3 + random_.nextInt(2);
                const int z = 3 + random_.nextInt(2);
                CityPiece piece = add(list, parent, x, -3, z, "tower_base", rotation, true);
                piece = add(list, piece, 0, 7, 0, "tower_piece", rotation, true);
                std::optional<CityPiece> bridge;
                if (random_.nextInt(3) == 0) bridge = piece;
                const int floors = 1 + random_.nextInt(3);
                for (int i = 0; i < floors; ++i) {
                    piece = add(list, piece, 0, 4, 0, "tower_piece", rotation, true);
                    if (i < floors - 1 && random_.nextBoolean()) bridge = piece;
                }
                if (bridge) {
                    for (const CityOffset& b : kTowerBridges) {
                        if (!random_.nextBoolean()) continue;
                        const CityPiece end = add(list, *bridge, b.x, b.y, b.z, "bridge_end", rotation + b.rotation, true);
                        (void)children(Section::Bridge, depth + 1, end, {0, 0, 0}, list);
                    }
                    add(list, piece, -1, 4, -1, "tower_top", rotation, true);
                } else if (depth != 7) {
                    return children(Section::FatTower, depth + 1, piece, {0, 0, 0}, list);
                } else {
                    add(list, piece, -1, 4, -1, "tower_top", rotation, true);
                }
                return true;
            }
            case Section::Bridge: {
                const int spans = random_.nextInt(4) + 1;
                CityPiece piece = add(list, parent, 0, 0, -4, "bridge_piece", rotation, true);
                list.back().depth = piece.depth = -1;
                int rise = 0;
                for (int i = 0; i < spans; ++i) {
                    if (random_.nextBoolean()) {
                        piece = add(list, piece, 0, rise, -4, "bridge_piece", rotation, true);
                        rise = 0;
                    } else {
                        if (random_.nextBoolean()) piece = add(list, piece, 0, rise, -4, "bridge_steep_stairs", rotation, true);
                        else piece = add(list, piece, 0, rise, -8, "bridge_gentle_stairs", rotation, true);
                        rise = 4;
                    }
                }
                if (!ship_ && random_.nextInt(10 - depth) == 0) {
                    const int x = -8 + random_.nextInt(8);
                    const int z = -70 + random_.nextInt(10);
                    add(list, piece, x, rise, z, "ship", rotation, true);
                    ship_ = true;
                } else if (!children(Section::HouseTower, depth + 1, piece, {-3, rise + 1, -11}, list)) {
                    return false;
                }
                add(list, piece, 4, rise, 0, "bridge_end", rotation + 2, true);
                list.back().depth = -1;
                return true;
            }
            case Section::FatTower: {
                CityPiece piece = add(list, parent, -3, 4, -3, "fat_tower_base", rotation, true);
                piece = add(list, piece, 0, 4, 0, "fat_tower_middle", rotation, true);
                for (int j = 0; j < 2 && random_.nextInt(3) != 0; ++j) {
                    piece = add(list, piece, 0, 8, 0, "fat_tower_middle", rotation, true);
                    for (const CityOffset& b : kFatBridges) {
                        if (!random_.nextBoolean()) continue;
                        const CityPiece end = add(list, piece, b.x, b.y, b.z, "bridge_end", rotation + b.rotation, true);
                        (void)children(Section::Bridge, depth + 1, end, {0, 0, 0}, list);
                    }
                }
                add(list, piece, -2, 8, -2, "fat_tower_top", rotation, true);
                return true;
            }
        }
        return false;
    }

    const std::string& root_;
    worldgen::JavaRandom& random_;
    bool ship_ = false;  // (one ship to a city)
};

}  // namespace

void Structures::endCity(Placer& at) const {
    // Structure.findGenerationPoint: the start chunk's random draws the turn, then the lowest of the ground at four corners 5 blocks apart, which has to be
    // 60 or higher.
    const int startX = (at.ox >> 4) * 16 + 7, startZ = (at.oz >> 4) * 16 + 7;
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, at.ox >> 4, at.oz >> 4);
    const int rotation = random.nextInt(4);
    const int dx = rotation == 1 || rotation == 2 ? -5 : 5, dz = rotation >= 2 ? -5 : 5;
    const int lowest = std::min({generator_.surfaceHeightAt(startX, startZ), generator_.surfaceHeightAt(startX, startZ + dz),
                                 generator_.surfaceHeightAt(startX + dx, startZ), generator_.surfaceHeightAt(startX + dx, startZ + dz)});
    if (lowest < 60) return;

    const std::string root = root_.string();
    std::vector<CityPiece> pieces;
    CityBuilder(root, random).start({startX, lowest, startZ}, rotation, pieces);
    for (const CityPiece& piece : pieces) {
        // (a chunk of a city only pays for the pieces that reach into it)
        if (!at.touches(piece.low[0] - at.ox, piece.low[2] - at.oz, piece.high[0] - at.ox, piece.high[2] - at.oz)) continue;
        std::array<int, 3> size{};
        const std::string name = std::string("end_city/") + piece.name;
        placeTemplate(at, name.c_str(), piece.low[0] - at.ox, piece.at[1] - at.oy, piece.low[2] - at.oz, piece.rotation, size, piece.overwrite);
    }
}

// ---- the nether fortress ----------------------------------------------------------------------------------------------------------
// NOT a port (see the note at the top of the file): the game's fortress is code, not templates, and its bytecode was not at hand.
// This is the game's kind of building in the game's materials: two bridges of nether bricks crossing over the lava sea on arches that
// reach down to the ground, railings of nether brick fence, rooms at the ends of the bridges with the walls patched in nether wart
// blocks, a blaze spawner on the platform in one of them, and a chest (empty: the loot tables are not read).
void Structures::fortress(Placer& at) const {
    const Block bricks = named(registry_, "nether_bricks");
    if (registry_.isAir(bricks)) return;
    const Block fence = named(registry_, "nether_brick_fence");
    const Block wart = named(registry_, "nether_wart_block");
    const Block spawner = named(registry_, "spawner");
    const Block chest = named(registry_, "chest");
    const Block soulsand = named(registry_, "soul_sand");

    std::uint64_t rng = at.rng;
    const auto roll = [&rng](int bound) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return bound > 0 ? static_cast<int>((rng >> 33) % static_cast<std::uint64_t>(bound)) : 0;
    };
    const int lengthZ = 28 + roll(8);  // (how far the long bridge runs each way)
    const int lengthX = 18 + roll(6);
    const int blazeEnd = roll(2) == 0 ? -1 : 1;  // (which end of the long bridge holds the blaze room)
    const bool secondBlaze = roll(2) == 0;       // (a short bridge's room can hold another blaze spawner, as a fortress's do)

    // A block of the fortress: nether bricks, with a patch of nether wart blocks where the game's own bridges have them.
    const auto brick = [&](int lx, int ly, int lz) {
        const std::uint64_t h = mix64(static_cast<std::uint64_t>(seed_) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.ox + lx)) * 0x9E3779B97F4A7C15ULL) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.oy + ly)) * 0xC2B2AE3D27D4EB4FULL) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.oz + lz)) * 0x165667B19E3779F9ULL));
        return h % 100 < 12 ? wart : bricks;
    };
    // The arch a bridge stands on: twelve blocks of nether bricks down into whatever is below (the ground, or the lava sea). The
    // game's bridges are arches that stop in the air; the Nether's surface height is not a reliable floor to reach for, so this is a
    // fixed drop.
    const auto support = [&](int lx, int lz) {
        for (int y = at.oy - 1; y >= at.oy - 12; --y) at.put(lx, y, lz, bricks);
    };

    // A bridge five wide along z: a walking floor at oy-1, railings of fence on both edges, arches every eight blocks. Nothing above:
    // the game's bridges are open to the Nether's ceiling.
    const auto bridgeZ = [&](int xc, int za, int zb) {
        const int z0 = std::min(za, zb), z1 = std::max(za, zb);
        if (!at.touches(xc - 3, z0 - 1, xc + 3, z1 + 1)) return;
        at.hollow(xc - 2, at.oy, z0, xc + 2, at.oy + 5, z1);
        for (int z = z0; z <= z1; ++z) {
            for (int x = xc - 2; x <= xc + 2; ++x) {
                at.put(x, at.oy - 1, z, brick(x, at.oy - 1, z));
                const bool edge = x == xc - 2 || x == xc + 2;
                if (edge && !registry_.isAir(fence)) {
                    at.put(x, at.oy, z, fence);
                    at.put(x, at.oy + 1, z, fence);
                }
            }
            if (((z - z0) % 8) == 0) {
                support(xc - 2, z);
                support(xc + 2, z);
            }
        }
    };
    const auto bridgeX = [&](int zc, int xa, int xb) {
        const int x0 = std::min(xa, xb), x1 = std::max(xa, xb);
        if (!at.touches(x0 - 1, zc - 3, x1 + 1, zc + 3)) return;
        at.hollow(x0, at.oy, zc - 2, x1, at.oy + 5, zc + 2);
        for (int x = x0; x <= x1; ++x) {
            for (int z = zc - 2; z <= zc + 2; ++z) {
                at.put(x, at.oy - 1, z, brick(x, at.oy - 1, z));
                const bool edge = z == zc - 2 || z == zc + 2;
                if (edge && !registry_.isAir(fence)) {
                    at.put(x, at.oy, z, fence);
                    at.put(x, at.oy + 1, z, fence);
                }
            }
            if (((x - x0) % 8) == 0) {
                support(x, zc - 2);
                support(x, zc + 2);
            }
        }
    };
    // A room: a floor at oy-1, walls of nether bricks four high, a roof, and a doorway through each wall that `doors` names
    // (1 +x, 2 -x, 4 +z, 8 -z).
    const auto room = [&](int xc, int zc, int halfX, int halfZ, int doors, bool blaze) {
        if (!at.touches(xc - halfX - 1, zc - halfZ - 1, xc + halfX + 1, zc + halfZ + 1)) return;
        at.hollow(xc - halfX, at.oy, zc - halfZ, xc + halfX, at.oy + 3, zc + halfZ);
        for (int z = zc - halfZ - 1; z <= zc + halfZ + 1; ++z) {
            for (int x = xc - halfX - 1; x <= xc + halfX + 1; ++x) {
                const bool wall = std::abs(x - xc) == halfX + 1 || std::abs(z - zc) == halfZ + 1;
                at.put(x, at.oy - 1, z, brick(x, at.oy - 1, z));
                at.put(x, at.oy + 4, z, bricks);
                if (!wall) continue;
                for (int yy = at.oy; yy <= at.oy + 3; ++yy) at.put(x, yy, z, brick(x, yy, z));
            }
        }
        for (int i = -1; i <= 1; ++i) {
            for (int yy = at.oy; yy <= at.oy + 2; ++yy) {
                if ((doors & 1) != 0) at.clear(xc + halfX + 1, yy, zc + i);
                if ((doors & 2) != 0) at.clear(xc - halfX - 1, yy, zc + i);
                if ((doors & 4) != 0) at.clear(xc + i, yy, zc + halfZ + 1);
                if ((doors & 8) != 0) at.clear(xc + i, yy, zc - halfZ - 1);
            }
        }
        if (blaze) {
            // The blaze spawner on a platform in the middle of the room, with a fence round it (the block only: the mob a spawner
            // makes is a block entity, which is not written).
            if (!registry_.isAir(spawner)) at.put(xc, at.oy, zc, spawner);
            if (!registry_.isAir(fence) && halfX >= 3 && halfZ >= 3) {
                for (int i = -2; i <= 2; ++i) {
                    at.put(xc + i, at.oy, zc - 2, fence);
                    at.put(xc + i, at.oy, zc + 2, fence);
                    at.put(xc - 2, at.oy, zc + i, fence);
                    at.put(xc + 2, at.oy, zc + i, fence);
                }
            }
        }
        if (!registry_.isAir(chest)) at.put(xc + halfX - 1, at.oy, zc + halfZ - 1, chest);
        if (!registry_.isAir(soulsand)) at.put(xc - halfX + 1, at.oy - 1, zc + halfZ - 1, soulsand);
    };

    // The two bridges, crossing at the middle of the fortress, and the two spurs that reach the rooms at the ends of the long one.
    bridgeZ(0, -lengthZ, lengthZ);
    bridgeX(0, -lengthX, lengthX);
    bridgeZ(0, -lengthZ - 9, -lengthZ - 1);
    bridgeZ(0, lengthZ + 1, lengthZ + 9);
    // The rooms: one at each end of the long bridge (the blaze room at one of them), and a small one at each end of the short one.
    room(0, blazeEnd < 0 ? -lengthZ - 14 : lengthZ + 14, 4, 4, blazeEnd < 0 ? 4 : 8, true);
    room(0, blazeEnd < 0 ? lengthZ + 14 : -lengthZ - 14, 4, 4, blazeEnd < 0 ? 8 : 4, false);
    room(lengthX + 4, 0, 2, 2, 2, secondBlaze);
    room(-lengthX - 4, 0, 2, 2, 1, false);

    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
        falcon::log::line("nether fortress: bridges %d and %d long, the blaze room to the %s\n", lengthZ, lengthX, blazeEnd < 0 ? "north" : "south");
    }
}

}  // namespace falcon
