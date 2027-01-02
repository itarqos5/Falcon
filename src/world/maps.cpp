#include "falcon/world/maps.hpp"

#include "falcon/world/chunk.hpp"
#include "falcon/world/components.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

// The maps of a world (MapItemSavedData and MapItem.update). The pixels are kept the way the game keeps them: one byte a pixel, an
// index into a palette of shaded colours, 0 for a column the player has not been to yet. Everything here is data and arithmetic, so a
// test can try the fill rule, the shades and the zoom without a world.

namespace falcon {

namespace {

// The byte a pixel of an unexplored column keeps.
constexpr std::uint8_t kUnexplored = 0;

// MapItem.update's shade for a pixel of a block that is not water: its height against the pixel to its north (`previous`, the height the
// pixel above it in the picture had, which the game keeps as previousAverageAreaHeight). The step is measured in scales (4 / (scale + 4)),
// and a 0.4 dither that alternates with the pixel's parity keeps a slope from being a solid band. A rise above 0.6 catches the light (the
// shade 255), a fall below -0.6 is in shadow (180), and anything between is the middle tone (220). The fourth shade (135) is the game's
// darkest, which only water's depth picks.
int shadeFor(double height, double previous, int step, int px, int pz) {
    const double diff = (height - previous) * 4.0 / (step + 4) + (((px + pz) & 1) - 0.5) * 0.4;
    return diff > 0.6 ? 2 : diff < -0.6 ? 0 : 1;
}

// MapItem.update's brightness for water (MapColor.WATER): the depth, a tenth of a step for each block of it, with the parity of the pixel as a
// fifth of a step. Shallow water is the light shade (255), deep water the dark one (180), and the middle is 220.
int waterShadeFor(int depth, int px, int pz) {
    const double diff = depth * 0.1 + ((px + pz) & 1) * 0.2;
    return diff < 0.5 ? 2 : diff > 0.9 ? 0 : 1;
}

// MapColor.WATER's colour (0x4040FF), which a column's surface is water by.
constexpr std::uint32_t kWaterMapColour = 4210943u;

}  // namespace

std::uint32_t mapShaded(std::uint32_t rgb, int shade) {
    const int permille = mapShadePermille(shade);
    const std::uint32_t r = ((rgb >> 16) & 0xFFu) * static_cast<std::uint32_t>(permille) / 255u;
    const std::uint32_t g = ((rgb >> 8) & 0xFFu) * static_cast<std::uint32_t>(permille) / 255u;
    const std::uint32_t b = (rgb & 0xFFu) * static_cast<std::uint32_t>(permille) / 255u;
    return (r << 16) | (g << 8) | b;
}

MapData::MapData() : pixels(static_cast<std::size_t>(kMapPixels) * kMapPixels, kUnexplored) {}

int MapData::exploredPixels() const {
    int seen = 0;
    for (const std::uint8_t p : pixels) {
        if (p != kUnexplored) ++seen;
    }
    return seen;
}

std::uint8_t MapData::paletteIndex(std::uint32_t rgb) {
    for (std::size_t i = 1; i < palette.size(); ++i) {
        if (palette[i] == rgb) return static_cast<std::uint8_t>(i);
    }
    if (palette.size() >= static_cast<std::size_t>(kMaxMapPalette)) return static_cast<std::uint8_t>(kMaxMapPalette - 1);  // (the palette is full: the last colour stands in)
    palette.push_back(rgb);
    return static_cast<std::uint8_t>(palette.size() - 1);
}

namespace {

// MapItem.update's helpers for the icons. MapDecorationTypes, in the game's order: the registry name, the sprite's file, showOnItemFrame and
// trackCount.
constexpr MapDecorationKind kDecorationKinds[] = {
    {"player", "player", false, true},
    {"frame", "frame", true, true},
    {"red_marker", "red_marker", false, true},
    {"blue_marker", "blue_marker", false, true},
    {"target_x", "target_x", true, false},
    {"target_point", "target_point", true, false},
    {"player_off_map", "player_off_map", false, true},
    {"player_off_limits", "player_off_limits", false, true},
    {"mansion", "woodland_mansion", true, false},
    {"monument", "ocean_monument", true, false},
    {"banner_white", "white_banner", true, true},
    {"banner_orange", "orange_banner", true, true},
    {"banner_magenta", "magenta_banner", true, true},
    {"banner_light_blue", "light_blue_banner", true, true},
    {"banner_yellow", "yellow_banner", true, true},
    {"banner_lime", "lime_banner", true, true},
    {"banner_pink", "pink_banner", true, true},
    {"banner_gray", "gray_banner", true, true},
    {"banner_light_gray", "light_gray_banner", true, true},
    {"banner_cyan", "cyan_banner", true, true},
    {"banner_purple", "purple_banner", true, true},
    {"banner_blue", "blue_banner", true, true},
    {"banner_brown", "brown_banner", true, true},
    {"banner_green", "green_banner", true, true},
    {"banner_red", "red_banner", true, true},
    {"banner_black", "black_banner", true, true},
    {"red_x", "red_x", true, false},
    {"village_desert", "desert_village", true, false},
    {"village_plains", "plains_village", true, false},
    {"village_savanna", "savanna_village", true, false},
    {"village_snowy", "snowy_village", true, false},
    {"village_taiga", "taiga_village", true, false},
    {"jungle_temple", "jungle_temple", true, false},
    {"swamp_hut", "swamp_hut", true, false},
    {"trial_chambers", "trial_chambers", true, false},
    {"abandoned_camp", "abandoned_camp", true, false},
    {"ancient_city", "ancient_city", true, false},
    {"desert_pyramid", "desert_pyramid", true, false},
    {"mineshaft", "mineshaft", true, false},
    {"ocean_ruin_warm", "warm_ocean_ruins", true, false},
};

// MapItemSavedData.clampMapCoordinate: a delta from the centre, in half pixels, as a byte (63 blocks and beyond is the edge: -128 or 127).
int clampMapCoordinate(float delta) {
    if (delta <= -63.0f) return -128;
    if (delta >= 63.0f) return 127;
    return static_cast<int>(delta * 2.0f + 0.5);
}

// MapItemSavedData.calculateRotation: the turn an icon is drawn at, 0..15. A Nether map turns its icons at random, changing every ten game
// ticks; any other map turns them with the yaw of what they show (8 degrees are added so the sixteenths round the right way).
int mapRotation(const MapData& map, const MapView& view, double yaw) {
    if (map.dimension == 1) {  // Level.NETHER
        // (Java's int arithmetic wraps: unsigned here, the low bits of the shift are the same either way)
        const std::uint32_t s = static_cast<std::uint32_t>(static_cast<std::int32_t>(view.gameTime / 10));
        return static_cast<int>(((s * s * 34187121u + s * 121u) >> 15) & 15u);
    }
    const double adjusted = yaw < 0.0 ? yaw - 8.0 : yaw + 8.0;
    return static_cast<int>(adjusted * 16.0 / 360.0) & 15;
}

// MapItemSavedData.checkBanners: a banner marked on the map at this column that is no longer there (or is another colour) is unmarked, as
// MapItem.update finds it while it looks at the column.
void checkBanners(MapData& map, const MapView& view, int x, int z) {
    if (!view.bannerAt) return;
    map.marks.erase(std::remove_if(map.marks.begin(), map.marks.end(),
                                   [&](const MapMark& m) {
                                       return m.onBlock && m.key.rfind("banner-", 0) == 0 && m.bx == x && m.bz == z &&
                                              view.bannerAt(m.bx, m.by, m.bz) != m.type;
                                   }),
                    map.marks.end());
}

// MapItem.update's columnY: the surface of a column, walked down past the blocks a map shows as nothing (air, a flower, a torch) to the
// first that shows, or to the bottom of the world (the game's do { --columnY } while (MapColor.NONE && columnY > minY)).
int mapShowingY(const MapView& view, int x, int z) {
    int y = view.surfaceY(x, z);
    while (y > kMinY && view.mapColor(view.blockAt(x, y, z)) == 0) --y;
    return y;
}

// One pixel's sample, as MapItem.update takes it for its averaging area (scale x scale blocks from the pixel's corner): whether its chunk is
// made, the mean height of its columns (averageAreaHeight), and the colour of its surface block (0 when the block shows as nothing, or the
// column is void). A pixel whose chunk is not made is not sampled, and the next pixel is not shaded against it.
struct MapSample {
    bool made = false;
    double height = 0.0;
    std::uint32_t colour = 0;
    bool water = false;  // the surface is water (MapColor.WATER): it is shaded by its depth, not its height
    int depth = 0;       // the water under the surface, the solid floor below it counted (MapItem.update's waterDepth, per column)
};

MapSample sampleMapPixel(MapData& map, const MapView& view, int wx, int wz, int step) {
    MapSample s;
    if (view.loaded != nullptr && !view.loaded(wx, wz)) return s;
    s.made = true;
    checkBanners(map, view, wx, wz);
    double total = 0.0;
    int depth = 0;
    for (int dz = 0; dz < step; ++dz) {
        for (int dx = 0; dx < step; ++dx) {
            const int x = wx + dx, z = wz + dz;
            const int top = mapShowingY(view, x, z);
            total += top;
            if (top <= kMinY || view.mapColor(view.blockAt(x, top, z)) != kWaterMapColour) continue;
            // MapItem.update: counts down from the water's surface, one block at a time, through the water and then the first block that is not
            // water (that one is counted too), stopping at the bottom of the world.
            int solidY = top - 1;
            bool wet = false;
            do {
                const int y = solidY--;
                wet = view.mapColor(view.blockAt(x, y, z)) == kWaterMapColour;
                ++depth;
            } while (solidY > kMinY && wet);
        }
    }
    s.height = total / (static_cast<double>(step) * step);
    s.depth = depth / (step * step);
    const int y = mapShowingY(view, wx, wz);
    if (y >= kMinY) s.colour = view.mapColor(view.blockAt(wx, y, wz));  // (a void column keeps 0: the void the map does not draw)
    s.water = s.colour == kWaterMapColour;
    return s;
}

}  // namespace

// MapItem.update: the surface of every column of the 128 x 128 area the map covers, coloured by its block and shaded by its height
// against its four neighbours. A column in a chunk that is not made is left as it was: a map only ever gains what the player has seen.
int updateMap(MapData& map, const MapView& view) {
    if (view.surfaceY == nullptr || view.blockAt == nullptr || view.mapColor == nullptr) return 0;
    const int step = 1 << std::max(0, std::min(map.scale, kMaxMapScale));
    int written = 0;
    for (int px = 0; px < kMapPixels; ++px) {
        const int wx = map.centerX + (px - kMapPixels / 2) * step;
        double previous = 0.0;  // (previousAverageAreaHeight: kept down a column of the picture, from the row above it)
        for (int pz = -1; pz < kMapPixels; ++pz) {  // (row -1 is sampled only for the height of row 0's neighbour)
            const int wz = map.centerZ + (pz - kMapPixels / 2) * step;
            const MapSample s = sampleMapPixel(map, view, wx, wz, step);
            if (!s.made) continue;
            const int shade = s.water ? waterShadeFor(s.depth, px, pz) : shadeFor(s.height, previous, step, px, pz);
            previous = s.height;
            if (pz < 0 || s.colour == 0) continue;
            const std::uint8_t value = map.paletteIndex(mapShaded(s.colour, shade));
            if (map.at(px, pz) != value) {
                map.set(px, pz, value);
                ++written;
            }
        }
    }
    return written;
}

int updateMapHeld(MapData& map, const MapView& view, double playerX, double playerZ) {
    if (view.surfaceY == nullptr || view.blockAt == nullptr || view.mapColor == nullptr) return 0;
    const int scale = 1 << std::max(0, std::min(map.scale, kMaxMapScale));
    const int step = ++map.holdStep;  // (HoldingPlayer.step++, before the pass)
    // MapItem.update: where the player is on the picture, Mth.floor(x - centre) / scale in whole numbers (Java's division, as C++'s, cuts
    // towards zero), 64 at the centre.
    const int playerImgX = static_cast<int>(std::floor(playerX - map.centerX)) / scale + kMapPixels / 2;
    const int playerImgY = static_cast<int>(std::floor(playerZ - map.centerZ)) / scale + kMapPixels / 2;
    int radius = kMapPixels / scale;
    if (view.ceiling) radius /= 2;  // (a dimension with a ceiling shows half as far)
    const int reach2 = radius * radius;
    const int dither2 = (radius - 2) * (radius - 2);
    int written = 0;
    bool changed = false;  // (foundConsecutiveChanges: a column that changed makes the next one be done, whatever its step)
    for (int imgX = playerImgX - radius + 1; imgX < playerImgX + radius; ++imgX) {
        if ((imgX & 15) != (step & 15) && !changed) continue;
        changed = false;
        double previous = 0.0;  // (previousAverageAreaHeight, reset for each column of the picture as the game does)
        for (int imgY = playerImgY - radius - 1; imgY < playerImgY + radius; ++imgY) {
            // (the game samples row -1 as well, for the height row 0 is shaded against; it is never drawn)
            if (imgX < 0 || imgX >= kMapPixels || imgY < -1 || imgY >= kMapPixels) continue;
            // (MapItem.update's averaging area starts at the map's centre in whole scales: (centre / scale + img - 64) * scale)
            const int wx = (map.centerX / scale + imgX - kMapPixels / 2) * scale;
            const int wz = (map.centerZ / scale + imgY - kMapPixels / 2) * scale;
            const MapSample s = sampleMapPixel(map, view, wx, wz, scale);
            if (!s.made) continue;  // (a column whose chunk is not made does not move the height the next row is shaded against)
            const int shade = s.water ? waterShadeFor(s.depth, imgX, imgY) : shadeFor(s.height, previous, scale, imgX, imgY);
            previous = s.height;
            if (imgY < 0 || s.colour == 0) continue;
            const int dx = imgX - playerImgX, dz = imgY - playerImgY;
            const int distance2 = dx * dx + dz * dz;
            if (distance2 >= reach2) continue;
            if (distance2 > dither2 && ((imgX + imgY) & 1) == 0) continue;  // (the outer ring is dithered: every other pixel only)
            const std::uint8_t value = map.paletteIndex(mapShaded(s.colour, shade));
            if (map.at(imgX, imgY) == value) continue;
            map.set(imgX, imgY, value);
            ++written;
            changed = true;
        }
    }
    return written;
}

namespace {

// MapRenderer.render: one icon. Its sprite is 8 pixels a side, drawn turned by the icon's rot and centred where the icon is (the game's pose:
// translate to the icon, rotate, scale 4, then shift the sprite by a pixel's eighth up and left). The sprite's top row is on the -y side
// of the quad, as the game's vertices put it. Each map pixel under the sprite takes the sprite's colour over it, by its alpha.
void drawMapMark(Image& picture, const Image& sprite, const MapMark& mark) {
    const float cx = static_cast<float>(mark.x) / 2.0f + 64.0f;
    const float cy = static_cast<float>(mark.z) / 2.0f + 64.0f;
    const float radians = static_cast<float>(mark.rot * 360) / 16.0f * 3.14159265358979f / 180.0f;
    const float c = std::cos(radians), s = std::sin(radians);
    const int reach = 7;  // (the corners of the turned 8-pixel quad are at most 6.4 pixels from the centre)
    for (int py = std::max(0, static_cast<int>(cy) - reach); py <= std::min(kMapPixels - 1, static_cast<int>(cy) + reach); ++py) {
        for (int px = std::max(0, static_cast<int>(cx) - reach); px <= std::min(kMapPixels - 1, static_cast<int>(cx) + reach); ++px) {
            const float dx = static_cast<float>(px) + 0.5f - cx;
            const float dy = static_cast<float>(py) + 0.5f - cy;
            // The pixel back in the sprite's own square: undo the turn, then the scale and the shift.
            const float qx = c * dx + s * dy;
            const float qy = -s * dx + c * dy;
            const float lx = qx / 4.0f + 0.125f;
            const float ly = qy / 4.0f - 0.125f;
            if (lx < -1.0f || lx > 1.0f || ly < -1.0f || ly > 1.0f) continue;
            const int col = std::clamp(static_cast<int>((lx + 1.0f) / 2.0f * static_cast<float>(sprite.width)), 0, sprite.width - 1);
            const int row = std::clamp(static_cast<int>((1.0f - ly) / 2.0f * static_cast<float>(sprite.height)), 0, sprite.height - 1);
            const unsigned char* src = &sprite.rgba[(static_cast<std::size_t>(row) * sprite.width + col) * 4];
            if (src[3] == 0) continue;
            unsigned char* dst = &picture.rgba[(static_cast<std::size_t>(py) * kMapPixels + px) * 4];
            const float sa = src[3] / 255.0f;
            const float da = dst[3] / 255.0f;
            const float oa = sa + da * (1.0f - sa);
            for (int k = 0; k < 3; ++k) {
                const float mixed = (src[k] * sa + dst[k] * da * (1.0f - sa)) / oa;
                dst[k] = static_cast<unsigned char>(std::clamp(static_cast<int>(mixed + 0.5f), 0, 255));
            }
            dst[3] = static_cast<unsigned char>(std::clamp(static_cast<int>(oa * 255.0f + 0.5f), 0, 255));
        }
    }
}

}  // namespace

Image mapImage(const MapData& map, bool onFrame, const MapSpriteSource& sprites) {
    Image image;
    image.width = kMapPixels;
    image.height = kMapPixels;
    image.rgba.assign(static_cast<std::size_t>(kMapPixels) * kMapPixels * 4, 0);
    for (int z = 0; z < kMapPixels; ++z) {
        for (int x = 0; x < kMapPixels; ++x) {
            const std::uint32_t rgb = map.colourAt(x, z);
            if (rgb == 0) continue;  // (transparent: the parchment shows through)
            unsigned char* p = &image.rgba[(static_cast<std::size_t>(z) * kMapPixels + x) * 4];
            p[0] = static_cast<unsigned char>((rgb >> 16) & 0xFFu);
            p[1] = static_cast<unsigned char>((rgb >> 8) & 0xFFu);
            p[2] = static_cast<unsigned char>(rgb & 0xFFu);
            p[3] = 255;
        }
    }
    if (!sprites) return image;
    for (const MapMark& mark : map.marks) {
        const MapDecorationKind* kind = mapDecorationKind(mark.type);
        if (kind == nullptr || (onFrame && !kind->onFrame)) continue;  // (an item frame shows only the icons that are kept on one)
        const Image* sprite = sprites(kind->sprite);
        if (sprite != nullptr && !sprite->empty()) drawMapMark(image, *sprite, mark);
    }
    return image;
}

const MapDecorationKind* mapDecorationKind(std::string_view name) {
    for (const MapDecorationKind& kind : kDecorationKinds) {
        if (kind.name == name) return &kind;
    }
    return nullptr;
}

bool placeMapMark(MapData& map, const MapView& view, MapMark mark, double worldX, double worldZ, double yaw) {
    const int scaling = 1 << map.scale;
    const float xd = static_cast<float>(worldX - map.centerX) / static_cast<float>(scaling);
    const float yd = static_cast<float>(worldZ - map.centerZ) / static_cast<float>(scaling);
    const bool inside = xd >= -63.0f && yd >= -63.0f && xd <= 63.0f && yd <= 63.0f;
    if (!inside) {
        // MapItemSavedData.decorationTypeForPlayerOutsideMap: a player a little way off the map shows as the off-map icon, and one further
        // off is left out. Anything else off the map is no icon at all (an unlimited map would keep it; Falcon's never do).
        const bool nearby = std::fabs(xd) < 320.0f && std::fabs(yd) < 320.0f;
        if (mark.type != "player" || !nearby) {
            removeMapMark(map, mark.key);
            return false;
        }
        mark.type = "player_off_map";
    }
    mark.x = clampMapCoordinate(xd);
    mark.z = clampMapCoordinate(yd);
    mark.rot = mapRotation(map, view, yaw);
    for (MapMark& old : map.marks) {  // (a mark put under a key it has keeps its place in the order, as a LinkedHashMap does)
        if (old.key == mark.key) {
            old = std::move(mark);
            return true;
        }
    }
    map.marks.push_back(std::move(mark));
    return true;
}

void removeMapMark(MapData& map, const std::string& key) {
    map.marks.erase(std::remove_if(map.marks.begin(), map.marks.end(), [&key](const MapMark& m) { return m.key == key; }), map.marks.end());
}

int trackedMarks(const MapData& map) {
    int count = 0;
    for (const MapMark& mark : map.marks) {
        const MapDecorationKind* kind = mapDecorationKind(mark.type);
        if (kind != nullptr && kind->tracked) ++count;
    }
    return count;
}

// ---------------------------------------------------------------------------------------------------------------
// The maps of one dimension

std::vector<MapData>::iterator MapStore::lower(int id) {
    return std::lower_bound(maps_.begin(), maps_.end(), id, [](const MapData& m, int other) { return m.id < other; });
}

MapData* MapStore::find(int id) {
    const auto it = lower(id);
    return it != maps_.end() && it->id == id ? &*it : nullptr;
}

const MapData* MapStore::find(int id) const { return const_cast<MapStore*>(this)->find(id); }

int MapStore::nextId() const {
    if (maps_.size() >= static_cast<std::size_t>(kMaxMapsPerDimension)) return -1;
    int id = 0;
    for (const MapData& map : maps_) {  // (the game's own rule: the lowest number this dimension has no map at)
        if (map.id != id) break;
        ++id;
    }
    return id;
}

MapData* MapStore::create(int dimension, int centerX, int centerZ, int scale) {
    const int id = nextId();
    if (id < 0) return nullptr;
    MapData map;
    map.id = id;
    map.dimension = dimension;
    map.scale = std::clamp(scale, 0, kMaxMapScale);
    map.centerX = centerX;
    map.centerZ = centerZ;
    const auto at = lower(id);
    return &*maps_.insert(at, std::move(map));
}

MapData* MapStore::fetch(int id, int dimension) {
    if (MapData* known = find(id)) return known;
    if (maps_.size() >= static_cast<std::size_t>(kMaxMapsPerDimension)) return nullptr;
    MapData map;
    map.id = id;
    map.dimension = dimension;
    const auto at = lower(id);
    return &*maps_.insert(at, std::move(map));
}

namespace {
// MapColor.MATERIAL_COLORS: the RGB of each of the game's 62 map colours, by id (the id 0 is "no colour").
constexpr std::array<std::uint32_t, 62> kMapBaseColours = {
    0x000000, 0x7FB238, 0xF7E9A3, 0xC7C7C7, 0xFF0000, 0xA0A0FF, 0xA7A7A7, 0x007C00,
    0xFFFFFF, 0xA4A8B8, 0x976D4D, 0x707070, 0x4040FF, 0x8F7748, 0xFFFCF5, 0xD87F33,
    0xB24CD8, 0x6699D8, 0xE5E533, 0x7FCC19, 0xF27FA5, 0x4C4C4C, 0x999999, 0x4C7F99,
    0x7F3FB2, 0x334CB2, 0x664C33, 0x667F33, 0x993333, 0x191919, 0xFAEE4D, 0x5CDBD5,
    0x4A80FF, 0x00D93A, 0x815631, 0x700200, 0xD1B1A1, 0x9F5224, 0x95576C, 0x706C8A,
    0xBA8524, 0x677535, 0xA04D4E, 0x392923, 0x876B62, 0x575C5C, 0x7A4958, 0x4C3E5C,
    0x4C3223, 0x4C522A, 0x8E3C2E, 0x251610, 0xBD3031, 0x943F61, 0x5C191D, 0x167E86,
    0x3A8E8C, 0x562C3E, 0x14B485, 0x646464, 0xD8AF93, 0x7FA796,
};
}  // namespace

std::uint32_t mapPackedColour(int packed) {
    const int base = packed >> 2;
    if (base <= 0 || base >= static_cast<int>(kMapBaseColours.size())) return 0;
    return mapShaded(kMapBaseColours[static_cast<std::size_t>(base)], packed & 3);
}

// MapItemSavedData.MapPatch.applyToMap: the bytes are row by row, a row of `width` bytes.
void applyMapPatch(MapData& map, int x, int y, int width, int height, const std::vector<std::uint8_t>& packed) {
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            const std::size_t index = static_cast<std::size_t>(i) + static_cast<std::size_t>(j) * static_cast<std::size_t>(width);
            if (index >= packed.size()) return;
            const int value = packed[index];
            // (a byte under 4 is the base colour 0, which is "not explored": the pixel goes back to nothing)
            map.set(x + i, y + j, value < 4 ? 0 : map.paletteIndex(mapPackedColour(value)));
        }
    }
    ++map.revision;
}

