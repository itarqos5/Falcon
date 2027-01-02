#include "falcon/world/item_registry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

Rarity rarityOf(const std::string& s) {
    if (s == "uncommon") return Rarity::Uncommon;
    if (s == "rare") return Rarity::Rare;
    if (s == "epic") return Rarity::Epic;
    return Rarity::Common;
}

EquipSlot slotOf(const std::string& s) {
    if (s == "head") return EquipSlot::Head;
    if (s == "chest") return EquipSlot::Chest;
    if (s == "legs") return EquipSlot::Legs;
    if (s == "feet") return EquipSlot::Feet;
    if (s == "body") return EquipSlot::Body;
    if (s == "offhand") return EquipSlot::OffHand;
    if (s == "mainhand") return EquipSlot::MainHand;
    if (s == "saddle") return EquipSlot::Saddle;
    return EquipSlot::None;
}

// The numbers behind "minecraft:cooking/time_coal" and friends (data/minecraft/context_int_provider/...): a division of
// a constant by a reduction factor that is 1 unless the fuel is burnt in a "fast cooking" block, which an item never is.
class IntProviders {
public:
    explicit IntProviders(fs::path dir) : dir_(std::move(dir)) {}

    int resolve(const std::string& reference, int depth = 0) {
        if (depth > 8) return 0;
        const std::string name(stripNamespace(reference));
        if (const auto it = cache_.find(name); it != cache_.end()) return it->second;
        int value = 0;
        std::ifstream in(dir_ / (name + ".json"));
        if (in) {
            const json doc = json::parse(in, nullptr, false);
            if (!doc.is_discarded()) value = eval(doc, depth + 1);
        }
        cache_[name] = value;
        return value;
    }

private:
    int eval(const json& node, int depth) {
        if (node.is_number()) return node.get<int>();
        if (node.is_string()) return resolve(node.get<std::string>(), depth);
        if (!node.is_object()) return 0;
        const std::string type = node.value("type", std::string());
        if (type == "minecraft:div") {
            const int right = eval(node.value("right", json(1)), depth + 1);
            return right == 0 ? 0 : eval(node.value("left", json(0)), depth + 1) / right;
        }
        if (type == "minecraft:mul") return eval(node.value("left", json(0)), depth + 1) * eval(node.value("right", json(1)), depth + 1);
        if (type == "minecraft:add") return eval(node.value("left", json(0)), depth + 1) + eval(node.value("right", json(0)), depth + 1);
        if (type == "minecraft:conditional") return eval(node.value("on_false", json(0)), depth + 1);  // no condition holds for an item
        if (type == "minecraft:constant") return eval(node.value("value", json(0)), depth + 1);
        return 0;
    }

    fs::path dir_;
    std::unordered_map<std::string, int> cache_;
};


// ---------------------------------------------------------------------------------------------------------------
// The binary cache: the parsed items (without block links, which come from the block registry) in one small file.

constexpr char kCacheMagic[4] = {'F', 'I', 'R', '9'};  // (the tables' format: a cache written by another version is rebuilt)

struct Fingerprint {
    std::uint64_t size[2] = {};
    std::int64_t time[2] = {};
    bool operator==(const Fingerprint&) const = default;
};

std::optional<Fingerprint> fingerprintOf(const fs::path& dir) {
    Fingerprint f;
    const char* names[2] = {"items.json", "registries.json"};
    for (int i = 0; i < 2; ++i) {
        std::error_code ec;
        const fs::path p = dir / names[i];
        f.size[i] = fs::file_size(p, ec);
        if (ec) return std::nullopt;
        f.time[i] = static_cast<std::int64_t>(fs::last_write_time(p, ec).time_since_epoch().count());
        if (ec) return std::nullopt;
    }
    return f;
}

template <typename T>
void put(std::ostream& out, const T& v) {
    out.write(reinterpret_cast<const char*>(&v), sizeof(T));
}
template <typename T>
bool get(std::istream& in, T& v) {
    in.read(reinterpret_cast<char*>(&v), sizeof(T));
    return static_cast<bool>(in);
}
void putString(std::ostream& out, const std::string& s) {
    put(out, static_cast<std::uint16_t>(s.size()));
    out.write(s.data(), static_cast<std::streamsize>(s.size()));
}
bool getString(std::istream& in, std::string& s) {
    std::uint16_t n = 0;
    if (!get(in, n)) return false;
    s.resize(n);
    in.read(s.data(), n);
    return static_cast<bool>(in);
}

}  // namespace

