#pragma once

// Villager trading: what a villager offers (the game's VillagerTrades and TradeSet, read from data/minecraft/villager_trade, trade_set and
// the villager_trade tags), what one offer is worth (MerchantOffer: its costs, how many times it can be used, the demand that moves its
// price), the professions a workstation gives (VillagerProfession's own table), and the experience that makes a villager a master.
//
// The offers are the game's data, not a table of ours: every <profession>/<level>/<name>.json is one offer, and trade_set/<profession>/level_<n>
// says how many of the offers of its tag a villager of that level draws. The offers whose given item the game would change with an item
// modifier other than an enchantment (a treasure map, a dyed tunic, a potion, a tipped arrow) are not made here: see docs/GAMEPLAY.md.

#include "falcon/world/item_stack.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

class ItemRegistry;
class EnchantmentRegistry;

// One offer of a villager (the game's MerchantOffer): what it costs (one or two stacks), what it gives, how many times it can be used before it
// is out of stock, the experience the villager earns from it, and the demand that moves its price.
struct MerchantOffer {
    ItemStack costA, costB, result;  // costB is empty for an offer paid for with one thing
    int uses = 0, maxUses = 1;
    int xp = 0;                  // the villager's experience for one trade (the game's VillagerTrades xp)
    int demand = 0;              // MerchantOffer.demand: what earlier trades did to the price
    int specialPriceDiff = 0;    // MerchantOffer.specialPriceDiff: a reputation's discount (0: no gossip is modelled)
    float priceMultiplier = 0.0f;  // the data's reputation_discount: how much demand moves the price
    bool rewardExp = true;       // MerchantOffer.shouldRewardExp: the player gets a few points of experience too

    [[nodiscard]] bool outOfStock() const { return uses >= maxUses; }
    // MerchantOffer.getCostA / getCostB: the base cost, a share of it by the demand, and the special price of this player.
    [[nodiscard]] ItemStack getCostA() const { return priced(costA); }
    [[nodiscard]] ItemStack getCostB() const { return priced(costB); }
    [[nodiscard]] ItemStack priced(const ItemStack& base) const;
    // MerchantOffer.increaseUses: one more use.
    void increaseUses();
    // MerchantOffer.resetUses: a restock puts the offer back in stock (Villager.restock calls updateDemand first).
    void resetUses() { uses = 0; }
    void updateDemand();
};

// The experience each villager level starts at (VillagerData: novice 0, apprentice 10, journeyman 70, expert 150, master 250).
inline constexpr int kVillagerLevelXp[5] = {0, 10, 70, 150, 250};
// The level that experience buys (1..5): Villager.setVillagerXp goes up a level each time a threshold is passed, as VillagerData.level says.
[[nodiscard]] int villagerLevelForXp(int xp);
// The most experience a villager of that level needs before it levels up, or 0 for a master.
[[nodiscard]] int villagerNextLevelXp(int level);

// VillagerProfession: the profession a workstation gives (the game's own table, written in code there and not in its data). "" for a block
// that is nobody's job site.
[[nodiscard]] const char* professionOfWorkstation(std::string_view blockName);
// Whether a name is one of the game's professions that trades (the 13 of the villager_profession tag that have a job site): "farmer", "armorer" ...
// The biome type of a villager by its variant number ("plains", "desert", "snow" ...).
[[nodiscard]] const char* villagerTypeName(int variant);
[[nodiscard]] bool isTradingProfession(std::string_view name);

// The offers of every profession and level, as the game's data writes them.
class TradeData {
public:
    // Reads <dataRoot>/data/minecraft/villager_trade/**.json, trade_set/**.json and tags/villager_trade/**.json. Null and `error` when there is no
    // villager_trade folder. `items` resolves the item names of the offers (an offer of an item this game does not know is left out).
    [[nodiscard]] static std::shared_ptr<const TradeData> loadFromGameData(const std::filesystem::path& dataRoot, const ItemRegistry& items, std::string& error);
    // Offers defined directly (tests).
    void defineOffer(const std::string& id, const std::string& profession, int level, MerchantOffer offer);
    void defineTradeSet(const std::string& profession, int level, int amount, std::vector<std::string> ids);

    // What a villager of that profession and level draws: `amount` offers of the level's trade set, picked at random (no offer twice), each with its
    // costs, its uses and its price multiplier. `enchants` (may be null) rolls the enchantments of the offers that come enchanted; without it
    // those offers are not made (the game's filter would discard them).
    [[nodiscard]] std::vector<MerchantOffer> rollOffers(const std::string& profession, int level, std::mt19937& random, const EnchantmentRegistry* enchants,
                                                        std::string_view villagerType = "plains") const;
    // Every offer of a profession and level that this game can make (for tests and for the count the trade set draws from).
    [[nodiscard]] std::vector<std::string> offerIds(const std::string& profession, int level) const;
    [[nodiscard]] std::size_t offerCount() const { return offers_.size(); }
    [[nodiscard]] std::size_t setCount() const { return sets_.size(); }
    [[nodiscard]] bool isFromGameData() const { return fromGameData_; }

private:
    struct Entry {
        std::string id;        // "minecraft:farmer/1/wheat_emerald"
        std::string profession;
        int level = 1;
        MerchantOffer offer;
        // A given_item_modifier the offer cannot be made without: an enchantment to roll (its range), or one Falcon does not run (then the offer is
        // never made: the game's own filter would have discarded it).
        bool enchanted = false;
        int enchantMin = 0, enchantMax = 0;
        std::string enchantTag;                  // enchant_randomly's options ("" for none)
        bool enchantOnlyCompatible = false;
        bool additionalCost = false;             // include_additional_cost_component: the enchantment adds to the price
        std::string doublePriceTag;              // double_trade_price_enchantments
        int price = 0;                           // wants.count as the data has it (a librarian's book asks 0 before its enchantment is priced)
        int dyes = 0, extraDyes = 0;             // set_random_dyes: `dyes`, and `extraDyes` tries more at `dyeChance`
        float dyeChance = 0.0f;
        std::vector<std::pair<std::string, int>> stew;  // set_stew_effect: the effect and its seconds
        std::vector<std::string> potions;        // set_potion / set_random_potion: one of these
        std::vector<std::string> villagerTypes;  // merchant_predicate: the only villagers that offer it (empty: any)
        bool unsupported = false;
    };
    struct Set {
        int amount = 1;     // how many offers a villager of that level draws (a uniform range in the data: min and max)
        int amountMax = 0;
        std::vector<std::string> ids;  // the tag's offers, resolved ("minecraft:farmer/1/wheat_emerald")
    };

    [[nodiscard]] std::vector<std::string> tagValues(std::string_view tag) const;
    [[nodiscard]] MerchantOffer makeOffer(const Entry& entry, std::mt19937& random, const EnchantmentRegistry* enchants, bool& made) const;

    bool fromGameData_ = false;
    std::map<std::string, Entry> offers_;                 // by id
    std::map<std::pair<std::string, int>, Set> sets_;     // (profession, level)
    std::map<std::string, std::vector<std::string>> tags_;  // "farmer/level_1" -> offer ids (and "#" tags, resolved at load)
};

}  // namespace falcon
