#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/text/language.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/enchantments.hpp"

#include <algorithm>
#include <array>
#include <random>
#include <string>
#include <vector>

// GameSession: the enchanting table — its window with the three offers, the bookshelves it draws on, the player's enchantment seed,
// and the click that pays for an offer and puts what it rolls on the item. The rules are the game's EnchantingTableBlock and
// EnchantmentMenu, with EnchantmentHelper's rolls in world/enchantments.cpp.

namespace falcon {

// The game's data files are read once, the first time something asks for them (a table is opened, or a blow lands with an enchanted
// weapon). Without them a table opens but offers nothing, which the log says.
const EnchantmentRegistry* GameSession::enchantments() {
    if (!enchantmentsTried_) {
        enchantmentsTried_ = true;
        std::string error;
        enchantments_ = EnchantmentRegistry::loadFromGameData(dataRoot_, itemRegistry(), error);
        if (!enchantments_) falcon::log::line("enchanting: %s (a table will offer nothing)\n", error.c_str());
    }
    return enchantments_.get();
}

// EnchantmentHelper.getBlockEfficiency under Player.getDigSpeed: efficiency's attribute is level * level + 1 (the data's levels_squared).
float GameSession::toolEfficiencyBonus(const ItemStack& tool) {
    if (tool.enchantments.empty()) return 0.0f;
    const int level = enchantmentLevel(tool, "minecraft:efficiency");
    if (level <= 0) return 0.0f;
    const EnchantmentRegistry* registry = enchantments();
    const EnchantmentDef* def = registry != nullptr ? registry->find("minecraft:efficiency") : nullptr;
    return static_cast<float>(level * level) + (def != nullptr ? def->miningEfficiencyAdded : 1.0f);
}

// Unbreaking's roll (the game's remove_binomial): true when this point of wear does not land.
bool GameSession::wearSkipped(const ItemStack& stack) {
    if (stack.enchantments.empty() || enchantmentLevel(stack, "minecraft:unbreaking") <= 0) return false;
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr) return false;
    const float chance = durabilityIgnoreChance(stack, *registry);
    return chance > 0.0f && randomFloat() < chance;
}

int GameSession::toolFortune(const ItemStack& tool) { return tool.enchantments.empty() ? 0 : enchantmentLevel(tool, "minecraft:fortune"); }

int GameSession::killerLooting() {
    const ItemStack& weapon = inventory_.selectedItem();
    return weapon.enchantments.empty() ? 0 : enchantmentLevel(weapon, "minecraft:looting");
}

std::vector<ItemStack> GameSession::wornArmor() const {
    std::vector<ItemStack> worn;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty()) worn.push_back(stack);
    }
    return worn;
}

// EnchantingTableBlock.isValidBookshelf over the game's own block tags, for the table at (x, y, z): the shelves stand in the ring two
// blocks out (BookShelf offsets: -2..2 in x and z, the outside of the square, at the table's level and one above) and nothing blocks
// the cell above a shelf. 15 shelves are as much as a table can draw on.
int GameSession::bookshelfPowerAt(int x, int y, int z) {
    if (!blockTags_) return 0;
    const auto blockAt = [this](int bx, int by, int bz) { return static_cast<std::size_t>(registry_->state(renderer_.level().block(bx, by, bz)).block); };
    const auto isShelf = [&](int dx, int dy, int dz) { return blockTags_->contains("#minecraft:enchantment_power_provider", blockAt(x + dx, y + dy, z + dz)); };
    const auto isClear = [&](int dx, int dy, int dz) {
        // (EnchantingTableBlock.isValidBookshelf: the cell above the shelf passes the power: air, a plant, a torch ...)
        return blockTags_->contains("#minecraft:enchantment_power_transmitter", blockAt(x + dx, y + dy, z + dz));
    };
    return bookshelfPower(isShelf, isClear);
}

bool GameSession::openEnchantingTable(int x, int y, int z) {
    if (!enchantments()) return false;
    const std::array<int, 3> pos = {x, y, z};
    // The two slots belong to the window, not to the block (an enchanting table has no block entity to keep them in).
    openLocalMenu(RemoteMenuKind::Enchanting, 0, nullptr, true, services_.language.get("container.enchant"), StorageKind::None, &pos);
    if (!remoteMenu_) return false;
    enchantingTablePos_ = pos;
    remoteMenu_->onButton = [this](int button) { enchantItem(button); };
    remoteMenu_->onSlotsChanged = [this] { updateEnchantingOffers(); };
    remoteMenu_->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        enchantingTablePos_.reset();
    };
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.enchantment_table.use", SoundSource::Blocks, 0.5f, randomFloat() * 0.1f + 0.9f, &where);
    const int bookshelves = bookshelfPowerAt(x, y, z);
    updateEnchantingOffers();
    falcon::log::line("enchanting table at %d %d %d: %d bookshelves\n", x, y, z, bookshelves);
    return true;
}

