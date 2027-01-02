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

// The End's structure: the end city and its ship (the nether fortress is in structure_fortress.cpp).
//
// What is a port and what is not:
//  - The END CITY is a port: the game's templates (data/minecraft/structure/end_city/*.nbt, read by worldgen/structure_template.hpp)
//    put together as EndCityStructure and EndCityPieces do it. Not made: the loot of its chests, its shulkers and the elytra in its frame.

namespace falcon {
namespace {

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
        if (stateText.rfind("minecraft:structure_block", 0) == 0) {
            // EndCityPiece.handleDataMarker: a "Chest..." marker gives the chest under it the End city's treasure table.
            if (block.tag >= 0 && templ->tags[static_cast<std::size_t>(block.tag)].getString("metadata").rfind("Chest", 0) == 0) {
                std::string mode = templ->tags[static_cast<std::size_t>(block.tag)].getString("mode");
                for (char& c : mode) {
                    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
                }
                if (mode == "DATA") at.lootAt(dx + lx, dy + ly - 1, dz + lz, "chests/end_city_treasure");
            }
            // The same handler's other markers: "Sentry" is a shulker, "Elytra" the item frame with the elytra on the ship's wall.
            if (block.tag >= 0) {
                const std::string meta = templ->tags[static_cast<std::size_t>(block.tag)].getString("metadata");
                const int wx = at.ox + dx + lx, wy = dy + ly, wz = at.oz + dz + lz;  // (heights are the world's, as put takes them)
                if (meta.rfind("Sentry", 0) == 0) at.mobAt("shulker", wx, wy, wz);
                if (meta.rfind("Elytra", 0) == 0) {
                    PendingMob frame;
                    frame.x = wx + 0.5;
                    frame.y = wy;
                    frame.z = wz + 0.5;
                    frame.id = "item_frame";
                    frame.mainHand = "elytra";
                    frame.yaw = static_cast<float>(quarter * 90);  // Rotation.rotate(Direction.SOUTH)
                    at.mob(frame);
                }
            }
            continue;
        }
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

}  // namespace falcon
