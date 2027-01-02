#pragma once

#include "falcon/text/language.hpp"
#include "falcon/world/block_physics.hpp"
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
// What each enchantment does is read from its own `effects` (the data's attribute modifiers, its post_attack sides, its "add"
// values), so a data pack that changes their numbers changes what they do here. The rules the numbers are read by, and the
// enchantments whose effects are not modelled, are listed in docs/GAMEPLAY.md.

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

// One number that grows a level at a time (minecraft:linear) or not at all (minecraft:constant): `at(level)`.
struct LinearAmount {
    float base = 0.0f;
    float perLevelAboveFirst = 0.0f;
    [[nodiscard]] float at(int level) const { return base + perLevelAboveFirst * static_cast<float>(level - 1); }
};

// The amount of an effect: a linear (or constant) value, or a fraction (minecraft:fraction: a numerator over a denominator, each
// linear) — sweeping edge's damage ratio is the second shape.
struct EffectAmount {
    bool fraction = false;
    LinearAmount value;                    // the plain one
    LinearAmount numerator, denominator;   // the fraction's two halves
    [[nodiscard]] float at(int level) const;
};

// One minecraft:attribute effect of an enchantment: which attribute it moves, how, and by how much.
struct AttributeBonus {
    std::string attribute;  // "oxygen_bonus" (the game's Attributes name, without its namespace)
    std::string operation;  // "add_value", "add_multiplied_base", "add_multiplied_total"
    EffectAmount amount;
    [[nodiscard]] float at(int level) const { return amount.at(level); }
};

// What one piece of armour with thorns answers a blow taken with: the chance it does (0..1), the damage given back, and the wear
// it costs the piece (the game's minecraft:post_attack with `enchanted: victim`, `affected: attacker`).
struct ThornsReply {
    float chance = 0.0f;
    float minDamage = 1.0f;
    float maxDamage = 1.0f;
    int itemDamage = 0;
};

