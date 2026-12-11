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

}  // namespace

std::vector<ExtraBlock> modExtraBlocks(const jvm::ModHost* host) {
    std::vector<ExtraBlock> out;
    if (host == nullptr) return out;
    for (const auto& mod : host->mods()) {
        for (const jvm::ModBlockDef& b : mod->content().blocks) {
            out.push_back(ExtraBlock{b.id, b.instabreak ? 0.0f : b.hardness, b.resistance, b.light, b.requiresTool, b.noOcclusion, b.sound, {}});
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
        out.push_back(ExtraBlock{block.id, block.hardness, block.resistance, block.light, block.requiresTool, block.noOcclusion, block.sound, {}});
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
        // The rest of ExtraItem (tool rules, attack and armour values, food effects, fuel, what repairs it) is what wasm::ModItemDef has to carry: the api adds a field and
        // this is the one place it is turned into a registry item (ItemRegistry::extended, world/item_registry.hpp).
        out.push_back(std::move(entry));
    }
    return out;
}

std::vector<CreativeTabs::ExtraEntry> modCreativeEntries(const wasm::ModHost* host, const Language& language) {
    std::vector<CreativeTabs::ExtraEntry> out;
    if (host == nullptr) return out;
    for (const wasm::ModItemDef& item : host->items()) {
        // Where a .wasm mod's items are listed: the ingredients tab (a block or an item made by hand is a building thing), and the search tab under what the
        // language or the mod calls it. A mod cannot say which tab it wants yet (docs/mods/limitations.md).
        const auto [ns, path] = split(item.id);
        const std::string key = (item.blockId.empty() ? "item." : "block.") + ns + "." + path;
        out.push_back({"minecraft:ingredients", item.id, language.get(key)});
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
// What a mod's recipe calls land on. A host keeps one ModRegistrations per mod (game/mod_registration.hpp) and drops it when the mod is unloaded, so the recipes
// of a mod that is gone are not in the table the next one is built from. Neither host captures recipe calls yet, so the only record here is the capture aid's.

ExtraRecipes modExtraRecipes() {
    if (const ModRegistrations* demo = demoModRegistrations()) return demo->recipes();
    return {};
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
