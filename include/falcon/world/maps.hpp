#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// The maps of a world: what MapItemSavedData keeps, per dimension, in the world's save.
//
// A map is 128 x 128 pixels whatever its scale is; a pixel at scale s covers a square of 2^s blocks a side, so a scale 0 map shows
// 128 x 128 blocks. A pixel is one byte: 0 for what the player has never seen, and otherwise an index into the map's own palette of
// colours (MapItemSavedData.colors, which the game packs as MapColor id * 4 + shade in the same byte). The colour of a pixel is the
// MapColor of the surface block there, shaded by how high the column stands against its neighbours.
//
// The item that carries a map says only which map it is (`map_id`; ItemStack::mapId here): the pixels are the world's, and they are
// shared by every copy of the map, which is what makes copying a map in a cartography table a copy of a picture that keeps growing.

// The picture a map is drawn at, in pixels a side.
inline constexpr int kMapPixels = 128;
// MapItemSavedData's scale: 0 to 4 (a scale 4 map shows 2048 x 2048 blocks).
inline constexpr int kMaxMapScale = 4;
// How many maps one dimension of a world may hold. The game has no such limit; a Falcon save should not be able to grow without end
// from a player who keeps making maps (each is 16 KB), so the store refuses to make more than this (MapStore::create returns null).
inline constexpr int kMaxMapsPerDimension = 256;
// How many colours a map's palette holds (a pixel is one byte, and 0 means "not explored").
inline constexpr int kMaxMapPalette = 255;
// The four shades MapColor makes of a colour, as the percentages of it the game's map table holds (MapColor.COLORS).
inline constexpr int kMapShades = 4;
[[nodiscard]] constexpr int mapShadePermille(int shade) {
    return shade == 0 ? 180 : shade == 1 ? 220 : shade == 2 ? 255 : 135;
}

// A colour at one of the four shades (MapColor's own table, which the game's map bytes index): the RGB scaled by the shade.
[[nodiscard]] std::uint32_t mapShaded(std::uint32_t rgb, int shade);

// One map: its id in its dimension, where it is, how far it is zoomed, whether it is locked, and its pixels.
struct MapData {
    int id = 0;
    int dimension = 0;  // 0 the Overworld, 1 the Nether, 2 the End
    int scale = 0;      // 0..kMaxMapScale
    bool locked = false;
    int holdStep = 0;  // MapItemSavedData.HoldingPlayer.step: the ticks the map has been held for (not saved; it starts again with the session)
    int centerX = 0, centerZ = 0;
    std::vector<std::uint8_t> pixels;             // kMapPixels * kMapPixels, row by row (z * kMapPixels + x); 0 not explored
    std::vector<std::uint32_t> palette{0};        // the shaded colours the pixels index; [0] is never drawn

    MapData();
    // A pixel, and a pixel set. Both are bounds-checked a side at a time: a coordinate off the picture reads as "not explored" and a write
    // there is dropped. (The zoom once wrote its picture with an index that ran past the end of this buffer, and a flat index would also let
    // x = kMapPixels wrap onto the next row, so neither is trusted.)
    [[nodiscard]] std::uint8_t at(int x, int z) const {
        if (!inside(x, z)) return 0;
        return pixels[static_cast<std::size_t>(offset(x, z))];
    }
    void set(int x, int z, std::uint8_t value) {
        if (!inside(x, z)) return;
        pixels[static_cast<std::size_t>(offset(x, z))] = value;
    }
    // The colour of a pixel, 0 (nothing) for one that has not been explored.
    [[nodiscard]] std::uint32_t colourAt(int x, int z) const {
        const std::uint8_t p = at(x, z);
        return p < palette.size() ? palette[p] : 0;
    }
    // How many pixels the player has seen.
    [[nodiscard]] int exploredPixels() const;
    // The byte a shaded colour is kept as in this map, adding it to the palette when it is new (the last entry is reused when the
    // palette is full: a map that has seen more than 255 colours has one wrong shade somewhere rather than growing a save).
    [[nodiscard]] std::uint8_t paletteIndex(std::uint32_t rgb);

private:
    [[nodiscard]] static bool inside(int x, int z) { return x >= 0 && x < kMapPixels && z >= 0 && z < kMapPixels; }
    [[nodiscard]] static std::ptrdiff_t offset(int x, int z) {
        return static_cast<std::ptrdiff_t>(z) * kMapPixels + static_cast<std::ptrdiff_t>(x);
    }
};

