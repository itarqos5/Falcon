#include "falcon/game/mod_registration.hpp"

namespace falcon {

bool ModRegistrations::registerItem(ExtraItem def) {
    if (def.name.empty() || items_.size() >= kMaxModItems) return false;
    items_.push_back(std::move(def));
    return true;
}

bool ModRegistrations::registerBlock(ExtraBlock def) {
    if (def.name.empty() || blocks_.size() >= kMaxModBlocks) return false;
    blocks_.push_back(std::move(def));
    return true;
}

// A recipe needs a result and something to make it of; what it names is checked against the tables where the recipes are built (RecipeManager::extended), which is
// the only place an item id is known.
bool ModRegistrations::addShapedRecipe(ExtraShapedRecipe def) {
    if (def.result.empty() || def.pattern.empty() || recipes_.size() >= kMaxModRecipes) return false;
    recipes_.shaped.push_back(std::move(def));
    return true;
}

bool ModRegistrations::addShapelessRecipe(ExtraShapelessRecipe def) {
    if (def.result.empty() || def.ingredients.empty() || recipes_.size() >= kMaxModRecipes) return false;
    recipes_.shapeless.push_back(std::move(def));
    return true;
}

bool ModRegistrations::addCookingRecipe(ExtraCookingRecipe def) {
    if (def.result.empty() || def.ingredient.empty() || recipes_.size() >= kMaxModRecipes) return false;
    recipes_.cooking.push_back(std::move(def));
    return true;
}

bool ModRegistrations::addBrewingRecipe(ExtraBrewingRecipe def) {
    if (def.outputPotion.empty() || def.reagent.empty() || recipes_.size() >= kMaxModRecipes) return false;
    recipes_.brewing.push_back(std::move(def));
    return true;
}

void ModRegistrations::clear() {
    items_.clear();
    blocks_.clear();
    recipes_ = ExtraRecipes{};
}

}  // namespace falcon
