// What a mod may read and change of the player (game/mod_player.hpp), and the data it keeps for a world (world/world_save.hpp). No world is opened and no
// graphics card is needed: the parts that have rules of their own - what a health is clamped to, the inventory's add/remove/replace round trip, the caps on
// a mod's key/value store - are checked on their own, and the store is put through a save file more than once: as this Falcon writes it, as an older one
// wrote it (a version before there was any mod data at all), and as a later one might.
#include "falcon/game/mod_player.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/world_save.hpp"
#include "test_logic.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace falcon;

// A value of 2000 bytes: eight of them fill a mod's 16 KiB, and the ninth does not fit (a value is capped at 2048).
constexpr std::size_t kBlobBytes = 2000;

Item itemNamed(const char* name) { return itemRegistry().find(name).value_or(Item::Air); }

NbtTag dbl(double value) {
    NbtTag tag;
    tag.type = NbtTag::Type::Double;
    tag.real = value;
    return tag;
}

void writeBytes(const std::filesystem::path& file, const std::vector<unsigned char>& bytes) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// What a save read back holds, without an at() that throws when the check above it failed.
std::string storedValue(const WorldSave& save, const std::string& mod, const std::string& key) {
    const auto found = save.modData.find(mod);
    if (found == save.modData.end()) return "<no mod>";
    const auto entry = found->second.find(key);
    return entry == found->second.end() ? "<no key>" : entry->second;
}

std::size_t storedKeys(const WorldSave& save, const std::string& mod) {
    const auto found = save.modData.find(mod);
    return found == save.modData.end() ? 0 : found->second.size();
}

// An NBT document gzipped, which is what a save file was before the FALCONS2 form: the shape readWorldSave reads a world from an older Falcon in.
std::vector<unsigned char> legacySave(const NbtTag& root) { return gzipStored(serializeNbt(root, "")); }

void installMinimal() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry()));
}

}  // namespace

// The clamps: a health a mod asks for is what the game would allow (0 up to the maximum the effects give), and the saturation never sits above the bar.
void testModPlayerClamp() {
    using namespace falcon;
    LCHECK(clampPlayerHealth(20.0f, 20.0f) == 20.0f);
    LCHECK(clampPlayerHealth(0.0f, 20.0f) == 0.0f);
    LCHECK(clampPlayerHealth(-3.0f, 20.0f) == 0.0f);   // (less than nothing is dead, and a health never goes below it)
    LCHECK(clampPlayerHealth(25.0f, 20.0f) == 20.0f);  // (more than the maximum is the maximum)
    LCHECK(clampPlayerHealth(26.0f, 40.0f) == 26.0f);  // (health boost: the maximum is what the effects make it, not always twenty)
    LCHECK(clampPlayerHealth(4.0f, 0.0f) == 0.0f);     // (a maximum of nothing: an effect that went wrong, a hand-edited save)
    LCHECK(clampPlayerHealth(4.0f, -2.0f) == 0.0f);
    LCHECK(clampPlayerHealth(4.0f, std::numeric_limits<float>::quiet_NaN()) == 0.0f);

    LCHECK(clampPlayerSaturation(5.0f, 20) == 5.0f);
    LCHECK(clampPlayerSaturation(9.0f, 4) == 4.0f);   // (FoodData.setSaturation: never more than the food)
    LCHECK(clampPlayerSaturation(-1.0f, 20) == 0.0f);  // (and never below nothing)
    LCHECK(clampPlayerSaturation(5.0f, 0) == 0.0f);
    LCHECK(clampPlayerSaturation(5.0f, 42) == 5.0f);  // (a food bar above twenty is twenty)
}

