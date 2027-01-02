#include "falcon/world/enchantments.hpp"

#include "falcon/world/recipes.hpp"  // ItemTags: the item tags an enchantment's supported_items name

#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <set>
#include <tuple>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

// "minecraft:sharpness" -> "sharpness"; "#minecraft:exclusive_set/damage" -> "exclusive_set/damage".
std::string tagName(std::string_view name) {
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    return std::string(stripNamespace(name));
}

std::optional<json> readJson(const fs::path& file) {
    std::ifstream in(file);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded()) return std::nullopt;
    return doc;
}

// The game's tags of one registry: data/minecraft/tags/<folder>/**/*.json, "#a" following the tags it names. (Enchantment tags hold
// enchantment ids, entity type tags entity ids.) The names are kept without their namespace, as everywhere else here.
class TagFiles {
public:
    void load(const fs::path& dir) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file() || it->path().extension() != ".json") continue;
            const auto doc = readJson(it->path());
            if (!doc || !doc->is_object()) continue;
            std::string name = fs::relative(it->path(), dir, ec).generic_string();
            name.erase(name.size() - 5);
            auto& values = raw_[name];
            if (const auto v = doc->find("values"); v != doc->end() && v->is_array()) {
                for (const json& e : *v) {
                    if (e.is_string()) {
                        values.push_back(tagName(e.get<std::string>()));
                    } else if (e.is_object() && e.contains("id") && e["id"].is_string()) {
                        values.push_back(tagName(e["id"].get<std::string>()));
                    }
                }
            }
            const auto replace = doc->find("replace");
            if (replace != doc->end() && replace->is_boolean() && replace->get<bool>()) replaces_.insert(name);
        }
    }

    // The members of a tag, its "#" entries followed. Empty for a tag that is not there.
    [[nodiscard]] const std::vector<std::string>& members(const std::string& name) {
        if (const auto done = resolved_.find(name); done != resolved_.end()) return done->second;
        std::vector<std::string> result;
        const auto it = raw_.find(name);
        if (it != raw_.end() && resolving_.insert(name).second) {
            for (const std::string& entry : it->second) {
                const auto nested = raw_.find(entry);
                if (nested == raw_.end()) {
                    result.push_back(entry);  // an id, not a tag
                    continue;
                }
                const std::vector<std::string>& inner = members(entry);
                result.insert(result.end(), inner.begin(), inner.end());
            }
            resolving_.erase(name);
            std::sort(result.begin(), result.end());
            result.erase(std::unique(result.begin(), result.end()), result.end());
        }
        return resolved_.emplace(name, std::move(result)).first->second;
    }

    [[nodiscard]] bool tagExists(const std::string& name) const { return raw_.find(name) != raw_.end(); }

    [[nodiscard]] std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto& [name, values] : raw_) {
            (void)values;
            out.push_back(name);
        }
        return out;
    }

private:
    std::map<std::string, std::vector<std::string>> raw_;
    std::map<std::string, std::vector<std::string>> resolved_;
    std::set<std::string> replaces_;
    std::set<std::string> resolving_;
};

float number(const json& object, const char* key, float fallback) {
    const auto it = object.find(key);
    return it != object.end() && it->is_number() ? it->get<float>() : fallback;
}

LevelCost levelCostOf(const json& object) {
    LevelCost cost;
    if (!object.is_object()) return cost;
    cost.base = static_cast<int>(number(object, "base", 0.0f));
    cost.perLevelAboveFirst = static_cast<int>(number(object, "per_level_above_first", 0.0f));
    return cost;
}