// EnchantmentMenu.slotsChanged, for a table this game runs: the power of the shelves around it, the item's own enchantability and the
// player's seed give the three costs; each offer also shows the one enchantment of its roll that a clue names (the game picks one of
// the roll at random, which is what the tooltip then says).
void GameSession::updateEnchantingOffers() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || menu->kind() != RemoteMenuKind::Enchanting) return;
    for (int i = 0; i < 3; ++i) {
        menu->setData(i, 0);
        menu->setData(4 + i, -1);
        menu->setData(7 + i, -1);
    }
    menu->setData(3, enchantmentSeed_);
    const ItemStack& item = menu->slot(0).getItem();
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr || item.isEmpty()) return;
    const int enchantability = item.enchantability();  // (the stack's enchantable component, else its item's)
    if (enchantability <= 0) return;  // (ItemStack.isEnchantable: no enchantable component, nothing to offer)
    const int power = enchantingTablePos_ ? bookshelfPowerAt((*enchantingTablePos_)[0], (*enchantingTablePos_)[1], (*enchantingTablePos_)[2]) : 0;
    // The costs come one after another from one stream seeded with the player's seed; each offer's roll is its own stream, seeded with
    // the seed plus the offer's number (EnchantmentMenu.getEnchantmentList).
    std::mt19937 costsRandom(static_cast<std::uint32_t>(enchantmentSeed_));
    int costs[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        costs[i] = enchantmentCost(costsRandom, i, power, enchantability);
        if (costs[i] < i + 1) costs[i] = 0;  // an offer is never cheaper than the levels it takes
        menu->setData(i, costs[i]);
    }
    for (int i = 0; i < 3; ++i) {
        if (costs[i] <= 0) continue;
        std::mt19937 roll(static_cast<std::uint32_t>(enchantmentSeed_ + i));
        const std::optional<AppliedEnchantment> clue = clueOf(costs[i], item.item, *registry, roll);
        if (!clue) continue;
        menu->setData(4 + i, registry->indexOf(clue->id));
        menu->setData(7 + i, clue->level);
    }
}

// EnchantmentMenu.clickMenuButton: the offer has to be there, the lapis too (one, two or three pieces for the three buttons) and so
// have the levels the offer asks for. What it costs is the button's own number of levels (not the offer's requirement), and the
// roll it puts on the item is the one the offer's clue came from.
bool GameSession::enchantItem(int button) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || menu->kind() != RemoteMenuKind::Enchanting || button < 0 || button > 2) return false;
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr) return false;
    const int cost = menu->data(button);
    const int need = button + 1;
    const ItemStack item = menu->slot(0).getItem();
    const int lapis = menu->slot(1).getItem().isEmpty() ? 0 : menu->slot(1).getItem().count;
    if (cost <= 0 || item.isEmpty()) return false;
    if (!creative() && (lapis < need || vitals_.level < need || vitals_.level < cost)) return false;
    std::mt19937 roll(static_cast<std::uint32_t>(enchantmentSeed_ + button));
    const std::vector<AppliedEnchantment> rolled = rollEnchantments(cost, item.item, *registry, roll);
    if (rolled.empty()) return false;
    // What is paid: the levels of the button and as much lapis (Player.onEnchantmentPerformed / EnchantmentMenu's own lapis).
    if (!creative()) {
        vitals_.level = std::max(0, vitals_.level - need);
        if (vitals_.level == 0) vitals_.progress = 0.0f;
        ItemStack& lapisStack = menu->slot(1).getItem();
        lapisStack.shrink(need);
        if (lapisStack.isEmpty()) lapisStack = ItemStack();
        menu->slot(1).setChanged();
    }
    // A book is enchanted into an enchanted book (EnchantmentHelper.enchantItem); anything else keeps its own item.
    ItemStack result = item;
    if (result.type().name == "book") {
        if (const auto book = itemRegistry().find("enchanted_book")) {
            result.item = *book;
            result.count = 1;
        }
    }
    for (const AppliedEnchantment& e : rolled) applyEnchantment(result, e.id, e.level);
    menu->slot(0).set(result);
    // The seed moves on, so the next offers are new ones (the game sets the player's seed from the menu's random and broadcasts it).
    enchantmentSeed_ = static_cast<int>(roll());
    updateEnchantingOffers();
    addStat("custom/enchant_item");
    advancementEvent("enchanted_item");
    std::string names;
    for (const AppliedEnchantment& e : rolled) {
        if (!names.empty()) names += ", ";
        const EnchantmentDef* def = registry->find(e.id);
        names += enchantmentDisplayName(e.id, e.level, services_.language, def != nullptr ? def->maxLevel : 0);
    }
    falcon::log::line("enchanting: %s -> %s (offer %d, %d levels and %d lapis; level %d, lapis left %d)\n", item.type().name.c_str(), names.c_str(), need,
                      creative() ? 0 : need, creative() ? 0 : need, vitals_.level,
                      menu->slot(1).getItem().isEmpty() ? 0 : menu->slot(1).getItem().count);
    return true;
}

// ExperienceOrb.repairPlayerItems: one damaged item with mending, picked at random from what is worn and held, takes the experience before
// the player is given any, two points of durability a point of experience; what it does not need goes on to another.
void GameSession::repairWithMending(int& points) {
    while (points > 0 && !remote_) {
        std::vector<ItemStack*> worn;
        for (ItemStack* stack : {&inventory_.selectedItem(), &inventory_.offhand(), &inventory_.item(Inventory::kFeet), &inventory_.item(Inventory::kLegs),
                                 &inventory_.item(Inventory::kChest), &inventory_.item(Inventory::kHead)}) {
            if (stack->isEmpty() || !stack->isDamageable() || stack->damage <= 0 || stack->enchantments.empty()) continue;
            if (enchantmentLevel(*stack, "minecraft:mending") > 0) worn.push_back(stack);
        }
        if (worn.empty()) return;  // (nothing enchanted: the game's data files are not read for nothing)
        if (enchantments() == nullptr) return;
        ItemStack& stack = *worn[std::min(worn.size() - 1, static_cast<std::size_t>(randomFloat() * static_cast<float>(worn.size())))];
        const int repaired = std::min(stack.damage, points * 2);
        stack.damage -= repaired;
        points -= (repaired + 1) / 2;
    }
}

}  // namespace falcon
