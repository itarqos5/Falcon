#pragma once

// The rules of the game's animals, kept apart from the world so that they can be read and tested on their own: Animal's love and the partner it finds,
// AgeableMob's age and growth, TamableAnimal's taming, and the wool of a Sheep. What an animal eats is the game's own item tags
// (data/minecraft/tags/item/<species>_food.json), read at run time rather than written into the code.
//
// The numbers are the game's: Animal.setInLove's 600 ticks, Animal.aiStep's hearts and BreedGoal's eight-block search for a free partner, the three
// blocks the two have to be within (BreedGoal's 9.0 squared distance) after thirty of its ticks, AgeableMob.getBabyStartAge's -24000, the 6000
// both parents are given (spawnChildFromBreeding), the 1 to 7 experience that pays the player, and TamableAnimal's one-in-three taming (wolf, cat,
// ocelot, the horses) and one in ten (parrot).

#include "falcon/world/item_registry.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// ---- AgeableMob's age, Animal's love ----

inline constexpr int kAnimalLoveTicks = 600;         // Animal.setInLove: half a minute of hearts
inline constexpr int kAnimalBreedCooldown = 6000;    // the age both parents take after a baby (five minutes)
inline constexpr int kAnimalBabyAge = -24000;        // AgeableMob.getBabyStartAge: twenty minutes to grow up
inline constexpr double kAnimalLoveRange = 8.0;      // Animal.getBreedingPartner: the box a partner is looked for in
inline constexpr double kAnimalBreedDistance = 3.0;  // BreedGoal: nearer than this (distanceToSqr < 9.0) and the baby is made
inline constexpr int kAnimalBreedLoveTicks = 60;      // BreedGoal: loveTime < 60 to keep going; adjustedTickDelay(60) = 30 goal ticks to breed
inline constexpr double kAnimalBabyScale = 0.5;      // a baby's model and its box
inline constexpr int kAnimalBreedXpMin = 1;          // spawnChildFromBreeding: an orb of 1 to 7
inline constexpr int kAnimalBreedXpMax = 7;
inline constexpr double kAnimalFollowOwner = 10.0;     // FollowOwnerGoal: further than this and a tamed animal comes
inline constexpr double kAnimalTeleportOwner = 12.0;   // and further than this it is put beside the player

// A baby is a negative age (AgeableMob.getBabyStartAge); 0 is a grown animal, and the 6000 after a baby is the cooldown.
[[nodiscard]] constexpr bool animalIsBaby(int age) { return age < 0; }
[[nodiscard]] constexpr float animalScale(int age) { return animalIsBaby(age) ? static_cast<float>(kAnimalBabyScale) : 1.0f; }
// AgeableMob.getSpeedUpSecondsWhenFeeding: a tenth of the seconds it has left, in ticks (a tenth of 24000 is 2400).
[[nodiscard]] constexpr int animalGrowthPerFeeding(int age) { return age >= 0 ? 0 : ((-age / 20) / 10) * 20; }
// Animal.canFallInLove: a grown animal that is not already in love; one in its cooldown (its age is not 0) is not asked again.
[[nodiscard]] constexpr bool animalCanFallInLove(int age, int love) { return age == 0 && love <= 0; }
// Animal.canMate, which getBreedingPartner and BreedGoal are built on: two grown animals of one kind, both in love.
[[nodiscard]] constexpr bool animalCanMate(int ageA, int loveA, int ageB, int loveB) { return loveA > 0 && loveB > 0 && ageA == 0 && ageB == 0; }
// What a baby takes from its parents (Animal's attribute inheritance): the mean of the two, moved up or down by up to a twentieth. `draw` is 0..1.
[[nodiscard]] inline float animalInherit(float a, float b, float draw) {
    const float mean = (a + b) * 0.5f;
    const float spread = (draw * 2.0f - 1.0f) / 20.0f;
    return mean * (1.0f + spread);
}

// ---- what a species eats, and what tames it ----

