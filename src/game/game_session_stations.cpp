#include "falcon/game/game_session.hpp"
#include "falcon/world/components.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/item_names.hpp"
#include "falcon/assets/image.hpp"
#include "falcon/gfx/texture_manager.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/text/language.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/books.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/dispenser.hpp"
#include "falcon/world/maps.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/stations.hpp"
#include "falcon/game/snbt.hpp"
#include "falcon/world/structures.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// GameSession: the work stations other than the anvil, the enchanting table and the brewing stand — the stonecutter, the loom, the grindstone, the
// smithing table, the cartography table (with the maps of this world), the beacon, the lectern (with the books) and the crafter. Their windows are
// RemoteMenus and the rules are in world/stations.cpp, world/maps.cpp and world/books.cpp; this is the click that opens each one, what the window
// shows as its slots change, what taking the result spends, and what a beacon's pyramid and powers do to the player.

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

// LoomMenu.slotsChanged and the pattern list (LoomMenu.getSelectablePatterns): with no banner or no dye the list is empty; with no pattern item it
// is #minecraft:banner_pattern/no_item_required; with one it is the patterns that item provides, and nothing else.
void GameSession::updateLoomResult() {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || data == nullptr || !menu->localLoom()) return;
    menu->loomChoices.clear();
    menu->loomSelected = -1;
    const bool readyForList = menu->slot(0).hasItem() && menu->slot(1).hasItem();
    const bool hasPatternItem = menu->slot(2).hasItem();
    const std::uint16_t patternItem = hasPatternItem ? itemId(menu->slot(2).getItem().item) : 0;
    for (const BannerPattern& pattern : data->bannerPatterns()) {
        if (!readyForList) break;
        const bool offered = hasPatternItem ? pattern.item != 0 && pattern.item == patternItem : pattern.noItemRequired;
        if (!offered) continue;
        RemoteMenu::PatternChoice choice;
        choice.id = pattern.id;
        choice.assetId = std::string(withoutNamespace(pattern.assetId));
        choice.nameKey = pattern.translationKey;
        choice.unlocked = true;
        if (choice.id == loomPattern_) menu->loomSelected = static_cast<int>(menu->loomChoices.size());
        menu->loomChoices.push_back(std::move(choice));
    }
    // LoomMenu.slotsChanged: a list of one pattern selects it by itself, so the banner it makes shows at once.
    if (menu->loomChoices.size() == 1) {
        menu->loomSelected = 0;
        loomPattern_ = menu->loomChoices[0].id;
    }
    if (menu->loomSelected < 0) loomPattern_.clear();
    const BannerPattern* pattern = loomPattern_.empty() ? nullptr : data->bannerPattern(loomPattern_);
    // LoomMenu.slotsChanged: a banner with six layers gets no seventh, and the selection goes with it (selectedBannerPatternIndex -1); the list stays.
    if (pattern != nullptr) {
        const std::string& components = menu->slot(0).getItem().components;
        std::size_t layers = 0;
        for (std::size_t at = components.find("\"pattern\":"); at != std::string::npos; at = components.find("\"pattern\":", at + 10)) ++layers;
        if (layers >= 6) {
            loomPattern_.clear();
            menu->loomSelected = -1;
            pattern = nullptr;
        }
    }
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

