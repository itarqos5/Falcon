#include "falcon/world/loot.hpp"

#include "falcon/game/effect_rules.hpp"
#include "falcon/world/components.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/maps.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/recipes.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace falcon {

using json = nlohmann::json;

namespace {

std::string withoutNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

std::shared_ptr<json> readJson(const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!in) return nullptr;
    auto doc = std::make_shared<json>(json::parse(in, nullptr, /*allow_exceptions=*/false));
    if (doc->is_discarded()) return nullptr;
    return doc;
}

bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// A level-based value (LevelBasedValue): a plain number, or {"type": "minecraft:linear", "base", "per_level_above_first"} read at an
// enchantment's level. LevelBasedValue.Linear.calculate is base + per_level_above_first * (level - 1); a number is the same at any level.
float levelBasedValue(const json& value, int level) {
    if (value.is_number()) return value.get<float>();
    if (!value.is_object()) return 0.0f;
    const std::string type = withoutNamespace(value.value("type", std::string()));
    if (type == "linear") return value.value("base", 0.0f) + value.value("per_level_above_first", 0.0f) * static_cast<float>(level - 1);
    return value.value("value", 0.0f);
}

}  // namespace

struct BlockLoot::Context {
    Block block;
    const ItemStack& tool;
    std::mt19937& random;
    bool openWater = false;  // the fishing hook's own condition (a bobber waiting over open water, or not)
    float luck = 0.0f;       // LootContextParams luck: the luck effect, plus (for fishing) the luck of the sea on the rod
    float explosionRadius = 0.0f;  // LootContextParams.EXPLOSION_RADIUS: 0 unless an explosion broke the block
    const MobLoot* mob = nullptr;  // a mob's death (rollMob): its own state and the blow; null for a block or a fishing hook
    std::array<int, 3> at{};       // where a container is (rollAt): the place location_check is taken from
    const std::function<std::string(int, int, int)>* biomeAt = nullptr;  // the biome of a place (rollAt); null when not asked
    // The level of an enchantment on the tool in hand: what the tables' table_bonus chances and apply_bonus formulas are read by
    // (fortune on a pickaxe, luck of the sea and lure on a rod, looting on a weapon). 0 when the tool has it not, or there is none.
    // A mob's death reads its looting from the killer's weapon instead (LootContext's killer looting: the player's blow).
    [[nodiscard]] int enchantedLevel(const std::string& id) const {
        if (mob != nullptr) return withoutNamespace(id) == "looting" ? mob->looting : 0;
        if (id.empty() || tool.isEmpty() || tool.enchantments.empty()) return 0;
        return enchantmentLevel(tool, id);
    }
    [[nodiscard]] float unit() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(random); }
    [[nodiscard]] int between(int lo, int hi) { return hi <= lo ? lo : std::uniform_int_distribution<int>(lo, hi)(random); }
};

BlockLoot::BlockLoot(std::filesystem::path dataRoot, const BlockRegistry& registry) : root_(std::move(dataRoot)), registry_(registry) {}
BlockLoot::~BlockLoot() = default;

const json* BlockLoot::table(const std::string& blockName) const {
    auto it = tables_.find(blockName);
    if (it == tables_.end()) it = tables_.emplace(blockName, readJson(root_ / "data" / "minecraft" / "loot_table" / "blocks" / (blockName + ".json"))).first;
    return it->second.get();
}

const json* BlockLoot::tableAt(const std::string& path) const {
    auto it = pathTables_.find(path);
    if (it == pathTables_.end()) it = pathTables_.emplace(path, readJson(root_ / "data" / "minecraft" / "loot_table" / (path + ".json"))).first;
    return it->second.get();
}

const json* BlockLoot::predicate(const std::string& id) const {
    const std::string path = withoutNamespace(id);
    auto it = predicates_.find(path);
    if (it == predicates_.end()) it = predicates_.emplace(path, readJson(root_ / "data" / "minecraft" / "predicate" / (path + ".json"))).first;
    return it->second.get();
}

// A number, or {"type": "minecraft:uniform" | "constant" | "binomial", ...}: the whole number it stands for this time.
int BlockLoot::sampleCount(const json& provider, Context& c) const {
    if (provider.is_number()) return static_cast<int>(provider.get<double>());
    if (!provider.is_object()) return 1;
    const std::string type = withoutNamespace(provider.value("type", std::string("constant")));
    const auto number = [&](const char* key, int fallback) {
        const auto it = provider.find(key);
        return it != provider.end() ? sampleCount(*it, c) : fallback;
    };
    if (type == "uniform") return c.between(number("min", 0), number("max", 0));
    if (type == "binomial") {
        const int n = number("n", 1);
        const double p = provider.value("p", 0.5);
        int hits = 0;
        for (int i = 0; i < n; ++i) hits += c.unit() < static_cast<float>(p) ? 1 : 0;
        return hits;
    }
    return number("value", 1);
}

bool BlockLoot::allMet(const json& holder, const char* key, Context& c) const {
    const auto it = holder.find(key);
    return it == holder.end() || met(*it, c);
}