class ItemRegistryBuilder {
public:
    static std::vector<ItemType>& items(ItemRegistry& r) { return r.items_; }
    static void add(ItemRegistry& r, ItemType t) {
        const auto index = static_cast<std::uint16_t>(r.items_.size());
        t.protocolId = index;
        r.byName_[t.name] = index;
        r.items_.push_back(std::move(t));
    }

    static void writeCache(const fs::path& path, const Fingerprint& fp, const ItemRegistry& r) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        const fs::path tmp = path.string() + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out.write(kCacheMagic, 4);
        put(out, fp);
        put(out, static_cast<std::uint32_t>(r.items_.size()));
        for (const ItemType& t : r.items_) {
            putString(out, t.name);
            putString(out, t.translationKey);
            putString(out, t.itemModel);
            putString(out, t.useRemainder);
            put(out, t.maxStack);
            put(out, t.maxDamage);
            put(out, static_cast<std::uint8_t>(t.rarity));
            put(out, static_cast<std::uint8_t>(t.glint));
            put(out, static_cast<std::uint8_t>(t.food.has_value()));
            put(out, t.food.value_or(FoodInfo{}));
            put(out, static_cast<std::uint8_t>(t.isTool));
            put(out, t.toolDamagePerBlock);
            put(out, static_cast<std::uint16_t>(t.toolRules.size()));
            for (const ToolRule& rule : t.toolRules) {
                putString(out, rule.blocks);
                put(out, static_cast<std::uint8_t>(rule.hasSpeed));
                put(out, rule.speed);
                put(out, rule.correctForDrops);
            }
            put(out, t.attackDamageBonus);
            put(out, t.attackSpeedBonus);
            put(out, static_cast<std::uint8_t>(t.hasAttackModifiers));
            put(out, static_cast<std::uint8_t>(t.weapon));
            put(out, t.weaponDamagePerAttack);
            put(out, t.armor);
            put(out, t.armorToughness);
            put(out, t.knockbackResistance);
            put(out, t.enchantability);
            put(out, static_cast<std::uint8_t>(t.armorSlot));
            put(out, static_cast<std::uint8_t>(t.equipSlot));
            put(out, t.fuelBurnTicks);
            put(out, static_cast<std::uint8_t>(t.consumable));
            put(out, t.consumeSeconds);
            putString(out, t.consumeAnimation);
            putString(out, t.consumeSound);
            put(out, static_cast<std::uint8_t>(t.consumeParticles));
            putString(out, t.spawnEntity);
            putString(out, t.repairItems);
            putString(out, t.breakSound);
            put(out, static_cast<std::uint16_t>(t.consumeEffects.size()));
            for (const MobEffectSpec& e : t.consumeEffects) {
                putString(out, e.id);
                put(out, e.duration);
                put(out, e.amplifier);
                put(out, static_cast<std::uint8_t>(e.showIcon));
                put(out, e.probability);
            }
        }
        out.close();
        if (out) {
            fs::rename(tmp, path, ec);
            if (ec) fs::remove(tmp, ec);
        }
    }

    static bool readCache(const fs::path& path, const Fingerprint& fp, ItemRegistry& r) {
        std::ifstream in(path, std::ios::binary);
        char magic[4] = {};
        Fingerprint stored;
        std::uint32_t count = 0;
        if (!in.read(magic, 4) || std::memcmp(magic, kCacheMagic, 4) != 0 || !get(in, stored) || !(stored == fp) || !get(in, count) || count > 65535) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            ItemType t;
            std::uint8_t rarity = 0, glint = 0, hasFood = 0, isTool = 0, hasSpeedFlag = 0, armorSlot = 0, equipSlot = 0, hasAttack = 0, weapon = 0;
            std::uint16_t rules = 0;
            FoodInfo food;
            bool ok = getString(in, t.name) && getString(in, t.translationKey) && getString(in, t.itemModel) && getString(in, t.useRemainder) &&
                      get(in, t.maxStack) && get(in, t.maxDamage) && get(in, rarity) && get(in, glint) && get(in, hasFood) && get(in, food) &&
                      get(in, isTool) && get(in, t.toolDamagePerBlock) && get(in, rules);
            if (!ok) return false;
            for (std::uint16_t k = 0; k < rules; ++k) {
                ToolRule rule;
                ok = getString(in, rule.blocks) && get(in, hasSpeedFlag) && get(in, rule.speed) && get(in, rule.correctForDrops);
                if (!ok) return false;
                rule.hasSpeed = hasSpeedFlag != 0;
                t.toolRules.push_back(std::move(rule));
            }
            ok = get(in, t.attackDamageBonus) && get(in, t.attackSpeedBonus) && get(in, hasAttack) && get(in, weapon) && get(in, t.weaponDamagePerAttack) &&
                 get(in, t.armor) && get(in, t.armorToughness) && get(in, t.knockbackResistance) && get(in, t.enchantability) && get(in, armorSlot) && get(in, equipSlot) &&
                 get(in, t.fuelBurnTicks);
            std::uint8_t consumable = 0, consumeParticles = 0;
            ok = ok && get(in, consumable) && get(in, t.consumeSeconds) && getString(in, t.consumeAnimation) && getString(in, t.consumeSound) && get(in, consumeParticles) &&
                 getString(in, t.spawnEntity) && getString(in, t.repairItems) && getString(in, t.breakSound);
            std::uint16_t effectCount = 0;
            ok = ok && get(in, effectCount);
            if (!ok || effectCount > 64) return false;
            for (std::uint16_t k = 0; k < effectCount; ++k) {
                MobEffectSpec e;
                std::uint8_t showIcon = 0;
                ok = getString(in, e.id) && get(in, e.duration) && get(in, e.amplifier) && get(in, showIcon) && get(in, e.probability);
                if (!ok) return false;
                e.showIcon = showIcon != 0;
                t.consumeEffects.push_back(std::move(e));
            }
            if (!ok) return false;
            t.consumable = consumable != 0;
            t.consumeParticles = consumeParticles != 0;
            t.rarity = static_cast<Rarity>(rarity);
            t.glint = glint != 0;
            if (hasFood != 0) t.food = food;
            t.isTool = isTool != 0;
            t.hasAttackModifiers = hasAttack != 0;
            t.weapon = weapon != 0;
            t.armorSlot = static_cast<EquipSlot>(armorSlot);
            t.equipSlot = static_cast<EquipSlot>(equipSlot);
            add(r, std::move(t));
        }
        return true;
    }
    // Links every block item to the block it places: a block named like the item first, else the first block
    // that lists the item as its own.
    static void linkBlocks(ItemRegistry& r, const BlockRegistry& blocks) {
        std::unordered_map<std::string, int> byItem;
        for (std::size_t i = 0; i < blocks.blocks().size(); ++i) {
            const BlockType& b = blocks.blocks()[i];
            if (b.item.empty() || b.item == "air") continue;
            const auto [it, inserted] = byItem.emplace(b.item, static_cast<int>(i));
            if (!inserted && b.name == b.item) it->second = static_cast<int>(i);  // the block that carries the item's own name wins
        }
        r.itemOfBlock_.clear();
        for (ItemType& t : r.items_) {
            t.blockIndex = -1;
            if (t.name == "air") continue;
            const auto it = byItem.find(t.name);
            if (it == byItem.end()) continue;
            t.blockIndex = it->second;
        }
        // The reverse: the item of a block is the item it lists (wall_torch stands for the torch item).
        for (std::size_t i = 0; i < blocks.blocks().size(); ++i) {
            const BlockType& b = blocks.blocks()[i];
            if (b.item.empty() || b.item == "air") continue;
            const auto id = r.byName_.find(b.item);
            if (id == r.byName_.end()) continue;
            r.itemOfBlock_[static_cast<int>(i)] = static_cast<Item>(id->second);
        }
    }
};