// LoomMenu's result slot onTake: a banner and a dye. The pattern item is not used up.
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
    // GrindstoneMenu's getExperienceAmount: from half the sum (rounded up) to just under twice that, thrown out of the stone as orbs.
    if (experience > 0 && stationPos_) {
        const int half = (experience + 1) / 2;
        const int paid = half + static_cast<int>(randomFloat() * static_cast<float>(half));
        awardExperienceOrbs(paid, (*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5);
    }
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
    // The recipe that makes the result (the advancements' recipe_crafted names it): a transform's file, or a trim's when its material is known.
    std::string recipeId;
    if (const StationData* data = stationData()) {
        const ItemStack& templateStack = menu->slot(0).getItem();
        const ItemStack& base = menu->slot(1).getItem();
        const ItemStack& addition = menu->slot(2).getItem();
        if (const SmithingTransformRecipe* transform = data->findSmithingTransform(templateStack, base, addition)) {
            recipeId = transform->id;
        } else if (const SmithingTrimRecipe* trim = data->findSmithingTrim(templateStack, base, addition)) {
            if (!data->trimMaterialOf(addition.item).empty()) recipeId = trim->id;
        }
    }
    for (int slot = 0; slot < 3; ++slot) {
        ItemStack& stack = menu->slot(slot).getItem();
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        menu->slot(slot).setChanged();
    }
    updateSmithingResult();
    if (!recipeId.empty()) advancementEvent("recipe_crafted", {}, {}, {}, {}, recipeId);
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("block.smithing_table.use", SoundSource::Blocks, 0.8f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The beacon

void GameSession::beaconLevelFound(const std::array<int, 3>& pos, BlockStorage& storage) {
    const int previous = storage.beacon.level;
    storage.beacon.level = beaconLevelAt(pos[0], pos[1], pos[2]);
    // BeaconBlockEntity.updateBase tells the players in range (ConstructBeaconTrigger) the level of the pyramid it has.
    if (storage.beacon.level > 0 && storage.beacon.level != previous) advancementEvent("construct_beacon", {}, {}, {}, {}, {}, {}, storage.beacon.level);
}

int GameSession::beaconLevelAt(int x, int y, int z) const {
    if (!blockTags_) return 0;
    // BeaconBlockEntity's beam: anything opaque above, bedrock excepted, cuts it off and the beacon does nothing.
    for (int up = y + 1; up < kMaxY; ++up) {
        const Block above = renderer_.level().block(x, up, z);
        if (registry_->state(above).dampening >= 15 && registry_->type(above).name != "bedrock") return 0;
    }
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
    beaconLevelFound({x, y, z}, storage);  // (it may have been built up or broken since the last time it was used)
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
    beaconLevelFound(pos, *storage);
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
        // BeaconBlockEntity.tick: a beacon with levels and an open beam hums every 80 ticks, power chosen or not.
        if (level > 0) {
            const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            playWorldSound("block.beacon.ambient", SoundSource::Blocks, 1.0f, 1.0f, &at);
        }
        const BeaconPower* first = beaconPowerById(storage->beacon.primary);
        if (level <= 0 || first == nullptr) continue;
        if (level < first->level) continue;  // (the pyramid was broken under a power it can no longer give)
        const BeaconPower* second = beaconPowerById(storage->beacon.secondary);
        // Which players are in reach: this world has one (a server's beacon effects are the server's, which this is not run for).
        // BeaconBlockEntity.applyEffects: the players whose box meets the beacon's block grown by the range on every side, and up to the top of the
        // world (a square, not a circle: the corners reach further). A player's box is 0.6 wide and 1.8 high standing.
        const double radius = static_cast<double>(beaconRadius(level));
        const double reachXZ = radius + 0.5 + 0.3;  // (half the beacon's block, then half the player's width)
        if (std::abs(player_.x - (pos[0] + 0.5)) >= reachXZ || std::abs(player_.z - (pos[2] + 0.5)) >= reachXZ) continue;
        if (player_.y + 1.8 <= static_cast<double>(pos[1]) - radius || player_.y >= static_cast<double>(kMaxY)) continue;
        const int duration = beaconDuration(level);
        const int amplifier = beaconAmplifier(level, first->id, storage->beacon.secondary);
        addEffect(first->id, duration, amplifier, /*showIcon=*/true, /*ambient=*/true);
        if (level >= 4 && second != nullptr && second->id != first->id) addEffect(second->id, duration, 0, /*showIcon=*/true, /*ambient=*/true);
        falcon::log::line("beacon at %d %d %d: %s %s for %d ticks\n", pos[0], pos[1], pos[2], first->id.c_str(), amplifier > 0 ? "II" : "I", duration);  // (a test aid)
    }
}

namespace {

// BeaconRenderer.submitBeaconBeam draws two shells of the beam's picture from y0 to y1 about (x, z): an inner one, opaque and turning, and a wider
// glow that stands still. The picture runs up it, once over for every `repeat` blocks (its V wraps), from `v` at the bottom.
void beamShell(SpriteRenderer& sprites, double x, double z, double y0, double y1, const std::array<std::array<double, 2>, 4>& corners,
               const std::array<int, 8>& sides, double v, double vPerBlock, const std::array<float, 4>& color) {
    constexpr double kPiece = 32.0;  // (in pieces, so that the fog is worked out along its length)
    for (double y = y0; y < y1; y += kPiece) {
        const double top = std::min(y + kPiece, y1);
        const float low = static_cast<float>(v + (y - y0) * vPerBlock), high = static_cast<float>(v + (top - y0) * vPerBlock);
        for (std::size_t side = 0; side < 4; ++side) {
            const std::array<double, 2>&p = corners[static_cast<std::size_t>(sides[side * 2])], &q = corners[static_cast<std::size_t>(sides[side * 2 + 1])];
            const auto at = [&](const std::array<double, 2>& c, double height, float u, float w) {
                return SpriteRenderer::Corner{{static_cast<float>(x + c[0]), static_cast<float>(height), static_cast<float>(z + c[1])}, u, w, color};
            };
            const SpriteRenderer::Corner a = at(p, top, 1.0f, high), b = at(p, y, 1.0f, low), c = at(q, y, 0.0f, low), d = at(q, top, 0.0f, high);
            sprites.triangle(a, b, c);
            sprites.triangle(a, c, d);
        }
    }
}

struct Beam {
    double x, z, y0, y1;  // relative to the camera
    std::uint32_t colour;
    double scale, solid, glow;  // how fast the picture repeats, and the two shells' radii
};

// The solid shells first, writing depth, then the glows over them (alpha 32 of 255), as the game's two beacon beam render types do.
void drawBeams(SpriteRenderer& sprites, const std::vector<Beam>& beams, const Matrix4f& viewProj, const std::array<float, 3>& fogColor,
               const std::array<float, 2>& fogRange, const Texture2D& picture, gl::GLuint lightmap, double animationTime) {
    const double scroll = -animationTime;
    const double offset = scroll * 0.2 - std::floor(scroll * 0.1);
    const double vOffset = offset - std::floor(offset) - 1.0;
    const double angle = (animationTime * 2.25 - 45.0) * 3.14159265358979323846 / 180.0;
    for (const bool glow : {false, true}) {
        sprites.begin(viewProj, fogColor, fogRange, picture, nullptr, lightmap, /*fullbright=*/true);
        for (const Beam& beam : beams) {
            const std::array<float, 4> color = {static_cast<float>((beam.colour >> 16) & 0xFF) / 255.0f, static_cast<float>((beam.colour >> 8) & 0xFF) / 255.0f,
                                                static_cast<float>(beam.colour & 0xFF) / 255.0f, glow ? 32.0f / 255.0f : 1.0f};
            if (glow) {
                const double r = beam.glow;
                beamShell(sprites, beam.x, beam.z, beam.y0, beam.y1, {{{-r, -r}, {r, -r}, {-r, r}, {r, r}}}, {0, 1, 3, 2, 1, 3, 2, 0}, vOffset, beam.scale, color);
            } else {
                const double c = std::cos(angle) * beam.solid, n = std::sin(angle) * beam.solid;
                // (the corners (0, r), (r, 0), (-r, 0) and (0, -r), turned about the middle)
                beamShell(sprites, beam.x, beam.z, beam.y0, beam.y1, {{{n, c}, {c, -n}, {-c, n}, {-n, -c}}}, {0, 1, 3, 2, 1, 3, 2, 0}, vOffset,
                          beam.scale * 0.5 / beam.solid, color);
            }
        }
        sprites.end(/*writeDepth=*/!glow);
    }
}

}  // namespace

bool GameSession::loadBeamPicture(Texture2D& texture, bool& tried, const char* path) {
    if (!tried) {
        tried = true;
        if (const auto image = TextureManager::decode(resources_, path)) {
            texture = Texture2D(*image, FilterMode::Nearest);
            texture.bind(0);
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        }
    }
    return texture.id() != 0;
}

// BeaconRenderer: the beam of every beacon on a pyramid with the sky open over it, up into the sky. It is white, coloured by the stained glass it
// passes through (BeaconBlockEntity.tick: the first glass gives its colour, each different one after is averaged in), and wider far off.
void GameSession::renderBeaconBeams(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0) return;
    if (!loadBeamPicture(beaconBeamTexture_, beaconBeamTried_, "entity/beacon/beacon_beam.png")) return;
    static constexpr std::pair<const char*, std::uint32_t> kDyes[] = {  // DyeColor.getTextureDiffuseColor
        {"white", 0xF9FFFE}, {"orange", 0xF9801D}, {"magenta", 0xC74EBD}, {"light_blue", 0x3AB3DA}, {"yellow", 0xFED83D}, {"lime", 0x80C71F},
        {"pink", 0xF38BAA},  {"gray", 0x474F52},   {"light_gray", 0x9D9D97}, {"cyan", 0x169C9C}, {"purple", 0x8932B8}, {"blue", 0x3C44AA},
        {"brown", 0x835432}, {"green", 0x5E7C16},  {"red", 0xB02E26},     {"black", 0x1D1D21}};
    std::vector<Beam> beams;
    const double reach = static_cast<double>(renderDistance()) * 16.0;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Beacon || storage->beacon.level <= 0) continue;
        const double x = pos[0] + 0.5 - camPos[0], z = pos[2] + 0.5 - camPos[2];
        const double away = std::sqrt(x * x + z * z);
        if (away >= reach || !renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const double wider = std::max(1.0, away / 96.0);
        std::vector<std::pair<std::uint32_t, int>> sections = {{0xF9FFFE, 1}};  // (colour and height; the beacon itself is white and the first block)
        int glasses = 0;
        for (int y = pos[1] + 1; y < kMaxY; ++y) {
            const Block block = renderer_.level().block(pos[0], y, pos[2]);
            const std::string_view name = registry_->type(block).name;
            std::size_t cut = name.rfind("_stained_glass_pane");
            if (cut == std::string_view::npos && name.ends_with("_stained_glass")) cut = name.size() - 14;
            std::uint32_t dye = 0;
            if (cut != std::string_view::npos) {
                for (const auto& [colourName, value] : kDyes) {
                    if (name.substr(0, cut) == colourName) dye = value;
                }
            }
            ++sections.back().second;
            if (dye == 0) continue;
            std::uint32_t colour = dye;
            if (glasses++ > 0) {
                const std::uint32_t last = sections.back().first;
                if (dye == last) continue;
                colour = ((((last >> 16) & 0xFF) + ((dye >> 16) & 0xFF)) / 2) << 16 | ((((last >> 8) & 0xFF) + ((dye >> 8) & 0xFF)) / 2) << 8 |
                         ((last & 0xFF) + (dye & 0xFF)) / 2;
            }
            --sections.back().second;  // (the glass is the new section's first block)
            sections.push_back({colour, 1});
        }
        double from = pos[1] - camPos[1];
        for (std::size_t i = 0; i < sections.size(); ++i) {
            const double height = i + 1 == sections.size() ? 2048.0 : static_cast<double>(sections[i].second);
            if (height > 0.0) beams.push_back({x, z, from, from + height, sections[i].first, 1.0, 0.2 * wider, 0.25 * wider});
            from += height;
        }
    }
    if (beams.empty()) return;
    drawBeams(renderer_.sprites(), beams, renderer_.viewProjection(), renderer_.fogColor(), renderer_.fogRange(static_cast<float>(reach)), beaconBeamTexture_,
              renderer_.lightmapTexture(), static_cast<double>(gameTime_ % 40) + partialTick_);
}