bool BlockLoot::met(const json& condition, Context& c, int depth) const {
    if (depth > 12) return true;
    if (condition.is_string()) {  // the id of a predicate file, such as minecraft:tool/can_shear
        const json* named = predicate(condition.get<std::string>());
        return named == nullptr || met(*named, c, depth + 1);
    }
    if (condition.is_array()) {
        return std::all_of(condition.begin(), condition.end(), [&](const json& term) { return met(term, c, depth + 1); });
    }
    if (!condition.is_object()) return true;
    const std::string type = withoutNamespace(condition.value("type", std::string()));
    if (type == "all_of" || type == "any_of") {
        const auto terms = condition.find("terms");
        if (terms == condition.end() || !terms->is_array()) return true;
        if (type == "all_of") return std::all_of(terms->begin(), terms->end(), [&](const json& t) { return met(t, c, depth + 1); });
        return std::any_of(terms->begin(), terms->end(), [&](const json& t) { return met(t, c, depth + 1); });
    }
    if (type == "inverted") {
        const auto term = condition.find("term");
        return term != condition.end() && !met(*term, c, depth + 1);
    }
    if (type == "random_chance") {
        const auto chance = condition.find("chance");
        const float p = chance == condition.end() ? 1.0f : chance->is_number() ? chance->get<float>() : static_cast<float>(sampleCount(*chance, c));
        return c.unit() < p;
    }
    if (type == "table_bonus") {  // chances by enchantment level (fortune on the block's tool): LootItemRandomChanceWithEnchantedBonusCondition
        const auto chances = condition.find("chances");
        if (chances == condition.end() || !chances->is_array() || chances->empty()) return true;
        const int level = c.enchantedLevel(condition.value("enchantment", std::string()));
        const int last = static_cast<int>(chances->size()) - 1;
        return c.unit() < (*chances)[static_cast<std::size_t>(std::clamp(level, 0, last))].get<float>();
    }
    if (type == "match_block") {
        const auto blocks = condition.find("blocks");
        if (blocks != condition.end()) {
            const std::string name = registry_.type(c.block).name;
            bool found = false;
            if (blocks->is_string()) found = withoutNamespace(blocks->get<std::string>()) == name;
            else if (blocks->is_array()) found = std::any_of(blocks->begin(), blocks->end(), [&](const json& b) { return b.is_string() && withoutNamespace(b.get<std::string>()) == name; });
            if (!found) return false;
        }
        const auto state = condition.find("state");
        if (state != condition.end() && state->is_object()) {
            for (const auto& [key, wanted] : state->items()) {
                const std::string_view have = registry_.get(c.block, key);
                if (wanted.is_string()) {
                    if (have != wanted.get<std::string>()) return false;
                } else if (wanted.is_boolean()) {
                    if (have != (wanted.get<bool>() ? "true" : "false")) return false;
                } else if (wanted.is_object()) {  // {"min": 2, "max": 7}
                    const int value = std::atoi(std::string(have).c_str());
                    if (wanted.contains("min") && value < wanted["min"].get<int>()) return false;
                    if (wanted.contains("max") && value > wanted["max"].get<int>()) return false;
                }
            }
        }
        return true;
    }
    if (type == "match_tool") {
        const auto pred = condition.find("predicate");
        if (pred == condition.end() || !pred->is_object()) return true;
        // The tool's own component predicates. Only the enchantments are kept here (silk touch's whole rule, and the smelts_loot of a
        // kill's equipment): a component Falcon does not copy is not met, as before.
        if (const auto predicates = pred->find("predicates"); predicates != pred->end()) {
            if (!predicates->is_object()) return false;
            bool any = false;
            for (const auto& [key, value] : predicates->items()) {
                if (withoutNamespace(key) != "enchantments" || !value.is_array()) return false;
                for (const json& entry : value) {
                    if (!entry.is_object()) return false;
                    const std::string id = entry.value("enchantments", std::string());
                    if (id.empty() || id.front() == '#') return false;  // an enchantment tag: no registry here resolves it
                    const int level = c.enchantedLevel(id);
                    if (const auto levels = entry.find("levels"); levels != entry.end() && levels->is_object()) {
                        if (levels->contains("min") && level < (*levels)["min"].get<int>()) return false;
                        if (levels->contains("max") && level > (*levels)["max"].get<int>()) return false;
                    } else if (level <= 0) {
                        return false;
                    }
                    any = true;
                }
            }
            if (!any) return false;
        }
        const auto items = pred->find("items");
        if (items == pred->end()) return !c.tool.isEmpty();
        if (c.tool.isEmpty()) return false;
        const std::string tool = c.tool.type().name;
        const auto matches = [&](const std::string& wanted) {
            if (wanted.rfind("#", 0) == 0) {  // the tool tags that block loot asks about
                const std::string tag = withoutNamespace(wanted.substr(1));
                return (tag == "pickaxes" && endsWith(tool, "_pickaxe")) || (tag == "axes" && endsWith(tool, "_axe")) || (tag == "shovels" && endsWith(tool, "_shovel")) ||
                       (tag == "hoes" && endsWith(tool, "_hoe")) || (tag == "swords" && endsWith(tool, "_sword"));
            }
            return withoutNamespace(wanted) == tool;
        };
        if (items->is_string()) return matches(items->get<std::string>());
        if (items->is_array()) return std::any_of(items->begin(), items->end(), [&](const json& i) { return i.is_string() && matches(i.get<std::string>()); });
        return true;
    }
    // LootItemRandomChanceWithEnchantedBonusCondition: the chance at the enchantment's level on the weapon (enchanted_chance, a linear
    // level-based value), or the plain unenchanted_chance when the weapon has none of it.
    if (type == "random_chance_with_enchanted_bonus") {
        const int level = c.enchantedLevel(condition.value("enchantment", std::string()));
        const auto enchanted = condition.find("enchanted_chance");
        const auto unenchanted = condition.find("unenchanted_chance");
        const float chance = level > 0 ? (enchanted != condition.end() ? levelBasedValue(*enchanted, level) : 0.0f)
                                       : (unenchanted != condition.end() ? levelBasedValue(*unenchanted, 0) : 0.0f);
        return c.unit() < chance;
    }
    if (type == "enchantment_active_check") return false;
    // LootItemExplosionCondition: with an explosion's radius, a pool survives one time in the radius; without one it always does.
    if (type == "survives_explosion") return c.explosionRadius <= 0.0f || c.unit() < 1.0f / c.explosionRadius;
    // killed_by_player: the last blow was a player's (LootContextParams.LAST_DAMAGE_PLAYER). A block has no killer.
    if (type == "killed_by_player") return c.mob == nullptr || c.mob->killedByPlayer;
    // A mob's death: the dying mob and its killer, as the entity table names them.
    if (type == "entity_properties" && c.mob != nullptr) return entityMet(condition, c);
    if (type == "damage_source_properties") {  // the blow: its tags, its attacker and its direct attacker (DamageSourcePredicate)
        if (c.mob == nullptr) return true;
        const auto pred = condition.find("predicate");
        return pred == condition.end() || damageMet(*pred, c);
    }
    // The fishing hook's own condition (gameplay/fishing rolls its treasure only when the bobber waits over open water).
    if (type == "entity_properties") {
        const auto pred = condition.find("predicate");
        if (pred != condition.end() && pred->is_object()) {
            for (const auto& [key, value] : pred->items()) {
                if (key.find("fishing_hook") != std::string::npos && value.is_object() && value.contains("in_open_water")) {
                    return c.openWater == value["in_open_water"].get<bool>();
                }
            }
        }
        return true;
    }
    // LocationCheck: the biome at the place (the container's, offset by offsetX/Y/Z). Only a predicate that is just a biome, or a list of them
    // or a #tag of them, is read here (the chests' music discs and camp maps); every other place check stays unknown and is taken as met.
    if (type == "location_check") {
        const auto pred = condition.find("predicate");
        if (c.biomeAt == nullptr || !*c.biomeAt || pred == condition.end() || !pred->is_object() || pred->size() != 1 || !pred->contains("biomes")) return true;
        const int x = c.at[0] + condition.value("offsetX", 0);
        const int y = c.at[1] + condition.value("offsetY", 0);
        const int z = c.at[2] + condition.value("offsetZ", 0);
        const std::string here = (*c.biomeAt)(x, y, z);
        if (here.empty()) return true;
        const auto named = [&](const std::string& wanted) {
            if (!wanted.empty() && wanted.front() == '#') {  // a biome tag: #minecraft:is_overworld
                for (const std::string& value : tagValues("worldgen/biome", withoutNamespace(wanted.substr(1)))) {
                    if (withoutNamespace(value) == withoutNamespace(here)) return true;
                }
                return false;
            }
            return withoutNamespace(wanted) == withoutNamespace(here);
        };
        const json& biomes = (*pred)["biomes"];
        if (biomes.is_string()) return named(biomes.get<std::string>());
        if (biomes.is_array()) return std::any_of(biomes.begin(), biomes.end(), [&](const json& b) { return b.is_string() && named(b.get<std::string>()); });
        return true;
    }
    return true;  // survives_explosion, and what is not known
}