std::optional<Item> ItemRegistry::find(std::string_view name) const {
    const auto it = byName_.find(std::string(stripNamespace(name)));
    if (it == byName_.end()) return std::nullopt;
    return static_cast<Item>(it->second);
}

std::shared_ptr<const ItemRegistry> ItemRegistry::loadFromGameData(const fs::path& dir, const fs::path& cacheDir, const BlockRegistry* blocks, std::string& error) {
    auto reg = std::make_shared<ItemRegistry>();
    const auto fingerprint = fingerprintOf(dir);
    const fs::path cachePath = cacheDir / "items.cache";
    if (fingerprint && ItemRegistryBuilder::readCache(cachePath, *fingerprint, *reg)) {
        if (blocks != nullptr) ItemRegistryBuilder::linkBlocks(*reg, *blocks);
        reg->fromGameData_ = true;
        return reg;
    }
    reg = std::make_shared<ItemRegistry>();
    try {
        // Protocol ids: the game numbers items by this table, and the order of items.json is alphabetical.
        std::vector<std::pair<int, std::string>> order;
        {
            std::ifstream in(dir / "registries.json");
            if (!in) throw std::runtime_error("registries.json is not in " + dir.string());
            const json registries = json::parse(in);
            const json& entries = registries.at("minecraft:item").at("entries");
            for (auto it = entries.begin(); it != entries.end(); ++it) {
                order.emplace_back(it.value().at("protocol_id").get<int>(), std::string(stripNamespace(it.key())));
            }
            std::sort(order.begin(), order.end());
        }
        std::ifstream in(dir / "items.json");
        if (!in) throw std::runtime_error("items.json is not in " + dir.string());
        const json doc = json::parse(in);
        IntProviders providers(dir / "data" / "minecraft" / "context_int_provider");

        for (std::size_t index = 0; index < order.size(); ++index) {
            if (order[index].first != static_cast<int>(index)) throw std::runtime_error("the item protocol ids are not consecutive");
            const std::string& name = order[index].second;
            ItemType t;
            t.name = name;
            const auto entry = doc.find("minecraft:" + name);
            if (entry != doc.end() && entry->is_object()) {
                const json& c = *entry;
                t.maxStack = c.value("minecraft:max_stack_size", 64);
                t.maxDamage = c.value("minecraft:max_damage", 0);
                if (const auto n = c.find("minecraft:item_name"); n != c.end() && n->is_object()) t.translationKey = n->value("translate", std::string());
                t.itemModel = std::string(stripNamespace(c.value("minecraft:item_model", std::string("minecraft:") + name)));
                t.rarity = rarityOf(c.value("minecraft:rarity", std::string("common")));
                if (const auto g = c.find("minecraft:enchantment_glint_override"); g != c.end() && g->is_boolean()) t.glint = g->get<bool>();
                if (const auto e = c.find("minecraft:enchantable"); e != c.end() && e->is_object()) t.enchantability = e->value("value", 0);
                if (const auto f = c.find("minecraft:food"); f != c.end() && f->is_object()) {
                    FoodInfo food;
                    food.nutrition = f->value("nutrition", 0);
                    food.saturation = f->value("saturation", 0.0f);
                    food.canAlwaysEat = f->value("can_always_eat", false);
                    t.food = food;
                }
                if (const auto tool = c.find("minecraft:tool"); tool != c.end() && tool->is_object()) {
                    t.isTool = true;
                    t.toolDamagePerBlock = tool->value("damage_per_block", 1);
                    if (const auto rules = tool->find("rules"); rules != tool->end() && rules->is_array()) {
                        for (const json& r : *rules) {
                            ToolRule rule;
                            if (r.contains("blocks") && r["blocks"].is_string()) rule.blocks = r["blocks"].get<std::string>();
                            if (r.contains("speed") && r["speed"].is_number()) {
                                rule.hasSpeed = true;
                                rule.speed = r["speed"].get<float>();
                            }
                            if (r.contains("correct_for_drops") && r["correct_for_drops"].is_boolean()) rule.correctForDrops = r["correct_for_drops"].get<bool>() ? 1 : 0;
                            t.toolRules.push_back(std::move(rule));
                        }
                    }
                }
                if (const auto mods = c.find("minecraft:attribute_modifiers"); mods != c.end() && mods->is_array()) {
                    for (const json& m : *mods) {
                        const std::string type = std::string(stripNamespace(m.value("type", std::string())));
                        const std::string slot = m.value("slot", std::string());
                        const float amount = m.value("amount", 0.0f);
                        if (type == "attack_damage") {
                            t.attackDamageBonus += amount;
                            t.hasAttackModifiers = true;
                        } else if (type == "attack_speed") {
                            t.attackSpeedBonus += amount;
                            t.hasAttackModifiers = true;
                        } else if (type == "armor") {
                            t.armor += amount;
                            t.armorSlot = slotOf(slot);
                        } else if (type == "armor_toughness") {
                            t.armorToughness += amount;
                        } else if (type == "knockback_resistance" && slot != "body") {
                            t.knockbackResistance += amount;
                        }
                    }
                }
                if (const auto w = c.find("minecraft:weapon"); w != c.end() && w->is_object()) {
                    t.weapon = true;
                    t.weaponDamagePerAttack = w->value("item_damage_per_attack", 1);
                }
                if (const auto e = c.find("minecraft:equippable"); e != c.end() && e->is_object()) t.equipSlot = slotOf(e->value("slot", std::string()));
                // break_sound: the sound the item makes as it breaks (LivingEntity.breakItem reads it from the stack's component).
                if (const auto bs = c.find("minecraft:break_sound"); bs != c.end() && bs->is_string()) t.breakSound = std::string(stripNamespace(bs->get<std::string>()));
                // repairable: what repairs it at an anvil, kept as the data writes it ("#minecraft:repairs_iron_armor" or an item id, or a
                // list of them, which goes in as one comma-separated string for the tag reader of world/anvil.cpp).
                if (const auto rep = c.find("minecraft:repairable"); rep != c.end()) {
                    if (rep->is_object()) {
                        if (const auto items = rep->find("items"); items != rep->end()) {
                            if (items->is_string()) {
                                t.repairItems = items->get<std::string>();
                            } else if (items->is_array()) {
                                for (const json& repairEntry : *items) {
                                    if (!repairEntry.is_string()) continue;
                                    if (!t.repairItems.empty()) t.repairItems += ',';
                                    t.repairItems += repairEntry.get<std::string>();
                                }
                            }
                        }
                    } else if (rep->is_string()) {
                        t.repairItems = rep->get<std::string>();
                    }
                }
                if (const auto fuel = c.find("minecraft:cooking_fuel"); fuel != c.end() && fuel->is_object()) {
                    if (fuel->contains("burn_time")) {
                        const json& bt = (*fuel)["burn_time"];
                        t.fuelBurnTicks = bt.is_number() ? bt.get<int>() : bt.is_string() ? providers.resolve(bt.get<std::string>()) : 0;
                    }
                }
                if (const auto cons = c.find("minecraft:consumable"); cons != c.end() && cons->is_object()) {
                    t.consumable = true;
                    t.consumeSeconds = cons->value("consume_seconds", 1.6f);
                    t.consumeAnimation = cons->value("animation", std::string("eat"));
                    if (const auto sound = cons->find("sound"); sound != cons->end() && sound->is_string()) t.consumeSound = std::string(stripNamespace(sound->get<std::string>()));
                    t.consumeParticles = cons->value("has_consume_particles", true);
                    // on_consume_effects: what eating or drinking does beside filling the player up. Only "apply_effects" is read (the others clear effects or
                    // teleport, which no food in the game does); each entry is a list of effects with how long, how strong and whether they are shown.
                    if (const auto on = cons->find("on_consume_effects"); on != cons->end() && on->is_array()) {
                        for (const json& effect : *on) {
                            if (!effect.is_object() || std::string(stripNamespace(effect.value("type", std::string()))) != "apply_effects") continue;
                            const float chance = effect.value("probability", 1.0f);
                            const auto list = effect.find("effects");
                            if (list == effect.end() || !list->is_array()) continue;
                            for (const json& e : *list) {
                                MobEffectSpec spec;
                                spec.id = std::string(stripNamespace(e.value("id", std::string())));
                                if (spec.id.empty()) continue;
                                spec.duration = e.value("duration", 0);
                                spec.amplifier = e.value("amplifier", 0);
                                spec.showIcon = e.value("show_icon", true);
                                spec.probability = chance;
                                t.consumeEffects.push_back(std::move(spec));
                            }
                        }
                    }
                }
                if (const auto r = c.find("minecraft:use_remainder"); r != c.end() && r->is_object()) {
                    t.useRemainder = std::string(stripNamespace(r->value("id", std::string())));
                }
                if (const auto e = c.find("minecraft:spawn_egg"); e != c.end() && e->is_object()) {
                    // "entity": "minecraft:zombie"  or  "entity": {"id": "minecraft:zombie", ...}
                    const auto& ent = (*e)["entity"];
                    if (ent.is_string()) {
                        t.spawnEntity = std::string(stripNamespace(ent.get<std::string>()));
                    } else if (ent.is_object() && ent.contains("id") && ent["id"].is_string()) {
                        t.spawnEntity = std::string(stripNamespace(ent["id"].get<std::string>()));
                    }
                }
            } else {
                t.translationKey = "item.minecraft." + name;
                t.itemModel = name;
            }
            ItemRegistryBuilder::add(*reg, std::move(t));
        }
        if (fingerprint) ItemRegistryBuilder::writeCache(cachePath, *fingerprint, *reg);
        if (blocks != nullptr) ItemRegistryBuilder::linkBlocks(*reg, *blocks);
        reg->fromGameData_ = true;
    } catch (const std::exception& e) {
        error = std::string("reading the item data failed: ") + e.what();
        return nullptr;
    }
    return reg;
}

