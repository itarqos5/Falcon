// D:/Projects/Falcon/tests/stations tests: the stonecutter, the loom, the grindstone, the smithing table and the beacon (world/stations.hpp), with
// tables defined here rather than read from the game's files, so that the arithmetic is checked on its own.
#include "test_items_support.hpp"

#include "falcon/world/enchantments.hpp"
#include "falcon/world/stations.hpp"

namespace {

// Two enchantments with the game's shapes: a cheap one that a grindstone pays 11 levels a point of, and a curse that stays on the item.
std::shared_ptr<EnchantmentRegistry> stationEnchantments() {
    auto registry = std::make_shared<EnchantmentRegistry>();
    EnchantmentDef sharpness;
    sharpness.id = "minecraft:sharpness";
    sharpness.maxLevel = 5;
    sharpness.minCost = {1, 11};
    sharpness.maxCost = {21, 11};
    sharpness.supportedItems = {itemId(itemNamed("diamond_pickaxe"))};
    registry->define(std::move(sharpness));
    EnchantmentDef unbreaking;
    unbreaking.id = "minecraft:unbreaking";
    unbreaking.maxLevel = 3;
    unbreaking.minCost = {5, 8};
    unbreaking.maxCost = {55, 8};
    unbreaking.supportedItems = {itemId(itemNamed("diamond_pickaxe"))};
    registry->define(std::move(unbreaking));
    EnchantmentDef curse;
    curse.id = "minecraft:vanishing_curse";
    curse.maxLevel = 1;
    curse.minCost = {25, 25};
    curse.maxCost = {50, 25};
    registry->define(std::move(curse));
    registry->defineTag("curse", {"vanishing_curse"});
    return registry;
}

}  // namespace