void BlockLoot::applyModifiers(const json& modifiers, Context& c, ItemStack& stack) const {
    // The jar's tables give an entry's functions either as a list or as one function on its own ("modifier": {...}: 724 of them in the block
    // tables, the large fern's set_count among them), so one function is taken as a list of one.
    if (modifiers.is_object()) {
        applyModifiers(json::array({modifiers}), c, stack);
        return;
    }
    if (!modifiers.is_array()) return;
    for (const json& m : modifiers) {
        if (!m.is_object() || !allMet(m, "condition", c)) continue;
        const std::string type = withoutNamespace(m.value("type", std::string()));
        if (type == "set_count") {
            const auto count = m.find("count");
            if (count == m.end()) continue;
            const int n = sampleCount(*count, c);
            stack.count = m.value("add", false) ? stack.count + n : n;
        } else if (type == "limit_count") {
            if (const auto limit = m.find("limit"); limit != m.end() && limit->is_object()) {
                if (limit->contains("min")) stack.count = std::max(stack.count, sampleCount((*limit)["min"], c));
                if (limit->contains("max")) stack.count = std::min(stack.count, sampleCount((*limit)["max"], c));
            }
        } else if (type == "set_enchantments") {  // EnchantWithLevelsFunction's list: each enchantment listed at its level (a book becomes an enchanted book)
            const auto listed = m.find("enchantments");
            if (listed == m.end() || !listed->is_object()) continue;
            std::vector<AppliedEnchantment> picked;
            for (const auto& [id, level] : listed->items()) {
                const int n = sampleCount(level, c);
                if (n > 0) picked.push_back({id, n});
            }
            if (picked.empty()) continue;
            if (stack.type().name == "book") {
                if (const auto enchanted = itemRegistry().find("enchanted_book")) stack = ItemStack(*enchanted, stack.count);
            }
            stack.enchantments = std::move(picked);
        } else if (type == "copy_state") {  // CopyBlockState: the listed properties of the block broken, kept on the item as its block_state (a beehive's honey level)
            if (c.block == Block::Air || withoutNamespace(m.value("block", std::string())) != registry_.type(c.block).name) continue;
            const auto props = m.find("properties");
            if (props == m.end() || !props->is_array()) continue;
            std::string pairs;
            for (const json& prop : *props) {
                if (!prop.is_string()) continue;
                const std::string value(registry_.get(c.block, prop.get<std::string>()));
                if (value.empty()) continue;
                pairs += (pairs.empty() ? "" : ",") + prop.get<std::string>() + ":\"" + value + "\"";
            }
            if (!pairs.empty()) stack.components = withComponent(stack.components, "block_state", "{" + pairs + "}");
        } else if (type == "furnace_smelt") {  // FurnaceSmeltFunction: what a furnace would cook the stack into (a burning kill's meat), the count kept
            if (recipes_ == nullptr) continue;
            if (const CookingRecipe* recipe = recipes_->findCooking(CookingKind::Smelting, stack); recipe != nullptr) {
                const int n = stack.count;
                stack = recipe->result;
                stack.count = n;
            }
        } else if (type == "explosion_decay") {  // ApplyExplosionDecay: each item of the stack survives one time in the radius of the explosion
            if (c.explosionRadius > 0.0f) {
                int kept = 0;
                for (int i = 0; i < stack.count; ++i) kept += c.unit() < 1.0f / c.explosionRadius ? 1 : 0;
                stack.count = kept;
            }
        } else if (type == "set_damage") {  // junk fished out of the water: worn boots, a worn rod
            const auto damage = m.find("damage");
            if (damage == m.end() || !stack.isDamageable()) continue;
            float fraction = 0.0f;  // how much of the item's wear is gone (a float provider: uniform, constant ...)
            if (damage->is_number()) {
                fraction = damage->get<float>();
            } else if (damage->is_object()) {
                const auto number = [&](const char* key, double fallback) {
                    const auto it = damage->find(key);
                    return it != damage->end() && it->is_number() ? it->get<double>() : fallback;
                };
                const std::string provider = withoutNamespace(damage->value("type", std::string("constant")));
                fraction = provider == "uniform" ? static_cast<float>(number("min", 0.0) + static_cast<double>(c.unit()) * (number("max", 0.0) - number("min", 0.0)))
                                                 : static_cast<float>(number("value", 0.0));
            }
            stack.damage = static_cast<int>(std::lround(static_cast<double>(fraction) * static_cast<double>(stack.maxDamage())));
        } else if ((type == "enchant_with_levels" || type == "enchant_randomly") && enchantments_ != nullptr) {
            const json options = m.contains("options") ? m["options"] : json();
            std::vector<AppliedEnchantment> picked;
            if (type == "enchant_with_levels") {
                const auto levels = m.find("levels");
                picked = rollEnchantments(levels != m.end() ? sampleCount(*levels, c) : 30, stack.item, *enchantments_, c.random, true);
            } else {
                // EnchantRandomlyFunction: one enchantment of the options that goes on the item, at any of its levels.
                std::vector<const EnchantmentDef*> fit;
                const bool book = stack.type().name == "book";
                for (const EnchantmentDef& def : enchantments_->all()) {
                    bool wanted = !options.is_string() || options.get<std::string>().starts_with("#") || options.get<std::string>() == def.id;
                    if (options.is_array()) wanted = std::find(options.begin(), options.end(), def.id) != options.end();
                    if (wanted && (book || def.supports(stack.item))) fit.push_back(&def);
                }
                if (!fit.empty()) {
                    const EnchantmentDef& def = *fit[static_cast<std::size_t>(c.between(0, static_cast<int>(fit.size()) - 1))];
                    picked.push_back({def.id, c.between(1, def.maxLevel)});
                }
            }
            if (!picked.empty()) {
                if (stack.type().name == "book") {  // (an enchanted book is its own item)
                    if (const auto enchanted = itemRegistry().find("enchanted_book")) stack = ItemStack(*enchanted, stack.count);
                }
                stack.enchantments = std::move(picked);
            }
        } else if (type == "apply_bonus") {  // the fortune and looting formulas of the tables
            const std::string formula = withoutNamespace(m.value("formula", std::string()));
            const int level = c.enchantedLevel(m.value("enchantment", std::string()));
            const json parameters = m.contains("parameters") && m["parameters"].is_object() ? m["parameters"] : json::object();
            if (formula == "binomial_with_bonus_count") {
                // extra + level trials, each adding one at `probability` (ApplyBonusCount.binomialWithBonusCount).
                const int extra = parameters.value("extra", 0);
                const float probability = parameters.value("probability", 0.5f);
                for (int i = 0; i < extra + level; ++i) stack.count += c.unit() < probability ? 1 : 0;
            } else if (formula == "uniform_bonus_count") {
                // count += nextInt(bonusMultiplier * level + 1) (ApplyBonusCount.uniformBonusCount; the data keys the multiplier "bonusMultiplier").
                const double multiplier = parameters.contains("bonusMultiplier") && parameters["bonusMultiplier"].is_number() ? parameters["bonusMultiplier"].get<double>()
                                                                                                                            : parameters.value("multiplier", 1.0);
                stack.count += c.between(0, static_cast<int>(std::lround(multiplier * static_cast<double>(level))));
            } else if (formula == "ore_drops") {
                // An ore at level 0 gives what it gives; each level doubles the most it can (ApplyBonusCount.oreDrops:
                // count *= 1 + max(0, nextInt(level + 2) - 1)).
                if (level > 0) stack.count *= 1 + std::max(0, c.between(0, level + 1) - 1);
            }
        }
        else if (type == "enchanted_count_increase") {
            // EnchantedCountIncreaseFunction.run: each level of the enchantment on the weapon adds the count (a float provider, rounded), and the
            // stack is cut to the limit when it has one (a limit of 0 means none).
            const int level = c.enchantedLevel(m.value("enchantment", std::string()));
            if (level == 0) continue;
            const auto count = m.find("count");
            float n = 0.0f;
            if (count != m.end() && count->is_number()) {
                n = count->get<float>();
            } else if (count != m.end() && count->is_object()) {
                const std::string provider = withoutNamespace(count->value("type", std::string("constant")));
                const auto number = [&](const char* key, float fallback) { return count->value(key, fallback); };
                n = provider == "uniform" ? number("min", 0.0f) + c.unit() * (number("max", 0.0f) - number("min", 0.0f)) : number("value", 0.0f);
            }
            stack.count += static_cast<int>(std::lround(static_cast<double>(level) * static_cast<double>(n)));
            const int limit = m.value("limit", 0);
            if (limit > 0 && stack.count > limit) stack.count = limit;
        }
        else if (type == "set_potion") {  // the brewed bottles of a chest, a fishing catch's water bottle
            if (const std::string potion = withoutNamespace(m.value("id", std::string())); !potion.empty()) {
                stack.potion = makePotionContents(potion);
                if (!stack.potion.isEmpty()) stack.tintColor = stack.potion.color;
            }
        } else if (type == "set_stew_effect") {  // one of the listed effects, for a number of seconds
            const auto effects = m.find("effects");
            if (effects == m.end() || !effects->is_array() || effects->empty()) continue;
            const json& picked = (*effects)[static_cast<std::size_t>(c.between(0, static_cast<int>(effects->size()) - 1))];
            const std::string id = picked.value("type", std::string());
            const auto length = picked.find("duration");
            const int seconds = length != picked.end() ? sampleCount(*length, c) : 8;
            stack.components = withComponent(stack.components, "suspicious_stew_effects", "[{duration:" + std::to_string(id == "minecraft:saturation" ? seconds : seconds * 20) + ",id:\"" + id + "\"}]");
        } else if (type == "set_ominous_bottle_amplifier") {
            if (const auto amplifier = m.find("amplifier"); amplifier != m.end()) {
                stack.components = withComponent(stack.components, "ominous_bottle_amplifier", std::to_string(std::clamp(sampleCount(*amplifier, c), 0, 4)));
            }
        } else if (type == "set_instrument") {  // one of the four calls a horn found in the world may blow
            static constexpr const char* kCalls[4] = {"ponder", "sing", "seek", "feel"};
            stack.components = withComponent(stack.components, "instrument", std::string("\"minecraft:") + kCalls[c.between(0, 3)] + "_goat_horn\"");
        } else if (type == "exploration_map") {  // ExplorationMapFunction: the stack is marked, and GameSession makes it the map once it is in the pack
            stack.components = withComponent(stack.components, "map_exploration",
                                             explorationMapMarker(m.value("destination", std::string()), withoutNamespace(m.value("decoration", std::string("mansion"))),
                                                                  m.value("zoom", 2), m.value("search_radius", 50)));
        } else if (type == "set_name" && !componentValue(stack.components, "map_exploration").empty()) {  // SetNameFunction on a map: its translated name
            const auto name = m.find("name");
            if (name != m.end() && name->is_object() && name->value("translate", std::string()).size() > 0) {
                stack.components = withComponent(stack.components, "map_name", "\"" + name->value("translate", std::string()) + "\"");
            }
        } else if (type == "set_components") {
            if (const auto components = m.find("components"); components != m.end() && components->is_object()) {
                for (const auto& [key, value] : components->items()) stack.components = withComponent(stack.components, withoutNamespace(key), value.dump());
            }
        }
        // explosion_decay: nothing to do here; copy_components: the block's own data goes onto the drop where the block is broken
    }
}