// The item set a supported_items / primary_items names: an item id, a list of them, or an item tag ("#minecraft:enchantable/sword").
std::vector<std::uint16_t> itemSet(const json* value, const ItemRegistry& items, const ItemTags& tags) {
    std::vector<std::uint16_t> out;
    if (value == nullptr) return out;
    const auto addTag = [&](std::string_view tag) {
        const std::vector<std::uint16_t>& members = tags.items(tag);
        out.insert(out.end(), members.begin(), members.end());
    };
    const auto addItem = [&](const std::string& name) {
        if (const auto item = items.find(name)) out.push_back(itemId(*item));
    };
    if (value->is_string()) {
        const std::string text = value->get<std::string>();
        if (!text.empty() && text.front() == '#') addTag(text);
        else addItem(text);
    } else if (value->is_array()) {
        for (const json& e : *value) {
            if (!e.is_string()) continue;
            const std::string text = e.get<std::string>();
            if (!text.empty() && text.front() == '#') addTag(text);
            else addItem(text);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// One "linear" (or constant) value of the data: base plus so much for each level after the first.
void linearOfValue(const json& value, float& base, float& perLevel) {
    if (!value.is_object()) return;
    const std::string type = std::string(stripNamespace(value.value("type", std::string())));
    if (type == "linear") {
        base = number(value, "base", 0.0f);
        perLevel = number(value, "per_level_above_first", 0.0f);
    } else if (type == "constant") {
        base = number(value, "value", 0.0f);
    }
}

// The same as a LinearAmount, for the callers that keep one. A plain number is the constant it is (soul speed's movement_efficiency
// of 1 is written as `"amount": 1.0`, not as a constant provider); false for a value of another kind (levels_squared and so on).
bool linearAmountOf(const json& value, LinearAmount& out) {
    if (value.is_number()) {
        out.base = value.get<float>();
        return true;
    }
    if (!value.is_object()) return false;
    const std::string type = std::string(stripNamespace(value.value("type", std::string())));
    if (type != "linear" && type != "constant") return false;
    linearOfValue(value, out.base, out.perLevelAboveFirst);
    return true;
}

// An effect's amount: a linear/constant value, a plain number, or a fraction of two of them.
bool amountOf(const json& value, EffectAmount& out) {
    if (!value.is_object()) return linearAmountOf(value, out.value);
    if (std::string(stripNamespace(value.value("type", std::string()))) != "fraction") return linearAmountOf(value, out.value);
    const auto numerator = value.find("numerator");
    const auto denominator = value.find("denominator");
    if (numerator == value.end() || denominator == value.end()) return false;
    if (!linearAmountOf(*numerator, out.numerator) || !linearAmountOf(*denominator, out.denominator)) return false;
    out.fraction = true;
    return true;
}

// The value of an effect of the form {"effect": {"type": "minecraft:add", "value": {...}}}.
void linearOf(const json& effect, float& base, float& perLevel) {
    const auto value = effect.find("value");
    if (value == effect.end()) return;
    linearOfValue(*value, base, perLevel);
}

// The entity type tag a requirement names ("minecraft:entity_type": "#minecraft:sensitive_to_smite"), "" for none.
std::string entityRequirement(const json& entry) {
    const auto req = entry.find("requirements");
    if (req == entry.end() || !req->is_object()) return {};
    if (const auto pred = req->find("predicate"); pred != req->end() && pred->is_object()) {
        const auto type = pred->find("minecraft:entity_type");
        if (type != pred->end() && type->is_string()) return tagName(type->get<std::string>());
    }
    if (const auto terms = req->find("terms"); terms != req->end() && terms->is_array()) {
        for (const json& term : *terms) {
            if (std::string found = entityRequirement(term); !found.empty()) return found;
        }
    }
    return {};
}

void parseDamage(const json& effects, EnchantmentDef& def) {
    const auto list = effects.find("minecraft:damage");
    if (list == effects.end() || !list->is_array()) return;
    for (const json& entry : *list) {
        if (!entry.is_object()) continue;
        const auto effect = entry.find("effect");
        if (effect == entry.end()) continue;
        DamageBonus bonus;
        linearOf(*effect, bonus.base, bonus.perLevelAboveFirst);
        bonus.against = entityRequirement(entry);
        def.damage.push_back(std::move(bonus));
    }
}

// The damage type tags a protection entry answers: "is_fire" and so on, "" for the plain protection (every kind).
void parseProtection(const json& effects, EnchantmentDef& def) {
    const auto list = effects.find("minecraft:damage_protection");
    if (list == effects.end() || !list->is_array()) return;
    for (const json& entry : *list) {
        if (!entry.is_object()) continue;
        const auto effect = entry.find("effect");
        if (effect == entry.end()) continue;
        ProtectionBonus bonus;
        linearOf(*effect, bonus.base, bonus.perLevelAboveFirst);
        if (const auto req = entry.find("requirements"); req != entry.end() && req->is_object()) {
            if (const auto pred = req->find("predicate"); pred != req->end() && pred->is_object()) {
                if (const auto tags = pred->find("tags"); tags != pred->end() && tags->is_array()) {
                    for (const json& t : *tags) {
                        if (!t.is_object() || !t.contains("id") || !t["id"].is_string()) continue;
                        const bool expected = t.value("expected", true);
                        if (!expected) continue;  // (bypasses_invulnerability: not a kind of damage, only a condition)
                        const std::string tag = tagName(t["id"].get<std::string>());
                        if (tag.rfind("is_", 0) == 0) bonus.against = "#" + tag;
                    }
                }
            }
        }
        def.protection.push_back(std::move(bonus));
    }
}

void parseDurability(const json& effects, EnchantmentDef& def) {
    const auto list = effects.find("minecraft:item_damage");
    if (list == effects.end() || !list->is_array()) return;
    for (const json& entry : *list) {
        if (!entry.is_object()) continue;
        const auto effect = entry.find("effect");
        if (effect == entry.end() || !effect->is_object()) continue;
        if (std::string(stripNamespace(effect->value("type", std::string()))) != "remove_binomial") continue;
        const auto chance = effect->find("chance");
        if (chance == effect->end() || !chance->is_object()) continue;
        const auto numerator = chance->find("numerator");
        const auto denominator = chance->find("denominator");
        if (numerator == chance->end() || denominator == chance->end()) continue;
        DurabilityIgnore ignore;
        linearOfValue(*numerator, ignore.numeratorBase, ignore.numeratorPerLevelAboveFirst);
        linearOfValue(*denominator, ignore.denominatorBase, ignore.denominatorPerLevelAboveFirst);
        // The condition that tells the two entries apart: the armor one names #minecraft:enchantable/armor.
        const std::string dumped = entry.dump();
        ignore.armorOnly = dumped.find("enchantable/armor") != std::string::npos;
        def.durability.push_back(ignore);
    }
}

// Every minecraft:attribute effect of an enchantment, wherever it is nested: the top-level minecraft:attributes of respiration,
// aqua affinity and swift sneak, and the minecraft:location_changed of soul speed, whose two attributes sit inside its all_of.
void parseAttributes(const json& node, EnchantmentDef& def) {
    if (node.is_array()) {
        for (const json& entry : node) parseAttributes(entry, def);
        return;
    }
    if (!node.is_object()) return;
    const auto attribute = node.find("attribute");
    const auto amount = node.find("amount");
    const auto operation = node.find("operation");
    if (attribute != node.end() && attribute->is_string() && amount != node.end() && operation != node.end() && operation->is_string()) {
        AttributeBonus bonus;
        bonus.attribute = std::string(stripNamespace(attribute->get<std::string>()));
        bonus.operation = std::string(stripNamespace(operation->get<std::string>()));
        if (amountOf(*amount, bonus.amount)) def.attributeBonuses.push_back(std::move(bonus));
    }
    for (const auto& [key, value] : node.items()) {
        (void)key;
        parseAttributes(value, def);
    }
}

// The plain "add" effects of the data by their key (minecraft:knockback, minecraft:fishing_luck_bonus, minecraft:fishing_time_reduction,
// minecraft:smash_damage_per_fallen_block ...). The requirements an entry may carry are not looked at: the ones Falcon reads are the
// unconditional ones (a weapon's knockback, a rod's luck and lure, a mace's smash). Protection and damage are "add" effects too, and
// are read by parseDamage / parseProtection instead.
void parseEffectAdds(const json& effects, EnchantmentDef& def) {
    for (const auto& [key, value] : effects.items()) {
        if (!value.is_array()) continue;
        for (const json& entry : value) {
            if (!entry.is_object()) continue;
            const auto effect = entry.find("effect");
            if (effect == entry.end() || !effect->is_object()) continue;
            if (std::string(stripNamespace(effect->value("type", std::string()))) != "add") continue;
            const auto amount = effect->find("value");
            if (amount == effect->end()) continue;
            EffectAmount parsed;
            if (!amountOf(*amount, parsed)) continue;
            def.effectAdds[std::string(stripNamespace(key))].push_back(parsed);
        }
    }
}

// The direct-attacker requirements of an explode post_attack entry (Wind Burst): entity_properties on direct_attacker checking
// minecraft:flags.is_flying == false and minecraft:movement.fall_distance.min.
void parseExplodeRequirements(const json& node, ExplodeEffect& out) {
    if (!node.is_object()) return;
    if (const auto entity = node.find("entity"); entity != node.end() && entity->is_string() && entity->get<std::string>() == "direct_attacker") {
        out.directAttacker = true;
    }
    if (const auto flags = node.find("minecraft:flags"); flags != node.end() && flags->is_object()) {
        if (const auto flying = flags->find("is_flying"); flying != flags->end() && flying->is_boolean() && !flying->get<bool>()) out.requiresNotFlying = true;
    }
    if (const auto movement = node.find("minecraft:movement"); movement != node.end() && movement->is_object()) {
        if (const auto fall = movement->find("fall_distance"); fall != movement->end() && fall->is_object()) {
            if (const auto min = fall->find("min"); min != fall->end() && min->is_number()) {
                out.minFallDistance = std::max(out.minFallDistance, min->get<double>());
            }
        }
    }
    if (const auto predicate = node.find("predicate"); predicate != node.end()) parseExplodeRequirements(*predicate, out);
    if (const auto terms = node.find("terms"); terms != node.end() && terms->is_array()) {
        for (const json& term : *terms) parseExplodeRequirements(term, out);
    }
}

std::string holderName(const json& value) {
    if (value.is_string()) return std::string(stripNamespace(value.get<std::string>()));
    if (value.is_object()) return std::string(stripNamespace(value.value("type", std::string())));
    return {};
}

// minecraft:explode (ExplodeEffect): the required radius, block_interaction, particles and sound, plus the optional knockback
// multiplier (a lookup with a linear fallback, or a plain level value), immune block tag and flags.
ExplodeEffect parseExplodeEffect(const json& effect) {
    ExplodeEffect out;
    if (const auto radius = effect.find("radius"); radius != effect.end()) (void)linearAmountOf(*radius, out.radius);
    if (const auto interaction = effect.find("block_interaction"); interaction != effect.end() && interaction->is_string()) {
        out.triggerBlocks = interaction->get<std::string>() == "trigger";
    }
    if (const auto particle = effect.find("small_particle"); particle != effect.end()) out.smallParticle = holderName(*particle);
    if (const auto particle = effect.find("large_particle"); particle != effect.end()) out.largeParticle = holderName(*particle);
    if (const auto sound = effect.find("sound"); sound != effect.end() && sound->is_string()) out.sound = std::string(stripNamespace(sound->get<std::string>()));
    if (const auto immune = effect.find("immune_blocks"); immune != effect.end() && immune->is_string()) out.immuneBlocks = tagName(immune->get<std::string>());
    if (const auto mult = effect.find("knockback_multiplier"); mult != effect.end()) {
        out.hasKnockback = true;
        const bool lookup = mult->is_object() && stripNamespace(mult->value("type", std::string())) == "lookup";
        if (lookup) {
            if (const auto values = mult->find("values"); values != mult->end() && values->is_array()) {
                for (const json& v : *values) {
                    if (v.is_number()) out.knockbackByLevel.push_back(v.get<float>());
                }
            }
            if (const auto fallback = mult->find("fallback"); fallback != mult->end()) (void)linearAmountOf(*fallback, out.knockbackFallback);
        } else {
            (void)linearAmountOf(*mult, out.knockbackFallback);
        }
    }
    out.attributeToUser = effect.value("attribute_to_user", false);
    out.createFire = effect.value("create_fire", false);
    return out;
}

// The effects of one tree: an effect may be an all_of (thorns) or a single one (fire aspect's ignite).
void visitEffects(const json& node, const std::function<void(const json&)>& visit) {
    if (node.is_array()) {
        for (const json& entry : node) visitEffects(entry, visit);
        return;
    }
    if (!node.is_object()) return;
    if (node.contains("type") && node["type"].is_string()) visit(node);
    if (const auto children = node.find("effects"); children != node.end()) visitEffects(*children, visit);
}

// minecraft:post_attack, the two sides Falcon acts on: fire aspect (the attacker's own weapon sets the victim alight) and thorns
// (the victim's armour answers the attacker, for the chance its requirements give).
void parsePostAttack(const json& effects, EnchantmentDef& def) {
    const auto list = effects.find("minecraft:post_attack");
    if (list == effects.end() || !list->is_array()) return;
    for (const json& entry : *list) {
        if (!entry.is_object()) continue;
        const std::string enchanted = entry.value("enchanted", std::string());
        const std::string affected = entry.value("affected", std::string());
        const auto effect = entry.find("effect");
        if (effect == entry.end()) continue;
        if (enchanted == "attacker" && affected == "victim") {
            visitEffects(*effect, [&def](const json& e) {
                if (stripNamespace(e.value("type", std::string())) != "ignite") return;
                if (const auto duration = e.find("duration"); duration != e.end()) (void)linearAmountOf(*duration, def.igniteSeconds);
            });
        } else if (enchanted == "attacker" && affected == "attacker") {
            // Wind Burst: the direct attacker's own explosion after the hit lands.
            visitEffects(*effect, [&def, &entry](const json& e) {
                if (stripNamespace(e.value("type", std::string())) != "explode") return;
                ExplodeEffect parsed = parseExplodeEffect(e);
                if (const auto requirements = entry.find("requirements"); requirements != entry.end()) parseExplodeRequirements(*requirements, parsed);
                def.explode = std::move(parsed);
            });
        } else if (enchanted == "victim" && affected == "attacker") {
            visitEffects(*effect, [&def](const json& e) {
                const std::string type(stripNamespace(e.value("type", std::string())));
                if (type == "damage_entity") {
                    def.thornsMinDamage = number(e, "min_damage", def.thornsMinDamage);
                    def.thornsMaxDamage = number(e, "max_damage", def.thornsMaxDamage);
                } else if (type == "change_item_damage") {
                    def.thornsItemDamage = static_cast<int>(std::lround(static_cast<double>(number(e, "amount", 0.0f))));
                }
            });
            // The chance is the entry's own requirement: minecraft:random_chance over the enchantment's level (0.15 + 0.15 a level).
            const auto requirements = entry.find("requirements");
            if (requirements == entry.end() || !requirements->is_object()) continue;
            const auto chance = requirements->find("chance");
            if (chance == requirements->end()) continue;
            if (chance->is_number()) def.thornsChance.base = chance->get<float>();
            else if (chance->is_object()) {
                if (const auto amount = chance->find("amount"); amount != chance->end()) (void)linearAmountOf(*amount, def.thornsChance);
            }
        }
    }
}

// minecraft:location_changed's replace_disk: the ice frost walker leaves under the player, and how far the disc reaches.
void parseLocationChanged(const json& effects, EnchantmentDef& def) {
    const auto list = effects.find("minecraft:location_changed");
    if (list == effects.end() || !list->is_array()) return;
    for (const json& entry : *list) {
        if (!entry.is_object()) continue;
        const auto effect = entry.find("effect");
        if (effect == entry.end() || !effect->is_object()) continue;
        if (std::string(stripNamespace(effect->value("type", std::string()))) != "replace_disk") continue;
        if (const auto state = effect->find("block_state"); state != effect->end() && state->is_object()) {
            def.freezeBlock = std::string(stripNamespace(state->value("id", std::string())));
        }
        // The radius is a clamped provider: the value inside it is the one a level moves.
        if (const auto radius = effect->find("radius"); radius != effect->end() && radius->is_object()) {
            if (const auto value = radius->find("value"); value != radius->end()) (void)linearAmountOf(*value, def.freezeRadius);
        }
    }
}

void parseEffects(const json& effects, EnchantmentDef& def) {
    if (!effects.is_object()) return;
    parseDamage(effects, def);
    parseProtection(effects, def);
    parseDurability(effects, def);
    parseAttributes(effects, def);
    parseEffectAdds(effects, def);
    parsePostAttack(effects, def);
    parseLocationChanged(effects, def);
    def.preventArmorChange = effects.contains("minecraft:prevent_armor_change");
    def.preventEquipmentDrop = effects.contains("minecraft:prevent_equipment_drop");
    if (const auto attributes = effects.find("minecraft:attributes"); attributes != effects.end() && attributes->is_array()) {
        for (const json& entry : *attributes) {
            if (!entry.is_object()) continue;
            if (stripNamespace(entry.value("attribute", std::string())) != "mining_efficiency") continue;
            const auto amount = entry.find("amount");
            if (amount == entry.end() || !amount->is_object()) continue;
            if (std::string(stripNamespace(amount->value("type", std::string()))) == "levels_squared") {
                // Efficiency: level * level + `added` (the game's LevelsSquared value effect).
                def.miningEfficiencyAdded = number(*amount, "added", 1.0f);
            } else {
                float base = 0.0f, perLevel = 0.0f;
                linearOfValue(*amount, base, perLevel);
                def.miningEfficiencyAdded = perLevel;  // (a linear amount: it is already per level)
            }
        }
    }
    if (const auto repair = effects.find("minecraft:repair_with_xp"); repair != effects.end() && repair->is_array() && !repair->empty()) {
        const json& entry = (*repair)[0];
        if (entry.is_object()) {
            if (const auto effect = entry.find("effect"); effect != entry.end() && effect->is_object()) {
                def.repairWithXpFactor = static_cast<int>(number(*effect, "factor", 0.0f));
            }
        }
    }
}

// The registry's own iteration order (BuiltInRegistries.ENCHANTMENT is alphabetical): a list by id keeps the offers the same
// every time the table opens.
constexpr bool byId(const EnchantmentDef& a, const EnchantmentDef& b) { return a.id < b.id; }

}  // namespace

float DurabilityIgnore::chance(int level) const {
    const float numerator = numeratorBase + numeratorPerLevelAboveFirst * static_cast<float>(level - 1);
    const float denominator = denominatorBase + denominatorPerLevelAboveFirst * static_cast<float>(level - 1);
    if (numerator <= 0.0f || denominator <= 0.0f) return 0.0f;
    return std::min(1.0f, numerator / denominator);
}

float EffectAmount::at(int level) const {
    if (!fraction) return value.at(level);
    const float below = denominator.at(level);
    return below == 0.0f ? 0.0f : numerator.at(level) / below;
}

// The sum of the "add" effects of one key ("knockback", "fishing_luck_bonus", ...) that this enchantment carries.
float EnchantmentDef::effectValue(std::string_view effect, int level) const {
    const auto it = effectAdds.find(std::string(stripNamespace(effect)));
    if (it == effectAdds.end()) return 0.0f;
    float total = 0.0f;
    for (const EffectAmount& amount : it->second) total += amount.at(level);
    return total;
}

bool EnchantmentDef::supports(Item item) const { return std::binary_search(supportedItems.begin(), supportedItems.end(), itemId(item)); }

// ---------------------------------------------------------------------------------------------------------------
// The registry

void EnchantmentRegistry::define(EnchantmentDef def) {
    const auto it = std::find_if(defs_.begin(), defs_.end(), [&](const EnchantmentDef& d) { return d.id == def.id; });
    if (it != defs_.end()) defs_.erase(it);
    defs_.push_back(std::move(def));
    std::sort(defs_.begin(), defs_.end(), byId);
    byId_.clear();
    for (std::size_t i = 0; i < defs_.size(); ++i) byId_[std::string(stripNamespace(defs_[i].id))] = static_cast<int>(i);
    for (EnchantmentDef& d : defs_) applyTags(d);
}

void EnchantmentRegistry::defineTag(const std::string& name, std::vector<std::string> members) {
    std::vector<std::string>& list = enchantmentTags_[tagName(name)];
    for (const std::string& member : members) list.push_back(tagName(member));
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
    for (EnchantmentDef& def : defs_) applyTags(def);  // the flags the tags set
}

void EnchantmentRegistry::applyTags(EnchantmentDef& def) const {
    const std::string name(stripNamespace(def.id));
    def.inEnchantingTable = inTag("in_enchanting_table", name);
    def.curse = inTag("curse", name);
    const auto order = enchantmentTags_.find("tooltip_order");
    if (order == enchantmentTags_.end()) {
        def.tooltipOrder = 1000;
        return;
    }
    const auto at = std::find(order->second.begin(), order->second.end(), name);
    def.tooltipOrder = at == order->second.end() ? 1000 : static_cast<int>(at - order->second.begin());
}

const EnchantmentDef* EnchantmentRegistry::find(std::string_view id) const {
    const auto it = byId_.find(std::string(stripNamespace(id)));
    return it == byId_.end() ? nullptr : &defs_[static_cast<std::size_t>(it->second)];
}

int EnchantmentRegistry::indexOf(std::string_view id) const {
    const auto it = byId_.find(std::string(stripNamespace(id)));
    return it == byId_.end() ? -1 : it->second;
}

const std::string* EnchantmentRegistry::idOf(int index) const {
    if (index < 0 || index >= static_cast<int>(defs_.size())) return nullptr;
    return &defs_[static_cast<std::size_t>(index)].id;
}

void EnchantmentRegistry::defineEntityTag(const std::string& name, std::vector<std::string> members) {
    std::vector<std::string>& list = entityTags_[tagName(name)];
    for (const std::string& member : members) list.push_back(std::string(stripNamespace(member)));
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
}

void EnchantmentRegistry::defineBlockTag(const std::string& name, std::vector<std::string> members) {
    std::vector<std::string>& list = blockTags_[tagName(name)];
    for (const std::string& member : members) list.push_back(std::string(stripNamespace(member)));
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
}

bool EnchantmentRegistry::blockTag(std::string_view tag, std::string_view block) const {
    const auto it = blockTags_.find(tagName(tag));
    if (it == blockTags_.end()) return false;
    const std::string name(stripNamespace(block));
    return std::find(it->second.begin(), it->second.end(), name) != it->second.end();
}

bool EnchantmentRegistry::inTag(std::string_view tag, std::string_view id) const {
    const auto it = enchantmentTags_.find(tagName(tag));
    if (it == enchantmentTags_.end()) return false;
    const std::string name(stripNamespace(id));
    return std::find(it->second.begin(), it->second.end(), name) != it->second.end();
}

bool EnchantmentRegistry::compatible(std::string_view a, std::string_view b) const {
    const std::string nameA(stripNamespace(a)), nameB(stripNamespace(b));
    if (nameA == nameB) return false;
    const EnchantmentDef* first = find(nameA);
    const EnchantmentDef* second = find(nameB);
    if (first == nullptr || second == nullptr) return true;
    if (!first->exclusiveSet.empty() && inTag(first->exclusiveSet, nameB)) return false;
    if (!second->exclusiveSet.empty() && inTag(second->exclusiveSet, nameA)) return false;
    return true;
}

bool EnchantmentRegistry::entityTag(std::string_view tag, std::string_view species) const {
    const auto it = entityTags_.find(tagName(tag));
    if (it == entityTags_.end()) return false;
    const std::string name(species);
    return std::find(it->second.begin(), it->second.end(), name) != it->second.end();
}

std::shared_ptr<const EnchantmentRegistry> EnchantmentRegistry::loadFromGameData(const fs::path& dataRoot, const ItemRegistry& items, std::string& error) {
    auto reg = std::make_shared<EnchantmentRegistry>();
    const fs::path root = dataRoot / "data" / "minecraft" / "enchantment";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no enchantments in " + root.string();
        return nullptr;
    }
    // The tags first: what an enchantment is (the table's own tag, an exclusive set) is a tag, not a field of its file. Every tag
    // of the folder is kept, so an exclusive_set/<group> an enchantment names is there to ask about.
    TagFiles enchantmentFiles;
    enchantmentFiles.load(dataRoot / "data" / "minecraft" / "tags" / "enchantment");
    for (const std::string& name : enchantmentFiles.names()) reg->enchantmentTags_[name] = enchantmentFiles.members(name);
    // The entity type tags that decide what smite and bane of arthropods hit.
    TagFiles entityFiles;
    entityFiles.load(dataRoot / "data" / "minecraft" / "tags" / "entity_type");
    static const char* const kEntityTags[] = {"sensitive_to_smite", "sensitive_to_bane_of_arthropods", "sensitive_to_impaling", "undead", "arthropod", "aquatic"};
    for (const char* tag : kEntityTags) reg->entityTags_[tag] = entityFiles.members(tag);
    // The block tags an explode effect can name (#minecraft:blocks_wind_charge_explosions).
    TagFiles blockFiles;
    blockFiles.load(dataRoot / "data" / "minecraft" / "tags" / "block");
    for (const std::string& name : blockFiles.names()) reg->blockTags_[name] = blockFiles.members(name);

    std::string tagError;
    const ItemTags itemTags = ItemTags::load(dataRoot, items, tagError);

    std::vector<fs::path> files;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file() && it->path().extension() == ".json") files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    for (const fs::path& file : files) {
        const auto doc = readJson(file);
        if (!doc || !doc->is_object()) continue;
        EnchantmentDef def;
        def.id = "minecraft:" + file.stem().string();
        def.maxLevel = std::max(1, doc->value("max_level", 1));
        def.weight = doc->value("weight", 1);
        def.anvilCost = doc->value("anvil_cost", 0);
        if (const auto c = doc->find("min_cost"); c != doc->end()) def.minCost = levelCostOf(*c);
        if (const auto c = doc->find("max_cost"); c != doc->end()) def.maxCost = levelCostOf(*c);
        def.supportedItems = itemSet(doc->contains("supported_items") ? &(*doc)["supported_items"] : nullptr, items, itemTags);
        def.primaryItems = itemSet(doc->contains("primary_items") ? &(*doc)["primary_items"] : nullptr, items, itemTags);
        if (const auto set = doc->find("exclusive_set"); set != doc->end() && set->is_string()) def.exclusiveSet = tagName(set->get<std::string>());
        if (const auto effects = doc->find("effects"); effects != doc->end()) parseEffects(*effects, def);
        reg->defs_.push_back(std::move(def));
    }
    if (reg->defs_.empty()) {
        error = "no enchantment could be read from " + root.string();
        return nullptr;
    }
    std::sort(reg->defs_.begin(), reg->defs_.end(), byId);
    for (std::size_t i = 0; i < reg->defs_.size(); ++i) reg->byId_[std::string(stripNamespace(reg->defs_[i].id))] = static_cast<int>(i);
    for (EnchantmentDef& def : reg->defs_) reg->applyTags(def);
    falcon::log::line("enchantments: %zu read from %s\n", reg->defs_.size(), root.string().c_str());
    return reg;
}