// A stack in, a stack out: Inventory.add for what fits, what is left over coming back, and taking some of it out again.
void testModInventory() {
    using namespace falcon;
    installMinimal();
    const Item stone = itemNamed("stone");
    const Item dirt = itemNamed("dirt");
    LCHECK(stone != Item::Air && dirt != Item::Air && stone != dirt);

    Inventory inventory;
    // Ten stone goes in and nothing comes back; another fifty-four fills the same slot up to the stack size.
    LCHECK(modplayer::addToInventory(inventory, ItemStack(stone, 10)).isEmpty());
    LCHECK(modplayer::countInInventory(inventory, stone) == 10 && inventory.item(0).count == 10);
    LCHECK(modplayer::addToInventory(inventory, ItemStack(stone, 54)).isEmpty());
    LCHECK(inventory.item(0).count == 64 && modplayer::countInInventory(inventory, stone) == 64);
    // A stack bigger than a slot goes on into the next one, and what does not fit anywhere comes back with its count.
    LCHECK(modplayer::addToInventory(inventory, ItemStack(dirt, 70)).isEmpty());
    LCHECK(inventory.item(1).count == 64 && inventory.item(2).count == 6 && modplayer::countInInventory(inventory, dirt) == 70);

    Inventory full;
    for (int slot = 0; slot < Inventory::kMainSize; ++slot) full.item(slot) = ItemStack(stone, 64);
    const ItemStack leftover = modplayer::addToInventory(full, ItemStack(dirt, 5));
    LCHECK(leftover.is(dirt) && leftover.count == 5);  // (all 36 slots are full of stone: not one dirt went in)
    LCHECK(modplayer::countInInventory(full, dirt) == 0);

    // Creative (infinite materials) takes the whole stack, as Inventory.add does: nothing comes back although only the slots it had took any.
    Inventory creative;
    creative.infiniteMaterials = true;
    LCHECK(modplayer::addToInventory(creative, ItemStack(stone, 5000)).isEmpty());
    LCHECK(modplayer::countInInventory(creative, stone) == Inventory::kMainSize * 64);

    // Taking some out: the count is what was taken, and the inventory is what is left.
    Inventory take;
    LCHECK(modplayer::addToInventory(take, ItemStack(stone, 10)).isEmpty());
    ItemStack taken = modplayer::removeFromInventory(take, stone, 4);
    LCHECK(taken.is(stone) && taken.count == 4 && modplayer::countInInventory(take, stone) == 6);
    // More than is there: everything comes out, and the count says what there was.
    taken = modplayer::removeFromInventory(take, stone, 100);
    LCHECK(taken.is(stone) && taken.count == 6 && take.item(0).isEmpty() && modplayer::countInInventory(take, stone) == 0);
    // Nothing of that kind (or nothing asked for) is nothing taken.
    LCHECK(modplayer::removeFromInventory(take, stone, 3).isEmpty());
    LCHECK(modplayer::removeFromInventory(take, stone, 0).isEmpty());
    LCHECK(modplayer::removeFromInventory(take, Item::Air, 3).isEmpty());
    // The off hand is the player's to take from; the four slots they wear are not.
    Inventory odd;
    odd.item(Inventory::kOffhand) = ItemStack(stone, 3);
    odd.item(Inventory::kChest) = ItemStack(stone, 5);
    LCHECK(modplayer::countInInventory(odd, stone) == 3);  // (what is worn is not counted either)
    taken = modplayer::removeFromInventory(odd, stone, 8);
    LCHECK(taken.count == 3 && odd.offhand().isEmpty() && odd.item(Inventory::kChest).count == 5);

    // Replacing a slot gives back what was there; an empty stack empties it; a slot the inventory does not have changes nothing.
    Inventory swap;
    swap.item(3) = ItemStack(dirt, 7);
    const std::optional<ItemStack> previous = modplayer::replaceInventorySlot(swap, 3, ItemStack(stone, 2));
    LCHECK(previous.has_value() && previous->is(dirt) && previous->count == 7);
    LCHECK(swap.item(3).is(stone) && swap.item(3).count == 2);
    const std::optional<ItemStack> emptied = modplayer::replaceInventorySlot(swap, 3, ItemStack());
    LCHECK(emptied.has_value() && emptied->is(stone) && swap.item(3).isEmpty());
    LCHECK(!modplayer::replaceInventorySlot(swap, -1, ItemStack(stone, 1)).has_value());
    LCHECK(!modplayer::replaceInventorySlot(swap, Inventory::kSize, ItemStack(stone, 1)).has_value());
    LCHECK(swap.item(0).isEmpty());  // (neither of those put the stone anywhere)
}