void BlockLoot::runEntry(const json& entry, Context& c, std::vector<ItemStack>& out, bool conditionsChecked, int depth) const {
    if (!entry.is_object() || (!conditionsChecked && !allMet(entry, "condition", c))) return;  // (a condition with a chance in it is rolled once, by whoever checks it first)
    const std::string type = withoutNamespace(entry.value("type", std::string()));
    const auto children = entry.find("children");
    if (type == "alternatives") {  // the first child whose conditions hold
        if (children == entry.end() || !children->is_array()) return;
        for (const json& child : *children) {
            if (child.is_object() && allMet(child, "condition", c)) {
                runEntry(child, c, out, true, depth);
                return;
            }
        }
    } else if (type == "group") {
        if (children != entry.end() && children->is_array()) {
            for (const json& child : *children) runEntry(child, c, out, false, depth);
        }
    } else if (type == "sequence") {
        if (children != entry.end() && children->is_array()) {
            for (const json& child : *children) {
                if (!child.is_object() || !allMet(child, "condition", c)) return;
                runEntry(child, c, out, true, depth);
            }
        }
    } else if (type == "loot_table") {  // a table that rolls another (the fishing table rolls its fish, junk and treasure ones)
        const json* nested = depth > 8 ? nullptr : tableAt(withoutNamespace(entry.value("value", std::string())));
        if (nested != nullptr) runPools(*nested, c, out, depth + 1);
    } else if (type == "tag") {  // TagEntry: an expanded tag gives one of its items (a pool's entry for each, all weighted alike), else all of them
        std::string name = entry.value("items", std::string());
        if (!name.empty() && name.front() == '#') name.erase(0, 1);
        const std::vector<std::string>& names = tagValues("item", withoutNamespace(name));
        if (names.empty()) return;
        const bool expand = entry.value("expand", false);
        const std::size_t first = expand ? static_cast<std::size_t>(c.between(0, static_cast<int>(names.size()) - 1)) : 0;
        const std::size_t last = expand ? first + 1 : names.size();
        for (std::size_t i = first; i < last; ++i) {
            if (const auto item = itemRegistry().find(names[i]); item && *item != Item::Air) out.push_back(ItemStack(*item, 1));
        }
    } else if (type == "item") {
        const auto item = itemRegistry().find(entry.value("name", std::string()));
        if (!item || *item == Item::Air) return;
        ItemStack stack(*item, 1);
        if (const auto modifiers = entry.find("modifier"); modifiers != entry.end()) applyModifiers(*modifiers, c, stack);
        if (stack.count > 0) out.push_back(std::move(stack));
    }
    // empty, tag, dynamic: nothing a bare block (or a fishing hook) gives
}