// CartographyTableMenu's zoom: the same centre one scale further out (the scale is one more, the centre is kept).
MapData* MapStore::zoomed(const MapData& source) {
    if (source.scale >= kMaxMapScale) return nullptr;
    const MapData old = source;  // (a copy: making the new map may move the list the old one is in)
    // MapItem.scaleMap: MapItemSavedData.scaled() is createFresh, a blank map one scale out, not a copy of the picture. It fills in as the
    // player holds it and walks about, as any new map does.
    return create(old.dimension, old.centerX, old.centerZ, old.scale + 1);
}

MapData* MapStore::locked(const MapData& source) {
    const MapData old = source;  // (a copy: making the new map may move the list the old one is in)
    MapData* map = create(old.dimension, old.centerX, old.centerZ, old.scale);
    if (map == nullptr) return nullptr;
    map->locked = true;
    map->palette = old.palette;
    map->pixels = old.pixels;
    map->marks = old.marks;  // (MapItemSavedData.locked copies the decorations and banners too)
    return map;
}

bool MapStore::erase(int id) {
    const auto it = lower(id);
    if (it == maps_.end() || it->id != id) return false;
    maps_.erase(it);
    return true;
}

std::vector<MapData> MapStore::all() const { return maps_; }

NbtTag MapStore::toNbt() const {
    std::vector<NbtTag> list;
    list.reserve(maps_.size());
    for (const MapData& map : maps_) {
        NbtTag t = NbtTag::compound();
        t.put("id", NbtTag::ofInteger(NbtTag::Type::Int, map.id));
        t.put("dimension", NbtTag::ofInteger(NbtTag::Type::Int, map.dimension));
        t.put("scale", NbtTag::ofInteger(NbtTag::Type::Int, map.scale));
        t.put("locked", NbtTag::ofBool(map.locked));
        t.put("x", NbtTag::ofInteger(NbtTag::Type::Int, map.centerX)).put("z", NbtTag::ofInteger(NbtTag::Type::Int, map.centerZ));
        // The palette as its colours, and the pixels as they are (a ByteArray of 16384 bytes: 16 KB a map).
        NbtTag palette;
        palette.type = NbtTag::Type::IntArray;
        for (const std::uint32_t rgb : map.palette) palette.numbers.push_back(static_cast<std::int64_t>(rgb));
        t.put("palette", std::move(palette));
        NbtTag colours;
        colours.type = NbtTag::Type::ByteArray;
        colours.numbers.reserve(map.pixels.size());
        for (const std::uint8_t p : map.pixels) colours.numbers.push_back(static_cast<std::int64_t>(p));
        t.put("colors", std::move(colours));
        // The icons kept on the map: the banners and the treasures' marks. The player's icon and a frame's are put on again each time the
        // map is carried or in a frame (MapItemSavedData.tickCarriedBy), so they are not kept.
        std::vector<NbtTag> marks;
        for (const MapMark& m : map.marks) {
            if (m.key == "player" || m.key.rfind("frame-", 0) == 0) continue;
            NbtTag mark = NbtTag::compound();
            mark.put("key", NbtTag::ofString(m.key)).put("type", NbtTag::ofString(m.type));
            mark.put("x", NbtTag::ofInteger(NbtTag::Type::Int, m.x)).put("z", NbtTag::ofInteger(NbtTag::Type::Int, m.z));
            mark.put("rot", NbtTag::ofInteger(NbtTag::Type::Int, m.rot)).put("onBlock", NbtTag::ofBool(m.onBlock));
            if (m.onBlock) {
                mark.put("bx", NbtTag::ofInteger(NbtTag::Type::Int, m.bx)).put("by", NbtTag::ofInteger(NbtTag::Type::Int, m.by));
                mark.put("bz", NbtTag::ofInteger(NbtTag::Type::Int, m.bz));
            }
            marks.push_back(std::move(mark));
        }
        t.put("marks", NbtTag::ofList(std::move(marks)));
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void MapStore::fromNbt(const NbtTag& list) {
    maps_.clear();
    if (list.type != NbtTag::Type::List) return;
    std::vector<MapData> loaded;
    for (const NbtTag& t : list.items) {
        if (loaded.size() >= static_cast<std::size_t>(kMaxMapsPerDimension)) break;  // (a file with more than a world may hold is cut off)
        if (t.type != NbtTag::Type::Compound) continue;
        MapData map;
        map.id = static_cast<int>(t.getInt("id", 0));
        map.dimension = static_cast<int>(t.getInt("dimension", 0));
        map.scale = std::clamp(static_cast<int>(t.getInt("scale", 0)), 0, kMaxMapScale);
        map.locked = t.getBool("locked", false);
        map.centerX = static_cast<int>(t.getInt("x", 0));
        map.centerZ = static_cast<int>(t.getInt("z", 0));
        const NbtTag* palette = t.get("palette");
        if (palette != nullptr && palette->type == NbtTag::Type::IntArray && !palette->numbers.empty()) {
            map.palette.clear();
            for (const std::int64_t rgb : palette->numbers) {
                map.palette.push_back(static_cast<std::uint32_t>(rgb) & 0xFFFFFFu);
                if (map.palette.size() >= static_cast<std::size_t>(kMaxMapPalette)) break;
            }
            if (map.palette.empty()) map.palette.push_back(0);
            map.palette[0] = 0;  // (index 0 is always "not explored")
        }
        if (const NbtTag* colours = t.get("colors"); colours != nullptr && colours->type == NbtTag::Type::ByteArray) {
            const std::size_t count = std::min(colours->numbers.size(), map.pixels.size());
            for (std::size_t i = 0; i < count; ++i) {
                const std::int64_t value = colours->numbers[i];
                map.pixels[i] = value > 0 && value < static_cast<std::int64_t>(map.palette.size()) ? static_cast<std::uint8_t>(value) : kUnexplored;
            }
        }
        if (const NbtTag* marks = t.get("marks"); marks != nullptr && marks->type == NbtTag::Type::List) {
            for (const NbtTag& m : marks->items) {
                if (m.type != NbtTag::Type::Compound) continue;
                MapMark mark;
                mark.key = m.getString("key");
                mark.type = m.getString("type");
                if (mark.key.empty() || mapDecorationKind(mark.type) == nullptr) continue;  // (an icon of a kind this game does not have is dropped)
                mark.x = std::clamp(static_cast<int>(m.getInt("x")), -128, 127);
                mark.z = std::clamp(static_cast<int>(m.getInt("z")), -128, 127);
                mark.rot = static_cast<int>(m.getInt("rot")) & 15;
                mark.onBlock = m.getBool("onBlock");
                mark.bx = static_cast<int>(m.getInt("bx"));
                mark.by = static_cast<int>(m.getInt("by"));
                mark.bz = static_cast<int>(m.getInt("bz"));
                map.marks.push_back(std::move(mark));
            }
        }
        if (map.id < 0) continue;
        // (a file that holds two maps of one id keeps the first)
        const bool taken = std::any_of(loaded.begin(), loaded.end(), [&map](const MapData& other) { return other.id == map.id; });
        if (!taken) loaded.push_back(std::move(map));
    }
    std::sort(loaded.begin(), loaded.end(), [](const MapData& a, const MapData& b) { return a.id < b.id; });
    maps_ = std::move(loaded);
}

// ---------------------------------------------------------------------------------------------------------------

// A server's map_id component ("minecraft:map_id": 12), which is where a map from another player says which map it is.
int mapIdOfComponents(const std::string& components) {    const std::size_t at = components.find("map_id");
    if (at == std::string::npos) return -1;
    const std::size_t colon = components.find(':', at);
    if (colon == std::string::npos) return -1;
    const char* start = components.c_str() + colon + 1;
    while (*start == ' ' || *start == '\t' || *start == '\n') ++start;
    char* end = nullptr;
    const long value = std::strtol(start, &end, 10);
    if (end == start || value < 0 || value > 0x7FFFFFFF) return -1;
    return static_cast<int>(value);
}

std::string explorationMapMarker(const std::string& destination, const std::string& decoration, int zoom, int radius) {
    return "{destination:\"" + destination + "\",decoration:\"" + decoration + "\",zoom:" + std::to_string(zoom) + ",radius:" + std::to_string(radius) + "}";
}

// ---------------------------------------------------------------------------------------------------------------
// The cartography table

// CartographyTableMenu.updateResult: a map and what is put with it. The order of the three tests is the game's: an empty map clones the map
// (whatever the map is), paper zooms it (unless it was locked), and a glass pane locks it.
CartographyResult cartographyResult(const ItemStack& map, const ItemStack& addition, MapStore& store) {
    CartographyResult out;
    if (map.isEmpty() || map.type().name != "filled_map" || map.mapId < 0) return out;
    const MapData* data = store.find(map.mapId);
    if (data == nullptr || addition.isEmpty()) return out;
    const std::string& what = addition.type().name;
    if (what == "map") {  // a copy of the same map: both copies show (and grow) the same picture (CartographyTableMenu: mapStack.copyWithCount(2))
        out.operation = CartographyOperation::Clone;
        out.result = map.copyWithCount(2);
        return out;
    }
    if (what == "paper") {  // one scale further out, the old picture in the middle of the new one
        if (data->locked || data->scale >= kMaxMapScale) return out;
        const MapData* zoomed = store.zoomed(*data);
        if (zoomed == nullptr) return out;  // (the world holds as many maps as it may)
        out.operation = CartographyOperation::Zoom;
        out.result = map.copyWithCount(1);
        out.result.mapId = zoomed->id;
        return out;
    }
    if (what == "glass_pane") {  // a locked copy of the map, a map of its own (made here, so the result can carry its id)
        if (data->locked) return out;  // (CartographyTableMenu.setupResultSlot: a glass pane makes a result only for a map not yet locked)
        const MapData* locked = store.locked(*data);
        if (locked == nullptr) return out;  // (the world holds as many maps as it may)
        out.operation = CartographyOperation::Lock;
        out.result = map.copyWithCount(1);
        out.result.mapId = locked->id;  // (MapItem.lockMap: the locked copy is a map of its own, with an id of its own)
        // CartographyTableMenu.updateResult: the locked copy carries MapPostProcessing.LOCK, which its tooltip reads ("Locked").
        out.result.components = withComponent(out.result.components, "map_post_processing", "lock");
        return out;
    }
    return out;
}

}  // namespace falcon