// ---------------------------------------------------------------------------------------------------------------
// The table

int enchantmentCost(std::mt19937& random, int slot, int bookshelves, int enchantability) {
    if (enchantability <= 0) return 0;
    const int shelves = std::clamp(bookshelves, 0, 15);
    std::uniform_int_distribution<int> roll(0, 7), shelf(0, shelves);
    const int base = roll(random) + 1 + (shelves >> 1) + shelf(random);
    if (slot == 0) return std::max(1, base / 3);
    if (slot == 1) return std::max(1, base * 2 / 3 + 1);
    return std::max(base, shelves * 2);
}

std::vector<AppliedEnchantment> availableEnchantments(int level, Item item, const EnchantmentRegistry& registry, bool treasure) {
    std::vector<AppliedEnchantment> out;
    if (item == Item::Air || level <= 0) return out;
    const bool book = itemRegistry().item(item).name == "book";
    for (const EnchantmentDef& def : registry.all()) {
        // EnchantmentHelper.getAvailableEnchantmentResults: the table's own set (no treasure), something the item supports (a
        // book supports them all), and the one level whose cost range holds the power.
        // (#on_random_loot adds the curses, frost walker and mending to it)
        if (!def.inEnchantingTable && !(treasure && (def.curse || def.id == "minecraft:mending" || def.id == "minecraft:frost_walker"))) continue;
        if (!book && !def.supports(item)) continue;
        for (int lvl = def.maxLevel; lvl >= 1; --lvl) {
            if (level >= def.minCost.at(lvl) && level <= def.maxCost.at(lvl)) {
                out.push_back({def.id, lvl});
                break;
            }
        }
    }
    return out;
}

