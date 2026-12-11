#pragma once

#include "falcon/world/item_stack.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// ---------------------------------------------------------------------------------------------------------------
// Potions
//
// Where this table comes from: the game's exported data has no potion *definitions*. data/minecraft has no potion/
// folder (the registry is not a data pack one), registries.json carries the 46 potion ids and their protocol numbers
// and nothing else, and items.json's minecraft:potion has an empty potion_contents component. The effects, their
// lengths and the liquid's colour are made in code, in the game's own Potions/MobEffects registration, so they are
// written out here: effects and durations are Potions.bootstrap's, the colour is Potion.getColor (the average of the
// effects' own colours, MobEffects.<effect>'s), the water bottle's blue (0x385DC6) when a potion has no effect.

inline constexpr int kWaterPotionColor = 0x385DC6;

// The colour of one status effect (MobEffect's own, what the game averages for a potion). 0xFFFFFF for an effect this
// table does not know (a mod's, which no vanilla potion holds).
[[nodiscard]] int mobEffectColor(std::string_view id);

// A potion of the game's registry, with what its bottle holds.
struct PotionType {
    std::string_view id;                 // "strength", "long_strength", "strong_strength", "water" ...
    std::vector<MobEffectSpec> effects;  // what drinking it gives (empty: water, mundane, thick, awkward)
    int color = kWaterPotionColor;       // 0xRRGGBB, the colour of the liquid in the bottle
};

// The potion of this id (without its namespace), or null for one this table does not have.
[[nodiscard]] const PotionType* potionType(std::string_view id);
// What a bottle of that potion holds: its type, its effects and its colour. Empty (a bottle with nothing in it) for an
// unknown id.
[[nodiscard]] PotionContents makePotionContents(std::string_view id);
// "long_swiftness" and "strong_swiftness" are both named "swiftness" (Potion.getName drops the length and the strength).
[[nodiscard]] std::string_view potionBaseType(std::string_view id);
// The language key of the name a bottle of that potion shows: the bottle's own item name with the potion's under it
// ("item.minecraft.potion.effect.strength" is "Potion of Strength").
[[nodiscard]] std::string potionNameKey(std::string_view bottleItem, std::string_view id);
// The potion a stack's components name ({minecraft:potion_contents:{potion:"minecraft:strength"}}), "" when they name
// none. For the stacks a server or the creative inventory hands out, which carry their potion in the component text.
[[nodiscard]] std::string potionFromComponents(std::string_view components);

// A bottle a brewing recipe may fill: a potion, a splash potion or a lingering potion (PotionBrewing.isContainer).
[[nodiscard]] bool isPotionBottle(Item item);
// What a stack's bottle holds: its own potion, or — for a stack a server or the creative inventory handed out, which carries the
// component in text only — the potion its components name. Empty for a stack that is not a bottle, or holds no potion.
[[nodiscard]] PotionContents potionOfStack(const ItemStack& stack);

// ---------------------------------------------------------------------------------------------------------------
// Brewing
//
// A brewing recipe (data/minecraft/recipe/brewing/*.json, 279 of them): a bottle holding one potion and one reagent
// make a bottle of another, the bottle keeping whether it is a plain, a splash or a lingering potion (gunpowder makes
// the splash one, dragon's breath the lingering one).

struct BrewingRecipe {
    std::string id;
    Item input = Item::Air;             // potion, splash_potion or lingering_potion
    std::string inputPotion;            // the potion the bottle must hold ("awkward", "water" ...)
    std::vector<std::uint16_t> reagent; // the items the ingredient may be (sorted, the game's own ids); empty: none
    Item output = Item::Air;
    std::string outputPotion;
};

// PotionBrewing.getMatchingRecipe: the recipe a bottle of `potion` and an ingredient make, or null. The first in the
// list wins, and the list keeps the game's own order (its recipe files, by name).
[[nodiscard]] const BrewingRecipe* findBrewing(const std::vector<BrewingRecipe>& recipes, Item bottle, std::string_view potion, Item reagent);
// Whether some recipe uses this item as its reagent (PotionBrewing.isIngredient): what a brewing stand's ingredient
// slot takes.
[[nodiscard]] bool isBrewingIngredient(const std::vector<BrewingRecipe>& recipes, Item reagent);

// ---------------------------------------------------------------------------------------------------------------
// Splash potions

// ThrownPotion: the four blocks around the splash it looks in (two either way across, up and down), and the share of an
// effect a body gets by how close it stood: 1 at the middle, nothing at four blocks, and an effect shorter than 20
// ticks after that share is not given at all.
inline constexpr double kSplashRadius = 4.0;
inline constexpr int kSplashMinTicks = 20;
[[nodiscard]] float splashScale(double distance);
// The length an effect of `duration` ticks gets for a body that stood `distance` blocks from the splash: its share of it, rounded, and 0
// when that leaves 20 ticks or fewer (ThrownPotion.splash gives no effect at all then).
[[nodiscard]] int splashDuration(int duration, double distance);

}  // namespace falcon
