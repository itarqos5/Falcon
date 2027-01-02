#include "test_logic.hpp"

#include "falcon/world/block_containers.hpp"
#include "falcon/world/chunk.hpp"  // (kMinY: a column of nothing)
#include "falcon/world/books.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/maps.hpp"
#include "falcon/world/recipes.hpp"

#include <cmath>
#include <string>
#include <vector>

// The maps, the books and the crafter (world/maps.hpp, world/books.hpp, world/block_containers.hpp): the rule a map fills in by, the
// shades and colours it keeps, the zoom a cartography table makes and the three things it can do with a map; a book's pages through the
// save and through the components a server writes them in; the lectern's page turns and the signal a comparator reads; and the recipe a
// crafter makes of its grid on a pulse. No world, no window and no graphics card.

namespace {

falcon::ItemStack item(const char* name, int count = 1) {
    using namespace falcon;
    const auto found = itemRegistry().find(name);
    return found && *found != Item::Air ? ItemStack(*found, count) : ItemStack();
}

}  // namespace

void testMapsAndBooks() {
    using namespace falcon;
    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry()));

    // ---- MapColor's four shades: the game's own table (180, 220, 255 and 135 percent of the block's colour) ----
    LCHECK(mapShaded(0x808080u, 2) == 0x808080u);   // the middle shade is the colour itself
    LCHECK(mapShaded(0xFFFFFFu, 0) == 0xB4B4B4u);   // 180 / 255 of every channel
    LCHECK(mapShaded(0xFFFFFFu, 1) == 0xDCDCDCu);   // 220 / 255
    LCHECK(mapShaded(0xFFFFFFu, 3) == 0x878787u);   // 135 / 255

    // ---- MapItem.update: one pixel a block round the map's centre, the colour of the block's surface, shaded by its height ----
    {
        MapStore store;
        MapData* map = store.create(0, 0, 0);
        LCHECK(map != nullptr);
        LCHECK(map->pixels.size() == static_cast<std::size_t>(kMapPixels) * kMapPixels);
        LCHECK(map->exploredPixels() == 0);  // (a new map is blank)
        const Block stone = *blockRegistry().find("stone");
        const Block water = *blockRegistry().find("water");
        // A flat floor of stone at y = 63, and a lake of water in the west half.
        MapView view;
        view.loaded = [](int, int) { return true; };
        view.surfaceY = [](int, int z) { return z == 40 ? kMinY - 1 : 63; };  // (one column of nothing, to see it left alone)
        view.blockAt = [water, stone](int x, int, int) { return x < -40 ? water : stone; };
        view.mapColor = [](Block b) { return blockRegistry().state(b).mapColor; };
        const int written = updateMap(*map, view);
        LCHECK(written > 0);
        LCHECK(map->exploredPixels() > 0);
        // The pixel in the middle is the surface block's colour at the middle shade (the neighbours are level with it).
        const std::uint32_t grey = blockRegistry().state(stone).mapColor;
        LCHECK(grey == 7368816u);
        LCHECK(map->colourAt(kMapPixels / 2, kMapPixels / 2) == mapShaded(grey, 1));
        // Water keeps its own, darker colour (the game's MapColor.WATER: 0x4040FF). Its shade is its depth, not its height: this lake goes down
        // to the bottom of the world, far past the 0.9 step, so it is in the dark shade.
        LCHECK(blockRegistry().state(water).mapColor == 4210943u);
        LCHECK(map->colourAt(10, 64) == mapShaded(4210943u, 0));
        // The column with nothing in it (world z = 40, so pixel row 64 + 40) was left as it was: not explored.
        LCHECK(map->at(kMapPixels / 2, kMapPixels / 2 + 40) == 0);
    }

    // ---- the shading: a column higher than its neighbours is brighter, a lower one darker ----
    {
        MapStore store;
        MapData* map = store.create(0, 0, 0);
        const Block stone = *blockRegistry().find("stone");
        MapView view;
        view.surfaceY = [](int x, int z) {
            if (x == 0 && z == 0) return 70;  // the middle column stands six blocks up
            return 64;
        };
        view.blockAt = [stone](int, int, int) { return stone; };
        view.mapColor = [](Block b) { return blockRegistry().state(b).mapColor; };
        updateMap(*map, view);
        const std::uint32_t grey = blockRegistry().state(stone).mapColor;
        LCHECK(map->colourAt(kMapPixels / 2, kMapPixels / 2) == mapShaded(grey, 2));  // the bright shade
        // The column just south of it stands below the tall one north of it (MapItem.update measures a pixel against the one above it), so it is
        // in shadow. The column east of it is level with the one north of it: the middle shade.
        LCHECK(map->colourAt(kMapPixels / 2, kMapPixels / 2 + 1) == mapShaded(grey, 0));
        LCHECK(map->colourAt(kMapPixels / 2 + 1, kMapPixels / 2) == mapShaded(grey, 1));
        // A column far from it is level with all four of its neighbours: the middle shade.
        LCHECK(map->colourAt(0, 0) == mapShaded(grey, 1));
        // A column that is lower than its neighbours is in shadow.
        MapStore store2;
        MapData* pit = store2.create(0, 0, 0);
        view.surfaceY = [](int x, int z) { return (x == 0 && z == 0) ? 50 : 64; };
        updateMap(*pit, view);
        LCHECK(pit->colourAt(kMapPixels / 2, kMapPixels / 2) == mapShaded(grey, 0));
    }

    // ---- a pixel in a chunk that is not made is left as it was (a map only gains what the player has explored) ----
    {
        MapStore store;
        MapData* map = store.create(0, 0, 0);
        const Block stone = *blockRegistry().find("stone");
        MapView view;
        view.loaded = [](int x, int) { return x < 0; };  // (the west half only)
        view.surfaceY = [](int, int) { return 64; };
        view.blockAt = [stone](int, int, int) { return stone; };
        view.mapColor = [](Block b) { return blockRegistry().state(b).mapColor; };
        updateMap(*map, view);
        LCHECK(map->at(0, 0) != 0);                         // west of the centre: written
        LCHECK(map->at(kMapPixels - 1, 0) == 0);               // east of it: not
        LCHECK(map->exploredPixels() == (kMapPixels / 2) * kMapPixels);
    }

    // ---- the store: the lowest free id, the cap, and a map of a locked kind kept where it was ----
    {
        MapStore store;
        LCHECK(store.nextId() == 0);
        MapData* first = store.create(0, 100, 200);
        LCHECK(first != nullptr && first->id == 0 && first->centerX == 100 && first->centerZ == 200);
        first->locked = true;
        MapData* second = store.create(0, 0, 0);
        LCHECK(second != nullptr && second->id == 1);
        LCHECK(store.size() == 2 && store.find(0) != nullptr && store.find(0)->locked);
        LCHECK(store.erase(0) && store.find(0) == nullptr);
        LCHECK(store.create(0, 0, 0)->id == 0);  // (the id that was freed is used again)
        // The cap: a world holds kMaxMapsPerDimension maps, and then makes no more.
        MapStore full;
        for (int i = 0; i < kMaxMapsPerDimension; ++i) LCHECK(full.create(0, 0, 0) != nullptr);
        LCHECK(full.size() == static_cast<std::size_t>(kMaxMapsPerDimension));
        LCHECK(full.create(0, 0, 0) == nullptr);
        LCHECK(full.nextId() == -1);
    }

    // ---- the cartography table's three rules: a copy of the same map, a zoom to a new one, and a lock ----
    {
        MapStore store;
        MapData* map = store.create(0, 0, 0);
        LCHECK(map != nullptr);
        const Block stone = *blockRegistry().find("stone");
        MapView view;
        view.surfaceY = [](int, int) { return 64; };
        view.blockAt = [stone](int, int, int) { return stone; };
        view.mapColor = [](Block b) { return blockRegistry().state(b).mapColor; };
        updateMap(*map, view);
        ItemStack held = item("filled_map");
        held.mapId = map->id;

        // With nothing, or something that is not one of the three: nothing is made.
        LCHECK(cartographyResult(ItemStack(), item("map"), store).operation == CartographyOperation::None);
        LCHECK(cartographyResult(held, ItemStack(), store).operation == CartographyOperation::None);
        LCHECK(cartographyResult(held, item("dirt"), store).operation == CartographyOperation::None);
        LCHECK(cartographyResult(item("filled_map"), item("map"), store).operation == CartographyOperation::None);  // (no map id: not a map of this world)

        // A copy: the same map id, so both copies show (and grow) one picture.
        const CartographyResult copy = cartographyResult(held, item("map"), store);
        LCHECK(copy.operation == CartographyOperation::Clone);
        LCHECK(copy.result.type().name == "filled_map" && copy.result.count == 2 && copy.result.mapId == map->id);  // (copyWithCount(2))
        LCHECK(store.size() == 1);  // (a copy makes no new map data)

        // A zoom: a new, blank map one scale further out at the same place (MapItem.scaleMap makes it fresh, not a copy of the picture).
        const CartographyResult zoom = cartographyResult(held, item("paper"), store);
        LCHECK(zoom.operation == CartographyOperation::Zoom);
        map = store.find(held.mapId);  // (the zoom's new entry may have moved the store's list)
        LCHECK(map != nullptr);
        if (map == nullptr) return;
        LCHECK(zoom.result.mapId != map->id);
        const MapData* scaled = store.find(zoom.result.mapId);
        LCHECK(scaled != nullptr && scaled->scale == 1 && scaled->centerX == map->centerX);
        LCHECK(scaled->exploredPixels() == 0);  // (blank until the player holds it)
        LCHECK(scaled->colourAt(kMapPixels / 4, kMapPixels / 4) == 0);
        // Every pixel of the whole picture is in bounds both ways round: a map set and read at its last pixel, and off it, is safe.
        {
            MapData probe;
            probe.set(0, 0, 7);
            probe.set(kMapPixels - 1, kMapPixels - 1, 9);
            probe.set(kMapPixels, 0, 11);   // (off the picture: dropped, not written past the end)
            probe.set(0, kMapPixels, 11);
            probe.set(-1, 0, 11);
            LCHECK(probe.at(0, 0) == 7 && probe.at(kMapPixels - 1, kMapPixels - 1) == 9);
            LCHECK(probe.at(kMapPixels, 0) == 0 && probe.at(0, kMapPixels) == 0 && probe.at(-1, 0) == 0);
            LCHECK(probe.exploredPixels() == 2);
        }

        // A locked map cannot be zoomed any more, but it can still be copied (a copy of a locked map is locked too). The store's list may
        // have moved when the zoom made its map, so the map is found again rather than kept from before.
        map = store.find(held.mapId);
        LCHECK(map != nullptr);
        if (map != nullptr) map->locked = true;
        LCHECK(cartographyResult(held, item("paper"), store).operation == CartographyOperation::None);
        LCHECK(cartographyResult(held, item("map"), store).operation == CartographyOperation::Clone);
        LCHECK(cartographyResult(held, item("glass_pane"), store).operation == CartographyOperation::None);  // (already locked: nothing to lock)
        // A map that is not locked can be, and the lock is a locked copy with an id of its own (the map it copies stays as it was).
        if (map != nullptr) map->locked = false;
        const std::size_t before = store.size();
        const CartographyResult lock = cartographyResult(held, item("glass_pane"), store);
        LCHECK(lock.operation == CartographyOperation::Lock);
        LCHECK(lock.result.mapId != held.mapId && store.size() == before + 1);
        map = store.find(held.mapId);
        LCHECK(map != nullptr && !map->locked);
        const MapData* lockedCopy = store.find(lock.result.mapId);
        LCHECK(lockedCopy != nullptr && lockedCopy->locked && lockedCopy->scale == map->scale);
        // A map at the last scale cannot be zoomed either.
        if (map != nullptr) {
            map->locked = false;
            map->scale = kMaxMapScale;
        }
        LCHECK(cartographyResult(held, item("paper"), store).operation == CartographyOperation::None);
    }

    // ---- a map's picture: 128 x 128 RGBA, an unexplored pixel transparent ----
    {
        MapStore store;
        MapData* map = store.create(0, 0, 0);
        map->set(3, 4, map->paletteIndex(0x336699u));
        const Image picture = mapImage(*map);
        LCHECK(picture.width == kMapPixels && picture.height == kMapPixels);
        const std::size_t at = (4 * kMapPixels + 3) * 4;
        LCHECK(picture.rgba[at] == 0x33 && picture.rgba[at + 1] == 0x66 && picture.rgba[at + 2] == 0x99 && picture.rgba[at + 3] == 255);
        LCHECK(picture.rgba[0 + 3] == 0);  // (nothing seen there: transparent)
    }

    // ---- the maps of a world through the save: the pixels, the palette, where each map is, and its lock ----
    {
        MapStore store;
        MapData* map = store.create(1, -500, 700, 2);
        map->locked = true;
        map->set(5, 6, map->paletteIndex(0x102030u));
        const NbtTag tag = store.toNbt();
        MapStore loaded;
        loaded.fromNbt(tag);
        const MapData* back = loaded.find(map->id);
        LCHECK(back != nullptr);
        if (back != nullptr) {
            LCHECK(back->dimension == 1 && back->centerX == -500 && back->centerZ == 700 && back->scale == 2 && back->locked);
            LCHECK(back->colourAt(5, 6) == 0x102030u);
            LCHECK(back->exploredPixels() == 1);
        }
    }

    // ---- a book: its pages, its title and its author through the save ----
    {
        BookContent book;
        book.present = true;
        book.title = "Field Notes";
        book.author = "Steve";
        book.generation = BookGeneration::CopyOfCopy;
        book.pages.push_back(parseLegacyFormatting("The first page."));
        book.pages.push_back(parseLegacyFormatting("\xC2\xA7" "cA red page\xC2\xA7" "r, and plain words."));
        LCHECK(bookGenerationKey(book.generation) == std::string("book.generation.2"));
        const BookContent back = bookFromNbt(bookToNbt(book));
        LCHECK(back.present && back.title == "Field Notes" && back.author == "Steve" && back.generation == BookGeneration::CopyOfCopy);
        LCHECK(back.pageCount() == 2);
        LCHECK(plainPage(back, 0) == "The first page.");
        LCHECK(plainPage(back, 1) == "A red page, and plain words.");
        // The colour of the page's second run survives the round trip.
        LCHECK(back.pages[1].size() >= 2 && back.pages[1][0].hasColor && back.pages[1][0].rgb == 0xFF5555u);
    }

    // ---- the components a server writes a book in: read back with the pages and their colours ----
    {
        ItemStack stack = item("written_book");
        stack.components =
            "{\"minecraft:written_book_content\":{\"pages\":[{\"text\":\"Hello\"},[\"plain\",{\"text\":\" red\",\"color\":\"#ff0000\"}]],"
            "\"title\":{\"raw\":\"A Book\"},\"author\":\"Alex\",\"generation\":1,\"resolved\":true}}";
        LCHECK(readBookComponents(stack));
        LCHECK(stack.book.present && stack.book.title == "A Book" && stack.book.author == "Alex");
        LCHECK(stack.book.generation == BookGeneration::Copy);
        LCHECK(stack.book.pageCount() == 2);
        LCHECK(plainPage(stack.book, 0) == "Hello");
        LCHECK(plainPage(stack.book, 1) == "plain red");
        LCHECK(stack.book.pages[1].size() == 2 && stack.book.pages[1][1].rgb == 0xFF0000u);
        // The same content written back by this client reads the same way.
        const std::string written = writtenBookComponents(stack.book);
        ItemStack again = item("written_book");
        again.components = written;
        LCHECK(readBookComponents(again));
        LCHECK(again.book.title == "A Book" && again.book.pageCount() == 2 && plainPage(again.book, 1) == "plain red");
        // A stack with nothing in its components has no book content.
        ItemStack plain = item("written_book");
        LCHECK(!readBookComponents(plain) && !plain.book.present);
    }

    // ---- a writable book signed into a written one ----
    {
        ItemStack writable = item("writable_book");
        writable.book.present = true;
        writable.book.pages.push_back(parseLegacyFormatting("A page typed here."));
        writable.book.pages.push_back(parseLegacyFormatting("And a second one."));
        writable.components = writableBookComponents(writable.book.pages);
        const ItemStack written = signedBook(writable, "My Book", "Steve");
        LCHECK(written.type().name == "written_book");
        LCHECK(written.book.present && written.book.title == "My Book" && written.book.author == "Steve");
        LCHECK(written.book.generation == BookGeneration::Original);
        LCHECK(written.book.pageCount() == 2 && plainPage(written.book, 0) == "A page typed here.");
        LCHECK(!written.components.empty());  // (the components say what is written in it, as the game's do)
        LCHECK(isBookStack(written) && isBookStack(writable));
        LCHECK(!isBookStack(item("book")));  // (a plain book is not a lectern's book)
    }

    // ---- the lectern: the page, its signal, and the page turns ----
    {
        LCHECK(lecternSignal(0, 1) == 15);   // (a one-page book is read at once)
        LCHECK(lecternSignal(0, 0) == 0);    // (no book at all)
        LCHECK(lecternSignal(0, 2) == 1);
        LCHECK(lecternSignal(1, 2) == 15);
        LCHECK(lecternSignal(0, 15) == 1);
        LCHECK(lecternSignal(7, 15) == 8);
        LCHECK(lecternSignal(14, 15) == 15);
        LCHECK(lecternSignal(99, 15) == 15);  // (clamped)
        LCHECK(lecternPageTurned(0, 3, -1) == 0);   // (the first page cannot be passed)
        LCHECK(lecternPageTurned(0, 3, 1) == 1);
        LCHECK(lecternPageTurned(2, 3, 1) == 2);    // (nor the last)
        BookContent empty;
        LCHECK(lecternPageCount(empty) == 0);
        BookContent one;
        one.present = true;
        LCHECK(lecternPageCount(one) == 1);  // (a book whose data left no page still has the one page a window opens on)
    }

    // ---- the crafter: its grid crafts on a pulse, the switched-off slots left out ----
    {
        auto recipes = RecipeManager::makeMinimal(itemRegistry());
        BlockStorage crafter(StorageKind::Crafter);
        LCHECK(crafter.items.size() == 9);
        // Oak planks from an oak log (the minimal table's own recipe): one ingredient in, four out.
        crafter.items.item(4) = item("oak_log", 2);
        const CrafterCraft first = craftFromGrid(crafter, recipes.get());
        LCHECK(first.made);
        LCHECK(first.result.type().name == "oak_planks" && first.result.count == 4);
        LCHECK(crafter.items.item(4).count == 1);  // (one of the ingredient went)
        LCHECK(!crafter.items.item(4).isEmpty());
        const CrafterCraft again = craftFromGrid(crafter, recipes.get());
        LCHECK(again.made && crafter.items.item(4).isEmpty());  // (the last log went this time)
        LCHECK(!craftFromGrid(crafter, recipes.get()).made);    // (nothing left: nothing made)
        crafter.items.item(0) = item("oak_log", 1);
        LCHECK(craftFromGrid(crafter, recipes.get()).made);
        // A slot whose switch is off takes no part: an empty grid makes nothing.
        crafter.items.item(0) = item("oak_log", 1);
        setCrafterSlotEnabled(crafter.crafter, 0, false);
        LCHECK(!crafterSlotEnabled(crafter.crafter, 0) && crafterSlotEnabled(crafter.crafter, 1));
        LCHECK(crafter.crafter.disabled == 1);
        LCHECK(!craftFromGrid(crafter, recipes.get()).made);
        setCrafterSlotEnabled(crafter.crafter, 0, true);
        LCHECK(craftFromGrid(crafter, recipes.get()).made);
        // Something that is not a crafter crafts nothing at all.
        BlockStorage chest(StorageKind::Chest);
        chest.items.item(0) = item("oak_log", 1);
        LCHECK(!craftFromGrid(chest, recipes.get()).made);
    }

    // ---- a map id out of a server's components, and a filled map's own field ----
    {
        LCHECK(mapIdOfComponents("{\"minecraft:map_id\": 7}") == 7);
        LCHECK(mapIdOfComponents("map_id:12") == 12);
        LCHECK(mapIdOfComponents("{\"minecraft:custom_name\":\"x\"}") == -1);
        LCHECK(mapIdOfComponents("") == -1);
        LCHECK(ItemStack(item("filled_map")).mapId == -1);  // (an item with no map id shows no map)
    }
}
