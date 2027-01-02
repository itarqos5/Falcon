#include "falcon/world/maps.hpp"

#include "falcon/world/chunk.hpp"
#include "falcon/world/components.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

// The maps of a world (MapItemSavedData and MapItem.update). The pixels are kept the way the game keeps them: one byte a pixel, an
// index into a palette of shaded colours, 0 for a column the player has not been to yet. Everything here is data and arithmetic, so a
// test can try the fill rule, the shades and the zoom without a world.

namespace falcon {

namespace {

// The byte a pixel of an unexplored column keeps.
constexpr std::uint8_t kUnexplored = 0;

// MapItem.update's shade for a column, from how far it stands above the average of its neighbours: a taller column catches the light
// (255), a level one is the middle tone (220), and a lower one is in shadow (180). The fourth shade of the game's table (135) is the
// one the game uses for the darkest step, which the height rule never picks.
int shadeFor(double delta) { return delta > 1.4 ? 2 : delta > -1.4 ? 1 : 0; }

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

// The palette index of one column's pixel (MapItem.update's colour and shade for a column): its block's colour, shaded by the column's
// height against its four neighbours at `step` blocks. -1 when the column is not made, is void, or its block shows as nothing, and the
// pixel is then left as it was.
int columnIndex(MapData& map, const MapView& view, int wx, int wz, int step) {
    if (view.loaded != nullptr && !view.loaded(wx, wz)) return -1;
    const auto height = [&view](int x, int z) { return view.surfaceY(x, z); };
    const int y = height(wx, wz);
    if (y < kMinY) return -1;  // (a column of nothing: the void the map does not draw)
    const std::uint32_t base = view.mapColor(view.blockAt(wx, y, wz));
    if (base == 0) return -1;  // (a block a map shows as nothing: air, a torch, a flower)
    // The neighbour average the shade is measured against (the four sides at the same scale).
    const int north = height(wx, wz - step), south = height(wx, wz + step);
    const int west = height(wx - step, wz), east = height(wx + step, wz);
    const double average = (static_cast<double>(north) + south + west + east) / 4.0;
    const int shade = shadeFor(static_cast<double>(y) - average);
    return map.paletteIndex(mapShaded(base, shade));
}

}  // namespace

// MapItem.update: the surface of every column of the 128 x 128 area the map covers, coloured by its block and shaded by its height
// against its four neighbours. A column in a chunk that is not made is left as it was: a map only ever gains what the player has seen.
int updateMap(MapData& map, const MapView& view) {
    if (view.surfaceY == nullptr || view.blockAt == nullptr || view.mapColor == nullptr) return 0;
    const int step = 1 << std::max(0, std::min(map.scale, kMaxMapScale));
    int written = 0;
    for (int pz = 0; pz < kMapPixels; ++pz) {
        const int wz = map.centerZ + (pz - kMapPixels / 2) * step;
        for (int px = 0; px < kMapPixels; ++px) {
            const int wx = map.centerX + (px - kMapPixels / 2) * step;
            const int value = columnIndex(map, view, wx, wz, step);
            if (value < 0) continue;
            if (map.at(px, pz) != value) {
                map.set(px, pz, static_cast<std::uint8_t>(value));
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
        for (int imgY = playerImgY - radius - 1; imgY < playerImgY + radius; ++imgY) {
            if (imgX < 0 || imgX >= kMapPixels || imgY < 0 || imgY >= kMapPixels) continue;
            const int dx = imgX - playerImgX, dz = imgY - playerImgY;
            const int distance2 = dx * dx + dz * dz;
            if (distance2 >= reach2) continue;
            if (distance2 > dither2 && ((imgX + imgY) & 1) == 0) continue;  // (the outer ring is dithered: every other pixel only)
            // (MapItem.update's averaging area starts at the map's centre in whole scales: (centre / scale + img - 64) * scale)
            const int wx = (map.centerX / scale + imgX - kMapPixels / 2) * scale;
            const int wz = (map.centerZ / scale + imgY - kMapPixels / 2) * scale;
            const int value = columnIndex(map, view, wx, wz, scale);
            if (value < 0 || map.at(imgX, imgY) == value) continue;
            map.set(imgX, imgY, static_cast<std::uint8_t>(value));
            ++written;
            changed = true;
        }
    }
    return written;
}

Image mapImage(const MapData& map) {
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
    return image;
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
