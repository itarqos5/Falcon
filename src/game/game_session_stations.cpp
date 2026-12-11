#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/item_names.hpp"
#include "falcon/assets/image.hpp"
#include "falcon/gfx/texture_manager.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/text/language.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/stations.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

// GameSession: the work stations other than the anvil, the enchanting table and the brewing stand — the stonecutter, the loom, the grindstone, the
// smithing table, the cartography table (whose window needs a map's own data, which Falcon keeps none of) and the beacon. Their windows are
// RemoteMenus and the rules are in world/stations.cpp; this is the click that opens each one, what the window shows as its slots change, what
// taking the result spends, and what a beacon's pyramid and powers do to the player.

namespace falcon {

using namespace session;

namespace {

// The language keys of the windows the game puts over each picture.
constexpr const char* kStonecutterTitle = "container.stonecutter";
constexpr const char* kLoomTitle = "container.loom";
constexpr const char* kGrindstoneTitle = "container.grindstone_title";
constexpr const char* kSmithingTitle = "container.upgrade";
constexpr const char* kBeaconTitle = "container.beacon";

// "minecraft:bricks" -> "bricks": the picture of a banner pattern is named without its namespace.
std::string_view withoutNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

bool hasItemNamed(const Inventory& inventory, std::uint16_t item) {
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        const ItemStack& stack = inventory.item(slot);
        if (!stack.isEmpty() && itemId(stack.item) == item) return true;
    }
    return false;
}

// Takes one of an item out of the player's own slots: the loom spends the pattern item the chosen pattern needs (from the slot if it is there,
// else from wherever in the inventory it is).
bool takeOneFromInventory(Inventory& inventory, std::uint16_t item) {
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        ItemStack& stack = inventory.item(slot);
        if (stack.isEmpty() || itemId(stack.item) != item) continue;
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        return true;
    }
    return false;
}

}  // namespace

// The recipes and patterns the windows need. They are read from the game's files on the loading thread at start-up (with the recipes, as they are the
// same few thousand small files) and installed there; a window opened before that finds none, and says so.
const StationData* GameSession::stationData() {
    if (!stationData_) stationData_ = currentStationData();
    return stationData_.get();
}

// ---------------------------------------------------------------------------------------------------------------
// The stonecutter

// StonecutterBlock.useWithoutItem: the item on the left, the recipes it can be cut by on the right, and no experience for any of them.
bool GameSession::openStonecutter(int x, int y, int z) {
    if (stationData() == nullptr) return false;
    const std::array<int, 3> pos = {x, y, z};
    stonecuttingRecipe_.clear();
    openLocalMenu(RemoteMenuKind::Stonecutter, 0, nullptr, true, services_.language.get(kStonecutterTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->onSlotsChanged = [this] { updateStonecutterResult(); };
    menu->onRecipeSelected = [this](int index) { chooseStonecutterRecipe(index); };
    menu->onCutterTaken = [this] { takeStonecutterResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        stonecuttingRecipe_.clear();
    };
    updateStonecutterResult();
    falcon::log::line("stonecutter at %d %d %d\n", x, y, z);  // (a test aid: what the window opened)
    return true;
}

// StonecutterMenu.slotsChanged: the list is the recipes that take what is in the input slot; the chosen one (by its id, so that it survives the
// list being worked out again) puts what it makes in the result slot.
void GameSession::updateStonecutterResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localStonecutter()) return;
    const StationData* data = stationData();
    menu->cutterResults.clear();
    menu->cutterSelected = -1;
    if (data != nullptr) {
        const std::vector<const StonecuttingRecipe*> list = data->stonecuttingFor(menu->slot(0).getItem().item);
        for (int i = 0; i < static_cast<int>(list.size()); ++i) {
            menu->cutterResults.push_back(list[static_cast<std::size_t>(i)]->result);
            if (!stonecuttingRecipe_.empty() && list[static_cast<std::size_t>(i)]->id == stonecuttingRecipe_) menu->cutterSelected = i;
        }
        if (menu->cutterSelected < 0) stonecuttingRecipe_.clear();  // (what it was chosen for is gone)
    }
    const StonecuttingRecipe* recipe = stationData() != nullptr && !stonecuttingRecipe_.empty() ? stationData()->stonecuttingById(stonecuttingRecipe_) : nullptr;
    menu->setCutterResult(recipe != nullptr ? recipe->result : ItemStack());
}

