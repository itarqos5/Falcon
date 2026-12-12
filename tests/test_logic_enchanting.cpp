#include "test_logic.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

// The enchanting table's rules that need no game data: the shelves it draws on, the costs and offers a seed makes, the exclusive
// sets and the effects the enchantments are read for, and what an enchanted item keeps through the save.

using namespace falcon;

namespace {

// A registry with the shapes of the game's own enchantments (real costs, weights and effects), so the rules can be checked without
// the data files.
std::shared_ptr<EnchantmentRegistry> testRegistry(const ItemRegistry& items) {
    auto registry = std::make_shared<EnchantmentRegistry>();
    const std::uint16_t pick = itemId(*items.find("diamond_pickaxe"));
    const std::uint16_t chest = itemId(*items.find("iron_chestplate"));
    const auto add = [&](const char* id, int maxLevel, int weight, LevelCost minCost, LevelCost maxCost, const std::string& exclusive,
                         std::vector<std::uint16_t> supports, const std::function<void(EnchantmentDef&)>& effects = {}) {
        EnchantmentDef def;
        def.id = std::string("minecraft:") + id;
        def.maxLevel = maxLevel;
        def.weight = weight;
        def.minCost = minCost;
        def.maxCost = maxCost;
        def.exclusiveSet = exclusive;
        def.supportedItems = std::move(supports);
        if (effects) effects(def);
        registry->define(std::move(def));
        return registry->find(id);
    };
    add("sharpness", 5, 10, {1, 11}, {21, 11}, "exclusive_set/damage", {pick}, [](EnchantmentDef& def) { def.damage = {{1.0f, 0.5f, ""}}; });
    add("smite", 5, 5, {5, 8}, {25, 8}, "exclusive_set/damage", {pick}, [](EnchantmentDef& def) { def.damage = {{2.5f, 2.5f, "#sensitive_to_smite"}}; });
    add("silk_touch", 1, 1, {15, 0}, {65, 0}, "exclusive_set/mining", {pick});
    add("fortune", 3, 2, {15, 9}, {65, 9}, "exclusive_set/mining", {pick});
    add("efficiency", 5, 10, {1, 10}, {51, 10}, "", {pick}, [](EnchantmentDef& def) { def.miningEfficiencyAdded = 1.0f; });
    add("mending", 1, 2, {25, 25}, {75, 25}, "", {pick}, [](EnchantmentDef& def) { def.repairWithXpFactor = 2; });  // (not in in_enchanting_table below: a treasure)
    add("protection", 4, 10, {1, 11}, {12, 11}, "exclusive_set/armor", {chest}, [](EnchantmentDef& def) { def.protection = {{1.0f, 1.0f, ""}}; });
    add("fire_protection", 4, 5, {10, 8}, {18, 8}, "exclusive_set/armor", {chest}, [](EnchantmentDef& def) { def.protection = {{2.0f, 2.0f, "#is_fire"}}; });
    // Unbreaking's roll: level / (level + 1).
    add("unbreaking", 3, 5, {5, 8}, {55, 8}, "", {pick}, [](EnchantmentDef& def) { def.durability = {{1.0f, 1.0f, 2.0f, 1.0f, false}}; });
    // The enchantments that move the body's attributes and the fight, with the numbers the game's data files carry.
    const std::uint16_t helmet = itemId(*items.find("iron_helmet"));
    const std::uint16_t swordItem = itemId(*items.find("iron_sword"));
    const auto linear = [](float base, float perLevel) {
        EffectAmount amount;
        amount.value = {base, perLevel};
        return amount;
    };
    const auto attribute = [](const char* name, const char* operation, EffectAmount amount) { return AttributeBonus{name, operation, amount}; };
    add("respiration", 3, 2, {10, 10}, {40, 10}, "", {helmet},
        [&](EnchantmentDef& def) { def.attributeBonuses.push_back(attribute("oxygen_bonus", "add_value", linear(1.0f, 1.0f))); });
    add("aqua_affinity", 1, 2, {1, 0}, {41, 0}, "", {helmet},
        [&](EnchantmentDef& def) { def.attributeBonuses.push_back(attribute("submerged_mining_speed", "add_multiplied_total", linear(4.0f, 4.0f))); });
    add("depth_strider", 3, 2, {10, 10}, {25, 10}, "exclusive_set/boots", {helmet},
        [&](EnchantmentDef& def) { def.attributeBonuses.push_back(attribute("water_movement_efficiency", "add_value", linear(1.0f / 3.0f, 1.0f / 3.0f))); });
    add("swift_sneak", 3, 1, {25, 25}, {75, 25}, "", {chest},
        [&](EnchantmentDef& def) { def.attributeBonuses.push_back(attribute("sneaking_speed", "add_value", linear(0.15f, 0.15f))); });
    add("soul_speed", 3, 1, {10, 10}, {25, 10}, "exclusive_set/boots", {helmet}, [&](EnchantmentDef& def) {
        def.attributeBonuses.push_back(attribute("movement_speed", "add_value", linear(0.0405f, 0.0105f)));
        def.attributeBonuses.push_back(attribute("movement_efficiency", "add_value", linear(1.0f, 0.0f)));
    });
    add("sweeping_edge", 3, 2, {5, 9}, {20, 9}, "", {swordItem}, [](EnchantmentDef& def) {
        EffectAmount fraction;
        fraction.fraction = true;
        fraction.numerator = {1.0f, 1.0f};
        fraction.denominator = {2.0f, 1.0f};
        def.attributeBonuses.push_back(AttributeBonus{"sweeping_damage_ratio", "add_value", fraction});
    });
    add("knockback", 2, 5, {5, 20}, {55, 20}, "", {swordItem},
        [&](EnchantmentDef& def) { def.effectAdds["knockback"].push_back(linear(1.0f, 1.0f)); });
    add("fire_aspect", 2, 2, {10, 20}, {60, 20}, "", {swordItem}, [](EnchantmentDef& def) { def.igniteSeconds = {4.0f, 4.0f}; });
    add("luck_of_the_sea", 3, 2, {15, 9}, {65, 9}, "", {pick},
        [&](EnchantmentDef& def) { def.effectAdds["fishing_luck_bonus"].push_back(linear(1.0f, 1.0f)); });
    add("lure", 3, 2, {15, 9}, {65, 9}, "", {pick},
        [&](EnchantmentDef& def) { def.effectAdds["fishing_time_reduction"].push_back(linear(5.0f, 5.0f)); });
    add("thorns", 3, 1, {10, 20}, {60, 20}, "", {chest}, [](EnchantmentDef& def) {
        def.thornsChance = {0.15f, 0.15f};
        def.thornsMinDamage = 1.0f;
        def.thornsMaxDamage = 5.0f;
        def.thornsItemDamage = 2;
    });
    add("frost_walker", 2, 2, {10, 10}, {25, 10}, "exclusive_set/boots", {helmet}, [](EnchantmentDef& def) {
        def.freezeBlock = "frosted_ice";
        def.freezeRadius = {3.0f, 1.0f};
    });
    add("binding_curse", 1, 1, {25, 0}, {50, 0}, "", {chest}, [](EnchantmentDef& def) { def.preventArmorChange = true; });
    add("vanishing_curse", 1, 1, {25, 0}, {50, 0}, "", {swordItem}, [](EnchantmentDef& def) { def.preventEquipmentDrop = true; });
    registry->defineTag("in_enchanting_table", {"sharpness", "smite", "silk_touch", "fortune", "efficiency", "protection", "fire_protection", "unbreaking"});
    registry->defineTag("exclusive_set/damage", {"sharpness", "smite"});
    registry->defineTag("exclusive_set/mining", {"silk_touch", "fortune"});
    registry->defineTag("exclusive_set/armor", {"protection", "fire_protection"});
    registry->defineTag("curse", {"binding_curse"});
    registry->defineTag("tooltip_order", {"sharpness", "smite", "protection", "unbreaking"});
    registry->defineEntityTag("sensitive_to_smite", {"zombie", "skeleton", "zombified_piglin"});
    return registry;
}

}  // namespace

