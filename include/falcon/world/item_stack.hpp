#pragma once

#include "falcon/text/styled_text.hpp"
#include "falcon/world/books.hpp"
#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// One of the enchantments on an item, the game's EnchantmentInstance: the enchantment's id ("minecraft:sharpness") and its level.
// An item's enchantments are not part of what makes two stacks alike, any more than a bottle's contents are (see ItemStack).
struct AppliedEnchantment {
    std::string id;
    int level = 1;
};

// The lodestone a compass is bound to (the game's LodestoneTracker component): the dimension and the block. A compass without
// one points at the world spawn.
struct LodestoneTracker {
    bool present = false;
    int dimension = 0;  // 0 the Overworld, 1 the Nether, 2 the End
    int x = 0, y = 0, z = 0;
};

// The game's custom_model_data component: four lists of values a resource pack's item model can read ("floats", "flags", "strings",
// "colors"), by index. Empty when the stack has none.
struct CustomModelValues {
    std::vector<float> floats;
    std::vector<bool> flags;
    std::vector<std::string> strings;
    std::vector<int> colors;
    bool operator==(const CustomModelValues&) const = default;
};

// The game's weapon component: how much a hit wears the weapon (item_damage_per_attack) and how long the blow of an axe takes a shield out
// (disable_blocking_for_seconds). A stack that carries one is weighed by it, in place of its item's own (see ItemStack::hasWeapon).
struct WeaponComponent {
    int itemDamagePerAttack = 1;
    float disableBlockingForSeconds = 0.0f;
    bool operator==(const WeaponComponent&) const = default;
};

// The game's tool component: the rules that say how fast a stack digs each block and whether it drops it (Tool.getMiningSpeed and
// Tool.isCorrectForDrops), the speed for a block no rule names (default_mining_speed) and the wear a broken block puts on it
// (damage_per_block). A stack that carries one digs by it, in place of its item's own tool rules (see ItemStack::toolRules).
struct ToolComponent {
    std::vector<ToolRule> rules;
    float defaultMiningSpeed = 1.0f;
    int damagePerBlock = 1;
    bool operator==(const ToolComponent&) const = default;
};

// What the attribute_modifiers component gives a stack in the main hand: the attack damage and attack speed of its add_value modifiers
// that apply in the hand (slot any, mainhand or hand), summed. The component replaces the item's own modifiers (see ItemStack::attackDamage).
struct AttackModifiers {
    float damage = 0.0f;
    float speed = 0.0f;
    bool operator==(const AttackModifiers&) const = default;
};

// A pile of one kind of item, like the game's ItemStack: the item, how many, its wear, and the few "components" Falcon
// keeps (a custom name, the lodestone a compass tracks, and the raw text of any other components, which only decides whether
// two stacks are alike). An empty stack is Air or a count of 0 or less; any operation may leave one behind, like the game's.
struct ItemStack {
    Item item = Item::Air;
    int popTime = 0;          // transient hotbar animation, not a stack component
    int count = 0;
    int damage = 0;           // wear (the damage component), 0..maxDamage
    StyledText customName;    // an anvil name or a server's custom_name: shown in italics, with the colours it was sent with
    StyledText itemName;      // the item_name component: the name in place of the item's own (a custom name still comes first); empty for none
    // The game's lore component: one styled line per entry, shown under the item's own tooltip lines in dark purple and italic.
    std::vector<StyledText> lore;
    std::string components;   // other components as the game wrote them (SNBT); "" for none
    std::string variantName;  // the name those components give it ("Potion of Healing"); not part of what makes stacks alike
    bool charged = false;     // a crossbow with something loaded (the charged_projectiles component is there and not empty); not part of what makes stacks alike
    int tintColor = -1;       // 0xRRGGBB from the stack's own components (dyed leather, a potion with a colour of its own), or -1: the item model's own colour then
    Item loadedItem = Item::Air;  // the arrow a charged crossbow holds, and its potion's name ("" for none)
    std::string loadedPotion;
    PotionContents potion;    // a potion, splash potion or lingering potion: what the bottle holds, named and coloured; not part of what makes stacks alike
    // What an enchanting table (or a book) put on the item: "minecraft:sharpness" at level III and so on, in the order they were
    // added (the tooltip sorts them). Their effects are worked out where they act (see world/enchantments.hpp); not part of what
    // makes stacks alike, like the potion of a bottle.
    std::vector<AppliedEnchantment> enchantments;
    LodestoneTracker lodestone;  // a compass bound to a lodestone: what its needle points at
    // A book's written content (world/books.hpp): the pages of a written or a writable book, and its title, author and generation.
    // Not part of what makes two stacks alike here (the components text carries it, as the game's does).
    BookContent book;
    // The map a filled map shows (MapItemSavedData's id in its dimension, ItemStack's map_id component): -1 for an item that carries
    // no map. What the map holds is the world's (world/maps.hpp), so two copies of one map are two stacks with one picture.
    // Not part of what makes two stacks alike, like the potion of a bottle.
    int mapId = -1;
    // The game's repair_cost component: what this item has already been through at an anvil (0 for a new one, then 1, 3, 7, ...). The
    // next operation on it costs that many levels more (see world/anvil.hpp). Not part of what makes two stacks alike here: Falcon
    // compares the components it keeps, not this one.
    int workPenalty = 0;
    // What a shulker box (slot by slot, empty ones included) or a bundle (the newest first) holds: the game's container and
    // bundle_contents components. Part of what makes two stacks alike.
    std::vector<ItemStack> contents;
    // The bundle's cursor (BundleContents.selectedItem): the index in contents the hovered bundle has selected, or -1. Not saved and not part
    // of what makes two stacks alike (the game does not write it to the component's codec either).
    int bundleSelected = -1;
    // The debug stick's memory (the game's debug_stick_state component): the property the stick has selected for each block, by the block's
    // name ("stone" -> "facing"). Part of what makes two stacks alike, as that component is.
    std::vector<std::pair<std::string, std::string>> debugSelection;