void GameSession::chooseStonecutterRecipe(int index) {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || data == nullptr || !menu->localStonecutter()) return;
    const std::vector<const StonecuttingRecipe*> list = data->stonecuttingFor(menu->slot(0).getItem().item);
    if (index < 0 || index >= static_cast<int>(list.size())) return;
    stonecuttingRecipe_ = list[static_cast<std::size_t>(index)]->id;
    menu->cutterSelected = index;
    menu->setCutterResult(list[static_cast<std::size_t>(index)]->result);
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.stonecutter.select_recipe", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
    falcon::log::line("stonecutter: %s -> %s (%d level(s) no cost)\n", menu->slot(0).getItem().type().name.c_str(),
                      list[static_cast<std::size_t>(index)]->result.type().name.c_str(), menu->slot(0).getItem().count);
}

// StonecutterMenu's result slot onTake: one of the input is used up, and what is left of it is cut again by the same recipe.
void GameSession::takeStonecutterResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localStonecutter()) return;
    ItemStack& input = menu->slot(0).getItem();
    input.shrink(1);
    if (input.isEmpty()) input = ItemStack();
    menu->slot(0).setChanged();
    updateStonecutterResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.stonecutter.take_result", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The loom

// LoomBlock.useWithoutItem: the banner, the dye and the pattern item on the left, the pattern list in the middle and the patterned banner on the right.
bool GameSession::openLoom(int x, int y, int z) {
    if (stationData() == nullptr) return false;
    const std::array<int, 3> pos = {x, y, z};
    loomPattern_.clear();
    openLocalMenu(RemoteMenuKind::Loom, 0, nullptr, true, services_.language.get(kLoomTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    const StationData* data = stationData();
    menu->isBannerItem = [data](const ItemStack& stack) { return !stack.isEmpty() && data->isBanner(stack.item); };
    menu->isLoomDyeItem = [data](const ItemStack& stack) { return !stack.isEmpty() && data->isLoomDye(stack.item); };
    menu->isPatternItem = [data](const ItemStack& stack) { return !stack.isEmpty() && data->isPatternItem(stack.item); };
    menu->onSlotsChanged = [this] { updateLoomResult(); };
    menu->onPatternSelected = [this](int index) { chooseLoomPattern(index); };
    menu->onLoomTaken = [this] { takeLoomResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        loomPattern_.clear();
        if (RemoteMenu* closed = remoteMenu_.get()) {
            closed->isBannerItem = nullptr;
            closed->isLoomDyeItem = nullptr;
            closed->isPatternItem = nullptr;
        }
    };
    updateLoomResult();
    falcon::log::line("loom at %d %d %d: %zu pattern(s)\n", x, y, z, stationData()->bannerPatterns().size());
    return true;
}

// LoomMenu.slotsChanged and the pattern list: the patterns this player may pick are the ones of #minecraft:banner_pattern/no_item_required and the
// ones of the pattern items they carry (the game lists exactly those, so a pattern whose item they do not have is not offered).
void GameSession::updateLoomResult() {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || data == nullptr || !menu->localLoom()) return;
    const auto has = [this](Item item) { return hasItemNamed(inventory_, itemId(item)); };
    menu->loomChoices.clear();
    menu->loomSelected = -1;
    for (const BannerPattern& pattern : data->bannerPatterns()) {
        // What the game's window offers: the patterns of #minecraft:banner_pattern/no_item_required, and the ones whose item the player carries (in
        // the pattern slot or anywhere in the inventory).
        const bool carried = pattern.item != 0 && has(static_cast<Item>(pattern.item));
        const bool inSlot = pattern.item != 0 && menu->slot(2).hasItem() && itemId(menu->slot(2).getItem().item) == pattern.item;
        if (!pattern.noItemRequired && !carried && !inSlot) continue;
        RemoteMenu::PatternChoice choice;
        choice.id = pattern.id;
        choice.assetId = std::string(withoutNamespace(pattern.assetId));
        choice.nameKey = pattern.translationKey;
        choice.unlocked = true;
        if (choice.id == loomPattern_) menu->loomSelected = static_cast<int>(menu->loomChoices.size());
        menu->loomChoices.push_back(std::move(choice));
    }
    if (menu->loomSelected < 0) loomPattern_.clear();
    const BannerPattern* pattern = loomPattern_.empty() ? nullptr : data->bannerPattern(loomPattern_);
    const std::optional<LoomResult> made = pattern != nullptr ? loomResult(menu->slot(0).getItem(), menu->slot(1).getItem(), *pattern, itemRegistry()) : std::nullopt;
    if (made) {
        menu->setLoomResult(made->stack, services_.language.get(made->nameKey));
        falcon::log::line("loom: %s + %s + %s -> %s\n", menu->slot(0).getItem().type().name.c_str(), menu->slot(1).getItem().type().name.c_str(),
                          pattern->id.c_str(), services_.language.get(made->nameKey).c_str());  // (a test aid: what the three slots made)
    } else {
        menu->setLoomResult(ItemStack(), std::string());
    }
}

void GameSession::chooseLoomPattern(int index) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localLoom() || index < 0 || index >= static_cast<int>(menu->loomChoices.size())) return;
    loomPattern_ = menu->loomChoices[static_cast<std::size_t>(index)].id;
    menu->loomSelected = index;
    updateLoomResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.loom.select_pattern", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// LoomMenu's result slot onTake: a banner, a dye, and, when the chosen pattern is not one the game gives away, one of its items.