namespace {
// EnchantmentHelper.weightedRandom: a pick by weight from the candidates (null when there are none).
const AppliedEnchantment* weightedPick(const std::vector<AppliedEnchantment>& list, const EnchantmentRegistry& registry, std::mt19937& random) {
    int total = 0;
    for (const AppliedEnchantment& e : list) {
        if (const EnchantmentDef* def = registry.find(e.id)) total += std::max(0, def->weight);
    }
    if (total <= 0) return nullptr;
    std::uniform_int_distribution<int> pick(0, total - 1);
    int roll = pick(random);
    for (const AppliedEnchantment& e : list) {
        const EnchantmentDef* def = registry.find(e.id);
        roll -= def == nullptr ? 0 : std::max(0, def->weight);
        if (roll < 0) return &e;
    }
    return nullptr;
}
}  // namespace

std::vector<AppliedEnchantment> rollEnchantments(int level, Item item, const EnchantmentRegistry& registry, std::mt19937& random, bool treasure) {
    std::vector<AppliedEnchantment> out;
    const ItemType& type = itemRegistry().item(item);
    const int enchantability = item == Item::Air ? 0 : type.enchantability;
    if (enchantability <= 0) return out;
    // EnchantmentHelper.selectEnchantment: the power gains a little of the item's enchantability and a wobble of 15 %.
    std::uniform_int_distribution<int> extra(0, enchantability / 4);
    int power = level + 1 + extra(random) + extra(random);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const float wobble = (unit(random) + unit(random) - 1.0f) * 0.15f;
    power = std::clamp(static_cast<int>(std::lround(static_cast<float>(power) + wobble * static_cast<float>(power))), 1, 1000000);
    std::vector<AppliedEnchantment> candidates = availableEnchantments(power, item, registry, treasure);
    if (candidates.empty()) return out;
    if (const AppliedEnchantment* first = weightedPick(candidates, registry, random)) out.push_back(*first);
    std::uniform_int_distribution<int> fifty(0, 49);
    while (!out.empty() && fifty(random) <= power) {
        // EnchantmentHelper.removeIncompatible: what is not compatible with the last pick (or is the same enchantment) is out.
        const std::string last = out.back().id;
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const AppliedEnchantment& e) { return !registry.compatible(last, e.id); }),
                         candidates.end());
        if (candidates.empty()) break;
        const AppliedEnchantment* next = weightedPick(candidates, registry, random);
        if (next == nullptr) break;
        out.push_back(*next);
        power /= 2;
        if (out.size() >= 8) break;  // (the game cannot give more than one of each, and there are only so many that fit)
    }
    return out;
}