// TheEndGatewayRenderer: while a gateway is spawning (its first 200 ticks, magenta) or dark after carrying someone (its cooldown, purple), a beam goes
// up and down from it as far as the sine of how far it has got: to the height of the End while spawning, 50 blocks when cooling.
void GameSession::renderGatewayBeams(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0 || dimension_ != 2) return;
    if (!loadBeamPicture(gatewayBeamTexture_, gatewayBeamTried_, "entity/end_portal/end_gateway_beam.png")) return;
    std::vector<Beam> beams;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::EndGateway) continue;
        const bool spawning = storage->gatewayAge < 200;
        if (!spawning && storage->gatewayCooldown <= 0) continue;
        const double spawnPercent = std::clamp((static_cast<double>(storage->gatewayAge) + partialTick_) / 200.0, 0.0, 1.0);
        const double cooldownPercent = 1.0 - std::clamp((static_cast<double>(storage->gatewayCooldown) - partialTick_) / 40.0, 0.0, 1.0);
        const double scale = std::sin((spawning ? spawnPercent : cooldownPercent) * 3.1415927);
        const double height = std::floor(scale * (spawning ? 255.0 : 50.0));
        if (height <= 0.0) continue;
        const double y = pos[1] - camPos[1];
        beams.push_back({pos[0] + 0.5 - camPos[0], pos[2] + 0.5 - camPos[2], y - height, y + height, spawning ? 0xC74EBDu : 0x8932B8u, scale, 0.15, 0.175});
    }
    if (beams.empty()) return;
    const double reach = static_cast<double>(renderDistance()) * 16.0;
    drawBeams(renderer_.sprites(), beams, renderer_.viewProjection(), renderer_.fogColor(), renderer_.fogRange(static_cast<float>(reach)), gatewayBeamTexture_,
              renderer_.lightmapTexture(), static_cast<double>(gameTime_ % 40) + partialTick_);
}

// ---------------------------------------------------------------------------------------------------------------
// The cartography table

// CartographyTableBlock.useWithoutItem: the map in the first slot, what is put with it in the second (an empty map, paper or a glass pane) and
// what the game's three rules make of them (world/maps.cpp: cartographyResult). The table keeps nothing of its own: what is left in the slots
// goes back to the player when the window shuts, as CartographyTableMenu.removed does.
bool GameSession::openCartographyTable(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    openLocalMenu(RemoteMenuKind::Cartography, 0, nullptr, true, services_.language.get("container.cartography_table"), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    cartographyZoomId_ = -1;
    menu->onSlotsChanged = [this] { updateCartography(); };
    menu->onCartographyTaken = [this] { takeCartographyResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        if (cartographyZoomId_ >= 0) maps_.erase(cartographyZoomId_);  // (a zoomed map nobody took is not kept)
        cartographyZoomId_ = -1;
    };
    updateCartography();
    falcon::log::line("cartography table at %d %d %d: %zu map(s) in this dimension\n", x, y, z, maps_.size());
    return true;
}

// CartographyTableMenu.updateResult: the map and what is put with it make one of the three things, or nothing. A zoom makes the new map as
// the window is worked out (so that the result can be its id); the one it replaced, and the one left behind when the window shuts, are
// dropped again rather than left in the world's save for ever.
void GameSession::updateCartography() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCartography()) return;
    const CartographyResult made = cartographyResult(menu->slot(0).getItem(), menu->slot(1).getItem(), maps_);
    // (a zoom and a lock both make a map of their own, which is kept only if it is taken)
    const int zoomed = made.operation == CartographyOperation::Zoom || made.operation == CartographyOperation::Lock ? made.result.mapId : -1;
    if (cartographyZoomId_ >= 0 && cartographyZoomId_ != zoomed) maps_.erase(cartographyZoomId_);
    cartographyZoomId_ = zoomed;
    menu->cartographyOperation = made.operation == CartographyOperation::Clone  ? "clone"
                                 : made.operation == CartographyOperation::Zoom ? "zoom"
                                 : made.operation == CartographyOperation::Lock ? "lock"
                                                                               : "";
    menu->setCartographyResult(made.result);
    if (!made.result.isEmpty()) {
        falcon::log::line("cartography: map %d + %s -> %s (map %d)\n", menu->slot(0).getItem().mapId, menu->slot(1).getItem().type().name.c_str(),
                          menu->cartographyOperation.c_str(), made.result.mapId);
    }
}

// CartographyTableMenu's result slot onTake: one of the map and of what was put with it is spent (slots.get(0).remove(1) and
// slots.get(1).remove(1)). A zoom or a lock has made its new map already, and the player who takes it now owns it.
void GameSession::takeCartographyResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCartography()) return;
    const std::string operation = menu->cartographyOperation;
    ItemStack& map = menu->slot(0).getItem();
    if (!map.isEmpty()) {
        map.shrink(1);
        if (map.isEmpty()) map = ItemStack();
        menu->slot(0).setChanged();
    }
    ItemStack& addition = menu->slot(1).getItem();
    if (!addition.isEmpty()) {
        addition.shrink(1);
        if (addition.isEmpty()) addition = ItemStack();
        menu->slot(1).setChanged();
    }
    if (operation == "zoom" || operation == "lock") cartographyZoomId_ = -1;  // (the map that was made belongs to the player who took it now)
    updateCartography();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.cartography_table.take_result", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The maps

// MapItem.inventoryTick: every tick, a map in one of the player's hands is brought up to date from what they have explored of the level it
// pictures (MapItem.update, a few columns at a time: updateMapHeld). A map in the pack or in a window is not changed until it is held, and a
// locked map never is. A map of another dimension is left alone: its picture is of the level it was drawn in.
void GameSession::tickMaps() {
    if (remote_ || !ready_) return;
    MapView view;
    view.blockAt = [this](int x, int y, int z) { return renderer_.level().block(x, y, z); };
    view.surfaceY = [this](int x, int z) { return mapSurfaceY(x, z); };
    view.loaded = [this](int x, int z) { return renderer_.level().isLoaded(x, z); };
    view.mapColor = [this](Block b) { return registry_->state(b).mapColor; };
    view.ceiling = dimension_ == 1;  // (the Nether has a ceiling: MapItem.update shows half as far)
    view.bannerAt = [this](int x, int y, int z) { return bannerIconOf(renderer_.level().block(x, y, z)); };  // (MapItemSavedData.checkBanners)
    view.gameTime = gameTime();
    // The explorer maps of loot and the cartographer's trades: a stack carrying the marker is made into its map here, once it is in the pack.
    for (int slot = 0; slot < inventory_.size(); ++slot) {
        ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty() && !componentValue(stack.components, "map_exploration").empty()) makeExplorationMap(stack);
    }
    // MapItem.onCraftedPostProcess: a map extended at the crafting table becomes a new map one scale further out. One that cannot be
    // (already the widest) is left as it was and its paper comes back.
    for (int slot = 0; slot < inventory_.size(); ++slot) {
        ItemStack& stack = inventory_.item(slot);
        if (stack.isEmpty() || stack.components.empty() || componentValue(stack.components, "map_post_processing").empty()) continue;
        stack.components = withoutComponent(stack.components, "map_post_processing");
        const MapData* source = maps_.find(stack.mapId);
        if (const MapData* wider = source != nullptr ? maps_.zoomed(*source) : nullptr) {
            stack.mapId = wider->id;
        } else if (const auto paper = itemRegistry().find("paper")) {
            ItemStack back(*paper, 8);
            if (!inventory_.add(back)) dropFromPlayer(back);
        }
    }
    const ItemStack* hands[2] = {&inventory_.selectedItem(), &inventory_.offhand()};
    for (int hand = 0; hand < 2; ++hand) {
        const ItemStack& stack = *hands[hand];
        if (stack.isEmpty() || stack.type().name != "filled_map" || stack.mapId < 0) continue;
        if (hand == 1 && hands[0]->mapId == stack.mapId) continue;  // (one map in both hands is one holder, not two)
        MapData* map = maps_.find(stack.mapId);
        if (map == nullptr || map->dimension != dimension_ || map->locked) continue;
        updateMapHeld(*map, view, player_.x, player_.z);
    }
    tickMapIcons(view);
}

namespace {

// The structure kinds a destination names. A tag ("#minecraft:on_treasure_maps") is the values of its file under data/minecraft/tags/worldgen/
// structure, and a value that is a tag of its own is read in turn (two levels at most); a plain name ("minecraft:buried_treasure") names itself.
std::vector<std::string> structureKindsOf(const std::filesystem::path& dataRoot, const std::string& names, int depth) {
    std::vector<std::string> out;
    if (names.empty() || depth > 2) return out;
    if (names[0] != '#') {
        out.push_back(names.rfind("minecraft:", 0) == 0 ? names.substr(10) : names);
        return out;
    }
    std::string tag = names.substr(1);
    if (tag.rfind("minecraft:", 0) == 0) tag.erase(0, 10);
    std::ifstream in(dataRoot / "data" / "minecraft" / "tags" / "worldgen" / "structure" / (tag + ".json"));
    if (!in) return out;
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return out;
    for (const nlohmann::json& value : doc["values"]) {
        if (!value.is_string()) continue;
        const std::vector<std::string> more = structureKindsOf(dataRoot, value.get<std::string>(), depth + 1);
        out.insert(out.end(), more.begin(), more.end());
    }
    return out;
}

}  // namespace

