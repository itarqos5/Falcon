#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/recipes.hpp"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// What one mod registered, in the shapes the game's own tables take. A mod's host owns one of these for as long as the mod is loaded and drops it when the mod is
// unloaded: what the tables are built from afterwards is what the loaded mods registered, and nothing of a mod that is gone. Nothing here calls into the mod, so a
// table built from a record is a copy of facts, exactly as ExtraItem and ExtraBlock are - an item, a block or a recipe a mod made is the game's own kind of thing
// once it is in the registry (ItemRegistry::extended, BlockRegistry::extended, RecipeManager::extended).
namespace falcon {

// Per mod, so that two mods cannot fill each other's allowance and one bad mod cannot fill the tables.
inline constexpr std::size_t kMaxModItems = 64;
inline constexpr std::size_t kMaxModBlocks = 64;
inline constexpr std::size_t kMaxModRecipes = 256;

class ModRegistrations {
public:
    ModRegistrations() = default;
    explicit ModRegistrations(std::string owner) : owner_(std::move(owner)) {}

    // What a mod's own register calls land on. A name is kept as the mod gave it ("examplemod:ruby", "ruby", "minecraft:stone"): the namespace is its host's
    // business, and the registry is where a name is looked up. Each returns false when the mod's allowance is spent (or the name is empty), which is the status its
    // host reports back to the mod; a refusal changes nothing.
    bool registerItem(ExtraItem def);
    bool registerBlock(ExtraBlock def);
    bool addShapedRecipe(ExtraShapedRecipe def);
    bool addShapelessRecipe(ExtraShapelessRecipe def);
    bool addCookingRecipe(ExtraCookingRecipe def);
    bool addBrewingRecipe(ExtraBrewingRecipe def);

    [[nodiscard]] const std::string& owner() const { return owner_; }
    [[nodiscard]] const std::vector<ExtraItem>& items() const { return items_; }
    [[nodiscard]] const std::vector<ExtraBlock>& blocks() const { return blocks_; }
    [[nodiscard]] const ExtraRecipes& recipes() const { return recipes_; }
    [[nodiscard]] bool empty() const { return items_.empty() && blocks_.empty() && recipes_.empty(); }

    // The mod was unloaded: everything it registered goes with it.
    void clear();

private:
    std::string owner_;
    std::vector<ExtraItem> items_;
    std::vector<ExtraBlock> blocks_;
    ExtraRecipes recipes_;
};

}  // namespace falcon