// EnchantmentsByCostWithDifficulty.enchant (the game's mob_spawn_equipment provider), with EnchantmentHelper.selectEnchantment: the cost is a
// number from min_cost (5) up to 5 + 17 times the special multiplier of the place, and the picks are from the enchantments of the
// on_mob_spawn_equipment tag that the item supports, at the level whose cost range holds the power.
std::vector<AppliedEnchantment> rollMobSpawnEnchantments(Item item, float special, const EnchantmentRegistry& registry, std::mt19937& random) {
    std::vector<AppliedEnchantment> out;
    // (the cost is drawn whatever the item is: Mth.randomBetweenInclusive comes first in the game)
    std::uniform_int_distribution<int> costRoll(5, 5 + static_cast<int>(special * 17.0f));
    int power = costRoll(random);
    const int enchantability = item == Item::Air ? 0 : itemRegistry().item(item).enchantability;
    if (enchantability <= 0) return out;  // (an item with no Enchantable component takes nothing)
    std::uniform_int_distribution<int> extra(0, enchantability / 4);
    power += 1 + extra(random) + extra(random);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const float wobble = (unit(random) + unit(random) - 1.0f) * 0.15f;
    power = std::clamp(static_cast<int>(std::lround(static_cast<float>(power) + wobble * static_cast<float>(power))), 1, 1000000);
    std::vector<AppliedEnchantment> candidates;
    for (const EnchantmentDef& def : registry.all()) {
        if (!registry.inTag("on_mob_spawn_equipment", def.id) || !def.supports(item)) continue;
        for (int lvl = def.maxLevel; lvl >= 1; --lvl) {
            if (power >= def.minCost.at(lvl) && power <= def.maxCost.at(lvl)) {
                candidates.push_back({def.id, lvl});
                break;
            }
        }
    }
    if (candidates.empty()) return out;
    if (const AppliedEnchantment* first = weightedPick(candidates, registry, random)) out.push_back(*first);
    std::uniform_int_distribution<int> fifty(0, 49);
    while (!out.empty() && fifty(random) <= power) {
        const std::string last = out.back().id;
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const AppliedEnchantment& e) { return !registry.compatible(last, e.id); }),
                         candidates.end());
        if (candidates.empty()) break;
        const AppliedEnchantment* next = weightedPick(candidates, registry, random);
        if (next == nullptr) break;
        out.push_back(*next);
        power /= 2;
        if (out.size() >= 8) break;
    }
    return out;
}

