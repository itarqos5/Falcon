#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/item_names.hpp"
#include "falcon/text/language.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/anvil.hpp"

#include <algorithm>
#include <array>
#include <string>

// GameSession: the anvil — its window, the result AnvilMenu.createResult works out of the two slots and the name box as they change, and
// the click that takes it: the levels, the material spent, the prior work penalty the item keeps, and the anvil's own wear. The rules
// themselves are in world/anvil.cpp.

namespace falcon {

// What repairs what, from the items' own repairable component, read the first time an anvil is opened. Without it an anvil still opens
// and renames, combines two of one item and merges enchantments; it just cannot repair with a material, which the log says.
const RepairMaterials* GameSession::repairMaterials() {
    if (!repairMaterialsTried_) {
        repairMaterialsTried_ = true;
        std::string error;
        repairMaterials_ = RepairMaterials::loadFromGameData(dataRoot_, itemRegistry(), error);
        if (repairMaterials_ == nullptr) falcon::log::line("anvil: %s (no material will repair anything)\n", error.c_str());
    }
    return repairMaterials_.get();
}

bool GameSession::openAnvil(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    // An anvil has no block entity: the three slots belong to the window, and go back to the player when it is closed (the result does not).
    openLocalMenu(RemoteMenuKind::Anvil, 0, nullptr, true, services_.language.get("container.repair"), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    anvilPos_ = pos;
    anvilName_.clear();
    anvilNameTouched_ = false;
    anvilItemShown_ = -2;
    menu->onSlotsChanged = [this] { updateAnvilResult(); };
    menu->onRename = [this](const std::string& name) {  // AnvilScreen's name box -> AnvilMenu.setItemName
        anvilName_ = name;
        anvilNameTouched_ = true;
        updateAnvilResult();
    };
    menu->onAnvilTaken = [this] { takeAnvilResult(); };  // (the slot's onTake: AnvilMenu.onTake)
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        anvilPos_.reset();
        anvilName_.clear();
        anvilNameTouched_ = false;
        anvilItemShown_ = -2;
    };
    (void)repairMaterials();  // (read here rather than on the first change, so the log line comes with the window)
    updateAnvilResult();
    falcon::log::line("anvil at %d %d %d: %s\n", x, y, z, registry_->type(renderer_.level().block(x, y, z)).name.c_str());
    return true;
}

// AnvilMenu.createResult, for the open window. The name box says what the player typed; until they type anything it says the first
// item's own name, and a different item in the first slot starts the box again (AnvilScreen.slotChanged).
void GameSession::updateAnvilResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localAnvil()) return;
    const ItemStack& first = menu->slot(0).getItem();
    const ItemStack& second = menu->slot(1).getItem();
    const int shown = first.isEmpty() ? -1 : static_cast<int>(first.item);
    if (shown != anvilItemShown_) {
        anvilItemShown_ = shown;
        anvilName_.clear();
        anvilNameTouched_ = false;
    }
    const std::string shownName = first.isEmpty() ? std::string() : itemDisplayName(first, services_.language);
    const std::string typed = anvilNameTouched_ ? anvilName_ : shownName;
    const AnvilResult made = createAnvilResult(first, second, typed, shownName, enchantments(), repairMaterials());
    menu->setAnvilResult(made.result, made.cost, made.materialsUsed);
    if (!made.empty()) {
        // (a test aid: what the two slots made, at what wear, for how many levels)
        const auto wear = [](const ItemStack& s) { return s.type().name + (s.damage > 0 ? "/" + std::to_string(s.damage) : std::string()); };
        std::string enchantments;
        for (const AppliedEnchantment& e : made.result.enchantments) {
            enchantments += " " + e.id + ":" + std::to_string(e.level);
        }
        falcon::log::line("anvil: %s + %s -> %s%s (%d levels%s%s)\n", wear(first).c_str(), second.isEmpty() ? "-" : wear(second).c_str(), wear(made.result).c_str(),
                          enchantments.c_str(), made.cost, made.renamed ? ", renamed" : "",
                          made.materialsUsed > 0 ? (", " + std::to_string(made.materialsUsed) + " material(s) spent").c_str() : "");
    }
}

// AnvilMenu.onTake: what the result cost is paid, the first slot is used up, so many of the second, and in survival the anvil itself
// wears one use in eight. A player who builds freely pays nothing and does not wear the anvil.
void GameSession::takeAnvilResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localAnvil()) return;
    const int cost = menu->data(0);
    const int materials = menu->anvilMaterialsUsed();
    if (!creative() && cost > 0) {
        vitals_.level = std::max(0, vitals_.level - cost);
        if (vitals_.level == 0) vitals_.progress = 0.0f;
    }
    // The slots: the first is gone, the second loses what the repair used (anything left of it stays there, as the game's does). One
    // setChanged once both are up to date, which works the (now empty) result out again.
    ItemStack& first = menu->slot(0).getItem();
    ItemStack& second = menu->slot(1).getItem();
    first = ItemStack();
    if (materials > 0) {
        second.shrink(materials);
        if (second.isEmpty()) second = ItemStack();
    } else {
        second = ItemStack();
    }
    menu->slot(0).setChanged();
    if (!anvilPos_) return;
    const std::array<int, 3> pos = *anvilPos_;
    const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
    const std::string& name = registry_->type(block).name;
    // AnvilBlock.damage: one use in eight (0.12) chips it — anvil, chipped anvil, damaged anvil, gone; the sound is the anvil's own.
    bool broke = false;
    if (!creative() && randomFloat() < 0.12f) {
        const std::string_view facing = registry_->get(block, "facing");
        if (name != "anvil" && name != "chipped_anvil") {
            broke = true;
            if (const auto air = registry_->find("air")) setBlock(pos[0], pos[1], pos[2], *air);
        } else if (const auto next = registry_->find(name == "anvil" ? "chipped_anvil" : "damaged_anvil")) {
            setBlock(pos[0], pos[1], pos[2], facing.empty() ? *next : registry_->with(*next, "facing", facing));
        }
    }
    playWorldSound(broke ? "block.anvil.destroy" : "block.anvil.use", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (broke) {  // (the window's block is gone: nothing is left to use)
        containerCloseRequested_ = true;
    }
    // (a test aid: what was paid and what the two slots are left with, and how worn the anvil now is)
    const std::string leftInSecond = menu->slot(1).hasItem() ? std::to_string(menu->slot(1).getItem().count) : std::string("0");
    falcon::log::line("anvil used: %d levels paid, level %d left, %d material(s) spent, %s left in the second slot, first slot %s, anvil %s\n",
                      creative() ? 0 : cost, vitals_.level, materials, leftInSecond.c_str(), menu->slot(0).hasItem() ? "occupied" : "empty",
                      broke ? "gone" : registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name.c_str());
}

}  // namespace falcon
