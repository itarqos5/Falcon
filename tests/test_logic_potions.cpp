#include "test_logic.hpp"

#include "falcon/world/block_containers.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/recipes.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// The brewing stand and the potions (world/potions.hpp, world/block_containers.hpp): the potion types and their effects, the colours the
// game averages for a bottle, what a bottle's components say, the brewing recipes and the arithmetic of the stand (400 ticks a brew, one
// ingredient, 20 brews a piece of blaze powder, the three bottles at once), and the length a splash gives an effect by distance.
// No world and no graphics card: the recipes are hand-made, and the stand is a container with five slots.

namespace {

falcon::BrewingRecipe recipeOf(const char* id, falcon::Item bottle, const char* potion, std::vector<falcon::Item> reagent, falcon::Item out, const char* outPotion) {
    falcon::BrewingRecipe r;
    r.id = id;
    r.input = bottle;
    r.inputPotion = potion;
    for (const falcon::Item item : reagent) r.reagent.push_back(falcon::itemId(item));
    std::sort(r.reagent.begin(), r.reagent.end());
    r.output = out;
    r.outputPotion = outPotion;
    return r;
}

}  // namespace

void testBrewingPotions() {
    using namespace falcon;
    const ItemRegistry& items = itemRegistry();  // (the small built-in set: the bottles and what a stand works with are in it)
    const auto item = [&items](const char* name) { return items.find(name).value_or(Item::Air); };
    const Item potion = item("potion");
    LCHECK(potion != Item::Air);
    LCHECK(isPotionBottle(potion));
    LCHECK(isPotionBottle(item("splash_potion")));
    LCHECK(!isPotionBottle(item("glass_bottle")));

    // ---- the potion types: Potions.bootstrap's effects, lengths and colours ----
    LCHECK(potionType("water") != nullptr);
    LCHECK(potionType("water")->effects.empty());
    LCHECK(potionType("water")->color == 0x385DC6);
    LCHECK(potionType("nonsense") == nullptr);

    // A potion of swiftness: three minutes of Speed I, and MobEffects.SPEED's colour.
    const PotionType* swiftness = potionType("swiftness");
    LCHECK(swiftness != nullptr);
    LCHECK(swiftness->effects.size() == 1);
    LCHECK(swiftness->effects[0].id == "speed");
    LCHECK(swiftness->effects[0].duration == 3600);
    LCHECK(swiftness->effects[0].amplifier == 0);
    LCHECK(swiftness->color == 0x7CAFC6);
    // ... its long and strong versions: the same effect, eight minutes, and half an hour's worth at level II.
    LCHECK(potionType("long_swiftness")->effects[0].duration == 9600);
    LCHECK(potionType("strong_swiftness")->effects[0].duration == 1800);
    LCHECK(potionType("strong_swiftness")->effects[0].amplifier == 1);
    LCHECK(potionType("strong_swiftness")->color == 0x7CAFC6);

    // The potion of the turtle master is two effects, and its colour is their average (Potion.getColor).
    const PotionType* turtle = potionType("turtle_master");
    LCHECK(turtle != nullptr);
    LCHECK(turtle->effects.size() == 2);
    LCHECK(turtle->color == ((((0x5A + 0x99) / 2) << 16) | (((0x6C + 0x45) / 2) << 8) | ((0x81 + 0x3A) / 2)));

    // Long and strong are named as the plain potion (Potion.getName), and a bottle is named for what it holds.
    LCHECK(potionBaseType("long_swiftness") == "swiftness");
    LCHECK(potionBaseType("strong_strength") == "strength");
    LCHECK(potionBaseType("strength") == "strength");
    LCHECK(potionNameKey("potion", "strong_strength") == "item.minecraft.potion.effect.strength");
    LCHECK(potionNameKey("splash_potion", "long_swiftness") == "item.minecraft.splash_potion.effect.swiftness");

    // A stack's potion, from its own or from what its components say (a server's or the creative inventory's stack).
    ItemStack bottle(potion, 1);
    LCHECK(potionOfStack(bottle).isEmpty());
    bottle.potion = makePotionContents("strength");
    LCHECK(potionOfStack(bottle).type == "strength");
    LCHECK(potionOfStack(bottle).effects.size() == 1);
    ItemStack servers(potion, 1);
    servers.components = "{minecraft:potion_contents:{potion:\"minecraft:healing\"}}";
    LCHECK(potionOfStack(servers).type == "healing");
    servers.components = "{components:{\"minecraft:potion_contents\":{potion:\"minecraft:water\"}},count:1,id:\"minecraft:potion\"}";
    LCHECK(potionOfStack(servers).type == "water");
    ItemStack plain(item("glass_bottle"), 1);
    plain.components = "{minecraft:potion_contents:{potion:\"minecraft:water\"}}";
    LCHECK(potionOfStack(plain).isEmpty());  // (a glass bottle is not a potion however its text reads)

    // ---- the recipes: a bottle of one potion and one reagent make a bottle of another ----
    const Item netherWart = item("nether_wart");
    const Item blazePowder = item("blaze_powder");
    const Item gunpowder = item("gunpowder");
    std::vector<BrewingRecipe> recipes;
    recipes.push_back(recipeOf("awkward_from_water", potion, "water", {netherWart}, potion, "awkward"));
    recipes.push_back(recipeOf("strength_from_awkward", potion, "awkward", {blazePowder}, potion, "strength"));
    recipes.push_back(recipeOf("splash_strength", potion, "strength", {gunpowder}, item("splash_potion"), "strength"));

    LCHECK(findBrewing(recipes, potion, "water", netherWart) != nullptr);
    LCHECK(findBrewing(recipes, potion, "water", netherWart)->outputPotion == "awkward");
    LCHECK(findBrewing(recipes, potion, "strength", gunpowder)->output == item("splash_potion"));
    LCHECK(findBrewing(recipes, potion, "water", gunpowder) == nullptr);     // the wrong reagent for that potion
    LCHECK(findBrewing(recipes, potion, "swiftness", netherWart) == nullptr);  // a potion no recipe starts from
    LCHECK(findBrewing(recipes, item("splash_potion"), "water", netherWart) == nullptr);  // (a splash bottle is another item)
    LCHECK(findBrewing(recipes, Item::Air, "water", netherWart) == nullptr);
    LCHECK(isBrewingIngredient(recipes, netherWart));
    LCHECK(!isBrewingIngredient(recipes, item("glass_bottle")));

    // ---- the stand: 400 ticks a brew, one ingredient, the three bottles at once, 20 brews to a piece of blaze powder ----
    BlockStorage stand(StorageKind::BrewingStand);
    LCHECK(stand.items.size() == 5);
    // The small built-in recipe set brews water and nether wart into an awkward potion, that and blaze powder into one of strength, and
    // gunpowder turns a potion of strength into a splash potion of it.
    const auto minimal = RecipeManager::makeMinimal(items);
    const auto putWater = [&] {
        for (int slot = 0; slot < 3; ++slot) {
            ItemStack water(potion, 1);
            water.potion = makePotionContents("water");
            stand.items.item(slot) = std::move(water);
        }
    };
    auto brew = [&](int ticks) {
        bool brewed = false;
        for (int i = 0; i < ticks; ++i) brewed = tickBrewingStand(stand, minimal.get()).brewed || brewed;
        return brewed;
    };
    putWater();
    stand.items.item(3) = ItemStack(netherWart, 1);
    stand.items.item(4) = ItemStack(blazePowder, 2);

    // The first tick takes a piece of powder into the fuel count (20), and starts the brew with 19 of them left.
    LCHECK(!brew(1));
    LCHECK(stand.brewing.fuel == 19);
    LCHECK(stand.brewing.brewTime == 400);
    LCHECK(stand.items.item(4).count == 1);
    // The next 399 ticks are the brew; the last of them makes all three bottles awkward and uses up the one nether wart.
    LCHECK(!brew(399));
    LCHECK(stand.brewing.brewTime == 1);
    LCHECK(stand.items.item(0).potion.type == "water");
    LCHECK(brew(1));
    LCHECK(stand.brewing.brewTime == 0);
    for (int slot = 0; slot < 3; ++slot) {
        LCHECK(stand.items.item(slot).potion.type == "awkward");
        LCHECK(stand.items.item(slot).tintColor == kWaterPotionColor);
    }
    LCHECK(stand.items.item(3).isEmpty());
    // Nothing left to brew: the stand does nothing at all, and the second piece of powder stays in its slot.
    LCHECK(!brew(50));
    LCHECK(stand.brewing.brewTime == 0);
    LCHECK(stand.items.item(4).count == 1);

    // A second brew (awkward and blaze powder make a potion of strength): another 400 ticks and another brew of the fuel count, and the
    // powder is still not taken, since there is some of the first piece left.
    stand.items.item(3) = ItemStack(blazePowder, 1);
    LCHECK(!brew(1));
    LCHECK(stand.brewing.fuel == 18);
    LCHECK(stand.brewing.brewTime == 400);
    LCHECK(stand.items.item(4).count == 1);
    LCHECK(stand.items.item(3).count == 1);
    LCHECK(brew(400));
    for (int slot = 0; slot < 3; ++slot) LCHECK(stand.items.item(slot).potion.type == "strength");
    LCHECK(stand.items.item(3).isEmpty());

    // A brew that loses its bottles stops where it is, without making anything.
    putWater();
    stand.items.item(3) = ItemStack(netherWart, 1);
    LCHECK(!brew(3));
    LCHECK(stand.brewing.brewTime > 0);
    stand.items.item(1) = ItemStack();  // (one bottle taken out is not enough: the two others could still be brewed)
    LCHECK(!brew(1));
    LCHECK(stand.brewing.brewTime > 0);
    for (int slot = 0; slot < 3; ++slot) stand.items.item(slot) = ItemStack();
    LCHECK(!brew(1));
    LCHECK(stand.brewing.brewTime == 0);

    // ---- a splash's share: 1 at the middle, nothing at four blocks, and no effect left with 20 ticks or fewer ----
    LCHECK(splashScale(0.0) == 1.0f);
    LCHECK(std::abs(splashScale(2.0) - 0.5f) < 1.0e-6f);
    LCHECK(splashScale(4.0) == 0.0f);
    LCHECK(splashScale(9.0) == 0.0f);
    LCHECK(splashDuration(3600, 0.0) == 3600);       // (at the middle: the whole of it)
    LCHECK(splashDuration(3600, 2.0) == 1800);       // (half of three minutes)
    LCHECK(splashDuration(3600, 4.0) == 0);          // (out of reach)
    LCHECK(splashDuration(60, 3.0) == 0);            // (a fifteenth of a minute is 80 ticks; a quarter of that is 15: too short)
    LCHECK(splashDuration(400, 3.5) == 50);          // (an eighth of 400)
    LCHECK(splashDuration(400, 3.9) == 0);           // (10 ticks left of it: nothing)
}