void GameSession::takeLoomResult() {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || data == nullptr || !menu->localLoom()) return;
    const BannerPattern* pattern = loomPattern_.empty() ? nullptr : data->bannerPattern(loomPattern_);
    if (pattern == nullptr) return;
    for (int slot = 0; slot < 2; ++slot) {
        ItemStack& stack = menu->slot(slot).getItem();
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        menu->slot(slot).setChanged();
    }
    if (!pattern->noItemRequired && pattern->item != 0) {
        ItemStack& patternStack = menu->slot(2).getItem();
        if (!patternStack.isEmpty() && itemId(patternStack.item) == pattern->item) {
            patternStack.shrink(1);
            if (patternStack.isEmpty()) patternStack = ItemStack();
            menu->slot(2).setChanged();
        } else {
            takeOneFromInventory(inventory_, pattern->item);  // (the game takes it from the pattern slot; a player who only carries it has it spent anyway)
        }
    }
    updateLoomResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.loom.take_result", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The grindstone

// GrindstoneBlock.useWithoutItem: two things ground into one, which loses its (non-curse) enchantments and is paid for in experience.
bool GameSession::openGrindstone(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    openLocalMenu(RemoteMenuKind::Grindstone, 0, nullptr, true, services_.language.get(kGrindstoneTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->onSlotsChanged = [this] { updateGrindstoneResult(); };
    menu->onGrindstoneTaken = [this] { takeGrindstoneResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
    };
    (void)enchantments();  // (read here, so the log says whether the game's enchantment files are there)
    updateGrindstoneResult();
    falcon::log::line("grindstone at %d %d %d\n", x, y, z);
    return true;
}

// GrindstoneMenu.createResult: the result and the experience its taking pays (the min_cost of every enchantment it takes off).
void GameSession::updateGrindstoneResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localGrindstone()) return;
    const GrindstoneResult made = grindstoneResult(menu->slot(0).getItem(), menu->slot(1).getItem(), enchantments());
    menu->setGrindstoneResult(made.result, made.experience);
    if (!made.result.isEmpty()) {
        falcon::log::line("grindstone: %s + %s -> %s, %d point(s) of experience\n", menu->slot(0).getItem().type().name.c_str(),
                          menu->slot(1).hasItem() ? menu->slot(1).getItem().type().name.c_str() : "-", made.result.type().name.c_str(), made.experience);
    }
}