// ExplorationMapFunction.run, made here once the stack is in the pack (loot and the cartographer's trades leave the marker on it). The map is
// centred on the nearest structure of the marker's destination within its radius (the game searches from the chest; the player stands in for
// it here), at the marker's zoom, and the structure carries the marker's icon (MapItemSavedData.addTargetDecoration). The stack becomes a filled
// map of this dimension, named as the game names it. A stack with no structure in reach, or no map left to make, is discarded: the game's
// "filtered" step throws away a stack with no map.
void GameSession::makeExplorationMap(ItemStack& stack) {
    const std::string marker(componentValue(stack.components, "map_exploration"));
    const std::optional<NbtTag> parsed = parseSnbt(marker);
    if (!parsed || parsed->type != NbtTag::Type::Compound) {
        stack = ItemStack();
        return;
    }
    const std::string destination = parsed->getString("destination");
    std::string decoration = parsed->getString("decoration", "mansion");
    if (mapDecorationKind(decoration) == nullptr) decoration = "mansion";  // (ExplorationMapFunction.DEFAULT_DECORATION)
    const int zoom = std::clamp(static_cast<int>(parsed->getInt("zoom", 2)), 0, kMaxMapScale);
    const int radiusChunks = static_cast<int>(parsed->getInt("radius", 50));
    // The name: the translated one a set_name gave the stack, else the item's own (an explorer map's "item.minecraft.<item>").
    std::string nameKey = "item.minecraft." + stack.type().name;
    const std::string_view named = componentValue(stack.components, "map_name");
    if (named.size() >= 2 && named.front() == '"') nameKey = std::string(named.substr(1, named.size() - 2));
    const std::string name(services_.language.get(nameKey));

    // The nearest structure of any kind the destination names, within the radius (ServerLevel.findNearestMapStructure: in chunks).
    const int here_x = static_cast<int>(std::floor(player_.x));
    const int here_z = static_cast<int>(std::floor(player_.z));
    const Structures* structures = dims_[static_cast<std::size_t>(dimension_)].structures;
    bool found = false;
    int at_x = 0, at_z = 0;
    long long best = 0;
    if (structures != nullptr) {
        for (const std::string& kind : structureKindsOf(dataRoot_, destination, 0)) {
            int x = 0, z = 0;
            if (!structures->nearestStructure(kind, here_x, here_z, &x, &z)) continue;
            if (std::max(std::abs(x - here_x), std::abs(z - here_z)) > radiusChunks * 16) continue;
            const long long dx = x - here_x, dz = z - here_z;
            if (!found || dx * dx + dz * dz < best) {
                found = true;
                best = dx * dx + dz * dz;
                at_x = x;
                at_z = z;
            }
        }
    }
    // MapItemSavedData.createFresh: the map is centred in the grid cell of its scale that holds the structure.
    const int size = 128 << zoom;
    const int centreX = static_cast<int>(std::floor((at_x + 64.0) / size)) * size + size / 2 - 64;
    const int centreZ = static_cast<int>(std::floor((at_z + 64.0) / size)) * size + size / 2 - 64;
    MapData* map = found ? maps_.create(dimension_, centreX, centreZ, zoom) : nullptr;
    if (map == nullptr) {
        stack = ItemStack();
        return;
    }
    MapView view;
    view.gameTime = gameTime();
    MapMark target;
    target.key = "+0";
    target.type = decoration;
    placeMapMark(*map, view, target, at_x, at_z, 180.0);  // (addTargetDecoration's yaw is 180)
    if (const auto filled = itemRegistry().find("filled_map")) stack.item = *filled;
    stack.mapId = map->id;
    stack.variantName = name;
    stack.components = withoutComponent(withoutComponent(stack.components, "map_exploration"), "map_name");
    falcon::log::line("exploration map %d of %s at %d %d, scale %d\n", map->id, destination.c_str(), at_x, at_z, zoom);
}

// The y of the highest block of a column: what a map's pixel is taken from (BlockGetter.getHeight(WORLD_SURFACE) - 1). The sections of the
// column are walked from the top, and a section that is all air is skipped whole.
int GameSession::mapSurfaceY(int x, int z) const {
    const Chunk* chunk = renderer_.level().chunk(ChunkPos{chunkOf(x), chunkOf(z)});
    if (chunk == nullptr) return kMinY - 1;
    for (int s = kSectionCount - 1; s >= 0; --s) {
        const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
        if (!section) continue;
        if (section->isUniform() && registry_->isAir(section->uniform)) continue;
        const int base = kMinY + s * kSectionSize;
        for (int y = kSectionSize - 1; y >= 0; --y) {
            if (!registry_->isAir(section->at(x & 15, y, z & 15))) return base + y;
        }
    }
    return kMinY - 1;
}

// EmptyMapItem.use: an empty map becomes a map of where the player stands (a new MapItemSavedData, scale 0, centred on them). One of the
// stack, unless the player builds freely.
bool GameSession::useEmptyMap(ItemStack& stack) {
    if (remote_ || stack.isEmpty() || stack.type().name != "map") return false;
    MapData* map = maps_.create(dimension_, static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)));
    if (map == nullptr) {
        addChatMessage("\xC2\xA7" "7This world already holds as many maps as it can. Draw one in another world.");
        return false;
    }
    const auto filledItem = itemRegistry().find("filled_map");
    if (!filledItem || *filledItem == Item::Air) return false;
    addStat("used/map");  // EmptyMapItem.use: Stats.ITEM_USED for the empty map, once the map is made
    ItemStack filled(*filledItem, 1);
    filled.mapId = map->id;
    if (creative() || stack.count == 1) {
        stack = filled;
    } else {
        stack.shrink(1);
        inventory_.placeItemBack(filled, [this](const ItemStack& s) { dropFromPlayer(s); });
    }
    playWorldSound("ui.cartography_table.take_result", SoundSource::Players, 1.0f, 1.0f);
    falcon::log::line("map %d drawn at %d %d, scale 0\n", map->id, map->centerX, map->centerZ);
    return true;
}

// MapItem.inventoryTick -> MapItemSavedData.tickCarriedBy, every tick, for each map of this dimension. The player's icon goes on a map they
// carry anywhere in the pack (the hands too), where they stand and facing as they face, and comes off one they do not. Each map in an item
// frame gets the frame's icon where the frame is, and loses it when the frame lets the map go.
void GameSession::tickMapIcons(const MapView& view) {
    std::set<int> carried;
    for (int slot = 0; slot < inventory_.size(); ++slot) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty() && stack.type().name == "filled_map" && stack.mapId >= 0) carried.insert(stack.mapId);
    }
    // (the frames are those of this world that are loaded: a map in a frame far off keeps its icon until the frame is near again)
    std::set<std::pair<int, std::string>> framed;  // (map id, the key of the frame's icon)
    for (const LocalHanging& hanging : localHangings_) {
        if (!hanging.frame || hanging.item.isEmpty() || hanging.item.type().name != "filled_map" || hanging.item.mapId < 0) continue;
        MapData* map = maps_.find(hanging.item.mapId);
        if (map == nullptr || map->dimension != dimension_) continue;
        MapMark mark;
        mark.key = "frame-" + std::to_string(hanging.x) + "," + std::to_string(hanging.y) + "," + std::to_string(hanging.z);
        mark.type = "frame";
        mark.onBlock = true;
        mark.bx = hanging.x;
        mark.by = hanging.y;
        mark.bz = hanging.z;
        framed.insert({map->id, mark.key});
        // (ItemFrame.getPos and its facing: 0 south, 1 west, 2 north, 3 east, a quarter turn each)
        placeMapMark(*map, view, mark, hanging.x, hanging.z, hanging.facing * 90.0);
    }
    for (MapData& map : maps_.entries()) {
        if (map.dimension != dimension_) continue;
        if (carried.count(map.id) != 0) {
            MapMark mark;
            mark.key = "player";
            mark.type = "player";
            placeMapMark(map, view, mark, player_.x, player_.z, player_.yaw);
        } else {
            removeMapMark(map, "player");
        }
        map.marks.erase(std::remove_if(map.marks.begin(), map.marks.end(),
                                       [&](const MapMark& m) {
                                           return m.key.rfind("frame-", 0) == 0 && framed.count({map.id, m.key}) == 0;
                                       }),
                        map.marks.end());
    }
}