// The pools of a loot table, rolled: each entry that is picked by weight (luck weighing in) and run.
void BlockLoot::runPools(const json& doc, Context& c, std::vector<ItemStack>& out, int depth) const {
    if (!doc.is_object()) return;
    const auto pools = doc.find("pools");
    if (pools == doc.end() || !pools->is_array()) return;
    for (const json& pool : *pools) {
        if (!pool.is_object() || !allMet(pool, "condition", c)) continue;
        const auto entries = pool.find("entries");
        if (entries == pool.end() || !entries->is_array()) continue;
        const auto rolls = pool.find("rolls");
        const int count = rolls == pool.end() ? 1 : sampleCount(*rolls, c);
        for (int roll = 0; roll < count; ++roll) {
            if (entries->size() == 1) {
                runEntry((*entries)[0], c, out, false, depth);
                continue;
            }
            // Several entries: each roll picks one by weight (among those whose conditions hold). The weight is the entry's own plus luck * its quality
            // (LootPoolEntryContainer.getWeight), and an entry that ends up at 0 is never picked.
            std::vector<const json*> candidates;
            int total = 0;
            for (const json& entry : *entries) {
                if (!entry.is_object() || !allMet(entry, "condition", c)) continue;
                const int weight = lootEntryWeight(entry.value("weight", 1), entry.value("quality", 0), c.luck);
                if (weight <= 0) continue;
                candidates.push_back(&entry);
                total += weight;
            }
            if (candidates.empty()) continue;
            int pick = c.between(0, total - 1);
            for (const json* entry : candidates) {
                pick -= lootEntryWeight(entry->value("weight", 1), entry->value("quality", 0), c.luck);
                if (pick < 0) {
                    runEntry(*entry, c, out, true, depth);
                    break;
                }
            }
        }
    }
}