// A mod's own key/value store for a world: what it keeps and gives back, the caps that keep one mod from bloating a save, and the store going through a
// save file - this Falcon's, one from before there was any mod data, and one from a Falcon that had changed the shape of it.
void testModWorldData() {
    using namespace falcon;
    installMinimal();

    ModWorldStore store;
    LCHECK(store.empty() && store.size("examplemod") == 0 && store.get("examplemod", "hut.x") == nullptr);
    LCHECK(store.set("examplemod", "hut.x", "128") == ModWorldStore::Result::Ok);
    LCHECK(store.set("examplemod", "hut.z", "-64") == ModWorldStore::Result::Ok);
    LCHECK(store.value("examplemod", "hut.x") == "128" && store.value("examplemod", "hut.z") == "-64");
    LCHECK(store.value("examplemod", "hut.y", "none") == "none");  // (a key it never kept)
    LCHECK(store.value("othermod", "hut.x", "none") == "none");
    LCHECK(store.keys("examplemod").size() == 2 && store.size("examplemod") == 2 && !store.empty());
    // Storing a key again replaces it, and does not count twice towards the caps.
    LCHECK(store.set("examplemod", "hut.x", "129") == ModWorldStore::Result::Ok);
    LCHECK(store.value("examplemod", "hut.x") == "129" && store.size("examplemod") == 2);
    LCHECK(store.remove("examplemod", "hut.z") && !store.remove("examplemod", "hut.z"));
    LCHECK(store.size("examplemod") == 1);
    store.clear("examplemod");
    LCHECK(store.size("examplemod") == 0 && store.keys("examplemod").empty() && store.empty());

    // What is refused: an empty mod id, an empty key, and a key or a value that is too long.
    LCHECK(store.set("", "k", "v") == ModWorldStore::Result::Refused);
    LCHECK(store.set("examplemod", "", "v") == ModWorldStore::Result::Refused);
    LCHECK(store.set(std::string(kMaxModDataModIdBytes + 1, 'm'), "k", "v") == ModWorldStore::Result::Refused);
    LCHECK(store.set("examplemod", std::string(kMaxModDataKeyBytes + 1, 'k'), "v") == ModWorldStore::Result::Refused);
    LCHECK(store.set("examplemod", "k", std::string(kMaxModDataValueBytes + 1, 'v')) == ModWorldStore::Result::Refused);
    LCHECK(store.empty());  // (none of those was stored)
    // ... and an empty value is a value: a mod may keep that.
    LCHECK(store.set("examplemod", "emptied", "") == ModWorldStore::Result::Ok && store.value("examplemod", "emptied").empty());
    store.clear("examplemod");

    // What fills up: a mod's bytes (eight of two thousand fill the sixteen thousand it may have, the ninth does not fit), its keys, the mods of a world.
    LCHECK(store.set("examplemod", "blob", std::string(kBlobBytes, 'a')) == ModWorldStore::Result::Ok);
    for (int i = 0; i < 7; ++i) {
        LCHECK(store.set("examplemod", "blob" + std::to_string(i), std::string(kBlobBytes, 'a')) == ModWorldStore::Result::Ok);
    }
    LCHECK(store.set("examplemod", "one_too_many", std::string(kBlobBytes, 'a')) == ModWorldStore::Result::Full);
    LCHECK(store.bytes("examplemod") <= kMaxModDataBytes && store.size("examplemod") == 8);
    ModWorldStore manyKeys;
    for (std::size_t i = 0; i < kMaxModDataKeys; ++i) LCHECK(manyKeys.set("m", "k" + std::to_string(i), "v") == ModWorldStore::Result::Ok);
    LCHECK(manyKeys.set("m", "one_more", "v") == ModWorldStore::Result::Full);
    ModWorldStore manyMods;
    for (std::size_t i = 0; i < kMaxModDataMods; ++i) LCHECK(manyMods.set("mod" + std::to_string(i), "k", "v") == ModWorldStore::Result::Ok);
    LCHECK(manyMods.set("one_more_mod", "k", "v") == ModWorldStore::Result::Full);

    // What was kept comes back out of a save file.
    ModWorldStore written;
    written.set("examplemod", "hut.x", "128");
    written.set("examplemod", "hut.z", "-64");
    written.set("examplemod", "hut.built", "1");
    written.set("othermod", "seen", "three pigs");
    WorldSave save;
    save.hasPlayer = true;
    save.player.x = 12.5;
    save.player.food = 17;
    save.modData = written.data();
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon-mod-data-test";
    std::filesystem::remove_all(dir);
    const std::filesystem::path file = dir / "falcon_save.dat";
    WorldEdits edits;
    LCHECK(writeWorldSave(file, save, edits, blockRegistry()).empty() && std::filesystem::exists(file));
    WorldSave loaded;
    WorldEdits loadedEdits;
    std::string error;
    LCHECK(readWorldSave(file, loaded, loadedEdits, blockRegistry(), error) && error.empty());
    LCHECK(loaded.modData.size() == 2);
    LCHECK(storedValue(loaded, "examplemod", "hut.x") == "128");
    LCHECK(storedValue(loaded, "examplemod", "hut.z") == "-64");
    LCHECK(storedValue(loaded, "examplemod", "hut.built") == "1");
    LCHECK(storedValue(loaded, "othermod", "seen") == "three pigs");
    LCHECK(storedKeys(loaded, "examplemod") == 3);
    LCHECK(loaded.hasPlayer && loaded.player.x == 12.5 && loaded.player.food == 17);  // (the rest of the save came back too)

    // A save from before there was any mod data (version 5: no "modData" at all) still loads, with nothing kept.
    const std::filesystem::path olderDir = dir / "older";
    std::filesystem::create_directories(olderDir);
    const std::filesystem::path olderFile = olderDir / "falcon_save.dat";
    {
        NbtTag root = NbtTag::compound();
        root.put("version", NbtTag::ofInteger(NbtTag::Type::Int, 5));
        NbtTag player = NbtTag::compound();
        player.put("x", dbl(4.5)).put("y", dbl(70.0)).put("z", dbl(-1.25));
        player.put("health", dbl(13.0)).put("food", NbtTag::ofInteger(NbtTag::Type::Int, 12));
        root.put("player", std::move(player));
        writeBytes(olderFile, legacySave(root));
    }
    WorldSave older;
    WorldEdits olderEdits;
    LCHECK(readWorldSave(olderFile, older, olderEdits, blockRegistry(), error) && error.empty());
    LCHECK(older.hasPlayer && older.player.x == 4.5 && older.player.y == 70.0 && older.player.z == -1.25);
    LCHECK(older.player.health == 13.0f && older.player.food == 12);
    LCHECK(older.modData.empty());

    // A blob written in a shape a later Falcon invented is left out whole rather than half read.
    const std::filesystem::path newerDir = dir / "newer";
    std::filesystem::create_directories(newerDir);
    const std::filesystem::path newerFile = newerDir / "falcon_save.dat";
    {
        NbtTag values = NbtTag::compound();
        values.put("hut.x", NbtTag::ofString("128"));
        NbtTag mods = NbtTag::compound();
        mods.put("examplemod", std::move(values));
        NbtTag modData = NbtTag::compound();
        modData.put("version", NbtTag::ofInteger(NbtTag::Type::Int, kModDataVersion + 1)).put("mods", std::move(mods));
        NbtTag root = NbtTag::compound();
        root.put("version", NbtTag::ofInteger(NbtTag::Type::Int, WorldSave::kVersion)).put("modData", std::move(modData));
        writeBytes(newerFile, legacySave(root));
    }
    WorldSave newer;
    WorldEdits newerEdits;
    LCHECK(readWorldSave(newerFile, newer, newerEdits, blockRegistry(), error) && error.empty());
    LCHECK(newer.modData.empty());

    // What a file carries past the caps is cut down to them as it is read: a value over the limit and a key over the limit are dropped, the rest is kept.
    const std::filesystem::path bigDir = dir / "big";
    std::filesystem::create_directories(bigDir);
    const std::filesystem::path bigFile = bigDir / "falcon_save.dat";
    {
        NbtTag values = NbtTag::compound();
        values.put("fits", NbtTag::ofString(std::string(kMaxModDataValueBytes, 'a')));
        values.put("too_big", NbtTag::ofString(std::string(kMaxModDataValueBytes + 1, 'a')));
        values.put(std::string(kMaxModDataKeyBytes + 1, 'k'), NbtTag::ofString("v"));
        NbtTag mods = NbtTag::compound();
        mods.put("examplemod", std::move(values));
        NbtTag modData = NbtTag::compound();
        modData.put("version", NbtTag::ofInteger(NbtTag::Type::Int, kModDataVersion)).put("mods", std::move(mods));
        NbtTag root = NbtTag::compound();
        root.put("version", NbtTag::ofInteger(NbtTag::Type::Int, WorldSave::kVersion)).put("modData", std::move(modData));
        writeBytes(bigFile, legacySave(root));
    }
    WorldSave big;
    WorldEdits bigEdits;
    LCHECK(readWorldSave(bigFile, big, bigEdits, blockRegistry(), error) && error.empty());
    LCHECK(big.modData.size() == 1 && storedKeys(big, "examplemod") == 1);
    LCHECK(storedValue(big, "examplemod", "fits").size() == kMaxModDataValueBytes);
    LCHECK(storedValue(big, "examplemod", "too_big") == "<no key>");

    // The store takes a save's own form back: that is what a dimension hands over when the player travels away and comes back.
    ModWorldStore round;
    round.load(big.modData);
    LCHECK(round.size("examplemod") == 1 && round.value("examplemod", "fits").size() == kMaxModDataValueBytes);
    std::filesystem::remove_all(dir);
}