// MapItem.useOn on a banner: MapItemSavedData.toggleBanner. A banner the map already marks is unmarked; another one is marked, while the map
// shows fewer than 256 icons that count. A banner off the map, or a map at the limit, is no use: nothing changes and the use fails.
bool GameSession::toggleMapBanner(MapData& map, int x, int y, int z) {
    const std::string icon = bannerIconOf(renderer_.level().block(x, y, z));
    if (icon.empty()) return false;
    const double scaling = static_cast<double>(1 << map.scale);
    const double xd = (x + 0.5 - map.centerX) / scaling;
    const double yd = (z + 0.5 - map.centerZ) / scaling;
    if (!(xd >= -63.0 && yd >= -63.0 && xd <= 63.0 && yd <= 63.0)) return false;
    const std::string key = "banner-" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z);
    const auto existing = std::find_if(map.marks.begin(), map.marks.end(), [&key](const MapMark& m) { return m.key == key; });
    if (existing != map.marks.end() && existing->type == icon) {
        map.marks.erase(existing);
        return true;
    }
    if (trackedMarks(map) > 256) return false;  // (MapItemSavedData.isTrackedCountOverLimit(256))
    MapMark mark;
    mark.key = key;
    mark.type = icon;
    mark.onBlock = true;
    mark.bx = x;
    mark.by = y;
    mark.bz = z;
    MapView view;
    view.gameTime = gameTime();  // (a Nether map's icon turns with the time; a banner's icon faces 180 degrees)
    return placeMapMark(map, view, mark, x + 0.5, z + 0.5, 180.0);
}

// BlockTags.BANNERS: the banner blocks of the sixteen colours, placed on the ground or on a wall. The icon of a banner is its colour's
// MapDecorationTypes entry ("banner_white" for a white banner); "" for any other block.
std::string GameSession::bannerIconOf(Block b) const {
    static constexpr std::string_view kSuffixes[] = {"_wall_banner", "_banner"};
    const std::string& name = registry_->type(b).name;
    for (const std::string_view suffix : kSuffixes) {
        if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            return "banner_" + name.substr(0, name.size() - suffix.size());
        }
    }
    return {};
}

// A decoration sprite, decoded the first time it is wanted (MapRenderer's decoration atlas, kept as the files are).
const Image* GameSession::mapSprite(std::string_view sprite) {
    auto found = mapSprites_.find(sprite);
    if (found == mapSprites_.end()) {
        found = mapSprites_.emplace(std::string(sprite), TextureManager::decode(resources_, "map/decorations/" + std::string(sprite) + ".png")).first;
    }
    return found->second ? &*found->second : nullptr;
}

// The map's picture as a texture, made the first time it is drawn (the item frame, the cartography window, the window's preview) and made
// again when the map has filled in further: a map's texture is the map's own pixels, so it is remade as the player explores.
const Texture2D* GameSession::mapTexture(int id, bool onFrame) {
    const MapData* map = maps_.find(id);
    if (map == nullptr) return nullptr;
    const int explored = map->exploredPixels();
    // What the picture is made from: the explored pixels, and the icons it shows (their kind, place and turn), so a moving icon is drawn again.
    // (a server's picture changes pixels without changing how many are explored: its revision counts those too)
    std::size_t signature = static_cast<std::size_t>(explored) * 1000003u + map->revision;
    bool icons = false;
    for (const MapMark& mark : map->marks) {
        const MapDecorationKind* kind = mapDecorationKind(mark.type);
        if (kind == nullptr || (onFrame && !kind->onFrame)) continue;
        icons = true;
        std::size_t h = std::hash<std::string>{}(mark.key) * 31u + std::hash<std::string>{}(mark.type);
        h = h * 1000003u + static_cast<std::size_t>(mark.x + 256) * 65536u + static_cast<std::size_t>(mark.z + 256) * 16u + static_cast<std::size_t>(mark.rot);
        signature = signature * 1000003u ^ h;
    }
    if (explored == 0 && !icons) return nullptr;  // (nothing seen yet and no icon: the parchment alone is drawn)
    MapPicture& picture = mapTextures_[std::pair<int, bool>{id, onFrame}];
    if (picture.texture == nullptr) picture.texture = std::make_unique<Texture2D>();
    if (picture.signature != signature) {
        // (the pixels, swapped in so the address other frames hold stays valid)
        Texture2D fresh(mapImage(*map, onFrame, [this](std::string_view sprite) { return mapSprite(sprite); }), FilterMode::Nearest);
        picture.texture->swap(fresh);
        picture.signature = signature;
    }
    return picture.texture.get();
}

// ---------------------------------------------------------------------------------------------------------------
// The lectern

// LecternBlock.useWithoutItem: a lectern with a book on it opens on the page it was left at. (The book is put on with a right click while
// holding one: LecternBlock.tryPlaceBook, in game_session_blocks.cpp.)
bool GameSession::openLectern(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    BlockStorage& storage = storages_.ensure(pos, StorageKind::Lectern);
    ItemStack& book = storage.items.item(0);
    if (book.isEmpty()) return false;  // (an empty lectern opens nothing: it is just a stand)
    readBookComponents(book);          // (a book from a server keeps its pages in its components)
    if (!book.book.present) {          // (a book with nothing written in it is still a book: one blank page)
        book.book.present = true;
        book.book.pages.push_back(StyledText{});
    }
    openLocalMenu(RemoteMenuKind::Lectern, 0, &storage.items, true, services_.language.get("container.lectern"), StorageKind::Lectern, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    lecternPos_ = pos;
    menu->onBookPageTurned = [this](int delta) { turnLecternPage(delta); };
    menu->onTakeBook = [this] { takeLecternBook(); };
    menu->onBookDone = [this] {
        remoteMenuOpen_ = false;
        lecternPos_.reset();
        requestContainerClose();
    };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        lecternPos_.reset();
    };
    showLecternPage();
    falcon::log::line("lectern at %d %d %d: \"%s\" by %s, %d page(s), open at %d\n", x, y, z, book.book.title.c_str(), book.book.author.c_str(),
                      book.book.pageCount(), storage.lectern.page);
    return true;
}

// The page the window shows: the block's own page of its book, with the page count and the redstone signal that page gives.
void GameSession::showLecternPage() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !lecternPos_) return;
    BlockStorage* storage = storages_.find(*lecternPos_);
    if (storage == nullptr || storage->kind != StorageKind::Lectern) return;
    const ItemStack& book = storage->items.item(0);
    const int pages = lecternPageCount(book.book);
    if (pages <= 0) return;
    storage->lectern.page = std::clamp(storage->lectern.page, 0, pages - 1);
    const StyledText page = storage->lectern.page < book.book.pageCount() ? book.book.pages[static_cast<std::size_t>(storage->lectern.page)] : StyledText{};
    menu->setBookPage(storage->lectern.page, pages, page, book.book.title, book.book.author);
}

// LecternBlockEntity.pageBack / pageForward: the page turns within the book (the last page cannot be passed), and is heard.
void GameSession::turnLecternPage(int delta) {
    if (!lecternPos_) return;
    BlockStorage* storage = storages_.find(*lecternPos_);
    if (storage == nullptr || storage->kind != StorageKind::Lectern) return;
    const int pages = lecternPageCount(storage->items.item(0).book);
    const int page = lecternPageTurned(storage->lectern.page, pages, delta);
    if (page == storage->lectern.page) return;
    storage->lectern.page = page;
    // LecternBlockEntity.setPage -> LecternBlock.signalPageChange: the turn is a two-tick redstone pulse out of the lectern.
    if (redstone_) redstone_->lecternPageChanged((*lecternPos_)[0], (*lecternPos_)[1], (*lecternPos_)[2]);
    showLecternPage();
    const std::array<double, 3> where = {(*lecternPos_)[0] + 0.5, (*lecternPos_)[1] + 0.5, (*lecternPos_)[2] + 0.5};
    playWorldSound("item.book.page_turn", SoundSource::Blocks, 1.0f, 1.0f, &where);
    // (the redstone signal a comparator reads follows the page: LecternBlockEntity.getRedstoneSignal, read by world/redstone.cpp)
    falcon::log::line("lectern at %d %d %d: page %d of %d, signal %d\n", (*lecternPos_)[0], (*lecternPos_)[1], (*lecternPos_)[2], page + 1, pages,
                      lecternSignal(page, pages));
}