std::optional<AppliedEnchantment> clueOf(int level, Item item, const EnchantmentRegistry& registry, std::mt19937& random) {
    const std::vector<AppliedEnchantment> list = rollEnchantments(level, item, registry, random);
    if (list.empty()) return std::nullopt;
    std::uniform_int_distribution<std::size_t> pick(0, list.size() - 1);
    return list[pick(random)];
}

namespace {
// EnchantingTableBlock.BOOKSHELF_OFFSETS: the 5 x 5 ring two blocks out, at the table's own level and one above it.
constexpr int kOffsetXZ[5] = {-2, -1, 0, 1, 2};
}  // namespace

int bookshelfPower(const std::function<bool(int dx, int dy, int dz)>& isBookshelf, const std::function<bool(int dx, int dy, int dz)>& isTransparent) {
    int count = 0;
    for (const int dz : kOffsetXZ) {
        for (const int dx : kOffsetXZ) {
            if (std::abs(dx) != 2 && std::abs(dz) != 2) continue;  // the ring, not the middle
            for (const int dy : {0, 1}) {
                if (count >= 15) return 15;
                if (!isBookshelf(dx, dy, dz)) continue;
                if (!isTransparent(dx, dy + 1, dz)) continue;  // EnchantingTableBlock.isValidBookshelf: the cell above the shelf is clear
                ++count;
            }
        }
    }
    return std::min(count, 15);
}

