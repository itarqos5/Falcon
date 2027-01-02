// The item argument of /give and /item: "diamond_sword[damage=5,enchantments={sharpness:3}]" (ItemParser).

#include "command_runner.hpp"

#include "falcon/game/snbt.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/potions.hpp"

namespace falcon {

std::optional<ItemStack> CommandRunner::itemArgument(const std::string& text) {
    const std::size_t bracket = text.find('[');
    const std::string id = text.substr(0, text.find_first_of("[{"));
    const auto item = itemRegistry().find(id);
    if (!item || *item == Item::Air) {
        fail(tr("argument.item.id.invalid", {id}));
        return std::nullopt;
    }
    ItemStack stack(*item, 1);
    if (bracket == std::string::npos) return stack;
    if (text.back() != ']') {
        fail(tr("arguments.item.component.expected"));
        return std::nullopt;
    }
    // The components are "name=value" pairs with SNBT values: cut at the commas outside every bracket and quote.
    const std::string inner = text.substr(bracket + 1, text.size() - bracket - 2);
    std::vector<std::string> parts;
    std::size_t start = 0;
    int depth = 0;
    char quote = 0;
    for (std::size_t i = 0; i <= inner.size(); ++i) {
        if (i < inner.size()) {
            const char c = inner[i];
            if (quote != 0) {
                if (c == '\\') ++i;
                else if (c == quote) quote = 0;
                continue;
            }
            if (c == '"' || c == '\'') quote = c;
            if (c == '[' || c == '{') ++depth;
            if (c == ']' || c == '}') --depth;
            if (c != ',' || depth != 0) continue;
        }
        if (i > start) parts.push_back(inner.substr(start, i - start));
        start = i + 1;
    }
    for (const std::string& part : parts) {
        const std::size_t eq = part.find('=');
        std::string name = part.substr(0, eq);
        while (!name.empty() && name.front() == ' ') name.erase(0, 1);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        if (!name.empty() && name.front() == '!') continue;  // (a component taken away: there is nothing to take)
        name = stripNamespace(name);
        const std::string written = eq == std::string::npos ? std::string() : part.substr(eq + 1);
        const std::optional<NbtTag> value = parseSnbt(written);
        if (!value) {
            fail(tr("arguments.item.component.malformed", {name, written}));
            return std::nullopt;
        }
        if (name == "damage" && value->isInteger()) {
            stack.damage = std::clamp(static_cast<int>(value->integer), 0, std::max(0, stack.maxDamage()));
        } else if (name == "food" && value->type == NbtTag::Type::Compound) {  // FoodProperties: nutrition, saturation, can_always_eat
            FoodInfo info;
            info.nutrition = static_cast<int>(value->getInt("nutrition", 0));
            info.saturation = static_cast<float>(value->getDouble("saturation", 0.0));
            info.canAlwaysEat = value->getBool("can_always_eat", false);
            stack.foodComponent = info;
        } else if (name == "custom_model_data" && value->type == NbtTag::Type::Compound) {  // the four lists, as the game's codec names them
            CustomModelValues& values = stack.customModelData;
            if (const NbtTag* list = value->get("floats")) {
                for (const NbtTag& v : list->items) values.floats.push_back(static_cast<float>(v.isInteger() ? static_cast<double>(v.integer) : v.real));
            }
            if (const NbtTag* list = value->get("flags")) {
                for (const NbtTag& v : list->items) values.flags.push_back(v.integer != 0);
            }
            if (const NbtTag* list = value->get("strings")) {
                for (const NbtTag& v : list->items) values.strings.push_back(v.text);
            }
            if (const NbtTag* list = value->get("colors")) {
                for (const NbtTag& v : list->items) values.colors.push_back(static_cast<int>(v.integer));
            }
        } else if (name == "weapon" && value->type == NbtTag::Type::Compound) {  // Weapon: item_damage_per_attack (1 by default), disable_blocking_for_seconds (0)
            WeaponComponent weapon;
            weapon.itemDamagePerAttack = static_cast<int>(value->getInt("item_damage_per_attack", 1));
            weapon.disableBlockingForSeconds = static_cast<float>(value->getDouble("disable_blocking_for_seconds", 0.0));
            stack.weaponComponent = weapon;
        } else if (name == "tool" && value->type == NbtTag::Type::Compound) {  // Tool: its rules, default_mining_speed (1) and damage_per_block (1)
            ToolComponent tool;
            tool.defaultMiningSpeed = static_cast<float>(value->getDouble("default_mining_speed", 1.0));
            tool.damagePerBlock = std::max(0, static_cast<int>(value->getInt("damage_per_block", 1)));
            if (const NbtTag* rules = value->get("rules")) {
                for (const NbtTag& written_rule : rules->items) {  // Tool.Rule: blocks (one tag or id here), speed, correct_for_drops
                    ToolRule rule;
                    rule.blocks = written_rule.getString("blocks");
                    if (written_rule.contains("speed")) {
                        rule.hasSpeed = true;
                        rule.speed = static_cast<float>(written_rule.getDouble("speed", 1.0));
                    }
                    if (written_rule.contains("correct_for_drops")) rule.correctForDrops = written_rule.getBool("correct_for_drops", false) ? 1 : 0;
                    tool.rules.push_back(rule);
                }
            }
            stack.toolComponent = tool;
        } else if (name == "attribute_modifiers" && value->type == NbtTag::Type::List) {  // ItemAttributeModifiers: a list of entries, each with its type, amount, operation and slot
            AttackModifiers attack;  // (the entries replace the item's own; only the hand's attack damage and attack speed are kept)
            for (const NbtTag& entry : value->items) {
                const std::string attribute = stripNamespace(entry.getString("type"));
                const std::string slot = entry.contains("slot") ? stripNamespace(entry.getString("slot")) : std::string("any");
                const bool inHand = slot == "any" || slot == "mainhand" || slot == "hand";
                if (!inHand || entry.getString("operation") != "add_value") continue;  // (the multiplying operations are not worked out here)
                if (attribute == "attack_damage") attack.damage += static_cast<float>(entry.getDouble("amount", 0.0));
                else if (attribute == "attack_speed") attack.speed += static_cast<float>(entry.getDouble("amount", 0.0));
            }
            stack.attackComponent = attack;
        } else if (name == "consumable" && value->type == NbtTag::Type::Compound) {  // Consumable: consume_seconds is what this falls back to
            if (value->contains("consume_seconds")) stack.consumeSecondsComponent = static_cast<float>(value->getDouble("consume_seconds", 0.0));
        } else if (name == "use_cooldown" && value->type == NbtTag::Type::Compound) {  // UseCooldown: seconds, and cooldown_group when there is one
            stack.useCooldownSeconds = static_cast<float>(value->getDouble("seconds", 0.0));
            stack.cooldownGroup = value->getString("cooldown_group");
        } else if (name == "use_remainder" && value->type == NbtTag::Type::Compound) {  // an ItemStackTemplate: its item's id
            if (const auto left = itemRegistry().find(stripNamespace(value->getString("id")))) stack.useRemainderComponent = *left;
        } else if (name == "tooltip_display" && value->type == NbtTag::Type::Compound) {  // TooltipDisplay: hide_tooltip, and the components whose lines are left out
            stack.hideTooltip = value->getBool("hide_tooltip", false);
            stack.hiddenTooltip.clear();
            if (const NbtTag* hidden = value->get("hidden_components")) {
                for (const NbtTag& component : hidden->items) stack.hiddenTooltip.push_back(stripNamespace(component.text));
            }
        } else if (name == "glider") {  // a unit: written as {} and present or not
            stack.glider = true;
        } else if (name == "enchantable" && value->isInteger()) {  // the game's codec: at least 1
            stack.enchantabilityComponent = std::max(1, static_cast<int>(value->integer));
        } else if (name == "rarity" && value->type == NbtTag::Type::String) {  // the game's Rarity codec: its lower-case name
            static const std::pair<const char*, Rarity> kRarities[] = {
                {"common", Rarity::Common}, {"uncommon", Rarity::Uncommon}, {"rare", Rarity::Rare}, {"epic", Rarity::Epic}};
            for (const auto& [word, rarity] : kRarities) {
                if (value->text == word) stack.rarityComponent = rarity;
            }
        } else if (name == "max_damage" && value->isInteger()) {  // the game's codec: at least 1
            stack.maxDamageComponent = std::max(1, static_cast<int>(value->integer));
        } else if (name == "max_stack_size" && value->isInteger()) {  // the game's codec: 1 to 99
            stack.maxStackComponent = std::clamp(static_cast<int>(value->integer), 1, 99);
        } else if (name == "repair_cost" && value->isInteger()) {
            stack.workPenalty = std::max(0, static_cast<int>(value->integer));
        } else if (name == "item_name") {
            stack.itemName = component(written);
        } else if (name == "custom_name") {
            stack.customName = component(written);
        } else if (name == "enchantments" || name == "stored_enchantments") {
            // {sharpness: 3}, or the older {levels: {...}}.
            const NbtTag* levels = value->get("levels");
            for (const auto& [enchantment, level] : (levels != nullptr ? *levels : *value).fields) {
                if (level.isInteger()) applyEnchantment(stack, "minecraft:" + stripNamespace(enchantment), static_cast<int>(level.integer));
            }
        } else if (name == "lore" && value->type == NbtTag::Type::List) {
            // ItemLore: a list of chat components, each written as a string (JSON or plain text).
            stack.lore.clear();
            for (const NbtTag& line : value->items) {
                if (line.type == NbtTag::Type::String) stack.lore.push_back(component(line.text));
            }
        } else if (name == "potion_contents") {
            const std::string potion = value->type == NbtTag::Type::String ? value->text : value->getString("potion");
            stack.potion = makePotionContents(stripNamespace(potion));
            if (!stack.potion.isEmpty()) stack.tintColor = stack.potion.color;
        } else if (name == "dyed_color") {
            const NbtTag* rgb = value->get("rgb");
            const NbtTag& colour = rgb != nullptr ? *rgb : *value;
            if (colour.isInteger()) stack.tintColor = static_cast<int>(colour.integer & 0xFFFFFF);
        } else {
            // Kept as written: it does nothing here, but two stacks that differ in it stay apart.
            stack.components += (stack.components.empty() ? "" : ",") + name + "=" + written;
        }
    }
    return stack;
}

}  // namespace falcon