// LecternScreen's "Take Book": the book leaves the lectern for the player's inventory.
void GameSession::takeLecternBook() {
    if (!lecternPos_) return;
    BlockStorage* storage = storages_.find(*lecternPos_);
    if (storage == nullptr || storage->kind != StorageKind::Lectern) return;
    ItemStack book = storage->items.item(0);
    if (book.isEmpty()) return;
    storage->items.item(0) = ItemStack();
    storage->lectern.page = 0;
    inventory_.placeItemBack(std::move(book), [this](const ItemStack& s) { dropFromPlayer(s); });
    playWorldSound("item.book.put", SoundSource::Players, 1.0f, 1.0f);
    falcon::log::line("took the book from the lectern at %d %d %d\n", (*lecternPos_)[0], (*lecternPos_)[1], (*lecternPos_)[2]);
    requestContainerClose();
}

// ---------------------------------------------------------------------------------------------------------------
// A book in the hand

// BookViewScreen (a written book) and BookEditScreen (a writable one): the pages, and a writable book signed into a written one. A page is
// typed as one line and wrapped when it is drawn, where the game's own editor wraps as it is typed.
bool GameSession::openBook(int slot) {
    if (slot < 0 || slot >= Inventory::kSize) return false;
    ItemStack& stack = inventory_.item(slot);
    if (stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    if (name != "written_book" && name != "writable_book") return false;
    readBookComponents(stack);
    if (!stack.book.present) stack.book.present = true;
    if (stack.book.pages.empty()) stack.book.pages.push_back(StyledText{});
    bookSlot_ = slot;
    openLocalMenu(RemoteMenuKind::Book, 0, nullptr, true, services_.language.get(name == "writable_book" ? "book.edit.title" : "book.view.title"), StorageKind::None, nullptr);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) {
        bookSlot_ = -1;
        return false;
    }
    menu->bookEditable = name == "writable_book";
    menu->bookPage = 0;
    menu->onBookPageTurned = [this](int delta) { turnBookPage(delta); };
    menu->onBookPageTyped = [this](const std::string& text) { editBookPage(text); };
    menu->onBookSigned = [this](const std::string& title) { signBook(title); };
    menu->onBookDone = [this] {
        trimBlankBookPages();
        remoteMenuOpen_ = false;
        bookSlot_ = -1;
        requestContainerClose();
    };
    menu->onRemoved = [this] {
        trimBlankBookPages();
        remoteMenuOpen_ = false;
        bookSlot_ = -1;
    };
    showBookPage();
    falcon::log::line("opened the %s in slot %d: \"%s\", %d page(s)\n", name.c_str(), slot, stack.book.title.c_str(), stack.book.pageCount());
    return true;
}

void GameSession::showBookPage() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    const ItemStack& stack = inventory_.item(bookSlot_);
    const BookContent& book = stack.book;
    const int pages = std::max(1, book.pageCount());
    menu->bookPage = std::clamp(menu->bookPage, 0, pages - 1);
    const StyledText page = menu->bookPage < book.pageCount() ? book.pages[static_cast<std::size_t>(menu->bookPage)] : StyledText{};
    menu->setBookPage(menu->bookPage, pages, page, book.title, book.author);
}

void GameSession::turnBookPage(int delta) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    ItemStack& stack = inventory_.item(bookSlot_);
    // BookEditScreen.pageForward: turning past the last page of a writable book adds an empty page (BookEditScreen.appendPageToBook,
    // up to 100 pages, WritableBookContent.MAX_PAGES), and turns to it.
    if (delta > 0 && stack.type().name == "writable_book" && menu->bookPage >= stack.book.pageCount() - 1 && stack.book.pageCount() < 100) {
        stack.book.pages.push_back(StyledText{});
        stack.components = writableBookComponents(stack.book.pages);
    }
    const int pages = std::max(1, inventory_.item(bookSlot_).book.pageCount());
    const int page = std::clamp(menu->bookPage + delta, 0, pages - 1);
    if (page == menu->bookPage) return;
    menu->bookPage = page;
    showBookPage();
    playWorldSound("item.book.page_turn", SoundSource::Players, 1.0f, 1.0f);
}

// The page as it was typed (one line): the game's editor keeps a page's styling, and text typed here is the page's own.
void GameSession::editBookPage(const std::string& text) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    ItemStack& stack = inventory_.item(bookSlot_);
    if (stack.type().name != "writable_book") return;
    BookContent& book = stack.book;
    if (book.pages.empty()) book.pages.push_back(StyledText{});
    const int page = std::clamp(menu->bookPage, 0, static_cast<int>(book.pages.size()) - 1);
    std::string cut = text;
    if (cut.size() > kMaxBookPageChars) cut.resize(kMaxBookPageChars);
    book.pages[static_cast<std::size_t>(page)] = parseLegacyFormatting(cut);
    stack.components = writableBookComponents(book.pages);  // (the item's own components say what is written in it, as the game's do)
}

// BookEditScreen.eraseEmptyTrailingPages: the empty pages at the end of a writable book go when it is closed or signed, and its
// components follow the pages that are left.
void GameSession::trimBlankBookPages() {
    if (bookSlot_ < 0) return;
    ItemStack& stack = inventory_.item(bookSlot_);
    if (stack.type().name != "writable_book") return;
    bool changed = false;
    while (!stack.book.pages.empty()) {
        bool blank = true;
        for (const TextSpan& span : stack.book.pages.back()) {
            if (!span.text.empty()) blank = false;
        }
        if (!blank) break;
        stack.book.pages.pop_back();
        changed = true;
    }
    if (changed) stack.components = writableBookComponents(stack.book.pages);
}

// BookSignScreen's finalise: a writable book becomes a written one, the pages kept, under the title that was typed and the player's name.
void GameSession::signBook(const std::string& title) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    trimBlankBookPages();  // (the Sign button saves the pages first, as BookEditScreen's does)
    ItemStack& stack = inventory_.item(bookSlot_);
    if (stack.type().name != "writable_book") return;
    const std::string pageTitle = title.empty() ? std::string("Untitled") : title;
    const ItemStack written = signedBook(stack, pageTitle, services_.playerName);
    if (written.isEmpty()) return;
    if (stack.count <= 1) {
        stack = written;
    } else {
        stack.shrink(1);
        ItemStack copy = written;
        inventory_.placeItemBack(std::move(copy), [this](const ItemStack& s) { dropFromPlayer(s); });
    }
    playWorldSound("item.book.put", SoundSource::Players, 1.0f, 1.0f);
    falcon::log::line("signed a book: \"%s\" by %s, %d page(s)\n", pageTitle.c_str(), services_.playerName.c_str(), written.book.pageCount());
    remoteMenuOpen_ = false;
    bookSlot_ = -1;
    requestContainerClose();
}

// ---------------------------------------------------------------------------------------------------------------
// The crafter

// CrafterBlock.useWithoutItem: the 3 x 3 grid, the switch on each slot and the preview of what a pulse would make.
bool GameSession::openCrafter(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    BlockStorage& storage = storages_.ensure(pos, StorageKind::Crafter);
    openLocalMenu(RemoteMenuKind::Crafter, 0, &storage.items, true, services_.language.get("container.crafter"), StorageKind::Crafter, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->setCrafterDisabled(storage.crafter.disabled);
    menu->onSlotsChanged = [this] { updateCrafterPreview(); };
    menu->onCrafterToggle = [this](int slot) { toggleCrafterSlot(slot); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
    };
    updateCrafterPreview();
    int switchedOff = 0;
    for (int i = 0; i < 9; ++i) {
        if (!crafterSlotEnabled(storage.crafter, i)) ++switchedOff;
    }
    falcon::log::line("crafter at %d %d %d: %d slot(s) switched off\n", x, y, z, switchedOff);
    return true;
}

// CrafterMenu's preview: the recipe the grid makes, with the slots whose switch is off read as empty (so a switched-off slot neither takes
// part in the recipe nor is spent by it). Nothing is made here: the pulse is what crafts.
void GameSession::updateCrafterPreview() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCrafter() || !stationPos_) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Crafter) return;
    menu->crafterPreview = ItemStack();
    if (const auto recipes = currentRecipeManager()) {
        std::vector<ItemStack> grid(9);
        for (int i = 0; i < 9; ++i) {
            if (crafterSlotEnabled(storage->crafter, i)) grid[static_cast<std::size_t>(i)] = storage->items.item(i);
        }
        if (const auto match = recipes->find(CraftingInput::fromGrid(3, 3, grid)); match.has_value() && !match->result.isEmpty()) menu->crafterPreview = match->result;
    }
    menu->crafterTriggered = storage->crafter.triggered;
}