const char* damageKindTag(DamageKind kind) {
    switch (kind) {
        case DamageKind::Fire: return "#is_fire";
        case DamageKind::Explosion: return "#is_explosion";
        case DamageKind::Projectile: return "#is_projectile";
        case DamageKind::Fall: return "#is_fall";
        case DamageKind::OutOfWorld: return "#out_of_world";
        default: return "";
    }
}

float enchantmentAttackBonus(const ItemStack& weapon, std::string_view victim, const EnchantmentRegistry& registry) {
    if (weapon.isEmpty()) return 0.0f;
    float bonus = 0.0f;
    for (const AppliedEnchantment& e : weapon.enchantments) {
        const EnchantmentDef* def = registry.find(e.id);
        if (def == nullptr) continue;
        for (const DamageBonus& d : def->damage) {
            // A requirement on the victim: smite only against the undead, bane of arthropods only against arthropods.
            if (!d.against.empty() && (victim.empty() || !registry.entityTag(d.against, victim))) continue;
            bonus += d.at(e.level);
        }
    }
    return bonus;
}

int enchantmentProtection(const std::vector<ItemStack>& worn, DamageKind kind, const EnchantmentRegistry& registry) {
    // Damage that bypasses invulnerability (the void) is answered by no protection: every entry of the family carries that
    // requirement (DamageTypeTags.BYPASSES_INVULNERABILITY), and plain protection carries nothing else.
    if (kind == DamageKind::OutOfWorld) return 0;
    const std::string tag = damageKindTag(kind);
    int points = 0;
    for (const ItemStack& stack : worn) {
        if (stack.isEmpty()) continue;
        for (const AppliedEnchantment& e : stack.enchantments) {
            const EnchantmentDef* def = registry.find(e.id);
            if (def == nullptr) continue;
            for (const ProtectionBonus& p : def->protection) {
                // The plain protection answers every kind; the others only their own (a fire_protection does nothing against a fall).
                if (!p.against.empty() && p.against != tag) continue;
                points += static_cast<int>(std::lround(p.at(e.level)));
            }
        }
    }
    return points;
}

namespace {
// The attribute modifiers of one item, in the order an AttributeInstance applies them.
struct AttributeTotal {
    float added = 0.0f, multipliedBase = 0.0f, multipliedTotal = 0.0f;
};

void addAttributeModifiers(const ItemStack& stack, std::string_view attribute, const EnchantmentRegistry& registry, AttributeTotal& total) {
    if (stack.isEmpty() || stack.enchantments.empty()) return;
    const std::string wanted(stripNamespace(attribute));
    for (const AppliedEnchantment& e : stack.enchantments) {
        const EnchantmentDef* def = registry.find(e.id);
        if (def == nullptr) continue;
        for (const AttributeBonus& bonus : def->attributeBonuses) {
            if (bonus.attribute != wanted) continue;
            const float amount = bonus.at(e.level);
            if (bonus.operation == "add_value") total.added += amount;
            else if (bonus.operation == "add_multiplied_base") total.multipliedBase += amount;
            else if (bonus.operation == "add_multiplied_total") total.multipliedTotal += amount;
        }
    }
}

float totalOf(const AttributeTotal& total, float base) {
    // AttributeInstance.calculateValue: the added values, then the base once more per add_multiplied_base, then the multiplied total.
    float value = base + total.added + base * total.multipliedBase;
    return value * (1.0f + total.multipliedTotal);
}
}  // namespace

float enchantmentAttribute(const ItemStack& item, std::string_view attribute, float base, const EnchantmentRegistry& registry) {
    AttributeTotal total;
    addAttributeModifiers(item, attribute, registry, total);
    return totalOf(total, base);
}

float enchantmentAttribute(const std::vector<ItemStack>& items, std::string_view attribute, float base, const EnchantmentRegistry& registry) {
    AttributeTotal total;
    for (const ItemStack& item : items) addAttributeModifiers(item, attribute, registry, total);
    return totalOf(total, base);
}

float enchantmentEffectValue(const ItemStack& item, std::string_view effect, const EnchantmentRegistry& registry) {
    return enchantmentEffectValue(std::vector<ItemStack>{item}, effect, registry);
}

float enchantmentEffectValue(const std::vector<ItemStack>& items, std::string_view effect, const EnchantmentRegistry& registry) {
    float total = 0.0f;
    for (const ItemStack& item : items) {
        if (item.isEmpty() || item.enchantments.empty()) continue;
        for (const AppliedEnchantment& e : item.enchantments) {
            if (const EnchantmentDef* def = registry.find(e.id)) total += def->effectValue(effect, e.level);
        }
    }
    return total;
}

float enchantmentIgniteSeconds(const ItemStack& weapon, const EnchantmentRegistry& registry) {
    if (weapon.isEmpty() || weapon.enchantments.empty()) return 0.0f;
    float seconds = 0.0f;
    for (const AppliedEnchantment& e : weapon.enchantments) {
        const EnchantmentDef* def = registry.find(e.id);
        if (def != nullptr) seconds += def->igniteSeconds.at(e.level);
    }
    return seconds;
}