// Frost walker: the block its replace_disk turns the water into, and how far the disc of it reaches (3 blocks at level I).
struct FrostWalker {
    std::string block;  // "frosted_ice"
    float radius = 0.0f;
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

// minecraft:explode (ExplodeEffect): the explosion a post_attack effect makes. Wind Burst is the one in 26.4. The codec's required fields are the
// radius, block_interaction, the two particles and the sound; the knockback multiplier is a level lookup with a linear fallback, and the
// immune block set names a block tag (the barriers and bedrock a wind-charge blast does not pass). The entry's requirements are kept as the two
// checks Wind Burst uses: the direct attacker must not be flying and must have fallen at least `minFallDistance` blocks.
struct ExplodeEffect {
    LinearAmount radius;
    bool triggerBlocks = false;           // block_interaction == "trigger" (otherwise "none")
    std::vector<float> knockbackByLevel;  // minecraft:lookup values, by level - 1
    LinearAmount knockbackFallback{1.0f, 0.0f};
    bool hasKnockback = false;
    std::string immuneBlocks;             // block tag without "#" or namespace ("blocks_wind_charge_explosions"), "" for none
    std::string smallParticle, largeParticle;
    std::string sound;                    // sound event without namespace
    double minFallDistance = 0.0;
    bool requiresNotFlying = false;
    bool directAttacker = false;
    bool attributeToUser = false;
    bool createFire = false;
    [[nodiscard]] float knockbackAt(int level) const;
};

// Wind Burst resolved on an item: the effect definition and the level it fires at.
struct WindBurstEffect {
    const ExplodeEffect* explode = nullptr;
    int level = 0;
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
    // What the effect components below the ones the class is named for carry (the data's own numbers).
    std::vector<AttributeBonus> attributeBonuses;  // every minecraft:attribute effect: respiration's oxygen bonus, aqua affinity, depth
                                                  // strider, swift sneak, soul speed, sweeping edge ...
    std::map<std::string, std::vector<EffectAmount>> effectAdds;  // the "add" effects, by the data's key: "knockback",
                                                                  // "fishing_luck_bonus", "fishing_time_reduction", "smash_damage_per_fallen_block"
    LinearAmount igniteSeconds;             // fire aspect: minecraft:post_attack's ignite (seconds, on the victim)
    LinearAmount thornsChance;              // thorns: the chance its post_attack fires, a level at a time
    float thornsMinDamage = 1.0f;           // ... and the damage it gives back
    float thornsMaxDamage = 1.0f;
    int thornsItemDamage = 0;               // ... at the price of this much wear
    std::optional<ExplodeEffect> explode;   // the attacker's post_attack minecraft:explode (Wind Burst)
    std::string freezeBlock;                // frost walker: the block its replace_disk sets ("frosted_ice")
    LinearAmount freezeRadius;              // ... and how far the disc of it reaches (3, one more a level)
    bool preventArmorChange = false;        // the binding curse: minecraft:prevent_armor_change
    bool preventEquipmentDrop = false;      // the vanishing curse: minecraft:prevent_equipment_drop
    [[nodiscard]] float effectValue(std::string_view effect, int level) const;  // the sum of the "add" effects of that key
    [[nodiscard]] bool supports(Item item) const;
};

// The damage kinds Falcon tells apart for the protection family (DamageTypeTags). OutOfWorld is the game's OutOfWorld/genericKill
// (#minecraft:bypasses_invulnerability): the void, which no protection answers.
enum class DamageKind : std::uint8_t { Generic, Fire, Explosion, Projectile, Fall, OutOfWorld };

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
    // Block tags an enchantment effect names ("blocks_wind_charge_explosions"): loaded from data/minecraft/tags/block.
    void defineBlockTag(const std::string& name, std::vector<std::string> members);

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
    // Whether a block (its registry name, with or without "minecraft:") is in a block tag ("blocks_wind_charge_explosions").
    [[nodiscard]] bool blockTag(std::string_view tag, std::string_view block) const;

private:
    void applyTags(EnchantmentDef& def) const;  // the flags and the order a definition takes from the tags

    std::vector<EnchantmentDef> defs_;
    std::unordered_map<std::string, int> byId_;
    std::map<std::string, std::vector<std::string>> enchantmentTags_;
    std::map<std::string, std::vector<std::string>> entityTags_;
    std::map<std::string, std::vector<std::string>> blockTags_;
};

// EnchantmentHelper.getEnchantmentCost: the power of one of the three offers of a table. `slot` 0, 1 or 2; `bookshelves` the
// table's power (0..15, see bookshelfPower); `enchantability` the item's (0: nothing is offered). 0 when there is no offer.
[[nodiscard]] int enchantmentCost(std::mt19937& random, int slot, int bookshelves, int enchantability);

// EnchantmentHelper.getAvailableEnchantmentResults: every level of every enchantment the power `level` can buy for that item —
// the table's tag, what supports the item, and the level's own min_cost..max_cost.
[[nodiscard]] std::vector<AppliedEnchantment> availableEnchantments(int level, Item item, const EnchantmentRegistry& registry,
                                                                     bool treasure = false);  // (treasure: loot may hold the ones a table never offers)

// EnchantmentHelper.selectEnchantment: what the table puts on the item for `level` — one pick by weight, then more while a roll
// (50) stays under the power, each of them compatible with what is already picked, the power halved each time.
[[nodiscard]] std::vector<AppliedEnchantment> rollEnchantments(int level, Item item, const EnchantmentRegistry& registry, std::mt19937& random,
                                                                 bool treasure = false);

// EnchantmentsByCostWithDifficulty (the mob_spawn_equipment provider) with EnchantmentHelper.selectEnchantment: what a mob's piece of gear
// gets when it is spawned. `special` is the special multiplier of the place (0 on Peaceful, up to 1 from an effective difficulty of 4).
[[nodiscard]] std::vector<AppliedEnchantment> rollMobSpawnEnchantments(Item item, float special, const EnchantmentRegistry& registry, std::mt19937& random);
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
// 20 points. `kind` is what did the damage (the data decides which enchantments answer it); a hit that bypasses invulnerability
// (the void) is answered by nothing.
[[nodiscard]] int enchantmentProtection(const std::vector<ItemStack>& worn, DamageKind kind, const EnchantmentRegistry& registry);

