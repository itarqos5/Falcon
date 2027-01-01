#include "falcon/game/mod_content_apply.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>

namespace falcon {
namespace {

// "examplemod:ruby" -> {"examplemod", "ruby"}
std::pair<std::string, std::string> split(const std::string& id) {
    const std::size_t colon = id.find(':');
    return colon == std::string::npos ? std::pair<std::string, std::string>{"minecraft", id} : std::pair<std::string, std::string>{id.substr(0, colon), id.substr(colon + 1)};
}

Rarity rarityOf(const std::string& name) {
    if (name == "uncommon") return Rarity::Uncommon;
    if (name == "rare") return Rarity::Rare;
    if (name == "epic") return Rarity::Epic;
    return Rarity::Common;
}

// EquipmentSlot.HEAD -> EquipSlot::Head (the game's enum constants, as a mod names them).
EquipSlot equipSlotOf(const std::string& name) {
    if (name == "head") return EquipSlot::Head;
    if (name == "chest") return EquipSlot::Chest;
    if (name == "legs") return EquipSlot::Legs;
    if (name == "feet") return EquipSlot::Feet;
    if (name == "body") return EquipSlot::Body;
    if (name == "offhand" || name == "off_hand") return EquipSlot::OffHand;
    if (name == "mainhand" || name == "main_hand") return EquipSlot::MainHand;
    if (name == "saddle") return EquipSlot::Saddle;
    return EquipSlot::None;
}

// The same enum, as the mod ABI numbers it (api.hpp's ItemDefRecord): 0 none, 1 head, 2 chest, 3 legs, 4 feet, 5 body, 6 off hand, 7 main hand, 8 saddle.
EquipSlot equipSlotNumber(int which) {
    switch (which) {
        case 1: return EquipSlot::Head;
        case 2: return EquipSlot::Chest;
        case 3: return EquipSlot::Legs;
        case 4: return EquipSlot::Feet;
        case 5: return EquipSlot::Body;
        case 6: return EquipSlot::OffHand;
        case 7: return EquipSlot::MainHand;
        case 8: return EquipSlot::Saddle;
        default: return EquipSlot::None;
    }
}

// The tags a mod's block belongs to, as a block of the game would say it in its own files: what mines it fast, and the tier it needs to drop anything. It is
// the one place a mod's tool class and tier become the game's own tag names (mineable/pickaxe, needs_iron_tool), so that a diamond pickaxe is fast on a mod's
// block and a wooden one gets nothing from it.
std::vector<std::string> modBlockTags(const wasm::ModBlockDef& block) {
    static const char* const kMineable[7] = {"", "mineable/pickaxe", "mineable/axe", "mineable/shovel", "mineable/hoe", "mineable/shears", "mineable/sword"};
    static const char* const kNeeds[8] = {"", "needs_wooden_tool", "needs_golden_tool", "needs_stone_tool", "needs_copper_tool", "needs_iron_tool", "needs_diamond_tool", "needs_netherite_tool"};
    std::vector<std::string> tags;
    if (block.toolClass > 0 && block.toolClass < 7 && kMineable[block.toolClass][0] != '\0') tags.emplace_back(std::string("minecraft:") + kMineable[block.toolClass]);
    if (block.toolTier > 0 && block.toolTier < 8) tags.emplace_back(std::string("minecraft:") + kNeeds[block.toolTier]);
    return tags;
}

}  // namespace

std::vector<ExtraBlock> modExtraBlocks(const jvm::ModHost* host) {
    std::vector<ExtraBlock> out;
    if (host == nullptr) return out;
    for (const auto& mod : host->mods()) {
        for (const jvm::ModBlockDef& b : mod->content().blocks) {
            out.push_back(ExtraBlock{b.id, b.instabreak ? 0.0f : b.hardness, b.resistance, b.light, b.requiresTool, b.noOcclusion, b.sound, {}, {}, {}});
        }
    }
    return out;
}

std::vector<ExtraItem> modExtraItems(const jvm::ModHost* host) {
    std::vector<ExtraItem> out;
    if (host == nullptr) return out;
    for (const auto& mod : host->mods()) {
        for (const jvm::ModItemDef& i : mod->content().items) {
            const auto [ns, path] = split(i.id);
            ExtraItem e;
            e.name = i.id;
            e.translationKey = (i.block.empty() ? "item." : "block.") + ns + "." + path;
            e.itemModel = i.id;
            e.maxStack = i.stacksTo;
            e.maxDamage = i.durability;
            e.rarity = rarityOf(i.rarity);
            if (i.food) e.food = FoodInfo{i.nutrition, i.saturation * static_cast<float>(i.nutrition) * 2.0f, i.canAlwaysEat};  // (the game's builder takes a modifier: saturation = nutrition * modifier * 2)
            e.fireResistant = i.fireResistant;
            e.block = i.block;
            e.useRemainder = i.useRemainder;
            e.enchantability = i.enchantable;
            e.equipSlot = equipSlotOf(i.equipSlot);
            out.push_back(std::move(e));
        }
    }
    return out;
}

std::vector<CreativeTabs::ExtraEntry> modCreativeEntries(const jvm::ModHost* host, const Language& language) {
    std::vector<CreativeTabs::ExtraEntry> out;
    if (host == nullptr) return out;
    for (const ExtraItem& e : modExtraItems(host)) {
        for (const auto& mod : host->mods()) {
            for (const jvm::ModItemDef& i : mod->content().items) {
                if (i.id == e.name) out.push_back({i.tab, i.id, language.get(e.translationKey)});
            }
        }
    }
    return out;
}

std::vector<ModKeyMapping> modKeyMappings(const jvm::ModHost* host) {
    std::vector<ModKeyMapping> out;
    if (host == nullptr) return out;
    for (const auto& mod : host->mods()) {
        for (const jvm::ModKeyDef& k : mod->content().keys) {
            ModKeyMapping m;
            m.name = k.name;
            m.category = k.category;
            m.defaultKey = k.key <= 0 && !k.mouse ? KeyId::unbound() : k.mouse ? KeyId::mouse(k.key) : KeyId::keyboard(k.key);  // (0 is no key: a mod that wants the player to choose)
            out.push_back(std::move(m));
        }
    }
    return out;
}

// ---- Falcon's own mods (mods/wasm/) -------------------------------------------------------------------------------------------------
// The same three shapes, filled from what the loaded .wasm mods registered. They are already namespaced ("examplemod:ruby"), so nothing here has to add a namespace:
// what the mod's manifest said its id was is the namespace of everything it made.

std::vector<ExtraBlock> modExtraBlocks(const wasm::ModHost* host) {
    std::vector<ExtraBlock> out;
    if (host == nullptr) return out;
    for (const wasm::ModBlockDef& block : host->blocks()) {
        out.push_back(ExtraBlock{block.id, block.hardness, block.resistance, block.light, block.requiresTool, block.noOcclusion, block.sound, modBlockTags(block), block.properties, {}});
        for (const auto& box : block.boxes) {
            out.back().boxes.push_back({box[0] / 16.0, box[1] / 16.0, box[2] / 16.0, box[3] / 16.0, box[4] / 16.0, box[5] / 16.0});
        }
    }
    return out;
}

// What the mod blocks do with themselves: the whole of ModBlockBehaviour, which is what the game's own block classes answer for a block of the game's.
std::vector<ModBlockBehaviour> modBlockBehaviours(const wasm::ModHost* host) {
    std::vector<ModBlockBehaviour> out;
    if (host == nullptr) return out;
    for (const wasm::ModBlockDef& block : host->blocks()) {
        ModBlockBehaviour behaviour;
        behaviour.name = block.id;
        behaviour.tool = static_cast<ModToolClass>(std::clamp(block.toolClass, 0, 6));
        behaviour.tier = static_cast<ModToolTier>(std::clamp(block.toolTier, 0, 7));
        behaviour.dropKind = static_cast<ModDropKind>(std::clamp(block.dropKind, 0, 2));
        for (const wasm::ModBlockDrop& drop : block.drops) {
            behaviour.drops.push_back(ModBlockDrop{drop.item, drop.min, drop.max, drop.chance});
        }
        behaviour.flammable = block.flammable;
        behaviour.igniteOdds = block.igniteOdds;
        behaviour.burnOdds = block.burnOdds;
        behaviour.collision = block.collision;
        behaviour.replaceable = block.replaceable;
        behaviour.supportsAttachments = block.supportsAttachments;
        behaviour.conductsRedstone = block.conductsRedstone;
        behaviour.randomTick = static_cast<ModGrowKind>(std::clamp(block.randomTick, 0, 4));
        behaviour.spreadTo = block.spreadTo;
        behaviour.treeSpecies = block.treeSpecies.empty() ? "oak" : block.treeSpecies;
        behaviour.ticksEveryTick = block.ticksEveryTick;
        behaviour.containerSlots = block.containerSlots;
        behaviour.containerTitle = block.containerTitle;
        out.push_back(std::move(behaviour));
    }
    return out;
}

std::vector<ExtraItem> modExtraItems(const wasm::ModHost* host) {
    std::vector<ExtraItem> out;
    if (host == nullptr) return out;
    for (const wasm::ModItemDef& item : host->items()) {
        const auto [ns, path] = split(item.id);
        ExtraItem entry;
        entry.name = item.id;
        entry.translationKey = (item.blockId.empty() ? "item." : "block.") + ns + "." + path;
        entry.itemModel = item.id;
        entry.maxStack = item.maxStack;
        entry.maxDamage = item.maxDamage;
        entry.rarity = item.rarity == 3 ? Rarity::Epic : item.rarity == 2 ? Rarity::Rare : item.rarity == 1 ? Rarity::Uncommon : Rarity::Common;
        entry.fireResistant = item.fireResistant;
        entry.block = item.blockId;  // (the block the item places: without it a mod's block item placed nothing)
        entry.glint = item.glint;
        // The tool component, the main hand's attributes and the armour.
        entry.isTool = item.isTool;
        entry.toolDamagePerBlock = item.toolDamagePerBlock;
        for (const wasm::ModToolRule& rule : item.toolRules) {
            ToolRule tool;
            tool.blocks = rule.blocks;
            tool.hasSpeed = rule.hasSpeed;
            tool.speed = rule.speed;
            tool.correctForDrops = rule.correctForDrops;
            entry.toolRules.push_back(std::move(tool));
        }
        entry.attackDamageBonus = item.attackDamageBonus;
        entry.attackSpeedBonus = item.attackSpeedBonus;
        entry.hasAttackModifiers = item.hasAttackModifiers;
        entry.armor = item.armor;
        entry.armorToughness = item.armorToughness;
        entry.armorSlot = equipSlotNumber(item.armorSlot);
        entry.equipSlot = equipSlotNumber(item.equipSlot);
        entry.enchantability = item.enchantability;
        entry.fuelBurnTicks = item.fuelBurnTicks;
        // The consumable component: what eating or drinking it does (a food's own numbers, and the effects that land with it).
        if (item.consumable || item.foodNutrition > 0) {
            entry.consumable = item.consumable;
            entry.consumeSeconds = item.consumeSeconds;
            entry.consumeAnimation = item.consumeAnimation;
            entry.consumeSound = item.consumeSound;
            entry.consumeParticles = item.consumeParticles;
            if (item.foodNutrition > 0 || item.canAlwaysEat) entry.food = FoodInfo{item.foodNutrition, item.foodSaturation, item.canAlwaysEat};
            for (const wasm::ModEffect& effect : item.consumeEffects) {
                entry.consumeEffects.push_back(MobEffectSpec{effect.id, effect.duration, effect.amplifier, effect.showIcon, effect.probability});
            }
        }
        entry.useRemainder = item.useRemainder;
        entry.repairItems = item.repairItems;
        entry.spawnEntity = item.spawnEntity;
        out.push_back(std::move(entry));
    }
    return out;
}

std::vector<CreativeTabs::ExtraEntry> modCreativeEntries(const wasm::ModHost* host, const Language& language) {
    std::vector<CreativeTabs::ExtraEntry> out;
    if (host == nullptr) return out;
    for (const wasm::ModItemDef& item : host->items()) {
        // Where a .wasm mod's items are listed: the tab it names (one of the game's, or "<its id>:<name>", a tab of its own), else the ingredients tab; and
        // the search tab under what the language or the mod calls it.
        const auto [ns, path] = split(item.id);
        const std::string key = (item.blockId.empty() ? "item." : "block.") + ns + "." + path;
        CreativeTabs::ExtraEntry entry{"minecraft:ingredients", item.id, language.get(key)};
        if (const auto [tabNs, tabPath] = split(item.creativeTab); tabNs == "minecraft" && !item.creativeTab.empty()) {
            entry.tab = item.creativeTab;
        } else if (tabNs == ns && !tabPath.empty()) {
            const std::string title = "itemGroup." + ns + "." + tabPath;
            entry.tab = item.creativeTab;
            entry.tabTitle = language.get(title) == title ? tabPath : language.get(title);
        }
        out.push_back(std::move(entry));
    }
    return out;
}

std::vector<ModKeyMapping> modKeyMappings(const wasm::ModHost* host) {
    std::vector<ModKeyMapping> out;
    if (host == nullptr) return out;
    for (const wasm::ModKeyDef& key : host->keys()) {
        ModKeyMapping mapping;
        mapping.name = key.name;
        mapping.category = key.category;
        mapping.defaultKey = key.defaultKey <= 0 && !key.mouse ? KeyId::unbound() : key.mouse ? KeyId::mouse(key.defaultKey) : KeyId::keyboard(key.defaultKey);
        out.push_back(std::move(mapping));
    }
    return out;
}

// ---- the recipes ----------------------------------------------------------------------------------------------------------------------------
// What a mod's recipe calls land on. A host keeps them per mod (a mod's own record) and drops them when it is unloaded, so the recipes of a mod that is gone
// are not in the table the next one is built from. The mod's strings and its ids are turned into the table's own kinds here, which is the one place that
// knows both (ExtraShapedRecipe and the rest, world/recipes.hpp).

ExtraRecipes modExtraRecipes(const wasm::ModHost* host) {
    ExtraRecipes out;
    if (host != nullptr) {
        const wasm::ModRecipes recipes = host->recipes();
        for (const wasm::ModShapedRecipeDef& recipe : recipes.shaped) {
            ExtraShapedRecipe shaped;
            shaped.id = recipe.name;
            shaped.pattern = recipe.pattern;
            for (const auto& [symbol, names] : recipe.key) shaped.key.emplace_back(symbol, names);
            shaped.result = recipe.result;
            shaped.count = recipe.count;
            shaped.group = recipe.group;
            out.shaped.push_back(std::move(shaped));
        }
        for (const wasm::ModShapelessRecipeDef& recipe : recipes.shapeless) {
            ExtraShapelessRecipe shapeless;
            shapeless.id = recipe.name;
            shapeless.ingredients = recipe.ingredients;
            shapeless.result = recipe.result;
            shapeless.count = recipe.count;
            shapeless.group = recipe.group;
            out.shapeless.push_back(std::move(shapeless));
        }
        for (const wasm::ModCookingRecipeDef& recipe : recipes.cooking) {
            ExtraCookingRecipe cooking;
            cooking.id = recipe.name;
            cooking.kind = static_cast<CookingKind>(std::clamp(recipe.kind, 0, 3));
            cooking.ingredient = recipe.ingredient;
            cooking.result = recipe.result;
            cooking.count = recipe.count;
            cooking.cookingTime = recipe.cookingTime;
            cooking.experience = recipe.experience;
            out.cooking.push_back(std::move(cooking));
        }
        for (const wasm::ModBrewingRecipeDef& recipe : recipes.brewing) {
            ExtraBrewingRecipe brewing;
            brewing.id = recipe.name;
            brewing.inputPotion = recipe.inputPotion;
            brewing.reagent = recipe.reagent;
            brewing.outputPotion = recipe.outputPotion;
            out.brewing.push_back(std::move(brewing));
        }
    }
    if (const ModRegistrations* demo = demoModRegistrations()) {  // (FALCON_MOD_DEMO: the same record shape, for a capture)
        const ExtraRecipes& extra = demo->recipes();
        out.shaped.insert(out.shaped.end(), extra.shaped.begin(), extra.shaped.end());
        out.shapeless.insert(out.shapeless.end(), extra.shapeless.begin(), extra.shapeless.end());
        out.cooking.insert(out.cooking.end(), extra.cooking.begin(), extra.cooking.end());
        out.brewing.insert(out.brewing.end(), extra.brewing.begin(), extra.brewing.end());
    }
    return out;
}

// ---- the capture aid ------------------------------------------------------------------------------------------------------------------------

const ModRegistrations* demoModRegistrations() {
    // Built once, on the first world of a run, and only when the variable says so: an ordinary run registers nothing of this.
    static const std::unique_ptr<const ModRegistrations> demo = []() -> std::unique_ptr<const ModRegistrations> {
        const char* on = std::getenv("FALCON_MOD_DEMO");
        if (on == nullptr || on[0] == '\0' || std::string(on) == "0") return nullptr;
        auto record = std::make_unique<ModRegistrations>("examplemod");

        ExtraBlock block;
        block.name = "examplemod:ruby_block";
        block.hardness = 3.0f;
        block.resistance = 6.0f;
        block.light = 15;  // (glowstone's)
        block.requiresTool = true;
        block.sound = "amethyst_block";
        block.tags = {"minecraft:mineable/pickaxe"};  // (so the game's own pickaxes are fast on it and it drops, as a mod's block would want)
        record->registerBlock(block);

        ExtraItem ruby;
        ruby.name = "examplemod:ruby";
        ruby.translationKey = "item.examplemod.ruby";
        ruby.itemModel = "diamond";  // (the game's own model: without a resource pack a mod's item would be the missing one, and a capture sees a real icon)
        ruby.rarity = Rarity::Uncommon;
        record->registerItem(ruby);

        ExtraItem pickaxe;
        pickaxe.name = "examplemod:ruby_pickaxe";
        pickaxe.translationKey = "item.examplemod.ruby_pickaxe";
        pickaxe.itemModel = "diamond_pickaxe";
        pickaxe.maxStack = 1;
        pickaxe.maxDamage = 1561;  // (a diamond pickaxe's)
        pickaxe.rarity = Rarity::Rare;
        pickaxe.isTool = true;
        pickaxe.toolDamagePerBlock = 1;
        pickaxe.toolRules = {{"#minecraft:mineable/pickaxe", true, 8.0f, 1}};  // (a diamond tool's rule: speed 8, and it gets the drops)
        pickaxe.attackDamageBonus = 4.0f;
        pickaxe.attackSpeedBonus = -2.8f;
        pickaxe.enchantability = 10;
        pickaxe.repairItems = "minecraft:diamond";
        record->registerItem(pickaxe);

        ExtraItem blockItem;
        blockItem.name = "examplemod:ruby_block";
        blockItem.translationKey = "block.examplemod.ruby_block";
        blockItem.itemModel = "glowstone";
        blockItem.block = "examplemod:ruby_block";
        blockItem.fireResistant = true;
        record->registerItem(blockItem);

        ExtraItem apple;
        apple.name = "examplemod:ruby_apple";
        apple.translationKey = "item.examplemod.ruby_apple";
        apple.itemModel = "golden_apple";
        apple.rarity = Rarity::Rare;
        apple.glint = true;
        apple.food = FoodInfo{4, 2.4f, false};
        apple.consumable = true;
        apple.consumeEffects = {{"regeneration", 100, 1, true, 1.0f}, {"absorption", 2400, 0, true, 1.0f}};
        record->registerItem(apple);

        ExtraShapedRecipe blockRecipe;
        blockRecipe.id = "examplemod:ruby_block";
        blockRecipe.pattern = {"RR", "RR"};
        blockRecipe.key = {{'R', {"examplemod:ruby"}}};
        blockRecipe.result = "examplemod:ruby_block";
        record->addShapedRecipe(blockRecipe);

        ExtraShapelessRecipe appleRecipe;
        appleRecipe.id = "examplemod:ruby_apple";
        appleRecipe.ingredients = {{"examplemod:ruby"}, {"minecraft:apple"}};
        appleRecipe.result = "examplemod:ruby_apple";
        record->addShapelessRecipe(appleRecipe);

        ExtraCookingRecipe smelt;  // the game's own cobblestone into a ruby: a vanilla ingredient, a mod's result
        smelt.id = "examplemod:ruby_from_cobblestone";
        smelt.kind = CookingKind::Smelting;
        smelt.ingredient = {"minecraft:cobblestone"};
        smelt.result = "examplemod:ruby";
        smelt.cookingTime = 200;
        smelt.experience = 0.5f;
        record->addCookingRecipe(smelt);

        ExtraBrewingRecipe brew;
        brew.id = "examplemod:strength_from_ruby";
        brew.inputPotion = "water";
        brew.reagent = {"examplemod:ruby"};
        brew.outputPotion = "strength";
        record->addBrewingRecipe(brew);
        return record;
    }();
    return demo.get();
}

}  // namespace falcon