// CrafterScreen.slotClicked on an empty slot: its switch flips. A slot that holds something keeps its switch as it is (the game's screen only
// answers a click on an empty slot).
void GameSession::toggleCrafterSlot(int slot) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCrafter() || !stationPos_ || slot < 0 || slot >= 9) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Crafter) return;
    if (!storage->items.item(slot).isEmpty()) return;
    const bool enabled = !crafterSlotEnabled(storage->crafter, slot);
    setCrafterSlotEnabled(storage->crafter, slot, enabled);
    menu->setCrafterSlotDisabled(slot, !enabled);
    updateCrafterPreview();
}

// CrafterBlock.tick, the four-tick tick a rising redstone edge schedules (world/redstone.cpp): the grid is crafted, one of each ingredient
// goes, and what it made is thrown out of the block's front face -- into a container that is there, or onto the ground in front of it.
void GameSession::craftFrom(int x, int y, int z) {
    if (remote_) return;
    const Block here = renderer_.level().block(x, y, z);
    if (registry_->type(here).name != "crafter") return;  // (broken or replaced in the four ticks since the pulse)
    BlockStorage* storage = storages_.find({x, y, z});
    if (storage == nullptr || storage->kind != StorageKind::Crafter) return;
    const CrafterCraft craft = craftFromGrid(*storage, currentRecipeManager().get());
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    if (!craft.made) {
        playWorldSound("block.crafter.fail", SoundSource::Blocks, 1.0f, 1.0f, &where);
        falcon::log::line("crafter at %d %d %d: nothing can be made of its grid\n", x, y, z);  // (a test aid)
        return;
    }
    storage->crafter.craftingTicks = 6;  // (CrafterBlockEntity.craftingTicks: the block shows it crafting for six ticks)
    storage->crafter.crafting = true;
    if (renderer_.level().isLoaded(x, z)) setBlock(x, y, z, registry_->with(here, "crafting", "true"));
    // The front is the first half of the block's `orientation` ("north_up", "up_east"): the way the crafter was put down facing.
    const std::string_view orientation = registry_->get(here, "orientation");
    const std::string_view front = orientation.substr(0, orientation.find('_'));
    const int face = dispenseFaceOf(front);
    // The face (dispenseFaceOf's order: east, west, up, down, south, north) as Direction.get3DDataValue (down, up, north, south, west, east).
    static constexpr int kFaceDataNumber[6] = {5, 4, 1, 0, 3, 2};
    const std::array<int, 3> cell = face >= 0 ? dispenseCell(face, x, y, z) : std::array<int, 3>{x, y, z};
    // CrafterBlock.dispenseFrom: the result, then each thing left over from the recipe, goes through CrafterBlock.dispenseItem. A container in
    // front takes it (a crafter always; another while it has room), and what does not fit is thrown out in front: that is the one place the
    // craft sound (level event 1049), the white smoke (2010) and the recipe's advancement (within 17 blocks) come from. A container that takes
    // all of it makes no sound.
    const auto dispenseCrafted = [&](ItemStack stack) {
        if (BlockStorage* target = storages_.find(cell); target != nullptr) {
            for (int i = 0; i < target->items.size() && !stack.isEmpty(); ++i) {
                ItemStack& slot = target->items.item(i);
                if (!slot.isEmpty() && slot.item == stack.item && slot.count + stack.count <= slot.maxStackSize() && isSameItemSameComponents(slot, stack)) {
                    slot.count += stack.count;
                    stack = ItemStack();
                }
            }
            for (int i = 0; i < target->items.size() && !stack.isEmpty(); ++i) {
                ItemStack& slot = target->items.item(i);
                if (slot.isEmpty()) {
                    slot = stack;
                    stack = ItemStack();
                }
            }
            if (stack.isEmpty()) return;
        }
        playWorldSound("block.crafter.craft", SoundSource::Blocks, 1.0f, 1.0f, &where);
        if (face >= 0) levelEventParticles(2010, x, y, z, kFaceDataNumber[face]);
        itemEntities_.spawn(stack, cell[0] + 0.5, cell[1] + 0.5, cell[2] + 0.5, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
        // Players within 17 blocks of a thrown item are told of the recipe (Crafters Crafting Crafters asks for the "crafter" recipe, whose id is
        // its result's name).
        if (std::abs(player_.x - (x + 0.5)) <= 17.0 && std::abs(player_.y - (y + 0.5)) <= 17.0 && std::abs(player_.z - (z + 0.5)) <= 17.0) {
            advancementEvent("crafter_recipe_crafted", {}, {}, {}, {}, craft.result.type().name);
        }
    };
    dispenseCrafted(craft.result);
    for (const ItemStack& left : craft.remainders) dispenseCrafted(left);
    falcon::log::line("crafter at %d %d %d: made %s, out to %d %d %d\n", x, y, z, craft.result.type().name.c_str(), cell[0], cell[1], cell[2]);
}

// LecternRenderer: the book lying open on the lectern. The game's own book model is not in the entity models (it is built by code), so the
// book is drawn from its own picture: the open spread of textures/entity/enchantment/enchanting_table_book.png (the pages are the
// central 14 x 16 of it, the cover the rest), laid flat on the lectern's top plate and leaning with it. The page turned to is not shown
// on the paper: only the book itself is, as the game shows the spread and the window shows the words.
void GameSession::renderLecternBooks(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0) return;
    if (!lecternBookTried_) {  // the book's picture, read once (as the beacon's beam picture is)
        lecternBookTried_ = true;
        if (const auto image = TextureManager::decode(resources_, "entity/enchantment/enchanting_table_book.png")) {
            lecternBookTexture_ = Texture2D(*image, FilterMode::Nearest);
        }
    }
    if (lecternBookTexture_.id() == 0) return;
    constexpr float kPageU0 = 16.0f / 64.0f, kPageU1 = 48.0f / 64.0f;  // (the open spread: the left page, the spine, the right page)
    constexpr float kPageV0 = 8.0f / 32.0f, kPageV1 = 24.0f / 32.0f;
    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    SpriteRenderer& sprites = renderer_.sprites();
    bool begun = false;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Lectern) continue;
        if (storage->items.item(0).isEmpty()) continue;  // (an empty lectern has no book on it)
        if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(block).name != "lectern") continue;
        // The book lies on the top plate, which leans 22.5 degrees toward the reader (the model's own rotation), and turns with the
        // lectern's facing.
        const std::string_view facing = registry_->get(block, "facing");
        const float yaw = facing == "north" ? 0.0f : facing == "east" ? 90.0f : facing == "south" ? 180.0f : 270.0f;
        const double radians = static_cast<double>(yaw) * 0.017453292519943295;
        const double cx = pos[0] + 0.5 - camPos[0], cz = pos[2] + 0.5 - camPos[2];
        const double cy = pos[1] + 0.98 - camPos[1];  // (the top of the lectern's plate)
        const double cosine = std::cos(radians), sine = std::sin(radians);
        constexpr double kHalf = 0.36;  // (the spread is 0.72 of a block across)
        constexpr double kLean = 0.13;  // (how far the far edge rises: the plate's 22.5 degrees)
        // The two edges of the book across its width, and the two along its depth, turned by the lectern's facing.
        const auto place = [&](double across, double back, double rise) {
            const double x = cx + across * cosine + back * sine;
            const double z = cz - across * sine + back * cosine;
            return std::array<float, 3>{static_cast<float>(x), static_cast<float>(cy + rise), static_cast<float>(z)};
        };
        const std::array<float, 3> left = place(-kHalf, -0.3, kLean), leftNear = place(-kHalf, 0.3, -kLean);
        const std::array<float, 3> right = place(kHalf, -0.3, kLean), rightNear = place(kHalf, 0.3, -kLean);
        int sky = 15, blockLight = 0;
        renderer_.lightAtWithCarried(pos[0], pos[1] + 1, pos[2], sky, blockLight);
        const std::array<float, 3> light = entityLightColor(sky, blockLight, static_cast<float>(services_.options.gamma));
        if (!begun) {
            sprites.begin(viewProj, fogColor, fogRange, lecternBookTexture_, nullptr, renderer_.lightmapTexture());
            begun = true;
        }
        sprites.quad(left, right, rightNear, leftNear, kPageU0, kPageV0, kPageU1, kPageV1, light, 1.0f);
    }
    if (begun) sprites.end();
}

