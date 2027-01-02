#include "falcon/game/item_names.hpp"

#include "falcon/game/item_tooltip.hpp"
#include "falcon/world/potions.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace falcon {
namespace {

// Replaces the first "%s" of a translation with `value` (the game's %s / %1$s placeholders, which is all these strings use).
std::string fill(std::string pattern, const std::string& value) {
    const std::size_t at = pattern.find("%s");
    if (at != std::string::npos) pattern.replace(at, 2, value);
    return pattern;
}
std::string fill2(std::string pattern, const std::string& a, const std::string& b) {
    return fill(fill(std::move(pattern), a), b);
}

const char* slotKey(EquipSlot slot) {
    switch (slot) {
        case EquipSlot::Head: return "item.modifiers.head";
        case EquipSlot::Chest: return "item.modifiers.chest";
        case EquipSlot::Legs: return "item.modifiers.legs";
        case EquipSlot::Feet: return "item.modifiers.feet";
        case EquipSlot::Body: return "item.modifiers.body";
        default: return "item.modifiers.any";
    }
}

}  // namespace

std::string formatTooltipNumber(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", std::round(value * 100.0) / 100.0);
    std::string s = buffer;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s.empty() ? "0" : s;
}

std::string itemDisplayName(const ItemStack& stack, const Language& language) {
    if (!stack.customName.empty()) return plainText(stack.customName);
    if (!stack.itemName.empty()) return plainText(stack.itemName);  // (ItemStack.getHoverName: the item_name component replaces the item's own name)
    // A bottle is named for what is in it: "Potion of Strength", "Splash Potion of Swiftness" (the game's
    // item.minecraft.<bottle>.effect.<potion> keys, long and strong variants under the plain name).
    if (isPotionBottle(stack.item)) {
        const PotionContents potion = potionOfStack(stack);
        if (!potion.isEmpty()) return language.get(potionNameKey(stack.type().name, potion.type));
    }
    // TippedArrowItem.getName: "Arrow of Slowness", from the potion on the arrow.
    if (stack.type().name == "tipped_arrow") {
        const std::string potion = stack.potion.isEmpty() ? potionFromComponents(stack.components) : stack.potion.type;
        if (!potion.empty()) return language.get(potionNameKey(stack.type().name, potion));
    }
    if (!stack.variantName.empty()) return stack.variantName;
    // CompassItem.getName: a compass bound to a lodestone is named for the lodestone, not the compass.
    if (stack.lodestone.present) return language.get("item.minecraft.lodestone_compass");
    // ItemStack.getHoverName: a written book is called by its title.
    if (stack.book.written() && stack.type().name == "written_book") return stack.book.title;
    const ItemType& type = stack.type();
    return language.get(type.translationKey.empty() ? "item.minecraft." + type.name : type.translationKey);
}

Rarity stackRarity(const ItemStack& stack) {
    const Rarity base = stack.rarityComponent.value_or(stack.type().rarity);  // (the rarity component replaces the item's own)
    if (stack.enchantments.empty() || stack.type().name == "enchanted_book") return base;
    switch (base) {
        case Rarity::Common:
        case Rarity::Uncommon: return Rarity::Rare;
        case Rarity::Rare: return Rarity::Epic;
        default: return base;
    }
}

StyledText itemNameStyled(const ItemStack& stack, const Language& language, std::uint32_t defaultRgb) {
    if (!stack.customName.empty()) return stack.customName;
    if (!stack.itemName.empty()) return stack.itemName;
    return StyledText{TextSpan{itemDisplayName(stack, language), defaultRgb & 0xFFFFFFu, true, false, false, false, false}};
}

