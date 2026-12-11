#pragma once

#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

// The anvil: the game's AnvilMenu (an ItemCombinerMenu) and the two questions of the game's data it asks.
//
// The window itself is a RemoteMenu (RemoteMenuKind::Anvil) and the work is done by GameSession (game_session_anvil.cpp); this file is
// the rules alone, so they can be tried without a window: what the two slots and the name box make (createResult), what a use costs
// (AnvilMenu's cost), and what is left of the anvil afterwards.

// AnvilMenu.MAX_NAME_LENGTH: a name is cut to this many characters (the name box will not type more either).
inline constexpr int kAnvilMaxNameLength = 50;
// AnvilMenu's COST_LIMIT: an operation of 40 levels or more cannot be taken, however many levels the player has ("Too Expensive!").
// A player who builds freely (creative) is not held to it.
inline constexpr int kAnvilTooExpensive = 40;

// What repairs an item when it is put in the second slot, as the item's own minecraft:repairable component says (items.json): a
// "#minecraft:..." tag of data/minecraft/tags/item, an item id, or a list of them. Item.isValidRepairItem asks this.
// Main thread only: read once, the first time an anvil is opened.
class RepairMaterials {
public:
    // Reads the repairable component of every item and the item tags it names (ItemTags). Null and `error` when the game's files
    // have no item with one (then only the same-item repair and the name work).
    [[nodiscard]] static std::shared_ptr<const RepairMaterials> loadFromGameData(const std::filesystem::path& dataRoot,
                                                                                const ItemRegistry& items, std::string& error);
    // A repair rule of its own (a test, or a data pack).
    void define(Item item, std::vector<Item> materials);
    // Item.isValidRepairItem(target, material): the material is one of the target's own repair items.
    [[nodiscard]] bool repairs(Item target, Item material) const;
    // How many items the data gives a repair material (0: nothing repairs anything).
    [[nodiscard]] std::size_t itemCount() const { return byItem_.size(); }

private:
    std::unordered_map<std::uint16_t, std::vector<std::uint16_t>> byItem_;
};

// What AnvilMenu.createResult made of the two slots: the stack the result slot shows (empty when the game shows nothing, which the
// window draws as the crossed-out arrow), the levels it costs in all (the operation, the merged enchantments and the prior work), how
// many of the second slot the result spends when it is taken, and whether the name is not the item's own.
struct AnvilResult {
    ItemStack result;
    int cost = 0;
    int materialsUsed = 0;  // AnvilMenu's repairItemCountCost
    bool renamed = false;
    [[nodiscard]] bool empty() const { return result.isEmpty(); }
};

// AnvilMenu.createResult: `name` is what the name box holds and `shownName` what the first stack is called now (itemDisplayName): a
// different name is a rename (one level), and a name of nothing but spaces takes one away. `registry` (the enchantments) and
// `materials` may be null: then nothing merges and no material repairs (the same-item repair and the name still work).
//
// The result carries the prior work penalty of the next use (increasedRepairCost), so the stack that is taken from the anvil already
// knows what it has been through.
[[nodiscard]] AnvilResult createAnvilResult(const ItemStack& target, const ItemStack& sacrifice, const std::string& name,
                                            const std::string& shownName, const EnchantmentRegistry* registry,
                                            const RepairMaterials* materials);

// ItemStack.getBaseRepairCost after one more use of an anvil: the first use makes it 1, then 3, 7, 15, ... (2n + 1, capped).
[[nodiscard]] int increasedRepairCost(int penalty);

// AnvilMenu.mayPickup: whether the result of that cost can be taken at all by this player. An operation of 40 levels or more cannot,
// however many levels the player has, unless they build freely.
[[nodiscard]] bool anvilTakeable(int cost, int playerLevel, bool creative);

}  // namespace falcon