std::shared_ptr<const ItemRegistry> ItemRegistry::extended(const ItemRegistry& base, const std::vector<ExtraItem>& extra, const BlockRegistry* blocks) {
    auto reg = std::make_shared<ItemRegistry>(base);
    // The items a mod named a block for: the block link is put on top of what linkBlocks finds by name, because a mod's item is rarely named like its block
    // ("examplemod:ruby" places "examplemod:ruby_block").
    std::vector<std::pair<std::size_t, int>> placed;  // (item index, block index)
    for (const ExtraItem& e : extra) {
        if (reg->byName_.count(e.name) != 0 || reg->items_.size() >= 65535) continue;
        ItemType t = itemTypeOfExtraItem(e, blocks);
        if (!e.block.empty()) placed.emplace_back(reg->items_.size(), t.blockIndex);
        ItemRegistryBuilder::add(*reg, std::move(t));
    }
    if (blocks != nullptr) {
        ItemRegistryBuilder::linkBlocks(*reg, *blocks);
        // ... and the other way round, so that breaking a mod's block gives its own item back (itemOfBlock, which the drops ask).
        for (const auto& [itemIndex, blockIndex] : placed) {
            if (blockIndex < 0) continue;
            ItemType& t = reg->items_[itemIndex];
            t.blockIndex = blockIndex;
            reg->itemOfBlock_[blockIndex] = static_cast<Item>(itemIndex);
        }
    }
    return reg;
}