std::vector<TooltipLine> itemTooltipLines(const ItemStack& stack, const Language& language, bool advanced, const std::vector<TooltipLine>& extra,
                                          const EnchantmentRegistry* enchantments, bool withPicture, bool creative) {
    std::vector<TooltipLine> lines;
    if (stack.isEmpty()) return lines;
    if (stack.hideTooltip && !creative) return lines;  // ItemStack.getTooltipLines: hide_tooltip leaves the list empty unless the flag is creative
    const ItemType& type = stack.type();
    TooltipLine name{itemDisplayName(stack, language), 0xFF000000u | rarityColor(stackRarity(stack))};
    if (!stack.customName.empty()) name.styled = stack.customName;  // a custom name keeps the colour it was sent with
    else if (!stack.itemName.empty()) name.styled = stack.itemName;
    lines.push_back(std::move(name));
    for (const TooltipLine& e : extra) lines.push_back(e);
    appendComponentTooltip(lines, stack, language, advanced, withPicture);
    // (ItemStack.addToTooltip: a component the tooltip_display hides has no lines; a book's enchantments are its stored ones)
    if (!stack.enchantments.empty() && stack.tooltipShows(type.name == "enchanted_book" ? "stored_enchantments" : "enchantments")) {  // ItemEnchantments.addToTooltip: in the game's own order, the curses in red
        std::vector<AppliedEnchantment> sorted = stack.enchantments;
        const auto orderOf = [enchantments](const AppliedEnchantment& e) { return enchantments != nullptr ? enchantments->find(e.id) : nullptr; };
        std::sort(sorted.begin(), sorted.end(), [&](const AppliedEnchantment& a, const AppliedEnchantment& b) {
            const EnchantmentDef* first = orderOf(a);
            const EnchantmentDef* second = orderOf(b);
            const int orderA = first != nullptr ? first->tooltipOrder : 1000;
            const int orderB = second != nullptr ? second->tooltipOrder : 1000;
            if (orderA != orderB) return orderA < orderB;
            return a.id < b.id;
        });
        for (const AppliedEnchantment& e : sorted) {
            const EnchantmentDef* def = orderOf(e);
            const bool curse = def != nullptr && def->curse;
            lines.push_back({enchantmentDisplayName(e.id, e.level, language, def != nullptr ? def->maxLevel : 0), curse ? 0xFFFF5555u : kTooltipGray});
        }
    }
    if (stack.tooltipShows("dyed_color")) appendDyedTooltip(lines, stack, language, advanced);
    // LORE in ItemStack.addDetailsToTooltip comes after the dyed colour and before the attribute lines. A line's own colour wins;
    // the rest is ItemLore's LORE_STYLE (dark purple).
    if (stack.tooltipShows("lore")) {
        for (const StyledText& line : stack.lore) lines.push_back({plainText(line), kTooltipDarkPurple, line});
    }

    // (a stack's attribute_modifiers component replaces the item's own: its attack lines are its own, and none when it gives no attack)
    const bool attackShown = stack.tooltipShows("attribute_modifiers") &&
                             (stack.attackComponent ? (stack.attackComponent->damage != 0.0f || stack.attackComponent->speed != 0.0f) : type.hasAttackModifiers);
    if (attackShown) {
        lines.push_back({"", kTooltipGray});
        lines.push_back({language.get("item.modifiers.mainhand"), kTooltipGray});
        lines.push_back({" " + fill2(language.get("attribute.modifier.equals.0"), formatTooltipNumber(stack.attackDamage()), language.get("attribute.name.attack_damage")),
                         kTooltipDarkGreen});
        lines.push_back({" " + fill2(language.get("attribute.modifier.equals.0"), formatTooltipNumber(stack.attackSpeed()), language.get("attribute.name.attack_speed")),
                         kTooltipDarkGreen});
    }
    if (type.armor > 0.0f && type.armorSlot != EquipSlot::None && stack.tooltipShows("attribute_modifiers")) {
        lines.push_back({"", kTooltipGray});
        lines.push_back({language.get(slotKey(type.armorSlot)), kTooltipGray});
        lines.push_back({fill2(language.get("attribute.modifier.plus.0"), formatTooltipNumber(type.armor), language.get("attribute.name.armor")), kTooltipBlue});
        if (type.armorToughness > 0.0f) {
            lines.push_back({fill2(language.get("attribute.modifier.plus.0"), formatTooltipNumber(type.armorToughness), language.get("attribute.name.armor_toughness")),
                             kTooltipBlue});
        }
        if (type.knockbackResistance > 0.0f) {  // (ItemAttributeModifiers shows this one ten times over)
            lines.push_back({fill2(language.get("attribute.modifier.plus.0"), formatTooltipNumber(type.knockbackResistance * 10.0f), language.get("attribute.name.knockback_resistance")),
                             kTooltipBlue});
        }
    }
    if (stack.tooltipShows("unbreakable")) appendUnbreakableTooltip(lines, stack, language);
    if (advanced) {
        if (stack.maxDamage() > 0 && stack.isDamaged() && stack.tooltipShows("damage")) {
            lines.push_back({fill2(language.get("item.durability"), std::to_string(stack.maxDamage() - stack.damage), std::to_string(stack.maxDamage())), 0xFFFFFFFFu});
        }
        lines.push_back({"minecraft:" + type.name, kTooltipDarkGray});
    }
    return lines;
}

}  // namespace falcon