// GrindstoneMenu's result slot onTake: both inputs go, and the player is paid the experience of what was taken off them.
void GameSession::takeGrindstoneResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localGrindstone()) return;
    const int experience = menu->grindstoneExperience();  // (read before the inputs are cleared, which works the result out again)
    for (int slot = 0; slot < 2; ++slot) {
        menu->slot(slot).getItem() = ItemStack();
        menu->slot(slot).setChanged();
    }
    if (experience > 0) addExperience(experience);
    updateGrindstoneResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("block.grindstone.use", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
    falcon::log::line("grindstone used: %d point(s) of experience, level %d\n", experience, vitals_.level);
}

// ---------------------------------------------------------------------------------------------------------------
// The smithing table

// SmithingTableBlock.useWithoutItem: the template, the base and the addition, and what the game's smithing recipes make of them.
bool GameSession::openSmithingTable(int x, int y, int z) {
    if (stationData() == nullptr) return false;
    const std::array<int, 3> pos = {x, y, z};
    openLocalMenu(RemoteMenuKind::Smithing, 0, nullptr, true, services_.language.get(kSmithingTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->onSlotsChanged = [this] { updateSmithingResult(); };
    menu->onSmithingTaken = [this] { takeSmithingResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
    };
    updateSmithingResult();
    falcon::log::line("smithing table at %d %d %d: %zu transform(s), %zu trim(s)\n", x, y, z, stationData()->smithingTransform().size(),
                      stationData()->smithingTrim().size());
    return true;
}

// SmithingMenu.createResult: a transform recipe (a netherite upgrade) wins over a trim one; the two are the game's own files.
void GameSession::updateSmithingResult() {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || !menu->localSmithing()) return;
    if (data == nullptr) {
        menu->setSmithingResult(ItemStack());
        return;
    }
    const ItemStack& templateStack = menu->slot(0).getItem();
    const ItemStack& base = menu->slot(1).getItem();
    const ItemStack& addition = menu->slot(2).getItem();
    ItemStack result;
    if (const SmithingTransformRecipe* transform = data->findSmithingTransform(templateStack, base, addition)) {
        result = smithingTransformResult(*transform, base);
    } else if (const SmithingTrimRecipe* trim = data->findSmithingTrim(templateStack, base, addition)) {
        const std::string material = data->trimMaterialOf(addition.item);
        if (!material.empty()) result = smithingTrimResult(*trim, base, material);
    }
    menu->setSmithingResult(result);
    if (!result.isEmpty()) {
        falcon::log::line("smithing: %s + %s + %s -> %s\n", templateStack.type().name.c_str(), base.type().name.c_str(), addition.type().name.c_str(),
                          result.type().name.c_str());
    }
}

// SmithingMenu's result slot onTake: one of each of the three inputs goes.
void GameSession::takeSmithingResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localSmithing()) return;
    for (int slot = 0; slot < 3; ++slot) {
        ItemStack& stack = menu->slot(slot).getItem();
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        menu->slot(slot).setChanged();
    }
    updateSmithingResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("block.smithing_table.use", SoundSource::Blocks, 0.8f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The beacon

int GameSession::beaconLevelAt(int x, int y, int z) const {
    if (!blockTags_) return 0;
    const auto isBase = [this, x, y, z](int dx, int dy, int dz) {
        const Block block = renderer_.level().block(x + dx, y - dy, z + dz);
        return blockTags_->contains("#minecraft:beacon_base_blocks", static_cast<std::size_t>(registry_->state(block).block));
    };
    return beaconLevelOf(isBase);
}

// BeaconBlock.useWithoutItem: the window shows the payment slot, the pyramid's level and the powers already chosen.
bool GameSession::openBeacon(int x, int y, int z) {
    const StationData* data = stationData();
    const std::array<int, 3> pos = {x, y, z};
    BlockStorage& storage = storages_.ensure(pos, StorageKind::Beacon);
    storage.beacon.level = beaconLevelAt(x, y, z);  // (it may have been built up or broken since the last time it was used)
    openLocalMenu(RemoteMenuKind::Beacon, 0, &storage.items, true, services_.language.get(kBeaconTitle), StorageKind::Beacon, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    const auto indexOf = [](const std::string& id) {
        if (id.empty()) return -1;
        for (int i = 0; i < static_cast<int>(beaconPowers().size()); ++i) {
            if (beaconPowers()[static_cast<std::size_t>(i)].id == id) return i;
        }
        return -1;
    };
    beaconPendingPrimary_ = indexOf(storage.beacon.primary);
    beaconPendingSecondary_ = indexOf(storage.beacon.secondary);
    menu->isBeaconPayment = [data](const ItemStack& stack) { return !stack.isEmpty() && data != nullptr && data->isBeaconPayment(stack.item); };
    menu->onBeaconPower = [this](int index) { chooseBeaconPower(index); };
    menu->onBeaconConfirm = [this] { confirmBeaconPower(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        beaconPendingPrimary_ = -1;
        beaconPendingSecondary_ = -1;
        if (RemoteMenu* closed = remoteMenu_.get()) closed->isBeaconPayment = nullptr;
    };
    updateBeaconWindow();
    falcon::log::line("beacon at %d %d %d: level %d, %s\n", x, y, z, storage.beacon.level, storage.beacon.primary.empty() ? "no power" : storage.beacon.primary.c_str());
    return true;
}

// BeaconMenu's numbers: the level the pyramid gives, and the power chosen in each of the window's two rows (the power's number plus one, 0 for none).
void GameSession::updateBeaconWindow() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localBeacon() || !stationPos_) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Beacon) return;
    menu->setBeaconData(storage->beacon.level, beaconPendingPrimary_ + 1, beaconPendingSecondary_ + 1);
}