// The total an attribute of one item (or of several) comes to under the game's AttributeModifier operations: `base` is the
// attribute's own value, then every add_value is added, then `base` is added once more per add_multiplied_base, then the whole is
// multiplied by one plus the add_multiplied_total. A worn item's are the modifiers the game gives the wearer.
[[nodiscard]] float enchantmentAttribute(const ItemStack& item, std::string_view attribute, float base, const EnchantmentRegistry& registry);
[[nodiscard]] float enchantmentAttribute(const std::vector<ItemStack>& items, std::string_view attribute, float base, const EnchantmentRegistry& registry);

// The sum of one effect of the data over an item's enchantments ("minecraft:knockback" and the like: the "add" effects only,
// their requirements not looked at).
[[nodiscard]] float enchantmentEffectValue(const ItemStack& item, std::string_view effect, const EnchantmentRegistry& registry);
[[nodiscard]] float enchantmentEffectValue(const std::vector<ItemStack>& items, std::string_view effect, const EnchantmentRegistry& registry);

// Fire aspect: the seconds a weapon's enchantments set what it hits alight for (0 without it).
[[nodiscard]] float enchantmentIgniteSeconds(const ItemStack& weapon, const EnchantmentRegistry& registry);

// Thorns: what a piece of armour gives back to whoever hit the wearer, at its own level (nullopt when it has none).
[[nodiscard]] std::optional<ThornsReply> enchantmentThorns(const ItemStack& armour, const EnchantmentRegistry& registry);

// Wind Burst on a weapon: the explosion it carries, at the level on the stack (nullopt when absent).
[[nodiscard]] std::optional<WindBurstEffect> enchantmentWindBurst(const ItemStack& weapon, const EnchantmentRegistry& registry);
// The requirements of the post_attack entry: direct attacker not flying and fall_distance >= the effect's threshold (1.5 blocks).
[[nodiscard]] bool windBurstRequirementsMet(const ExplodeEffect& effect, double fallDistance, bool flying);
// ExplodeEffect -> ServerExplosion's SimpleExplosionDamageCalculator: radius is max(radius(level), 0), the knockback multiplier is
// knockbackAt(level), block positions are collected when block_interaction is "trigger", and the immune tag resolves to every block in
// `blocks` whose name the enchantment registry's tag holds. A named tag stays an immune set even when it resolves to no block.
[[nodiscard]] TriggerBlast windBurstBlast(const ExplodeEffect& effect, int level, const BlockRegistry& blocks, const EnchantmentRegistry& enchantments);
// A wind charge's blast (AbstractWindCharge.EXPLOSION_DAMAGE_CALCULATOR): radius 1.2, knockback multiplier 1.22, block_interaction trigger, and
// #minecraft:blocks_wind_charge_explosions as its immune set.
[[nodiscard]] TriggerBlast windChargeBlast(const BlockRegistry& blocks, const EnchantmentRegistry& enchantments);

// Frost walker: the ice the boots leave under the player, and the radius of the disc it covers (nullopt when the item has none).
[[nodiscard]] std::optional<FrostWalker> enchantmentFrostWalker(const ItemStack& boots, const EnchantmentRegistry& registry);

// The curses' two flags: an item that cannot be taken off the body (binding) and one that is destroyed with the player rather
// than dropped (vanishing).
[[nodiscard]] bool enchantmentKeepsArmorOn(const ItemStack& armour, const EnchantmentRegistry& registry);
[[nodiscard]] bool enchantmentDestroysOnDeath(const ItemStack& item, const EnchantmentRegistry& registry);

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