std::vector<ItemStack> BlockLoot::drops(Block block, const ItemStack& tool, std::mt19937& random, float luck, float explosionRadius) const {
    std::vector<ItemStack> out;
    const json* doc = table(registry_.type(block).name);
    if (doc == nullptr && registry_.type(block).name.find(':') != std::string::npos) {  // a mod's block has no table here: it drops its own item (a tool, when it needs one)
        const Item own = itemRegistry().itemOfBlock(registry_.state(block).block);
        if (own != Item::Air && (!registry_.state(block).has(kStateRequiresTool) || !tool.isEmpty())) out.push_back(ItemStack(own, 1));
        return out;
    }
    Context c{block, tool, random};
    c.luck = luck;
    c.explosionRadius = explosionRadius;
    if (doc != nullptr) runPools(*doc, c, out, 0);
    return out;
}

// A table asked for by its path: the game's fishing table and the fish, junk and treasure tables it rolls.
std::vector<ItemStack> BlockLoot::roll(const std::string& path, std::mt19937& random, float luck, bool openWater, const ItemStack& tool) const {
    std::vector<ItemStack> out;
    const json* doc = tableAt(path);
    if (doc == nullptr) return out;
    Context c{Block::Air, tool, random};
    c.luck = luck;
    c.openWater = openWater;
    runPools(*doc, c, out, 1);
    return out;
}