float ExplodeEffect::knockbackAt(int level) const {
    const int lvl = std::max(1, level);
    if (static_cast<std::size_t>(lvl) <= knockbackByLevel.size()) return knockbackByLevel[static_cast<std::size_t>(lvl - 1)];
    return knockbackFallback.at(lvl);
}

std::optional<WindBurstEffect> enchantmentWindBurst(const ItemStack& weapon, const EnchantmentRegistry& registry) {
    if (weapon.isEmpty() || weapon.enchantments.empty()) return std::nullopt;
    for (const AppliedEnchantment& e : weapon.enchantments) {
        if (stripNamespace(e.id) != "wind_burst") continue;
        const EnchantmentDef* def = registry.find(e.id);
        if (def == nullptr || !def->explode.has_value()) return std::nullopt;
        return WindBurstEffect{&*def->explode, e.level};
    }
    return std::nullopt;
}

bool windBurstRequirementsMet(const ExplodeEffect& effect, double fallDistance, bool flying) {
    if (effect.requiresNotFlying && flying) return false;
    return fallDistance >= effect.minFallDistance;
}

TriggerBlast windBurstBlast(const ExplodeEffect& effect, int level, const BlockRegistry& blocks, const EnchantmentRegistry& enchantments) {
    TriggerBlast blast;
    blast.radius = std::max(effect.radius.at(level), 0.0f);
    blast.knockbackMultiplier = effect.knockbackAt(level);
    blast.triggerBlocks = effect.triggerBlocks;
    blast.hasImmuneBlocks = !effect.immuneBlocks.empty();
    if (blast.hasImmuneBlocks) {
        const std::vector<BlockType>& all = blocks.blocks();
        for (std::size_t i = 0; i < all.size(); ++i) {
            if (enchantments.blockTag(effect.immuneBlocks, all[i].name)) blast.immuneBlocks.push_back(static_cast<int>(i));
        }
    }
    return blast;
}

TriggerBlast windChargeBlast(const BlockRegistry& blocks, const EnchantmentRegistry& enchantments) {
    TriggerBlast blast;
    blast.radius = 1.2f;  // (AbstractWindCharge.EXPLOSION_DAMAGE_CALCULATOR: SimpleExplosionDamageCalculator(true, false, 1.22f, ...))
    blast.knockbackMultiplier = 1.22f;
    blast.triggerBlocks = true;
    blast.hasImmuneBlocks = true;
    const std::vector<BlockType>& all = blocks.blocks();
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (enchantments.blockTag("blocks_wind_charge_explosions", all[i].name)) blast.immuneBlocks.push_back(static_cast<int>(i));
    }
    return blast;
}

std::optional<ThornsReply> enchantmentThorns(const ItemStack& armour, const EnchantmentRegistry& registry) {
    if (armour.isEmpty() || armour.enchantments.empty()) return std::nullopt;
    for (const AppliedEnchantment& e : armour.enchantments) {
        const EnchantmentDef* def = registry.find(e.id);
        if (def == nullptr || def->thornsChance.base <= 0.0f) continue;
        ThornsReply reply;
        reply.chance = def->thornsChance.at(e.level);
        reply.minDamage = std::min(def->thornsMinDamage, def->thornsMaxDamage);
        reply.maxDamage = std::max(def->thornsMinDamage, def->thornsMaxDamage);
        reply.itemDamage = def->thornsItemDamage;
        return reply;
    }
    return std::nullopt;
}

std::optional<FrostWalker> enchantmentFrostWalker(const ItemStack& boots, const EnchantmentRegistry& registry) {
    if (boots.isEmpty() || boots.enchantments.empty()) return std::nullopt;
    for (const AppliedEnchantment& e : boots.enchantments) {
        const EnchantmentDef* def = registry.find(e.id);
        if (def == nullptr || def->freezeBlock.empty()) continue;
        FrostWalker frost;
        frost.block = def->freezeBlock;
        frost.radius = def->freezeRadius.at(e.level);
        return frost;
    }
    return std::nullopt;
}

bool enchantmentKeepsArmorOn(const ItemStack& armour, const EnchantmentRegistry& registry) {
    for (const AppliedEnchantment& e : armour.enchantments) {
        if (const EnchantmentDef* def = registry.find(e.id); def != nullptr && def->preventArmorChange) return true;
    }
    return false;
}

bool enchantmentDestroysOnDeath(const ItemStack& item, const EnchantmentRegistry& registry) {
    for (const AppliedEnchantment& e : item.enchantments) {
        if (const EnchantmentDef* def = registry.find(e.id); def != nullptr && def->preventEquipmentDrop) return true;
    }
    return false;
}

float durabilityIgnoreChance(const ItemStack& stack, const EnchantmentRegistry& registry) {
    const int level = enchantmentLevel(stack, "minecraft:unbreaking");
    if (level <= 0) return 0.0f;
    const EnchantmentDef* def = registry.find("minecraft:unbreaking");
    if (def == nullptr) return 0.0f;
    const bool armor = stack.type().armor > 0.0f || stack.type().armorSlot != EquipSlot::None;
    for (const DurabilityIgnore& ignore : def->durability) {
        if (ignore.armorOnly != armor) continue;
        return ignore.chance(level);
    }
    return 0.0f;
}

int enchantmentLevel(const ItemStack& stack, std::string_view id) {
    const std::string name(stripNamespace(id));
    for (const AppliedEnchantment& e : stack.enchantments) {
        if (stripNamespace(e.id) == name) return e.level;
    }
    return 0;
}

void applyEnchantment(ItemStack& stack, const std::string& id, int level) {
    if (stack.isEmpty() || level <= 0) return;
    for (AppliedEnchantment& e : stack.enchantments) {
        if (stripNamespace(e.id) != stripNamespace(id)) continue;
        e.level = std::max(e.level, level);
        return;
    }
    stack.enchantments.push_back({id, level});
}

std::string enchantmentDisplayName(std::string_view id, int level, const Language& language, int maxLevel) {
    const std::string path(stripNamespace(id));
    std::string text = language.get("enchantment.minecraft." + path);
    // Enchantment.getFullname: the numeral is left out only for the first level of an enchantment that has only one.
    if (level != 1 || maxLevel != 1) text += " " + language.get("enchantment.level." + std::to_string(level));
    return text;
}

}  // namespace falcon
