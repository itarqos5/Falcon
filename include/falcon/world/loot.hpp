#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

class EnchantmentRegistry;
class RecipeManager;

// What a mob's death is rolled against: the LootContext of its entity table (LootContextParamSets.ENTITY), that is the dying mob's own state and
// the blow that killed it. Entities are named without their namespace ("sheep"), and what Falcon does not track is left at its default (no
// attacker, no variant), so a condition on it is not met.
struct MobLoot {
    std::string entity;                   // THIS_ENTITY's type: the table is entities/<entity>
    bool baby = false;                    // flags.is_baby
    bool onFire = false;                  // flags.is_on_fire: a burning kill's meat comes cooked (furnace_smelt)
    bool killedByPlayer = false;          // killed_by_player: the last blow was a player's
    int looting = 0;                      // the looting level of the killer's weapon (the player's; 0 for none)
    bool smeltingWeapon = false;          // the killer's weapon has smelts_loot (the equipment check of the attacker)
    std::string sheepColour;              // components sheep/color ("white"...), for a sheep
    bool sheared = false;                 // type_specific/sheep: sheared
    int size = 0;                         // type_specific/cube_mob: size (a slime, a magma cube); 0 for others
    bool captain = false;                 // type_specific/raider: is_captain (a raid's leader)
    std::string mooshroomVariant;         // components mooshroom/variant ("red", "brown"), for a mooshroom
    std::string chickenVariant;           // components chicken/variant ("temperate", "warm", "cold"), for a chicken
    std::string frogVariant;              // components frog/variant ("temperate", "warm", "cold"), for a frog
    std::string vehicle;                  // the entity it rides (vehicle's entity_type), "" for none
    std::string attacker;                 // ATTACKING_ENTITY's type: "player", "skeleton", "frog" ...; "" for none
    std::string attackerVariant;          // the attacker's frog/variant, when it is a frog
    std::string directAttacker;           // DIRECT_ATTACKING_ENTITY's type: "player", "arrow", "fireball" ...; "" for none
    std::vector<std::string> damageTags;  // the damage type's tags the blow has: "is_projectile", "is_lightning"
};

// What a broken block gives: the game's own block loot tables (data/minecraft/loot_table/blocks/<block>.json), worked out for a player with the tool in their hand.
// The tool's own enchantments are read where the tables ask for them: silk touch (the tool/can_silk_touch predicate of the block tables), fortune (the table_bonus chances
// and the apply_bonus formulas), and looting on a kill's table. Conditions and functions it does not know are taken as met and as not changing anything. Whether the
// tool is the right one to get drops from the block at all is a separate question (see MiningRules::correctForDrops).
// Main thread only: the tables are read when first needed and kept.
class BlockLoot {
public:
    // `dataRoot` is the folder that holds data/minecraft/... (ResourceManager::dataRoot()).
    BlockLoot(std::filesystem::path dataRoot, const BlockRegistry& registry);
    ~BlockLoot();

    // What enchant_with_levels and enchant_randomly pick from (without it, what they would enchant comes out plain).
    void setEnchantments(const EnchantmentRegistry* enchantments) { enchantments_ = enchantments; }
    // What furnace_smelt cooks with (the smelting recipes): without it, a burning kill's meat stays raw.
    void setRecipes(const RecipeManager* recipes) { recipes_ = recipes; }

    // A mob's death: the entity table at `path` ("entities/zombie", "shearing/sheep", "charged_creeper/root") rolled against `mob`. The table's
    // pools, its killed_by_player, looting, entity_properties, damage_source_properties and furnace_smelt conditions are read as the game reads them.
    [[nodiscard]] std::vector<ItemStack> rollMob(const std::string& path, const MobLoot& mob, std::mt19937& random) const;

    // `luck` is the luck attribute of whoever broke the block (1 a level of the luck effect, 0 without it): LootPoolEntryContainer.getWeight adds
    // luck * the entry's quality to the entry's weight, which is the one place luck changes a block's drop. Fortune is not luck: the tool's
    // own level of it is what the tables' table_bonus and apply_bonus read.
    // `explosionRadius` is LootContextParams.EXPLOSION_RADIUS: 0 for no explosion. With it, the tables' survives_explosion condition keeps a pool one time
    // in the radius and their explosion_decay function keeps each item one time in the radius.
    [[nodiscard]] std::vector<ItemStack> drops(Block block, const ItemStack& tool, std::mt19937& random, float luck = 0.0f, float explosionRadius = 0.0f) const;
    // A table that is not a block's, by its path under data/minecraft/loot_table ("gameplay/fishing"): the game's fishing table rolls
    // its fish, junk and treasure entries, and rolls those sub-tables in turn. `openWater` answers the fishing hook's own condition
    // (entity_properties: type_specific/fishing_hook, in_open_water): over open water the treasure entries are drawn at all. `tool` is the
    // rod: its luck of the sea and lure are read by the table's own conditions.
    [[nodiscard]] std::vector<ItemStack> roll(const std::string& path, std::mt19937& random, float luck = 0.0f, bool openWater = false, const ItemStack& tool = ItemStack()) const;
    // A container's loot table (a chest a structure left), rolled where the container is: its location_check conditions ask `biomeAt` for the
    // biome of a place (the chest's own, offset by the condition's offsetX/Y/Z). An empty answer, or no function, leaves such a check unknown.
    [[nodiscard]] std::vector<ItemStack> rollAt(const std::string& path, std::mt19937& random, const std::array<int, 3>& at,
                                                const std::function<std::string(int, int, int)>& biomeAt) const;

private:
    struct Context;
    [[nodiscard]] const nlohmann::json* table(const std::string& blockName) const;
    [[nodiscard]] const nlohmann::json* tableAt(const std::string& path) const;
    void runPools(const nlohmann::json& doc, Context& c, std::vector<ItemStack>& out, int depth) const;
    [[nodiscard]] const nlohmann::json* predicate(const std::string& id) const;
    [[nodiscard]] bool met(const nlohmann::json& condition, Context& c, int depth = 0) const;
    [[nodiscard]] bool allMet(const nlohmann::json& holder, const char* key, Context& c) const;
    void runEntry(const nlohmann::json& entry, Context& c, std::vector<ItemStack>& out, bool conditionsChecked = false, int depth = 0) const;
    void applyModifiers(const nlohmann::json& modifiers, Context& c, ItemStack& stack) const;
    [[nodiscard]] int sampleCount(const nlohmann::json& provider, Context& c) const;
    [[nodiscard]] bool entityMet(const nlohmann::json& condition, Context& c) const;
    [[nodiscard]] bool damageMet(const nlohmann::json& predicate, Context& c) const;
    // An entity_type predicate's value (a type, a "#tag", or a list of them) against the type of an entity.
    [[nodiscard]] bool typeMatches(const nlohmann::json& want, const std::string& type) const;
    // The names in a tag ("minecraft:skeletons" of entity_type, or an item tag), with the tags it lists expanded.
    [[nodiscard]] const std::vector<std::string>& tagValues(const std::string& registry, const std::string& name, int depth = 0) const;

    std::filesystem::path root_;
    const EnchantmentRegistry* enchantments_ = nullptr;
    const RecipeManager* recipes_ = nullptr;
    const BlockRegistry& registry_;
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> tables_;
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> pathTables_;  // the ones asked for by path (roll)
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> predicates_;
    mutable std::unordered_map<std::string, std::vector<std::string>> tagCache_;  // by "registry/name"
};

}  // namespace falcon
