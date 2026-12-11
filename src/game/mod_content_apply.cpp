#include "falcon/game/mod_content_apply.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>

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

}  // namespace

std::vector<ExtraBlock> modExtraBlocks(const jvm::ModHost* host) {
    std::vector<ExtraBlock> out;
    if (host == nullptr) return out;
    for (const auto& mod : host->mods()) {
        for (const jvm::ModBlockDef& b : mod->content().blocks) {
            out.push_back(ExtraBlock{b.id, b.instabreak ? 0.0f : b.hardness, b.resistance, b.light, b.requiresTool, b.noOcclusion, b.sound});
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
            if (i.food) e.food = FoodInfo{i.nutrition, i.saturation * static_cast<float>(i.nutrition) * 2.0f, false};  // (the game's builder takes a modifier: saturation = nutrition * modifier * 2)
            e.fireResistant = i.fireResistant;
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
        out.push_back(ExtraBlock{block.id, block.hardness, block.resistance, block.light, block.requiresTool, block.noOcclusion, block.sound});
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

}  // namespace falcon