// A click on one of the six power buttons: it becomes the choice of its row. A power the game only ever gives second (regeneration) goes to the second
// row when the pyramid is high enough; every other one becomes the power the beacon gives. A second click on the same one clears it. Nothing is applied
// until Confirm.
void GameSession::chooseBeaconPower(int index) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localBeacon() || index < 0 || index >= static_cast<int>(beaconPowers().size())) return;
    const BeaconPower& power = beaconPowers()[static_cast<std::size_t>(index)];
    if (menu->data(0) < power.level) return;  // (the pyramid is too low for it: the button is drawn disabled)
    const bool asSecondary = power.secondary && menu->data(0) >= 4;
    int& row = asSecondary ? beaconPendingSecondary_ : beaconPendingPrimary_;
    row = row == index ? -1 : index;
    if (asSecondary && beaconPendingPrimary_ == index) beaconPendingPrimary_ = -1;
    updateBeaconWindow();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("block.beacon.power_select", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
}

// BeaconMenu's confirm: it needs a payment in the slot and a level 1 pyramid at least; the payment is spent, the powers become the block's, and
// the window shuts.
void GameSession::confirmBeaconPower() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localBeacon() || !stationPos_) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Beacon) return;
    const std::array<int, 3> pos = *stationPos_;
    storage->beacon.level = beaconLevelAt(pos[0], pos[1], pos[2]);
    if (storage->beacon.level <= 0) {
        addChatMessage("\xC2\xA7" "7The beacon needs a pyramid of iron, gold, diamond, emerald or netherite blocks.");
        return;
    }
    ItemStack& payment = menu->slot(0).getItem();
    if (payment.isEmpty() || (stationData() != nullptr && !stationData()->isBeaconPayment(payment.item))) {
        // (nothing chosen and nothing paid is a beacon that keeps what it had)
        return;
    }
    const int primary = beaconPendingPrimary_;
    const int secondary = beaconPendingSecondary_;
    const BeaconPower* first = primary >= 0 ? &beaconPowers()[static_cast<std::size_t>(primary)] : nullptr;
    const BeaconPower* second = secondary >= 0 ? &beaconPowers()[static_cast<std::size_t>(secondary)] : nullptr;
    if (first == nullptr && second != nullptr) return;  // (the game gives a second power only beside a first one)
    // A power the pyramid is too low for cannot be set (the window would not have offered it).
    if (first != nullptr && storage->beacon.level < first->level) return;
    if (second != nullptr && storage->beacon.level < second->level) return;
    storage->beacon.primary = first != nullptr ? first->id : std::string();
    storage->beacon.secondary = second != nullptr ? second->id : std::string();
    if (!creative()) {  // (the payment is spent for the beacon's owner either way; a creative player's items are given back by the game)
        payment.shrink(1);
        if (payment.isEmpty()) payment = ItemStack();
        menu->slot(0).setChanged();
    }
    const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    playWorldSound(storage->beacon.primary.empty() ? "block.beacon.deactivate" : "block.beacon.activate", SoundSource::Blocks, 1.0f, 1.0f, &where);
    beaconTickTimer_ = 79;  // (the next tick is the eightieth: the power is handed out at once, as the game's beacon does)
    updateBeaconWindow();
    requestContainerClose();
    falcon::log::line("beacon confirmed: level %d, %s%s%s\n", storage->beacon.level, storage->beacon.primary.empty() ? "no power" : storage->beacon.primary.c_str(),
                      storage->beacon.secondary.empty() ? "" : " and ", storage->beacon.secondary.c_str());
}