// The game's own classes, one row each: Cow.isFood (the cow_food tag), Wolf.mobInteract (a bone, one in three), Cat (cod or salmon, one in three),
// Parrot (seeds, one in ten), AbstractHorse (an empty hand and a ride, over and over). A species that is not in the table has no food and no taming.
struct AnimalRule {
    const char* species;    // "cow"
    const char* food;       // the item tag of its food ("cow_food"); null: it does not breed
    const char* tameItem;   // what tames it, one item ("bone") or an item tag ("cat_food"); null: it cannot be tamed
    bool tameIsTag = false; // `tameItem` names an item tag rather than a single item
    int tameOneIn = 0;      // TamableAnimal's chance: one attempt in this many works
    bool tameByHand = false;  // tamed by an empty hand over and over (the game's bucking ride): horse, donkey, mule, llama
};

[[nodiscard]] const std::vector<AnimalRule>& animalRules();
[[nodiscard]] const AnimalRule* animalRule(std::string_view species);

// The game's sixteen dyes in its own order (DyeColor): the wool each gives, and the colour a collar or a fleece is tinted with.
struct AnimalDye {
    const char* name;     // "white"
    std::uint32_t color;  // 0xRRGGBB, DyeColor's texture-diffuse colour
};
inline constexpr std::array<AnimalDye, 16> kAnimalDyes{{
    {"white", 0xF9FFFE},      {"orange", 0xF9801D},     {"magenta", 0xC74EBD},   {"light_blue", 0x3AB3DA},
    {"yellow", 0xFED83D},     {"lime", 0x80C71F},       {"pink", 0xF38BAA},      {"gray", 0x474F52},
    {"light_gray", 0x9D9D97}, {"cyan", 0x169C9C},       {"purple", 0x8932B8},    {"blue", 0x3C44AA},
    {"brown", 0x835432},      {"green", 0x5E7C16},      {"red", 0xB02E26},       {"black", 0x1D1D21},
}};
inline constexpr int kSheepWoolWhite = 0;  // DyeColor.WHITE: a sheep's wool (and a cat's collar) before anything dyes it
inline constexpr int kWolfCollarRed = 14;  // DyeColor.RED: the collar a tamed wolf is given
// "white_wool" for 0; empty for a colour the game does not have.
[[nodiscard]] std::string woolItemName(int dye);
// The dye an item dyes with ("red_dye" -> 14), or -1 when it is not a dye.
[[nodiscard]] int dyeOfItem(std::string_view itemName);

// The foods of every species, from the game's item tags, by the tags' own names ("cow_food", "cat_food", ...): what an adult eats to fall in love, what
// a baby is fed to grow up faster, and what tames a wolf or a cat. The built-in table is what the 26.3 tags hold, for a build with no data folder (the
// tests); a data folder that has them replaces it, so a pack may change what an animal eats.
class AnimalFoods {
public:
    [[nodiscard]] static AnimalFoods builtIn(const ItemRegistry& items);
    // Reads <gameDataDir>/data/minecraft/tags/item. `error` says what was missing; the built-in table is then what is used.
    [[nodiscard]] static AnimalFoods load(const std::filesystem::path& gameDataDir, const ItemRegistry& items, std::string& error);
    void define(std::string_view tag, std::vector<std::uint16_t> items);  // (tests, and the tags that were read)
    // A two-dye recipe of the game: `first` and `second` (DyeColor indices) make `result`, in either order. The first recipe for a pair is kept.
    void defineMix(int first, int second, int result);

    [[nodiscard]] bool hasTag(std::string_view tag) const;
    [[nodiscard]] bool inTag(std::string_view tag, Item item) const;
    [[nodiscard]] const std::vector<std::uint16_t>& tag(std::string_view tag) const;
    // The species' own food tag; false for a species that has none (a polar bear, a zombie).
    [[nodiscard]] bool breeds(std::string_view species) const;
    [[nodiscard]] bool isFood(std::string_view species, Item item) const;
    // DyeColor.getMixedColor's recipe lookup: the dye two dyes make, or -1 when no recipe makes one (the caller then takes one of the two at random).
    [[nodiscard]] int mixDyes(int first, int second) const;
    [[nodiscard]] std::size_t size() const { return tags_.size(); }

private:
    std::map<std::string, std::vector<std::uint16_t>, std::less<>> tags_;
    std::map<std::pair<int, int>, int> mixes_;
};

// Whether this item is the one that tames the species (Wolf's bone, the cod and salmon of a cat or an ocelot, the seeds of a parrot). `foods` gives the
// tags; `itemName` is its name without the namespace.
[[nodiscard]] bool animalTameItem(const AnimalRule& rule, const AnimalFoods& foods, std::string_view itemName, Item item);

}  // namespace falcon