ItemType itemTypeOfExtraItem(const ExtraItem& e, const BlockRegistry* blocks) {
    ItemType t;
    t.name = e.name;
    t.translationKey = e.translationKey;
    t.itemModel = e.itemModel;
    t.maxStack = std::clamp(e.maxStack, 1, 99);
    t.maxDamage = std::max(e.maxDamage, 0);
    t.rarity = e.rarity;
    t.glint = e.glint;
    t.food = e.food;
    t.isTool = e.isTool;
    t.toolDamagePerBlock = std::max(e.toolDamagePerBlock, 0);
    t.toolRules = e.toolRules;
    t.attackDamageBonus = e.attackDamageBonus;
    t.attackSpeedBonus = e.attackSpeedBonus;
    t.hasAttackModifiers = e.hasAttackModifiers || e.attackDamageBonus != 0.0f || e.attackSpeedBonus != 0.0f;
    t.armor = e.armor;
    t.armorToughness = e.armorToughness;
    t.enchantability = std::max(e.enchantability, 0);
    t.armorSlot = e.armorSlot;
    t.equipSlot = e.equipSlot != EquipSlot::None ? e.equipSlot : e.armorSlot;  // (an armour piece is equipped in its own slot unless it says otherwise)
    t.fuelBurnTicks = std::max(e.fuelBurnTicks, 0);
    // A food is a consumable in the game's data: the consumable component is what makes an item eaten, and the food component is what it is worth.
    t.consumable = e.consumable || e.food.has_value();
    if (!t.consumable) {
        t.consumeEffects.clear();
    } else {
        t.consumeSeconds = e.consumeSeconds;
        t.consumeAnimation = e.consumeAnimation;
        t.consumeSound = e.consumeSound;
        t.consumeParticles = e.consumeParticles;
        t.consumeEffects = e.consumeEffects;
    }
    t.useRemainder = e.useRemainder;
    t.repairItems = e.repairItems;
    t.spawnEntity = e.spawnEntity;
    if (blocks != nullptr && !e.block.empty()) t.blockIndex = blocks->findBlock(e.block).value_or(-1);
    return t;
}

