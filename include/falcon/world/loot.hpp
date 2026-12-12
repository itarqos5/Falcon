#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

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

    // `luck` is the luck attribute of whoever broke the block (1 a level of the luck effect, 0 without it): LootPoolEntryContainer.getWeight adds
    // luck * the entry's quality to the entry's weight, which is the one place luck changes a block's drop. Fortune is not luck: the tool's
    // own level of it is what the tables' table_bonus and apply_bonus read.
    [[nodiscard]] std::vector<ItemStack> drops(Block block, const ItemStack& tool, std::mt19937& random, float luck = 0.0f) const;
    // A table that is not a block's, by its path under data/minecraft/loot_table ("gameplay/fishing"): the game's fishing table rolls
    // its fish, junk and treasure entries, and rolls those sub-tables in turn. `openWater` answers the fishing hook's own condition
    // (entity_properties: type_specific/fishing_hook, in_open_water): over open water the treasure entries are drawn at all. `tool` is the
    // rod: its luck of the sea and lure are read by the table's own conditions.
    [[nodiscard]] std::vector<ItemStack> roll(const std::string& path, std::mt19937& random, float luck = 0.0f, bool openWater = false, const ItemStack& tool = ItemStack()) const;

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

    std::filesystem::path root_;
    const BlockRegistry& registry_;
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> tables_;
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> pathTables_;  // the ones asked for by path (roll)
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> predicates_;
};

}  // namespace falcon
