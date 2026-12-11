#pragma once

#include "falcon/text/language.hpp"
#include "falcon/world/item_stack.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

// The game's enchanting: the enchantments of data/minecraft/enchantment/*.json (their levels, weights, costs and what they can go
// on), the tags that decide which of them the table offers (in_enchanting_table = #non_treasure), which share an exclusive set and
// the order a tooltip lists them in, and the rules of EnchantmentHelper and EnchantmentMenu: the three offers of a table, and what a
// click on one rolls.
//
// The five effects Falcon honours are read from each enchantment's own data (its `effects`), so a data pack that changes their
// numbers changes what they do here; the enchantments whose effects are not modelled are listed in docs/GAMEPLAY.md.

// A "level cost" of the game's data: the base of level I plus so much for each level after the first (min_cost / max_cost).
struct LevelCost {
    int base = 0;
    int perLevelAboveFirst = 0;
    [[nodiscard]] int at(int level) const { return base + perLevelAboveFirst * (level - 1); }
};

// minecraft:damage: the extra damage a weapon does (sharpness, smite, bane of arthropods). `against` is the entity type tag the
// victim must be in ("#minecraft:sensitive_to_smite"), "" for any of them.
struct DamageBonus {
    float base = 0.0f;
    float perLevelAboveFirst = 0.0f;
    std::string against;
    [[nodiscard]] float at(int level) const { return base + perLevelAboveFirst * static_cast<float>(level - 1); }
};

// minecraft:damage_protection: what a worn enchantment takes off a hit (the protection family). `against` is the damage type tag
// the hit must carry ("#minecraft:is_fire"), "" for every kind the game damages a player with by default (protection).
struct ProtectionBonus {
    float base = 0.0f;
    float perLevelAboveFirst = 0.0f;
    std::string against;
    [[nodiscard]] float at(int level) const { return base + perLevelAboveFirst * static_cast<float>(level - 1); }
};

// minecraft:item_damage with remove_binomial: what unbreaking does to a point of wear. The chance that wear is skipped is a
// fraction of level-dependent numbers (numerator / denominator); the game has one for armor and one for everything else.
struct DurabilityIgnore {
    float numeratorBase = 0.0f;
    float numeratorPerLevelAboveFirst = 0.0f;
    float denominatorBase = 1.0f;
    float denominatorPerLevelAboveFirst = 0.0f;
    bool armorOnly = false;  // (the game's match_tool condition: the item is in #minecraft:enchantable/armor)
    [[nodiscard]] float chance(int level) const;
};

// One enchantment, as the game's data file says.
struct EnchantmentDef {
    std::string id;  // "minecraft:sharpness"
    int maxLevel = 1;
    int weight = 1;
    int anvilCost = 0;
    LevelCost minCost, maxCost;               // the power of the offer each level wants: Enchantment.getMinCost / getMaxCost
    std::vector<std::uint16_t> supportedItems;  // supported_items, resolved (the table offers it only for these)
    std::vector<std::uint16_t> primaryItems;    // primary_items, resolved (kept: nothing here reads it)
    std::string exclusiveSet;                 // "#minecraft:exclusive_set/damage", "" for none
    std::vector<DamageBonus> damage;
    std::vector<ProtectionBonus> protection;
    std::vector<DurabilityIgnore> durability;
    float miningEfficiencyAdded = 0.0f;  // efficiency: minecraft:attributes mining_efficiency, levels_squared: level * level + added
    int repairWithXpFactor = 0;          // mending: minecraft:repair_with_xp's multiplier (2 points of durability a point of experience)
    bool inEnchantingTable = false;      // the in_enchanting_table tag
    bool curse = false;                  // the curse tag
    int tooltipOrder = 1000;             // where the tooltip lists it (tooltip_order; unlisted ones come after, by id)
    [[nodiscard]] bool supports(Item item) const;
};

// The damage kinds Falcon tells apart for the protection family (DamageTypeTags).
enum class DamageKind : std::uint8_t { Generic, Fire, Explosion, Projectile, Fall };

// The enchantments of one data root, and the tags that decide how they behave at a table. Main thread only: read once, when the
// first enchanting table is opened (or the first item with one of them is drawn).
class EnchantmentRegistry {
public:
    // Reads <dataRoot>/data/minecraft/enchantment/*.json, data/minecraft/tags/enchantment/**.json and the item tags that the
    // supported_items of each enchantment name; the entity type tags too (what smite is for). `dataRoot` is
    // ResourceManager::dataRoot() (the folder that holds data/). Null and `error` when there are no enchantments.
    [[nodiscard]] static std::shared_ptr<const EnchantmentRegistry> loadFromGameData(const std::filesystem::path& dataRoot, const ItemRegistry& items,
                                                                                     std::string& error);
    // Direct definitions, for tests (and for a data pack that adds one).
    void define(EnchantmentDef def);
    void defineTag(const std::string& name, std::vector<std::string> members);
    // The entity type tags that smite and bane of arthropods ask about ("sensitive_to_smite").
    void defineEntityTag(const std::string& name, std::vector<std::string> members);