std::shared_ptr<const ItemRegistry> ItemRegistry::makeMinimal(const BlockRegistry* blocks) {
    auto reg = std::make_shared<ItemRegistry>();
    const auto add = [&](const char* name, const char* key, int maxStack = 64, int maxDamage = 0) {
        ItemType t;
        t.name = name;
        t.translationKey = key;
        t.itemModel = name;
        t.maxStack = maxStack;
        t.maxDamage = maxDamage;
        ItemRegistryBuilder::add(*reg, std::move(t));
        return static_cast<int>(reg->items_.size()) - 1;
    };
    add("air", "block.minecraft.air");
    for (const char* block : {"stone", "dirt", "grass_block", "bedrock", "sand", "gravel", "cobblestone", "deepslate", "oak_planks", "oak_log", "bricks", "stone_bricks", "sandstone"}) {
        add(block, (std::string("block.minecraft.") + block).c_str());
    }
    add("stick", "item.minecraft.stick");
    add("coal", "item.minecraft.coal");
    reg->items_.back().fuelBurnTicks = 1600;
    add("compass", "item.minecraft.compass");
    add("crafting_table", "block.minecraft.crafting_table");
    const int apple = add("apple", "item.minecraft.apple");
    reg->items_[static_cast<std::size_t>(apple)].food = FoodInfo{4, 2.4f, false};
    const int pick = add("diamond_pickaxe", "item.minecraft.diamond_pickaxe", 1, 1561);
    ItemType& p = reg->items_[static_cast<std::size_t>(pick)];
    p.isTool = true;
    p.hasAttackModifiers = true;
    p.attackDamageBonus = 4.0f;
    p.attackSpeedBonus = -2.8f;
    p.enchantability = 10;  // (the game's value for a diamond tool: the enchanting tests work on this one)
    const int chest = add("iron_chestplate", "item.minecraft.iron_chestplate", 1, 240);
    ItemType& c = reg->items_[static_cast<std::size_t>(chest)];
    c.armor = 6.0f;
    c.armorSlot = EquipSlot::Chest;
    c.equipSlot = EquipSlot::Chest;
    const int helmet = add("iron_helmet", "item.minecraft.iron_helmet", 1, 165);
    reg->items_[static_cast<std::size_t>(helmet)].armor = 2.0f;
    reg->items_[static_cast<std::size_t>(helmet)].armorSlot = EquipSlot::Head;
    reg->items_[static_cast<std::size_t>(helmet)].equipSlot = EquipSlot::Head;
    // The two the mob equipment tests are made of (a better piece for the same slot, and a weapon for the hand).
    const int diamondChest = add("diamond_chestplate", "item.minecraft.diamond_chestplate", 1, 528);
    ItemType& dc = reg->items_[static_cast<std::size_t>(diamondChest)];
    dc.armor = 8.0f;
    dc.armorToughness = 2.0f;
    dc.armorSlot = EquipSlot::Chest;
    dc.equipSlot = EquipSlot::Chest;
    const int sword = add("iron_sword", "item.minecraft.iron_sword", 1, 250);
    ItemType& sw = reg->items_[static_cast<std::size_t>(sword)];
    sw.isTool = true;
    sw.hasAttackModifiers = true;
    sw.attackDamageBonus = 5.0f;
    sw.attackSpeedBonus = -2.4f;
    const int shield = add("shield", "item.minecraft.shield", 1, 336);
    reg->items_[static_cast<std::size_t>(shield)].equipSlot = EquipSlot::OffHand;
    add("water_bucket", "item.minecraft.water_bucket", 1);
    add("lava_bucket", "item.minecraft.lava_bucket", 1);
    add("bucket", "item.minecraft.bucket", 16, 0);  // (16: a bucket does not stack in the game, but the tests of what a dispenser fires only need the item)
    add("arrow", "item.minecraft.arrow");
    add("flint_and_steel", "item.minecraft.flint_and_steel", 1, 64);
    add("tnt", "item.minecraft.tnt");  // (a dispenser primed it in the tests; the built-in blocks have no TNT block to link)
    // The bottles and what a brewing stand works with, so the brewing tests run without the game's files.
    for (const char* bottle : {"potion", "splash_potion", "lingering_potion"}) {
        const int index = add(bottle, (std::string("item.minecraft.") + bottle).c_str(), 1);
        reg->items_[static_cast<std::size_t>(index)].consumable = std::string(bottle) == "potion";
        reg->items_[static_cast<std::size_t>(index)].consumeAnimation = "drink";
        reg->items_[static_cast<std::size_t>(index)].consumeSound = "entity.generic.drink";
        reg->items_[static_cast<std::size_t>(index)].useRemainder = std::string(bottle) == "potion" ? "glass_bottle" : "";
    }
    add("glass_bottle", "item.minecraft.glass_bottle");
    add("nether_wart", "item.minecraft.nether_wart");
    add("blaze_powder", "item.minecraft.blaze_powder");
    add("gunpowder", "item.minecraft.gunpowder");
    add("white_dye", "item.minecraft.white_dye");
    add("red_dye", "item.minecraft.red_dye");
    add("blue_dye", "item.minecraft.blue_dye");
    add("pink_dye", "item.minecraft.pink_dye");
    add("magenta_dye", "item.minecraft.magenta_dye");
    add("bone_meal", "item.minecraft.bone_meal");
    add("ender_pearl", "item.minecraft.ender_pearl", 16);
    const int golden = add("enchanted_golden_apple", "item.minecraft.enchanted_golden_apple");
    reg->items_[static_cast<std::size_t>(golden)].rarity = Rarity::Epic;
    reg->items_[static_cast<std::size_t>(golden)].glint = true;
    if (blocks != nullptr) ItemRegistryBuilder::linkBlocks(*reg, *blocks);
    // The items the windows of the work stations ask about (world/stations.hpp): a banner and the two things a loom takes besides it, the beacon's
    // payment, and a smithing template. They are here so that those rules can be tried without the game's files, as the brewing items above are.
    add("white_banner", "block.minecraft.white_banner", 16);
    add("red_banner", "block.minecraft.red_banner", 16);
    add("field_masoned_banner_pattern", "item.minecraft.field_masoned_banner_pattern");
    add("netherite_upgrade_smithing_template", "item.minecraft.netherite_upgrade_smithing_template");
    add("iron_ingot", "item.minecraft.iron_ingot");
    add("netherite_ingot", "item.minecraft.netherite_ingot");
    add("diamond", "item.minecraft.diamond");
    add("emerald", "item.minecraft.emerald");
    // The books and the maps (world/books.hpp, world/maps.hpp): a written book, the writable one it is signed from, a map and the two
    // things a cartography table is given with one (an empty map to copy it, paper to zoom it, a pane to lock it).
    add("written_book", "item.minecraft.written_book", 16);
    add("writable_book", "item.minecraft.writable_book", 1);
    add("book", "item.minecraft.book");
    add("map", "item.minecraft.map");
    add("filled_map", "item.minecraft.filled_map");
    add("paper", "item.minecraft.paper");
    add("glass_pane", "block.minecraft.glass_pane");
    return reg;
}