// BeaconBlockEntity.serverTick: every 80 ticks the powers go on whoever stands in reach (level * 10 + 10 blocks across, as tall as it needs to be).
void GameSession::tickBeacons() {
    if (remote_) return;
    if (storages_.size() == 0) return;
    ++beaconTickTimer_;
    // The window that is open follows its block: the pyramid may be built up or broken while it is looked at.
    if (remoteMenuOpen_ && stationPos_ && remoteMenu_ != nullptr && remoteMenu_->localBeacon() && beaconTickTimer_ % 20 == 0) {
        if (BlockStorage* open = storages_.find(*stationPos_); open != nullptr && open->kind == StorageKind::Beacon) {
            const int level = beaconLevelAt((*stationPos_)[0], (*stationPos_)[1], (*stationPos_)[2]);
            if (level != open->beacon.level) {
                open->beacon.level = level;
                updateBeaconWindow();
            }
        }
    }
    if (beaconTickTimer_ % 80 != 0) return;
    beaconTickTimer_ = 0;
    for (auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Beacon) continue;
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        if (registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name != "beacon") continue;  // (the block was taken away)
        const int level = beaconLevelAt(pos[0], pos[1], pos[2]);
        storage->beacon.level = level;
        const BeaconPower* first = beaconPowerById(storage->beacon.primary);
        if (level <= 0 || first == nullptr) continue;
        if (level < first->level) continue;  // (the pyramid was broken under a power it can no longer give)
        const BeaconPower* second = beaconPowerById(storage->beacon.secondary);
        // Which players are in reach: this world has one (a server's beacon effects are the server's, which this is not run for).
        const double dx = player_.x - (pos[0] + 0.5), dz = player_.z - (pos[2] + 0.5);
        const double radius = static_cast<double>(beaconRadius(level));
        if (dx * dx + dz * dz > radius * radius) continue;
        if (player_.y < static_cast<double>(pos[1]) - radius || player_.y > static_cast<double>(kMaxY) + radius) continue;
        const int duration = beaconDuration(level);
        const int amplifier = beaconAmplifier(level, first->id, storage->beacon.secondary);
        addEffect(first->id, duration, amplifier, /*showIcon=*/true, /*ambient=*/true);
        if (level >= 4 && second != nullptr && second->id != first->id) addEffect(second->id, duration, 0, /*showIcon=*/true, /*ambient=*/true);
        falcon::log::line("beacon at %d %d %d: %s %s for %d ticks\n", pos[0], pos[1], pos[2], first->id.c_str(), amplifier > 0 ? "II" : "I", duration);  // (a test aid)
    }
}