// What a map is filled from: the world as MapItem.update asks it. Every one of these may be left unset (a test), in which case that
// part of the rule is skipped.
struct MapView {
    std::function<Block(int, int, int)> blockAt;     // the block at a cell (Air past the edge of the world)
    std::function<int(int, int)> surfaceY;           // BlockGetter.getHeight(WORLD_SURFACE) - 1: the y of the highest block of a column
    std::function<bool(int, int)> loaded;            // the column's chunk is made: a map only keeps what has been explored
    std::function<std::uint32_t(Block)> mapColor;    // BlockState.getMapColor: the state's own colour, 0 for a block a map shows as nothing
    bool ceiling = false;                            // the dimension has a ceiling (the Nether): a map fills in half as far round the player
};

// MapItem.update: the picture of the 128 x 128 area around the map's centre at its scale, one pixel a block, taken from the surface of
// each column, coloured by the block's MapColor and shaded by how high the column stands against its four neighbours. A column whose
// chunk is not made leaves its pixel as it was, so a map fills in as the player explores it. How many pixels were written.
int updateMap(MapData& map, const MapView& view);

// MapItem.inventoryTick -> MapItem.update, for a map in one of the player's hands, once a tick. The holder's step (MapData::holdStep) goes
// up each tick, and only the columns of the picture whose x is that step's sixteenth are brought up to date, with a run of changed columns
// going on past it, and only those within reach of the player (128 / scale pixels, half that in a dimension with a ceiling). So a map
// fills in over the ticks it is held, not all at once. How many pixels were written.
int updateMapHeld(MapData& map, const MapView& view, double playerX, double playerZ);

// The map's picture as pixels, 128 x 128 RGBA: what the frame, the cartography window and the map's own texture show. An unexplored
// pixel is transparent, so the parchment (or the window) shows through where the player has not been.
[[nodiscard]] Image mapImage(const MapData& map);

// The maps of one dimension: MapItemSavedData's own table, by id, with the cap above. Saved with the dimension.
class MapStore {
public:
    [[nodiscard]] std::size_t size() const { return maps_.size(); }
    [[nodiscard]] bool empty() const { return maps_.empty(); }
    [[nodiscard]] MapData* find(int id);
    [[nodiscard]] const MapData* find(int id) const;
    // MapItemSavedData.createFresh: a blank map with the lowest id this dimension does not use, or null when it holds as many as it
    // may (kMaxMapsPerDimension).
    [[nodiscard]] MapData* create(int dimension, int centerX, int centerZ, int scale = 0);
    // The id a new map would get (what a lockstone of a test may want to know), or -1 when the world is full.
    [[nodiscard]] int nextId() const;
    // CartographyTableMenu's zoom: a new, blank map one scale further out, at the same place (MapItem.scaleMap makes it fresh, so the
    // picture is drawn again as the player holds it). Null when the map is at kMaxMapScale or the dimension is full.
    [[nodiscard]] MapData* zoomed(const MapData& source);
    // MapItem.lockMap: a new map with the same place, scale and picture, which is locked. The map it copies is left as it was, so the
    // copies of that map that were not put in the cartography table stay unlocked. Null when the dimension is full.
    [[nodiscard]] MapData* locked(const MapData& source);
    bool erase(int id);
    void clear() { maps_.clear(); }
    // In id order, for saving.
    [[nodiscard]] std::vector<MapData> all() const;
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& list);  // (a damaged entry is skipped; more than the cap are cut off)

private:
    [[nodiscard]] std::vector<MapData>::iterator lower(int id);
    std::vector<MapData> maps_;  // by id, ascending
};

// The reading of a map's `map_id` from an item's components text (a server's "minecraft:map_id": 12), -1 when it carries none. The
// map's own field (ItemStack::mapId) is what the client uses; this is where it comes from when a server hands a map out.
[[nodiscard]] int mapIdOfComponents(const std::string& components);

// ---------------------------------------------------------------------------------------------------------------
// The cartography table (CartographyTableMenu and CartographyTableScreen)

enum class CartographyOperation : std::uint8_t {
    None,   // the two slots make nothing
    Clone,  // a filled map and an empty map: a second copy of the same map (the two grow together, as one picture is the world's)
    Zoom,   // a filled map and paper: the same place one scale further out, a new map (blank, as the game makes it)
    Lock,   // a filled map and a glass pane: a locked copy of the map, which can never be zoomed again
};

struct CartographyResult {
    CartographyOperation operation = CartographyOperation::None;
    ItemStack result;  // what the result slot shows; empty when the two slots make nothing
};

// CartographyTableMenu.updateResult: `map` is the first slot, `addition` the second. A clone is the same map id again (a copy of the same
// picture); a zoom or a lock is a new map, made through `store` (so the result can carry its id). A locked map cannot be zoomed.
[[nodiscard]] CartographyResult cartographyResult(const ItemStack& map, const ItemStack& addition, MapStore& store);

}  // namespace falcon