// ---------------------------------------------------------------------------------------------------------------

namespace {
std::shared_ptr<const ItemRegistry> g_items;
std::once_flag g_itemsFallbackOnce;
}  // namespace

void installItemRegistry(std::shared_ptr<const ItemRegistry> registry) { g_items = std::move(registry); }

const char* armorEquipSound(std::string_view itemName) {
    // (the equippable component's equip_sound of each item in items.json; the nautilus, wolf and turtle sets have their own)
    const auto ends = [&](std::string_view suffix) { return itemName.size() >= suffix.size() && itemName.substr(itemName.size() - suffix.size()) == suffix; };
    if (itemName == "elytra") return "item.armor.equip_elytra";
    if (itemName == "turtle_helmet") return "item.armor.equip_turtle";
    if (itemName == "wolf_armor") return "item.armor.equip_wolf";
    if (ends("_nautilus_armor")) return "item.armor.equip_nautilus";
    if (ends("_horse_armor")) return "entity.horse.armor";
    if (itemName.starts_with("leather_")) return "item.armor.equip_leather";
    if (itemName.starts_with("chainmail_")) return "item.armor.equip_chain";
    if (itemName.starts_with("iron_")) return "item.armor.equip_iron";
    if (itemName.starts_with("golden_")) return "item.armor.equip_gold";
    if (itemName.starts_with("diamond_")) return "item.armor.equip_diamond";
    if (itemName.starts_with("netherite_")) return "item.armor.equip_netherite";
    if (itemName.starts_with("copper_")) return "item.armor.equip_copper";
    return "item.armor.equip_generic";
}

bool hasItemRegistry() { return g_items != nullptr; }

std::shared_ptr<const ItemRegistry> currentItemRegistry() { return g_items; }

const ItemRegistry& itemRegistry() {
    if (!g_items) std::call_once(g_itemsFallbackOnce, [] { installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry())); });
    return *g_items;
}

}  // namespace falcon