void test_stations() {
    // ---- the stonecutter: the list is the recipes of the item in the slot, in the game's own order ----
    {
        StationData data;
        Ingredient stone;
        stone.items = {itemId(itemNamed("stone"))};
        Ingredient bricks;
        bricks.items = {itemId(itemNamed("bricks"))};
        data.defineStonecutting("stone_bricks_from_stone_stonecutting", stone, S("stone_bricks"));
        data.defineStonecutting("bricks_from_stone_stonecutting", stone, S("bricks", 2));
        data.defineStonecutting("stone_bricks_from_bricks_stonecutting", bricks, S("stone_bricks"));
        CHECK(data.stonecutting().size() == 3);
        const auto list = data.stonecuttingFor(itemNamed("stone"));
        CHECK(list.size() == 2);
        CHECK(list[0]->id == "stone_bricks_from_stone_stonecutting" && list[0]->result.count == 1);
        CHECK(list[1]->id == "bricks_from_stone_stonecutting" && list[1]->result.count == 2);
        CHECK(data.stonecuttingFor(itemNamed("stone_bricks")).empty());  // (a stonecutter cuts stone, not what is made of it)
        CHECK(data.stonecuttingById("stone_bricks_from_bricks_stonecutting")->result.item == itemNamed("stone_bricks"));
    }

    // ---- the loom: a banner, a dye and a pattern make the banner one layer richer ----
    {
        BannerPattern pattern;
        pattern.id = "minecraft:bricks";
        pattern.assetId = "minecraft:bricks";
        pattern.translationKey = "block.minecraft.banner.bricks";
        CHECK(dyeColour("minecraft:red_dye") == "red");
        CHECK(dyeColour("red_dye") == "red");
        CHECK(dyeColour("minecraft:iron_ingot").empty());
        CHECK(bannerColour("minecraft:white_banner") == "white");
        CHECK(bannerColour("minecraft:field_masoned_banner_pattern").empty());
        const auto made = loomResult(S("white_banner"), S("red_dye"), pattern, itemRegistry());
        CHECK(made.has_value());
        if (made) {
            CHECK(made->stack.item == itemNamed("white_banner") && made->stack.count == 1);
            CHECK(made->stack.components == "{banner_patterns:[{pattern:\"minecraft:bricks\",color:\"red\"}]}");
            CHECK(made->nameKey == "block.minecraft.banner.bricks.red");
        }
        // A second layer is added to the list that is there, and the stack still says only one banner.
        ItemStack twice = made ? made->stack : S("white_banner");
        const auto again = loomResult(twice, S("blue_dye"), pattern, itemRegistry());
        CHECK(again.has_value());
        if (again) {
            CHECK(again->stack.components == "{banner_patterns:[{pattern:\"minecraft:bricks\",color:\"red\"},{pattern:\"minecraft:bricks\",color:\"blue\"}]}");
        }
        CHECK(!loomResult(S("white_banner"), S("iron_ingot"), pattern, itemRegistry()).has_value());  // not a dye: nothing
    }

    // ---- the grindstone: one item keeps its wear and loses its non-curse enchantments, two are put together ----
    {
        const auto enchantments = stationEnchantments();
        ItemStack pick = S("diamond_pickaxe");
        pick.damage = 1000;  // of 1561
        pick.enchantments = {{"minecraft:sharpness", 3}, {"minecraft:vanishing_curse", 1}};
        GrindstoneResult one = grindstoneResult(pick, ItemStack(), enchantments.get());
        CHECK(!one.result.isEmpty());
        CHECK(one.result.damage == 1000);                          // grinding one item repairs nothing
        CHECK(one.result.enchantments.size() == 1);                // the curse stays, sharpness goes
        CHECK(one.result.enchantments[0].id == "minecraft:vanishing_curse");
        CHECK(one.experience == 23);                               // sharpness III costs 1 + 11 * 2 levels; a curse pays nothing
        CHECK(grindstoneResult(S("diamond_pickaxe"), ItemStack(), enchantments.get()).experience == 0);

        ItemStack second = S("diamond_pickaxe");
        second.damage = 1500;
        const GrindstoneResult two = grindstoneResult(pick, second, enchantments.get());
        CHECK(!two.result.isEmpty());
        // (1561 - 1000) + (1561 - 1500) + 1561 / 20 = 561 + 61 + 78 = 700 of 1561, so 861 damage is left
        CHECK(two.result.damage == 1561 - 700);
        CHECK(two.result.count == 1);

        // An item with nothing to take off is not ground, and neither are two different items.
        ItemStack book = S("apple");
        book.enchantments = {{"minecraft:sharpness", 1}};
        const GrindstoneResult plain = grindstoneResult(book, ItemStack(), enchantments.get());
        CHECK(!plain.result.isEmpty());
        CHECK(plain.result.enchantments.empty());
        CHECK(grindstoneResult(S("diamond_pickaxe"), ItemStack(), enchantments.get()).result.isEmpty());
        CHECK(grindstoneResult(S("stone"), S("dirt"), enchantments.get()).result.isEmpty());
    }

    // ---- the smithing table: the transform keeps what the base had, the trim adds to it ----
    {
        StationData data;
        Ingredient templateItem, base, addition;
        templateItem.items = {itemId(itemNamed("netherite_upgrade_smithing_template"))};
        base.items = {itemId(itemNamed("diamond_pickaxe"))};
        addition.items = {itemId(itemNamed("netherite_ingot"))};
        data.defineSmithingTransform("netherite_pickaxe_smithing", templateItem, base, addition, S("iron_helmet"));  // (whatever the result is)
        ItemStack worn = S("diamond_pickaxe");
        worn.damage = 200;
        worn.customName = parseLegacyFormatting("Digger");
        worn.enchantments = {{"minecraft:unbreaking", 3}};
        const SmithingTransformRecipe* transform = data.findSmithingTransform(S("netherite_upgrade_smithing_template"), worn, S("netherite_ingot"));
        CHECK(transform != nullptr);
        if (transform != nullptr) {
            const ItemStack result = smithingTransformResult(*transform, worn);
            CHECK(result.item == itemNamed("iron_helmet"));
            CHECK(result.damage == 200 && result.enchantments.size() == 1 && result.customName == worn.customName);
        }
        CHECK(data.findSmithingTransform(S("netherite_upgrade_smithing_template"), S("dirt"), S("netherite_ingot")) == nullptr);

        Ingredient armor;
        armor.items = {itemId(itemNamed("iron_chestplate"))};
        data.defineSmithingTrim("bolt_armor_trim", templateItem, armor, addition, "minecraft:bolt");
        const SmithingTrimRecipe* trim = data.findSmithingTrim(S("netherite_upgrade_smithing_template"), S("iron_chestplate"), S("netherite_ingot"));
        CHECK(trim != nullptr);
        if (trim != nullptr) {
            const ItemStack result = smithingTrimResult(*trim, S("iron_chestplate"), "minecraft:iron");
            CHECK(result.item == itemNamed("iron_chestplate"));
            CHECK(result.components == "{trim:{material:\"minecraft:iron\",pattern:\"minecraft:bolt\"}}");
        }
    }

    // ---- the beacon: its pyramid, and what its powers reach and last ----
    {
        // A three layer pyramid: layer 1 whole only. beaconLevelOf asks for the rings of the layers under the block (dy 1, 2, 3, 4).
        const auto base = [](int layer) {
            return [layer](int dx, int dy, int dz) {
                if (dy > layer) return false;
                return std::abs(dx) <= layer && std::abs(dz) <= layer;
            };
        };
        CHECK(beaconLevelOf(base(0)) == 0);
        CHECK(beaconLevelOf(base(1)) == 1);
        CHECK(beaconLevelOf(base(2)) == 2);
        CHECK(beaconLevelOf(base(4)) == 4);
        // A layer with one block missing stops the count there.
        const auto holed = [](int dx, int dy, int dz) {
            if (dy == 2 && dx == 2 && dz == 0) return false;
            return dy <= 4 && std::abs(dx) <= 4 && std::abs(dz) <= 4;
        };
        CHECK(beaconLevelOf(holed) == 1);

        CHECK(beaconRadius(1) == 20 && beaconRadius(4) == 50 && beaconRadius(0) == 0);
        CHECK(beaconDuration(1) == (9 + 2) * 20 && beaconDuration(4) == (9 + 8) * 20);
        CHECK(beaconAmplifier(4, "speed", "speed") == 1);   // a level 4 beacon hands the same power out at II
        CHECK(beaconAmplifier(3, "speed", "speed") == 0);
        CHECK(beaconAmplifier(4, "speed", "regeneration") == 0);
        CHECK(beaconAmplifier(4, "speed", "") == 0);
        CHECK(beaconPowers().size() == 6);
        const BeaconPower* speed = beaconPowerById("speed");
        CHECK(speed != nullptr && speed->level == 1 && !speed->secondary);
        const BeaconPower* regeneration = beaconPowerById("regeneration");
        CHECK(regeneration != nullptr && regeneration->level == 4 && regeneration->secondary);
        CHECK(beaconPowerAllowed(*speed, 1) && !beaconPowerAllowed(*regeneration, 3));
    }
}