    ItemStack() = default;
    explicit ItemStack(Item i, int n = 1) : item(i), count(n) {}

    [[nodiscard]] bool isEmpty() const { return item == Item::Air || count <= 0; }
    [[nodiscard]] const ItemType& type() const { return itemRegistry().item(item); }
    // The item definition it is drawn with: its own item_model component (a server pack's custom item), else its type's.
    std::string itemModel;
    [[nodiscard]] const std::string& modelName() const { return itemModel.empty() ? type().itemModel : itemModel; }
    CustomModelValues customModelData;  // the custom_model_data component: what an item model's select or range can read
    // The consumable component's consume_seconds (empty: the item's own). How long eating or drinking it takes.
    std::optional<float> consumeSecondsComponent;
    [[nodiscard]] float consumeSeconds() const { return consumeSecondsComponent.value_or(type().consumeSeconds); }
    // The tooltip_display component's hide_tooltip: the stack shows no tooltip at all, except to a creative player (ItemStack.getTooltipLines).
    bool hideTooltip = false;
    // The tooltip_display component's hidden_components: the components (without "minecraft:") whose tooltip lines are left out, such as
    // "enchantments" or "attribute_modifiers". Empty for none.
    std::vector<std::string> hiddenTooltip;
    [[nodiscard]] bool tooltipShows(const std::string& component) const {
        return std::find(hiddenTooltip.begin(), hiddenTooltip.end(), component) == hiddenTooltip.end();
    }
    // The weapon component (empty: the item's own). A weapon wears by its damage per attack on a hit, whichever way it has the component.
    std::optional<WeaponComponent> weaponComponent;
    [[nodiscard]] bool hasWeapon() const { return !isEmpty() && (weaponComponent.has_value() || type().weapon); }
    [[nodiscard]] int weaponDamagePerAttack() const { return weaponComponent ? weaponComponent->itemDamagePerAttack : type().weaponDamagePerAttack; }
    // The tool component (empty: the item's own tool rules). A stack with one digs by its rules and wears by its damage per block.
    std::optional<ToolComponent> toolComponent;
    [[nodiscard]] bool isTool() const { return toolComponent.has_value() || (!isEmpty() && type().isTool); }
    [[nodiscard]] const std::vector<ToolRule>& toolRules() const { return toolComponent ? toolComponent->rules : type().toolRules; }
    [[nodiscard]] float toolDefaultMiningSpeed() const { return toolComponent ? toolComponent->defaultMiningSpeed : 1.0f; }
    // The attribute_modifiers component's attack damage and speed in the hand (empty: the item's own). The player's base is 1 attack damage
    // and 4 attack speed; the modifiers add to it.
    std::optional<AttackModifiers> attackComponent;
    [[nodiscard]] float attackDamage() const { return 1.0f + (attackComponent ? attackComponent->damage : type().attackDamageBonus); }
    [[nodiscard]] float attackSpeed() const { return 4.0f + (attackComponent ? attackComponent->speed : type().attackSpeedBonus); }
    [[nodiscard]] int toolDamagePerBlock() const { return toolComponent ? toolComponent->damagePerBlock : type().toolDamagePerBlock; }
    // The food component: what eating the stack gives (nutrition, saturation, and whether it can be eaten when full). Empty: the item's own.
    std::optional<FoodInfo> foodComponent;
    [[nodiscard]] std::optional<FoodInfo> foodInfo() const { return foodComponent ? foodComponent : type().food; }
    // The use_cooldown component: how long after use the stack is cooling down, and the cooldown group it shares with others (empty: its own item).
    std::optional<float> useCooldownSeconds;
    std::string cooldownGroup;
    [[nodiscard]] std::string cooldownKey() const { return cooldownGroup.empty() ? type().name : cooldownGroup; }
    // The use_remainder component: the item left in the hand when this one is used up (empty: the item's own, see ItemType::useRemainder).
    std::optional<Item> useRemainderComponent;
    // The glider component (a unit): worn on the chest, the stack glides like an elytra. An elytra is a glider by its item too.
    bool glider = false;
    [[nodiscard]] bool isGlider() const { return glider || (!isEmpty() && type().name == "elytra"); }
    // The enchantable component (0 when the stack has none): what the enchanting table has to offer it. See enchantability().
    int enchantabilityComponent = 0;
    [[nodiscard]] int enchantability() const { return enchantabilityComponent > 0 ? enchantabilityComponent : type().enchantability; }
    // The rarity component (empty when the stack has none: the item's own rarity, see item_names.hpp stackRarity).
    std::optional<Rarity> rarityComponent;
    // The max_stack_size component (0 when the stack has none: the item's own limit).
    int maxStackComponent = 0;
    [[nodiscard]] int maxStackSize() const { return maxStackComponent > 0 ? maxStackComponent : type().maxStack; }
    // The max_damage component (0 when the stack has none: the item's own durability).
    int maxDamageComponent = 0;
    [[nodiscard]] int maxDamage() const { return maxDamageComponent > 0 ? maxDamageComponent : type().maxDamage; }
    // (an unbreakable component: the thing takes no wear)
    [[nodiscard]] bool isDamageable() const { return !isEmpty() && maxDamage() > 0 && (components.empty() || components.find("unbreakable") == std::string::npos); }
    [[nodiscard]] bool isDamaged() const { return isDamageable() && damage > 0; }
    // More than one fits in a slot, and a worn item never stacks.
    [[nodiscard]] bool isStackable() const { return maxStackSize() > 1 && (!isDamageable() || !isDamaged()); }
    [[nodiscard]] bool is(Item other) const { return item == other; }