// The beams: a column of the game's beam picture from the top of each beacon with a whole pyramid, coloured by its primary power (white with none),
// up to the sky. Two crossed faces are drawn for every sixteen blocks of their length (the picture is one block of streak to each sixteen rows).
void GameSession::renderBeaconBeams(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0) return;
    if (!beaconBeamTried_) {
        beaconBeamTried_ = true;
        if (const auto image = TextureManager::decode(resources_, "entity/beacon/beacon_beam.png")) {
            // The picture is 16 x 16, sampled with clamp-to-edge: tiled sixteen times it is a run of sixteen blocks, which is one face of a
            // beam's segment.
            Image tiled;
            tiled.width = image->width;
            tiled.height = image->height * 16;
            tiled.rgba.assign(static_cast<std::size_t>(tiled.width) * static_cast<std::size_t>(tiled.height) * 4, 0);
            for (int i = 0; i < 16; ++i) {
                const std::size_t row = static_cast<std::size_t>(image->width) * 4;
                std::copy_n(image->rgba.begin(), static_cast<std::ptrdiff_t>(row * static_cast<std::size_t>(image->height)),
                            tiled.rgba.begin() + static_cast<std::ptrdiff_t>(row * static_cast<std::size_t>(image->height) * static_cast<std::size_t>(i)));
            }
            beaconBeamTexture_ = Texture2D(tiled, FilterMode::Linear);
        }
    }
    if (beaconBeamTexture_.id() == 0) return;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Beacon || storage->beacon.level <= 0) continue;
        if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        const BeaconPower* power = beaconPowerById(storage->beacon.primary);
        const std::uint32_t colour = power != nullptr ? power->color : 0xFFFFFFu;
        const float r = static_cast<float>((colour >> 16) & 0xFF) / 255.0f, g = static_cast<float>((colour >> 8) & 0xFF) / 255.0f,
                    b = static_cast<float>(colour & 0xFF) / 255.0f;
        const double bx = pos[0] + 0.5 - camPos[0], bz = pos[2] + 0.5 - camPos[2];
        const double y0 = pos[1] + 1 - camPos[1];
        const double top = std::min<double>(kMaxY, pos[1] + 1 + 384) - camPos[1];
        constexpr double kHalf = 0.3;
        const Matrix4f viewProj = renderer_.viewProjection();
        const std::array<float, 3> fogColor = renderer_.fogColor();
        const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
        SpriteRenderer& sprites = renderer_.sprites();
        sprites.begin(viewProj, fogColor, fogRange, beaconBeamTexture_, nullptr, renderer_.lightmapTexture(), /*fullbright=*/true);
        for (double y = y0; y < top; y += 16.0) {
            const double y1 = std::min(y + 16.0, top);
            // The face seen along x and the face seen along z, so that the beam is there from any side.
            sprites.quad({static_cast<float>(bx - kHalf), static_cast<float>(y), static_cast<float>(bz)}, {static_cast<float>(bx + kHalf), static_cast<float>(y), static_cast<float>(bz)},
                         {static_cast<float>(bx + kHalf), static_cast<float>(y1), static_cast<float>(bz)}, {static_cast<float>(bx - kHalf), static_cast<float>(y1), static_cast<float>(bz)},
                         0.0f, 0.0f, 1.0f, 1.0f, {r, g, b}, 0.35f);
            sprites.quad({static_cast<float>(bx), static_cast<float>(y), static_cast<float>(bz - kHalf)}, {static_cast<float>(bx), static_cast<float>(y), static_cast<float>(bz + kHalf)},
                         {static_cast<float>(bx), static_cast<float>(y1), static_cast<float>(bz + kHalf)}, {static_cast<float>(bx), static_cast<float>(y1), static_cast<float>(bz - kHalf)},
                         0.0f, 0.0f, 1.0f, 1.0f, {r, g, b}, 0.35f);
        }
        sprites.end(false, SpriteBlend::Additive);
    }
}

}  // namespace falcon