std::vector<ItemStack> BlockLoot::rollAt(const std::string& path, std::mt19937& random, const std::array<int, 3>& at,
                                         const std::function<std::string(int, int, int)>& biomeAt) const {
    std::vector<ItemStack> out;
    const json* doc = tableAt(path);
    if (doc == nullptr) return out;
    const ItemStack none;  // (a container's table has no tool: the tool's own conditions are not met)
    Context c{Block::Air, none, random};
    c.at = at;
    c.biomeAt = biomeAt ? &biomeAt : nullptr;
    runPools(*doc, c, out, 1);
    return out;
}

// The entity_type of a predicate object, with or without its namespace ("minecraft:entity_type"), or null.
static const json* entityTypeOf(const json& predicate) {
    if (!predicate.is_object()) return nullptr;
    auto it = predicate.find("minecraft:entity_type");
    if (it == predicate.end()) it = predicate.find("entity_type");
    return it == predicate.end() ? nullptr : &*it;
}

bool BlockLoot::typeMatches(const json& want, const std::string& type) const {
    if (type.empty()) return false;
    if (want.is_array()) return std::any_of(want.begin(), want.end(), [&](const json& w) { return typeMatches(w, type); });
    if (!want.is_string()) return false;
    const std::string wanted = want.get<std::string>();
    if (!wanted.empty() && wanted.front() == '#') {  // an entity type tag: #minecraft:skeletons
        for (const std::string& value : tagValues("entity_type", withoutNamespace(wanted.substr(1)))) {
            if (withoutNamespace(value) == type) return true;
        }
        return false;
    }
    return withoutNamespace(wanted) == type;
}

// The tag's names, the tags it lists expanded (data/minecraft/tags/<registry>/<name>.json). Read once and kept.
const std::vector<std::string>& BlockLoot::tagValues(const std::string& registry, const std::string& name, int depth) const {
    const std::string key = registry + "/" + name;
    if (const auto it = tagCache_.find(key); it != tagCache_.end()) return it->second;
    std::vector<std::string> values;
    if (depth <= 8) {
        if (const std::shared_ptr<json> doc = readJson(root_ / "data" / "minecraft" / "tags" / registry / (name + ".json")); doc && doc->is_object()) {
            const auto list = doc->find("values");
            if (list != doc->end() && list->is_array()) {
                for (const json& v : *list) {
                    if (!v.is_string()) continue;  // (an object is a tag entry with its own "required" flag: it is not read here)
                    const std::string value = v.get<std::string>();
                    if (!value.empty() && value.front() == '#') {
                        const std::vector<std::string>& nested = tagValues(registry, withoutNamespace(value.substr(1)), depth + 1);
                        values.insert(values.end(), nested.begin(), nested.end());
                    } else {
                        values.push_back(value);
                    }
                }
            }
        }
    }
    return tagCache_.emplace(key, std::move(values)).first->second;
}