void testEnchanting() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry()));
    const auto registry = testRegistry(itemRegistry());
    const Item pickItem = *itemRegistry().find("diamond_pickaxe");

    // ---- the bookshelves ----
    {
        // The ring the game counts: -2..2 in x and z, the outside of the square, at the table's level and one above.
        std::set<std::array<int, 3>> shelves;
        for (int dz = -2; dz <= 2; ++dz) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (std::abs(dx) != 2 && std::abs(dz) != 2) continue;
                shelves.insert({dx, 0, dz});
                shelves.insert({dx, 1, dz});
            }
        }
        const auto isShelf = [&](int dx, int dy, int dz) { return shelves.count({dx, dy, dz}) != 0; };
        const auto clear = [](int, int, int) { return true; };
        LCHECK(bookshelfPower(isShelf, clear) == 15);  // 32 shelves count as 15

        shelves.clear();
        shelves.insert({2, 0, 0});  // two blocks to the east, at the table's own level
        LCHECK(bookshelfPower(isShelf, clear) == 1);
        shelves.insert({-2, 1, -2});  // a corner one level up
        LCHECK(bookshelfPower(isShelf, clear) == 2);
        // A shelf with a solid block above it passes nothing (EnchantingTableBlock.isValidBookshelf).
        const auto blockedAboveEast = [](int dx, int dy, int dz) { return !(dx == 2 && dy == 1 && dz == 0); };
        LCHECK(bookshelfPower(isShelf, blockedAboveEast) == 1);
        // A shelf beside the table but not two blocks out (the middle of a side, one out) is not counted.
        shelves.clear();
        shelves.insert({1, 0, 1});
        shelves.insert({1, 0, 0});
        LCHECK(bookshelfPower(isShelf, clear) == 0);
    }

    // ---- the costs of the three offers ----
    {
        // EnchantmentHelper.getEnchantmentCost: the first offer is about a third of the roll, the second two thirds, the third all
        // of it (and at least twice the shelves).
        std::mt19937 first(1234);
        const int low = enchantmentCost(first, 0, 15, 10);
        const int middle = enchantmentCost(first, 1, 15, 10);
        const int high = enchantmentCost(first, 2, 15, 10);
        LCHECK(low >= 2 && low <= 10);
        LCHECK(middle >= low && middle <= 21);
        LCHECK(high == 30);  // fifteen shelves: the top offer is always 30
        std::mt19937 again(1234);
        LCHECK(enchantmentCost(again, 0, 15, 10) == low && enchantmentCost(again, 1, 15, 10) == middle && enchantmentCost(again, 2, 15, 10) == high);
        std::mt19937 other(4321);
        LCHECK(enchantmentCost(other, 0, 15, 10) != low || enchantmentCost(other, 1, 15, 10) != middle);  // a new seed, new offers
        std::mt19937 nothing(1234);
        LCHECK(enchantmentCost(nothing, 0, 15, 0) == 0);  // an item that cannot be enchanted has no offers
        // No shelves: the top offer is the roll itself, which is smaller.
        std::mt19937 bare(1234);
        (void)enchantmentCost(bare, 0, 0, 10);
        (void)enchantmentCost(bare, 1, 0, 10);
        LCHECK(enchantmentCost(bare, 2, 0, 10) < 30);
    }

    // ---- what a power buys ----
    {
        const auto at21 = availableEnchantments(21, pickItem, *registry);
        const auto sharpness = std::find_if(at21.begin(), at21.end(), [](const AppliedEnchantment& e) { return e.id == "minecraft:sharpness"; });
        LCHECK(sharpness != at21.end() && sharpness->level == 2);  // min_cost 12..max_cost 32 for level II
        const auto at5 = availableEnchantments(5, pickItem, *registry);
        const auto first = std::find_if(at5.begin(), at5.end(), [](const AppliedEnchantment& e) { return e.id == "minecraft:sharpness"; });
        LCHECK(first != at5.end() && first->level == 1);
        // mending is a treasure in the tag: the table never offers it.
        LCHECK(std::none_of(at5.begin(), at5.end(), [](const AppliedEnchantment& e) { return e.id == "minecraft:mending"; }));
        // An item no enchantment supports gets nothing.
        LCHECK(availableEnchantments(30, Item::Air, *registry).empty());
    }

    // ---- the exclusive sets ----
    {
        LCHECK(!registry->compatible("minecraft:sharpness", "minecraft:smite"));
        LCHECK(!registry->compatible("minecraft:silk_touch", "minecraft:fortune"));
        LCHECK(!registry->compatible("minecraft:sharpness", "minecraft:sharpness"));  // never twice
        LCHECK(registry->compatible("minecraft:sharpness", "minecraft:efficiency"));
        LCHECK(registry->compatible("minecraft:protection", "minecraft:sharpness"));
        // A roll never holds two of an exclusive set, nor the same enchantment twice.
        bool clean = true;
        for (int seed = 0; seed < 200; ++seed) {
            std::mt19937 random(static_cast<std::uint32_t>(seed));
            const std::vector<AppliedEnchantment> rolled = rollEnchantments(40, pickItem, *registry, random);
            LCHECK(!rolled.empty());
            for (std::size_t i = 0; i < rolled.size(); ++i) {
                for (std::size_t j = i + 1; j < rolled.size(); ++j) clean = clean && registry->compatible(rolled[i].id, rolled[j].id);
            }
        }
        LCHECK(clean);
        // The same seed rolls the same set (the offers do not move under the player).
        std::mt19937 a(777), b(777);
        const std::vector<AppliedEnchantment> one = rollEnchantments(30, pickItem, *registry, a);
        const std::vector<AppliedEnchantment> two = rollEnchantments(30, pickItem, *registry, b);
        LCHECK(one.size() == two.size() && std::equal(one.begin(), one.end(), two.begin(), [](const AppliedEnchantment& x, const AppliedEnchantment& y) {
                   return x.id == y.id && x.level == y.level;
               }));
    }

    // ---- what the effects do ----
    {
        ItemStack sword(pickItem, 1);
        applyEnchantment(sword, "minecraft:sharpness", 3);
        applyEnchantment(sword, "minecraft:smite", 2);
        applyEnchantment(sword, "minecraft:sharpness", 1);  // never lowers what is there
        LCHECK(enchantmentLevel(sword, "minecraft:sharpness") == 3);
        LCHECK(sword.enchantments.size() == 2);
        // Sharpness on anything (1 + 0.5 a level), smite only on the undead (2.5 a level there).
        LCHECK(enchantmentAttackBonus(sword, "pig", *registry) == 2.0f);
        LCHECK(enchantmentAttackBonus(sword, "zombie", *registry) == 2.0f + 5.0f);
        // Protection: a point a level, and the fire protection only against fire.
        ItemStack chest(*itemRegistry().find("iron_chestplate"), 1);
        applyEnchantment(chest, "minecraft:protection", 4);
        applyEnchantment(chest, "minecraft:fire_protection", 2);
        LCHECK(enchantmentProtection({chest}, DamageKind::Generic, *registry) == 4);
        LCHECK(enchantmentProtection({chest}, DamageKind::Fire, *registry) == 4 + 4);
        LCHECK(enchantmentProtection({chest}, DamageKind::Fall, *registry) == 4);
        // Unbreaking skips level / (level + 1) of the wear.
        ItemStack tool(pickItem, 1);
        applyEnchantment(tool, "minecraft:unbreaking", 3);
        const float skip = durabilityIgnoreChance(tool, *registry);
        LCHECK(skip > 0.74f && skip < 0.76f);  // 3 / 4
        ItemStack plain(pickItem, 1);
        LCHECK(durabilityIgnoreChance(plain, *registry) == 0.0f);
        // Efficiency's attribute is level * level + 1.
        LCHECK(registry->find("minecraft:efficiency") != nullptr && registry->find("minecraft:efficiency")->maxLevel == 5);
    }

    // ---- the effects that move the body and the fight ----
    {
        const auto near = [](float a, float b) { return std::fabs(a - b) < 1.0e-4f; };
        ItemStack helmet(*itemRegistry().find("iron_helmet"), 1);
        applyEnchantment(helmet, "minecraft:respiration", 3);
        applyEnchantment(helmet, "minecraft:aqua_affinity", 1);
        applyEnchantment(helmet, "minecraft:depth_strider", 3);
        applyEnchantment(helmet, "minecraft:soul_speed", 3);
        applyEnchantment(helmet, "minecraft:frost_walker", 2);
        ItemStack chestplate(*itemRegistry().find("iron_chestplate"), 1);
        applyEnchantment(chestplate, "minecraft:swift_sneak", 3);
        applyEnchantment(chestplate, "minecraft:thorns", 3);
        applyEnchantment(chestplate, "minecraft:binding_curse", 1);
        ItemStack sword(*itemRegistry().find("iron_sword"), 1);
        applyEnchantment(sword, "minecraft:knockback", 2);
        applyEnchantment(sword, "minecraft:fire_aspect", 2);
        applyEnchantment(sword, "minecraft:sweeping_edge", 3);
        applyEnchantment(sword, "minecraft:vanishing_curse", 1);
        ItemStack rod(*itemRegistry().find("diamond_pickaxe"), 1);
        applyEnchantment(rod, "minecraft:luck_of_the_sea", 3);
        applyEnchantment(rod, "minecraft:lure", 2);
        // Respiration: oxygen_bonus +1 a level, so level III keeps the air through 3/4 of a tick's worth of it (f / (f + 1)).
        LCHECK(near(enchantmentAttribute(helmet, "oxygen_bonus", 0.0f, *registry), 3.0f));
        // Aqua affinity: add_multiplied_total of 4 on the submerged mining speed's own 0.2 is all of it back (0.2 * (1 + 4)).
        LCHECK(near(enchantmentAttribute(helmet, "submerged_mining_speed", 0.2f, *registry), 1.0f));
        LCHECK(near(enchantmentAttribute(ItemStack(*itemRegistry().find("iron_helmet"), 1), "submerged_mining_speed", 0.2f, *registry), 0.2f));
        // Depth strider: a third a level, added to whatever dolphin's grace gave (0 without it).
        LCHECK(near(enchantmentAttribute(helmet, "water_movement_efficiency", 0.0f, *registry), 1.0f));
        // Swift sneak: +0.15 a level on the sneaking speed's own 0.3 (level III is 0.75, two and a half times the walk of a crouch).
        LCHECK(near(enchantmentAttribute(chestplate, "sneaking_speed", 0.3f, *registry), 0.75f));
        // Soul speed: +0.0405 and +0.0105 a level of movement speed, and a movement efficiency of 1 (soul sand no longer slows the walk).
        LCHECK(near(enchantmentAttribute(helmet, "movement_speed", 0.0f, *registry), 0.0405f + 2.0f * 0.0105f));
        LCHECK(near(enchantmentAttribute(helmet, "movement_efficiency", 0.0f, *registry), 1.0f));
        // Sweeping edge: the data's fraction, 1/2, 2/3 and 3/4 for levels I to III.
        LCHECK(near(enchantmentAttribute(sword, "sweeping_damage_ratio", 0.0f, *registry), 0.75f));
        // Knockback and fire aspect: the data's "add" effect and its post_attack ignite.
        LCHECK(near(enchantmentEffectValue(sword, "minecraft:knockback", *registry), 2.0f));
        LCHECK(near(enchantmentIgniteSeconds(sword, *registry), 8.0f));
        LCHECK(enchantmentIgniteSeconds(chestplate, *registry) == 0.0f);
        // Luck of the Sea and Lure, on the rod.
        LCHECK(near(enchantmentEffectValue(rod, "minecraft:fishing_luck_bonus", *registry), 3.0f));
        LCHECK(near(enchantmentEffectValue(rod, "minecraft:fishing_time_reduction", *registry), 10.0f));
        // Thorns: 0.15 + 0.15 a level, 1 to 5 damage, two points of wear.
        const std::optional<ThornsReply> thorns = enchantmentThorns(chestplate, *registry);
        LCHECK(thorns.has_value() && near(thorns->chance, 0.45f) && thorns->minDamage == 1.0f && thorns->maxDamage == 5.0f && thorns->itemDamage == 2);
        LCHECK(!enchantmentThorns(helmet, *registry).has_value());
        // Frost walker: the ice and the reach of its disc (3 at level I, one more a level).
        const std::optional<FrostWalker> frost = enchantmentFrostWalker(helmet, *registry);
        LCHECK(frost.has_value() && frost->block == "frosted_ice" && near(frost->radius, 4.0f));
        // The curses.
        LCHECK(enchantmentKeepsArmorOn(chestplate, *registry));
        LCHECK(!enchantmentKeepsArmorOn(helmet, *registry));
        LCHECK(enchantmentDestroysOnDeath(sword, *registry));
        LCHECK(!enchantmentDestroysOnDeath(helmet, *registry));
        // Protection: nothing answers a hit that bypasses invulnerability (the void), and the plain protection answers every other kind.
        ItemStack plain(*itemRegistry().find("iron_chestplate"), 1);
        applyEnchantment(plain, "minecraft:protection", 4);
        LCHECK(enchantmentProtection({plain}, DamageKind::Projectile, *registry) == 4);
        LCHECK(enchantmentProtection({plain}, DamageKind::OutOfWorld, *registry) == 0);
        ItemStack fireCharm(*itemRegistry().find("iron_chestplate"), 1);
        applyEnchantment(fireCharm, "minecraft:fire_protection", 2);
        LCHECK(enchantmentProtection({fireCharm}, DamageKind::Fire, *registry) == 4);
        LCHECK(enchantmentProtection({fireCharm}, DamageKind::Projectile, *registry) == 0);
    }

    // ---- through the save ----
    {
        ItemStack pick(pickItem, 1);
        pick.damage = 42;
        applyEnchantment(pick, "minecraft:efficiency", 4);
        applyEnchantment(pick, "minecraft:unbreaking", 3);
        applyEnchantment(pick, "minecraft:fortune", 2);
        const NbtTag tag = stackToNbt(pick);
        const ItemStack back = stackFromNbt(tag);
        LCHECK(!back.isEmpty() && back.item == pick.item && back.damage == 42);
        LCHECK(back.enchantments.size() == 3);
        LCHECK(enchantmentLevel(back, "minecraft:efficiency") == 4);
        LCHECK(enchantmentLevel(back, "minecraft:unbreaking") == 3);
        LCHECK(enchantmentLevel(back, "minecraft:fortune") == 2);
        // An item of a save from before enchantments reads back with none.
        ItemStack bare(pickItem, 1);
        LCHECK(stackFromNbt(stackToNbt(bare)).enchantments.empty());
    }
}