    void grow(int n) { count += n; }
    void shrink(int n) { count -= n; }
    void setCount(int n) { count = n; }
    [[nodiscard]] ItemStack copy() const { return *this; }
    [[nodiscard]] ItemStack copyWithCount(int n) const {
        if (isEmpty()) return ItemStack();
        ItemStack c = *this;
        c.count = n;
        return c;
    }
    // Takes up to n items off this stack and returns them.
    ItemStack split(int n) {
        const int taken = std::min(n, count);
        ItemStack out = copyWithCount(taken);
        shrink(taken);
        return out;
    }

    // The bar under a worn item: its width in pixels (0..13) and its colour (0xRRGGBB, green to red).
    [[nodiscard]] int barWidth() const;
    [[nodiscard]] std::uint32_t barColor() const;
    // The name the item shows ("Diamond Pickaxe") needs the language: see itemDisplayName() in item_names.hpp.
};

// The same kind of item whatever the count and components.
[[nodiscard]] inline bool isSameItem(const ItemStack& a, const ItemStack& b) { return a.item == b.item; }
// The same kind of item with the same wear, name and components; two empty
// stacks are alike.
[[nodiscard]] inline bool isSameItemSameComponents(const ItemStack& a, const ItemStack& b) {
    if (a.item != b.item) return false;
    if (a.isEmpty() && b.isEmpty()) return true;
    if (a.damage != b.damage || a.customName != b.customName || a.itemName != b.itemName || a.lore != b.lore || a.components != b.components) return false;
    if (a.potion.type != b.potion.type) return false;  // (potion_contents is a component: two kinds of tipped arrow do not stack)
    if (a.contents.size() != b.contents.size()) return false;
    for (std::size_t i = 0; i < a.contents.size(); ++i) {
        if (a.contents[i].count != b.contents[i].count || !isSameItemSameComponents(a.contents[i], b.contents[i])) return false;
    }
    if (a.maxStackComponent != b.maxStackComponent || a.maxDamageComponent != b.maxDamageComponent || a.rarityComponent != b.rarityComponent ||
        a.enchantabilityComponent != b.enchantabilityComponent || a.glider != b.glider)
        return false;
    if (a.useRemainderComponent != b.useRemainderComponent || a.useCooldownSeconds != b.useCooldownSeconds || a.cooldownGroup != b.cooldownGroup) return false;
    if (a.consumeSecondsComponent != b.consumeSecondsComponent || a.customModelData != b.customModelData || a.weaponComponent != b.weaponComponent || a.hideTooltip != b.hideTooltip) return false;
    if (a.toolComponent != b.toolComponent || a.attackComponent != b.attackComponent || a.hiddenTooltip != b.hiddenTooltip) return false;
    if (a.debugSelection != b.debugSelection) return false;  // (debug_stick_state: a stick that selected other properties is another stack)
    if (a.foodComponent.has_value() != b.foodComponent.has_value()) return false;
    if (a.foodComponent && (a.foodComponent->nutrition != b.foodComponent->nutrition || a.foodComponent->saturation != b.foodComponent->saturation ||
                            a.foodComponent->canAlwaysEat != b.foodComponent->canAlwaysEat))
        return false;
    if (a.lodestone.present != b.lodestone.present) return false;
    return !a.lodestone.present || (a.lodestone.dimension == b.lodestone.dimension && a.lodestone.x == b.lodestone.x &&
                                    a.lodestone.y == b.lodestone.y && a.lodestone.z == b.lodestone.z);
}

}  // namespace falcon