// entity_properties in a mob's table. "this" is the dying mob; "attacker" is the entity that dealt the blow (the player, a skeleton, a frog) and
// "direct_attacker" the one that carried it (the player's arrow's owner is "attacker", the arrow "direct_attacker"). Falcon tracks the dying mob's
// fields and the attackers' types, frog variants and the smelts_loot of a weapon; any other predicate on them is not met.
bool BlockLoot::entityMet(const json& condition, Context& c) const {
    const MobLoot& mob = *c.mob;
    const std::string who = condition.value("entity", std::string("this"));
    const bool self = who == "this";
    const std::string kind = self ? mob.entity : who == "direct_attacker" ? withoutNamespace(mob.directAttacker) : withoutNamespace(mob.attacker);
    const std::string variant = self ? mob.frogVariant : who == "attacker" ? mob.attackerVariant : std::string();
    const auto pred = condition.find("predicate");
    if (kind.empty()) return false;  // (the blow had no such entity)
    if (pred == condition.end() || !pred->is_object()) return true;
    for (const auto& [key, value] : pred->items()) {
        const std::string name = withoutNamespace(key);
        if (name == "entity_type") {
            if (!typeMatches(value, kind)) return false;
        } else if (name == "flags") {  // EntityFlagsPredicate: is_baby and is_on_fire are the dying mob's
            if (!value.is_object()) return false;
            for (const auto& [flag, want] : value.items()) {
                bool has = false;
                if (flag == "is_baby") has = self && mob.baby;
                else if (flag == "is_on_fire") has = self && mob.onFire;
                else return false;
                if (!want.is_boolean() || has != want.get<bool>()) return false;
            }
        } else if (name == "vehicle") {  // the entity it rides (a chicken under a baby zombie, a zombie horse, a camel husk)
            const json* type = entityTypeOf(value);
            if (!self || type == nullptr || !typeMatches(*type, mob.vehicle)) return false;
        } else if (name == "components") {  // the component predicates of a sheep's colour and a frog's climate
            if (!value.is_object()) return false;
            for (const auto& [component, want] : value.items()) {
                const std::string name2 = withoutNamespace(component);
                std::string have;
                if (name2 == "sheep/color" && self) have = mob.sheepColour;
                else if (name2 == "mooshroom/variant" && self) have = mob.mooshroomVariant;
                else if (name2 == "chicken/variant" && self) have = mob.chickenVariant;
                else if (name2 == "frog/variant") have = variant;
                else return false;
                // (a variant is written with its namespace in some tables: "minecraft:warm"; a colour without one)
                if (!want.is_string() || have != withoutNamespace(want.get<std::string>())) return false;
            }
        } else if (name == "type_specific/sheep") {  // SheepPredicate: sheared (and its colour, above)
            if (!self || !value.is_object()) return false;
            if (const auto sheared = value.find("sheared"); sheared != value.end() && (!sheared->is_boolean() || sheared->get<bool>() != mob.sheared)) return false;
        } else if (name == "type_specific/cube_mob") {  // the size of a slime or a magma cube: one number, or a {min, max} range
            if (!self || !value.is_object()) return false;
            if (const auto s = value.find("size"); s != value.end()) {
                if (s->is_number()) {
                    if (s->get<int>() != mob.size) return false;
                } else if (s->is_object()) {
                    if (mob.size < s->value("min", 0) || mob.size > s->value("max", 1 << 30)) return false;
                }
            }
        } else if (name == "type_specific/raider") {  // RaiderPredicate: is_captain (a raid's leader, who drops the ominous bottle)
            if (!self || !value.is_object()) return false;
            if (const auto captain = value.find("is_captain"); captain != value.end() && (!captain->is_boolean() || captain->get<bool>() != mob.captain)) return false;
        } else if (name == "equipment") {  // the killer's weapon: its enchantments must hold smelts_loot (the tables' furnace_smelt of a smelting weapon)
            if (self || !value.is_object()) return false;
            const auto hand = value.find("mainhand");
            if (hand == value.end() || !hand->is_object()) return false;
            const auto preds = hand->find("predicates");
            if (preds == hand->end() || !preds->is_object()) return false;
            const auto enchants = preds->find("minecraft:enchantments");
            bool smelts = false;
            if (enchants != preds->end() && enchants->is_array()) {
                for (const json& e : *enchants) smelts = smelts || (e.is_object() && e.value("enchantments", std::string()) == "#minecraft:smelts_loot");
            }
            if (!smelts || !mob.smeltingWeapon) return false;
        } else {  // (a predicate Falcon does not track, the fishing hook's among them, is not met)
            return false;
        }
    }
    return true;
}

// damage_source_properties: the blow's tags, the attacker (source_entity) and the direct attacker (direct_entity).
bool BlockLoot::damageMet(const json& predicate, Context& c) const {
    const MobLoot& mob = *c.mob;
    if (!predicate.is_object()) return true;
    for (const auto& [key, value] : predicate.items()) {
        const std::string name = withoutNamespace(key);
        if (name == "tags") {  // each tag (#minecraft:is_projectile) is there, or not, as expected
            if (!value.is_array()) return false;
            for (const json& t : value) {
                if (!t.is_object()) return false;
                std::string id = t.value("id", std::string());
                if (!id.empty() && id.front() == '#') id.erase(0, 1);
                const bool has = std::find(mob.damageTags.begin(), mob.damageTags.end(), withoutNamespace(id)) != mob.damageTags.end();
                if (has != t.value("expected", true)) return false;
            }
        } else if (name == "source_entity") {  // the attacker: its type, and a frog's climate
            if (mob.attacker.empty() || !value.is_object()) return false;
            if (const json* type = entityTypeOf(value); type != nullptr && !typeMatches(*type, mob.attacker)) return false;
            if (const auto comps = value.find("minecraft:components"); comps != value.end()) {
                if (!comps->is_object()) return false;
                for (const auto& [component, want] : comps->items()) {
                    if (withoutNamespace(component) != "frog/variant" || !want.is_string() || withoutNamespace(want.get<std::string>()) != mob.attackerVariant) return false;
                }
            }
        } else if (name == "direct_entity") {  // the arrow, the fireball ...
            if (mob.directAttacker.empty() || !value.is_object()) return false;
            if (const json* type = entityTypeOf(value); type != nullptr && !typeMatches(*type, mob.directAttacker)) return false;
        } else {
            return false;
        }
    }
    return true;
}

// A mob's death: the entity table (entities/<entity>, shearing/sheep, charged_creeper/root ...) rolled with the dying mob and its blow.
std::vector<ItemStack> BlockLoot::rollMob(const std::string& path, const MobLoot& mob, std::mt19937& random) const {
    std::vector<ItemStack> out;
    const json* doc = tableAt(path);
    if (doc == nullptr) return out;
    static const ItemStack kNoTool;
    Context c{Block::Air, kNoTool, random};
    c.mob = &mob;
    runPools(*doc, c, out, 1);
    return out;
}

}  // namespace falcon