// One game tick of every crafter: the six ticks of the crafting animation, and the block's `crafting` property following it.
void GameSession::tickCrafters() {
    if (remote_ || storages_.size() == 0) return;
    for (auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Crafter || storage->crafter.craftingTicks <= 0) continue;
        --storage->crafter.craftingTicks;
        const bool crafting = storage->crafter.craftingTicks > 0;
        if (crafting == storage->crafter.crafting) continue;
        storage->crafter.crafting = crafting;
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(block).name == "crafter") setBlock(pos[0], pos[1], pos[2], registry_->with(block, "crafting", crafting ? "true" : "false"));
    }
}

// FALCON_TEST_STATIONS=<name>[,<name>...]: a row of blocks three blocks in front of the player, at head height, each filled with something
// to open: cartography_table, lectern (a three-page written book on it), crafter (the first recipe of the recipe table in its grid). The
// player's inventory is given a written book, a writable book and two empty maps, so a scripted run can open a window and fill it. A test
// aid, as FALCON_TEST_DISPENSER is.
void GameSession::testWorkStations() {
    static const char* const spec = std::getenv("FALCON_TEST_STATIONS");
    static bool done = false;
    if (spec == nullptr || done || !ready_ || remote_) return;
    done = true;
    std::vector<std::string> names;
    const std::string list(spec);
    for (std::size_t at = 0; at < list.size();) {
        const std::size_t comma = list.find(',', at);
        const std::string name = list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        if (!name.empty()) names.push_back(name);
        if (comma == std::string::npos) break;
        at = comma + 1;
    }
    // What the player carries: a written book to read, a writable one to sign, and two empty maps to draw.
    const auto put = [this](const ItemStack& stack) { inventory_.placeItemBack(stack, [this](const ItemStack& s) { dropFromPlayer(s); }); };
    const Item bookItem = itemRegistry().find("written_book").value_or(Item::Air);
    if (bookItem != Item::Air) {
        ItemStack book(bookItem, 1);
        book.book.present = true;
        book.book.title = "Field Notes";
        book.book.author = services_.playerName;
        book.book.pages = {parseLegacyFormatting("The first page."), parseLegacyFormatting("\xC2\xA7" "cA red page\xC2\xA7" "r, and plain words after it."),
                           parseLegacyFormatting("The last page.")};
        book.components = writtenBookComponents(book.book);
        put(book);
    }
    if (const Item writable = itemRegistry().find("writable_book").value_or(Item::Air); writable != Item::Air) put(ItemStack(writable, 1));
    if (const Item empty = itemRegistry().find("map").value_or(Item::Air); empty != Item::Air) put(ItemStack(empty, 2));
    // The row of blocks, three ahead at head height and one to the right of the next, so that each of them is in view.
    const double radians = static_cast<double>(player_.yaw) * 0.017453292519943295;
    const int aheadX = static_cast<int>(std::floor(player_.x - std::sin(radians) * 3.0));
    const int aheadZ = static_cast<int>(std::floor(player_.z + std::cos(radians) * 3.0));
    const int y = static_cast<int>(std::floor(player_.y)) + 1;
    const int rightX = static_cast<int>(std::floor(std::cos(radians) + 0.5));
    const int rightZ = static_cast<int>(std::floor(-std::sin(radians) + 0.5));
    const int quadrant = static_cast<int>(std::floor(player_.yaw / 90.0f + 0.5f)) & 3;
    static constexpr const char* kFacing[4] = {"south", "west", "north", "east"};  // (Direction.fromYRot)
    const char* facing = kFacing[quadrant];
    int step = 0;
    for (const std::string& name : names) {
        const int x = aheadX + rightX * step, z = aheadZ + rightZ * step;
        ++step;
        if (name == "lectern") {
            const auto lectern = registry_->parse(std::string("lectern[facing=") + facing + "]");
            if (!lectern) {
                falcon::log::line("FALCON_TEST_STATIONS: this game's blocks have no lectern\n");
                continue;
            }
            setBlock(x, y, z, *lectern);
            BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Lectern);
            if (bookItem != Item::Air) {
                ItemStack book(bookItem, 1);
                book.book.present = true;
                book.book.title = "Field Notes";
                book.book.author = services_.playerName;
                book.book.pages = {parseLegacyFormatting("The lectern opens on this page."),
                                   parseLegacyFormatting("\xC2\xA7" "cA red page\xC2\xA7" "r, and plain words after it."),
                                   parseLegacyFormatting("The last page.")};
                book.components = writtenBookComponents(book.book);
                storage.items.item(0) = std::move(book);
            }
            falcon::log::line("FALCON_TEST_STATIONS: lectern at %d %d %d\n", x, y, z);
            continue;
        }
        if (name == "cartography_table") {
            const auto table = registry_->parse(std::string("cartography_table[facing=") + facing + "]");
            if (!table) {
                falcon::log::line("FALCON_TEST_STATIONS: this game's blocks have no cartography_table\n");
                continue;
            }
            setBlock(x, y, z, *table);
            // A map to copy, zoom and lock: centred here, and filled from the world by the next tick of the maps.
            if (MapData* map = maps_.create(dimension_, static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)))) {
                if (const Item filled = itemRegistry().find("filled_map").value_or(Item::Air); filled != Item::Air) {
                    ItemStack stack(filled, 1);
                    stack.mapId = map->id;
                    put(stack);
                }
                falcon::log::line("FALCON_TEST_STATIONS: cartography table at %d %d %d, map %d drawn\n", x, y, z, map->id);
            }
            continue;
        }
        if (name == "crafter") {
            const auto crafter = registry_->findBlock("crafter");
            if (!crafter) {
                falcon::log::line("FALCON_TEST_STATIONS: this game's blocks have no crafter\n");
                continue;
            }
            const int back = (quadrant + 2) & 3;
            Block placed = registry_->with(registry_->defaultState(*crafter), "orientation", std::string(kFacing[back]) + "_up");
            setBlock(x, y, z, placed);
            BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Crafter);
            // The grid gets the first recipe of the table that fits a 3 x 3, so the preview and a pulse both have something to make.
            if (const auto recipes = currentRecipeManager()) {
                for (const ShapedRecipe& recipe : recipes->shaped()) {
                    if (recipe.width > 3 || recipe.height > 3) continue;
                    for (int r = 0; r < recipe.height; ++r) {
                        for (int c = 0; c < recipe.width; ++c) {
                            const Ingredient& cell = recipe.cells[static_cast<std::size_t>(r * recipe.width + c)];
                            if (cell.items.empty()) continue;  // (an empty cell of the pattern)
                            storage.items.item(r * 3 + c) = ItemStack(static_cast<Item>(cell.items.front()), 1);
                        }
                    }
                    falcon::log::line("FALCON_TEST_STATIONS: crafter at %d %d %d with %s\n", x, y, z, recipe.id.c_str());
                    break;
                }
            }
            // A button against its back, pressed: the rising edge a crafter waits for (as FALCON_TEST_DISPENSER's).
            if (redstone_) {
                const std::array<int, 3> behind = {x - rightX, y, z - rightZ};
                if (const auto button = registry_->parse(std::string("stone_button[face=wall,facing=") + facing + ",powered=false]")) {
                    setBlock(behind[0], behind[1], behind[2], *button);
                    redstone_->use(behind[0], behind[1], behind[2]);
                }
            }
            continue;
        }
        falcon::log::line("FALCON_TEST_STATIONS: %s is none of lectern, cartography_table or crafter\n", name.c_str());
    }
}

}  // namespace falcon