    [[nodiscard]] const std::vector<EnchantmentDef>& all() const { return defs_; }
    [[nodiscard]] const EnchantmentDef* find(std::string_view id) const;
    [[nodiscard]] bool contains(std::string_view id) const { return find(id) != nullptr; }
    // The number a menu sends for an enchantment, and back ("minecraft:sharpness" is 0 in a table this game runs).
    [[nodiscard]] int indexOf(std::string_view id) const;
    [[nodiscard]] const std::string* idOf(int index) const;
    [[nodiscard]] bool inTag(std::string_view tag, std::string_view id) const;
    // Enchantment.isCompatibleWith: never itself, and not one that shares an exclusive set with the other.
    [[nodiscard]] bool compatible(std::string_view a, std::string_view b) const;
    // Whether a creature of this species is in an entity type tag ("sensitive_to_smite"): what smite and bane of arthropods hit.
    [[nodiscard]] bool entityTag(std::string_view tag, std::string_view species) const;

private:
    void applyTags(EnchantmentDef& def) const;  // the flags and the order a definition takes from the tags

    std::vector<EnchantmentDef> defs_;
    std::unordered_map<std::string, int> byId_;
    std::map<std::string, std::vector<std::string>> enchantmentTags_;
    std::map<std::string, std::vector<std::string>> entityTags_;
};

// EnchantmentHelper.getEnchantmentCost: the power of one of the three offers of a table. `slot` 0, 1 or 2; `bookshelves` the
// table's power (0..15, see bookshelfPower); `enchantability` the item's (0: nothing is offered). 0 when there is no offer.
[[nodiscard]] int enchantmentCost(std::mt19937& random, int slot, int bookshelves, int enchantability);

// EnchantmentHelper.getAvailableEnchantmentResults: every level of every enchantment the power `level` can buy for that item —
// the table's tag, what supports the item, and the level's own min_cost..max_cost.
[[nodiscard]] std::vector<AppliedEnchantment> availableEnchantments(int level, Item item, const EnchantmentRegistry& registry);

// EnchantmentHelper.selectEnchantment: what the table puts on the item for `level` — one pick by weight, then more while a roll
// (50) stays under the power, each of them compatible with what is already picked, the power halved each time.
[[nodiscard]] std::vector<AppliedEnchantment> rollEnchantments(int level, Item item, const EnchantmentRegistry& registry, std::mt19937& random);

// The one enchantment an offer's clue names: a pick from that same roll (EnchantmentMenu.getEnchantmentList + the clue).
[[nodiscard]] std::optional<AppliedEnchantment> clueOf(int level, Item item, const EnchantmentRegistry& registry, std::mt19937& random);

// EnchantingTableBlock.BOOKSHELF_OFFSETS and isValidBookshelf: how many bookshelves the table at (0, 0, 0) can draw on, 0..15. A
// shelf counts when it stands two blocks out (or two out along z) within the 5 x 5 ring and one block above the table's own level,
// and the cell above the shelf lets the power through (air and the like).
[[nodiscard]] int bookshelfPower(const std::function<bool(int dx, int dy, int dz)>& isBookshelf,
                                 const std::function<bool(int dx, int dy, int dz)>& isTransparent);

// The tag of a damage kind, as the enchantment data names it (the "against" of a protection).
[[nodiscard]] const char* damageKindTag(DamageKind kind);  // "#minecraft:is_fire"; "" for the plain one

// EnchantmentHelper.modifyDamage: the extra damage an item's enchantments give a blow against `victim` (a species id,
// "zombie"; "" for something that is no creature).
[[nodiscard]] float enchantmentAttackBonus(const ItemStack& weapon, std::string_view victim, const EnchantmentRegistry& registry);

// The protection of everything worn, in the game's points (EnchantmentHelper.getDamageProtection): 4 % of a hit a point, at most
// 20 points. `kind` is what did the damage (the data decides which enchantments answer it).
[[nodiscard]] int enchantmentProtection(const std::vector<ItemStack>& worn, DamageKind kind, const EnchantmentRegistry& registry);

// The chance that a point of wear on this item is skipped (unbreaking); `random` a number in [0, 1).
[[nodiscard]] float durabilityIgnoreChance(const ItemStack& stack, const EnchantmentRegistry& registry);

// The level of one enchantment on a stack (0 when it is not there).
[[nodiscard]] int enchantmentLevel(const ItemStack& stack, std::string_view id);

// ItemStack.enchant: adds the enchantment, or raises it to `level` if it is already there (never lowers it).
void applyEnchantment(ItemStack& stack, const std::string& id, int level);

// The tooltip's name of an enchantment with its level ("Sharpness III"): the language's enchantment.minecraft.<id> and
// enchantment.level.<n>. Enchantment.getFullname writes the numeral for every level but the first of an enchantment that has one
// (so "Sharpness I" but "Silk Touch"); `maxLevel` says which this is, 0 when it is not known (then only levels above the first are
// numbered).
[[nodiscard]] std::string enchantmentDisplayName(std::string_view id, int level, const Language& language, int maxLevel = 0);

}  // namespace falcon
