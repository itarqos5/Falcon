// /compute (ComputeCommand): works out a number provider (data/minecraft/context_{int,float}_provider, or one written out in the
// command) and says what it gave. The providers are those of net.minecraft.world.level.storage.loot.providers.number.

#include "command_runner.hpp"

#include "falcon/game/snbt.hpp"
#include "falcon/worldgen/data_ids.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace falcon {

namespace {

using Json = nlohmann::json;

// Java's exact arithmetic: what does not fit is an error, not a wrap.
std::int32_t whole(std::int64_t value) {
    if (value < std::numeric_limits<std::int32_t>::min() || value > std::numeric_limits<std::int32_t>::max()) throw std::runtime_error("integer overflow");
    return static_cast<std::int32_t>(value);
}
std::int32_t whole(double value) {
    if (!std::isfinite(value)) throw std::runtime_error("not a finite number");
    return whole(static_cast<std::int64_t>(std::clamp(value, -1e18, 1e18)));
}

// A data file an id names; nothing outside the namespace's folder.
std::filesystem::path providerFile(const std::filesystem::path& root, const std::string& folder, const std::string& id) {
    if (id.find("..") != std::string::npos) return {};
    return worldgen::dataFile(root / "data", folder, id);
}

}  // namespace

Json CommandRunner::jsonOfNbt(const NbtTag& tag) {
    if (tag.type == NbtTag::Type::Compound) {
        Json out = Json::object();
        for (const auto& [key, value] : tag.fields) out[key] = jsonOfNbt(value);
        return out;
    }
    if (tag.type == NbtTag::Type::List) {
        Json out = Json::array();
        for (const NbtTag& value : tag.items) out.push_back(jsonOfNbt(value));
        return out;
    }
    if (tag.type == NbtTag::Type::String) return tag.text;
    if (tag.isInteger()) return tag.integer;
    return tag.real;
}

struct ComputeContext {
    CommandRunner& run;
    std::optional<std::array<int, 3>> block;  // the block context
    std::string entity;                       // the entity context's score holder
    int depth = 0;
};

void CommandRunner::computeCommand() {
    ComputeContext context{*this, std::nullopt, {}, 0};
    if (has("block")) {
        const Pos at = position(arg("computePos"), true);
        if (!at.ok) return;
        context.block = std::array<int, 3>{static_cast<int>(std::floor(at.x)), static_cast<int>(std::floor(at.y)), static_cast<int>(std::floor(at.z))};
    } else if (has("entity")) {
        const std::vector<std::string> holders = scoreHolders(arg("computeTarget"));
        if (holders.empty()) return fail(tr("argument.entity.notfound.entity"));
        context.entity = holders.front();
    }
    const bool integer = has("integer");
    const std::string kind = integer ? "context_int_provider" : "context_float_provider";
    std::string text = arg("provider"), name;
    Json provider;
    if (!text.empty() && (text[0] == '{' || text[0] == '[')) {
        const std::optional<NbtTag> tag = parseSnbt(text);
        if (!tag) return fail(tr("argument.nbt.expected.value"));
        provider = jsonOfNbt(*tag);
    } else if (!text.empty() && (std::isdigit(static_cast<unsigned char>(text[0])) != 0 || text[0] == '-')) {
        provider = std::atof(text.c_str());
    } else {
        name = "minecraft:" + stripNamespace(text);
        provider = name;
        std::ifstream exists(providerFile(s.dataRoot_, kind, name), std::ios::binary);
        if (!exists) return fail(tr("argument.resource.not_found", {name, "minecraft:" + kind}));
    }
    const auto invalid = [&](const std::string& why) {
        fail(name.empty() ? tr("command.compute.result.unnamed.invalid", {why}) : tr("command.compute.result.named.invalid", {name, why}));
    };
    try {
        if (integer) {
            result = computeInt(context, provider);
            return say(name.empty() ? tr("command.compute.result.unnamed.exact", {std::to_string(result)}) : tr("command.compute.result.named.exact", {name, std::to_string(result)}));
        }
        const float value = computeFloat(context, provider);
        if (!std::isfinite(value)) return invalid(std::to_string(value));
        const float scale = find("scale") != nullptr ? static_cast<float>(std::atof(arg("scale").c_str())) : 1.0f;
        result = static_cast<int>(std::floor(value * scale));
        if (value == 0.0f) return say(name.empty() ? tr("command.compute.result.unnamed.exact", {std::to_string(result)}) : tr("command.compute.result.named.exact", {name, std::to_string(result)}));
        char shown[64];
        std::snprintf(shown, sizeof shown, "%.9g", static_cast<double>(value));
        std::string number = shown;
        if (number.find_first_of(".eEn") == std::string::npos) number += ".0";  // (Float.toString)
        say(name.empty() ? tr("command.compute.result.unnamed.rounded", {number, std::to_string(result)})
                         : tr("command.compute.result.named.rounded", {name, number, std::to_string(result)}));
    } catch (const std::exception& e) {
        invalid(e.what());
    }
}

// The provider a string names, read from its file.
static Json readDataJson(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("unknown reference");
    Json doc = Json::parse(in, nullptr, false);
    if (doc.is_discarded()) throw std::runtime_error("unreadable reference");
    return doc;
}

// A loot condition, as far as a place in the world can answer it.
bool CommandRunner::computeCondition(ComputeContext& context, const Json& condition) {
    if (++context.depth > 64) throw std::runtime_error("too deeply nested");
    struct Leave {
        int& depth;
        ~Leave() { --depth; }
    } leave{context.depth};
    if (condition.is_string()) return computeCondition(context, readDataJson(providerFile(s.dataRoot_, "predicate", condition.get<std::string>())));
    if (condition.is_array()) return std::all_of(condition.begin(), condition.end(), [&](const Json& each) { return computeCondition(context, each); });
    const std::string type = stripNamespace(condition.value("type", condition.value("condition", std::string())));
    if (type == "inverted") return !computeCondition(context, condition.at("term"));
    if (type == "all_of" || type == "any_of") {
        const bool all = type == "all_of";
        for (const Json& each : condition.at("terms")) {
            if (computeCondition(context, each) != all) return !all;
        }
        return all;
    }
    if (type == "random_chance") return computeRandom() < computeFloat(context, condition.at("chance"));
    if ((type == "match_block" || type == "block_state_property") && context.block) {
        const Block there = s.renderer_.level().block((*context.block)[0], (*context.block)[1], (*context.block)[2]);
        const Json wanted = condition.contains("blocks") ? condition["blocks"] : condition.value("block", Json());
        const auto is = [&](const Json& id) { return id.is_string() && matches(there, id.get<std::string>()); };
        if (wanted.is_array() ? std::none_of(wanted.begin(), wanted.end(), is) : !is(wanted)) return false;
        const Json state = condition.value("state", condition.value("properties", Json::object()));
        for (const auto& [property, value] : state.items()) {
            if (value.is_string() && s.registry_->get(there, property) != value.get<std::string>()) return false;
        }
        return true;
    }
    throw std::runtime_error("Parameter not available in this context: " + type);
}

float CommandRunner::computeRandom() {
    return std::uniform_real_distribution<float>(0.0f, 1.0f)(s.rng_);
}

// predicate=<id> in a selector (EntitySelectorOptions.predicate): the predicate of the data, run on the entity with only THIS_ENTITY and ORIGIN in its
// context (LootContextParamSets.SELECTOR). A predicate the data does not have matches nothing, inverted or not; otherwise the ! inverts its test.
bool CommandRunner::selectorPredicate(const std::string& id, bool invert, const SelectorSubject& who, int depth) {
    const std::string named = id.find(':') == std::string::npos ? "minecraft:" + id : id;
    Json doc;
    try {
        doc = readDataJson(providerFile(s.dataRoot_, "predicate", named));
    } catch (const std::exception&) {
        return false;
    }
    if (depth > 32) return false;
    return selectorCondition(doc, who, depth + 1) != invert;
}

// A loot condition, as a selector's entity can answer it. The conditions whose parameter a selector's context does not have are not met
// (match_block needs a block state, match_tool a tool, killed_by_player and damage_source_properties a blow); the entity's type, scores and the chance
// are answered here. Any other condition is taken as met, as BlockLoot takes the ones it does not know.
bool CommandRunner::selectorCondition(const Json& condition, const SelectorSubject& who, int depth) {
    if (depth > 32) return false;
    if (condition.is_string()) return selectorPredicate(condition.get<std::string>(), false, who, depth + 1);
    if (condition.is_array()) return std::all_of(condition.begin(), condition.end(), [&](const Json& each) { return selectorCondition(each, who, depth + 1); });
    if (!condition.is_object()) return true;
    const std::string type = stripNamespace(condition.value("type", condition.value("condition", std::string())));
    if (type == "inverted") return !selectorCondition(condition.value("term", Json()), who, depth + 1);
    if (type == "all_of" || type == "any_of") {
        const bool all = type == "all_of";
        const Json terms = condition.value("terms", Json::array());
        for (const Json& each : terms) {
            if (selectorCondition(each, who, depth + 1) != all) return !all;
        }
        return all;
    }
    if (type == "random_chance") {
        const Json chance = condition.value("chance", Json(1.0));
        if (!chance.is_number()) return true;  // (a chance that is a provider is not read here)
        return computeRandom() < chance.get<float>();
    }
    if (type == "entity_properties") {  // LootItemEntityPropertyCondition: only this_entity is in the selector's set; another entity is absent, so not met
        if (condition.value("entity", std::string("this")) != "this") return false;
        const Json pred = condition.value("predicate", Json());
        if (!pred.is_object()) return true;
        if (const auto wanted = pred.find("type"); wanted != pred.end() && wanted->is_string()) {
            const std::string name = wanted->get<std::string>();
            const bool is = !name.empty() && name[0] == '#' ? inTypeTag(name.substr(1), who.type) : stripNamespace(name) == who.type;
            if (!is) return false;
        }
        return true;
    }
    if (type == "entity_scores") {  // EntityHasScoreCondition: every objective must hold the score the range asks for; a missing score is not met
        if (condition.value("entity", std::string("this")) != "this") return false;
        const Json scores = condition.value("scores", Json::object());
        for (const auto& [objective, range] : scores.items()) {
            const std::optional<int> score = who.score ? who.score(objective) : std::nullopt;
            if (!score) return false;
            if (range.is_number()) {
                if (*score != range.get<int>()) return false;
            } else if (range.is_object()) {
                if (range.contains("min") && *score < range["min"].get<int>()) return false;
                if (range.contains("max") && *score > range["max"].get<int>()) return false;
            }
        }
        return true;
    }
    if (type == "match_block" || type == "match_tool" || type == "killed_by_player" || type == "damage_source_properties") return false;
    return true;  // survives_explosion (no explosion here), and the conditions this does not read
}

// NumberDispatcher and ConditionalValue pick one of their providers; so does a weighted list.
Json CommandRunner::computeChoice(ComputeContext& context, const std::string& type, const Json& provider) {
    if (type == "conditional") return computeCondition(context, provider.at("condition")) ? provider.at("on_true") : provider.at("on_false");
    if (type == "number_dispatcher") {
        for (const Json& each : provider.at("cases")) {
            if (computeCondition(context, each.at("condition"))) return each.at("value");
        }
        return provider.at("default");
    }
    int total = 0;  // weighted_list
    for (const Json& each : provider.at("distribution")) total += each.value("weight", 1);
    if (total <= 0) throw std::runtime_error("empty distribution");
    int roll = static_cast<int>(computeRandom() * static_cast<float>(total));
    for (const Json& each : provider.at("distribution")) {
        roll -= each.value("weight", 1);
        if (roll < 0) return each.at("data");
    }
    return provider.at("distribution").back().at("data");
}

int CommandRunner::computeInt(ComputeContext& context, const Json& provider) {
    if (++context.depth > 64) throw std::runtime_error("too deeply nested");
    struct Leave {
        int& depth;
        ~Leave() { --depth; }
    } leave{context.depth};
    if (provider.is_number()) return whole(provider.get<double>());
    if (provider.is_string()) return computeInt(context, readDataJson(providerFile(s.dataRoot_, "context_int_provider", provider.get<std::string>())));
    const std::string type = stripNamespace(provider.value("type", std::string()));
    const auto of = [&](const char* field) { return computeInt(context, provider.at(field)); };
    const auto each = [&] {
        std::vector<int> values;
        for (const Json& input : provider.at("inputs")) values.push_back(computeInt(context, input));
        if (values.empty()) throw std::runtime_error("no inputs");
        return values;
    };
    if (type == "constant") return of("value");
    if (type == "conditional" || type == "number_dispatcher" || type == "weighted_list") return computeInt(context, computeChoice(context, type, provider));
    if (type == "abs") return whole(std::abs(static_cast<std::int64_t>(of("input"))));
    if (type == "negate") return whole(-static_cast<std::int64_t>(of("input")));
    if (type == "sum" || type == "add" || type == "avg" || type == "mul" || type == "max" || type == "min") {
        const std::vector<int> values = each();
        std::int64_t total = values[0];
        for (std::size_t i = 1; i < values.size(); ++i) {
            if (type == "mul") total = whole(total * values[i]);
            else if (type == "max") total = std::max<std::int64_t>(total, values[i]);
            else if (type == "min") total = std::min<std::int64_t>(total, values[i]);
            else total += values[i];
        }
        if (type == "avg") total /= static_cast<std::int64_t>(values.size());
        return whole(total);
    }
    if (type == "sub") return whole(static_cast<std::int64_t>(of("left")) - of("right"));
    if (type == "div" || type == "floor_div" || type == "mod" || type == "floor_mod") {
        const std::int64_t left = of("left"), right = of("right");
        if (right == 0) throw std::runtime_error("/ by zero");
        std::int64_t q = left / right, r = left % right;
        if (type == "div") return whole(q);
        if (type == "mod") return whole(r);
        if (r != 0 && ((r < 0) != (right < 0))) --q, r += right;
        return whole(type == "floor_div" ? q : r);
    }
    if (type == "pow") {
        const int base = of("base"), exponent = of("exponent");
        if (exponent < 0) throw std::runtime_error("negative exponent");
        std::int64_t total = 1;
        if (base == 0 || base == 1) return exponent == 0 ? 1 : base;
        if (base == -1) return exponent % 2 == 0 ? 1 : -1;
        for (int i = 0; i < exponent; ++i) total = whole(total * base);
        return whole(total);
    }
    if (type == "from_float") return whole(static_cast<double>(computeFloat(context, provider.at("input"))));
    if (type == "uniform") {
        const int low = of("min"), high = of("max");
        return low >= high ? low : std::uniform_int_distribution<int>(low, high)(s.rng_);
    }
    if (type == "binomial") {
        const int n = of("n");
        const float p = computeFloat(context, provider.at("p"));
        int hits = 0;
        for (int i = 0; i < std::min(n, 1000000); ++i) hits += computeRandom() < p ? 1 : 0;
        return hits;
    }
    if (type == "score") {
        const Json target = provider.value("target", Json("this"));
        const std::string holder = target.is_object() ? target.value("name", std::string()) : context.entity;
        const std::string objective = provider.value("score", std::string());
        if (const auto found = s.objectives_.find(objective); found != s.objectives_.end()) {
            if (const auto score = found->second.scores.find(holder); score != found->second.scores.end()) return score->second;
        }
        return provider.contains("fallback") ? of("fallback") : 0;
    }
    if (type == "storage") {
        if (const std::optional<double> value = computeStored(provider)) return whole(*value);
        return provider.contains("fallback") ? of("fallback") : 0;
    }
    throw std::runtime_error("Unsupported provider: " + type);
}

float CommandRunner::computeFloat(ComputeContext& context, const Json& provider) {
    if (++context.depth > 64) throw std::runtime_error("too deeply nested");
    struct Leave {
        int& depth;
        ~Leave() { --depth; }
    } leave{context.depth};
    if (provider.is_number()) return provider.get<float>();
    if (provider.is_string()) return computeFloat(context, readDataJson(providerFile(s.dataRoot_, "context_float_provider", provider.get<std::string>())));
    const std::string type = stripNamespace(provider.value("type", std::string()));
    const auto of = [&](const char* field) { return computeFloat(context, provider.at(field)); };
    if (type == "constant") return of("value");
    if (type == "conditional" || type == "number_dispatcher" || type == "weighted_list") return computeFloat(context, computeChoice(context, type, provider));
    if (type == "abs") return std::fabs(of("input"));
    if (type == "negate") return -of("input");
    if (type == "ceil") return std::ceil(of("input"));
    if (type == "floor") return std::floor(of("input"));
    if (type == "round") return std::floor(of("input") + 0.5f);  // (Math.round)
    if (type == "truncate") return std::trunc(of("input"));
    if (type == "sin") return std::sin(of("input"));
    if (type == "cos") return std::cos(of("input"));
    if (type == "sqrt") return std::sqrt(of("input"));
    if (type == "add" || type == "avg" || type == "mul" || type == "max" || type == "min" || type == "length") {
        std::vector<float> values;
        for (const Json& input : provider.at("inputs")) values.push_back(computeFloat(context, input));
        if (values.empty()) throw std::runtime_error("no inputs");
        float total = type == "length" ? 0.0f : values[0];
        for (std::size_t i = type == "length" ? 0 : 1; i < values.size(); ++i) {
            if (type == "mul") total *= values[i];
            else if (type == "max") total = std::max(total, values[i]);
            else if (type == "min") total = std::min(total, values[i]);
            else if (type == "length") total += values[i] * values[i];
            else total += values[i];
        }
        if (type == "avg") total /= static_cast<float>(values.size());
        return type == "length" ? std::sqrt(total) : total;
    }
    if (type == "sub") return of("left") - of("right");
    if (type == "div") return of("left") / of("right");
    if (type == "mod") return std::fmod(of("left"), of("right"));
    if (type == "pow") return static_cast<float>(std::pow(static_cast<double>(of("base")), static_cast<double>(of("exponent"))));
    if (type == "from_int") return static_cast<float>(computeInt(context, provider.at("input")));
    if (type == "uniform") {
        const float low = of("min"), high = of("max");
        return low >= high ? low : low + computeRandom() * (high - low);
    }
    if (type == "storage") {
        if (const std::optional<double> value = computeStored(provider)) return static_cast<float>(*value);
        return provider.contains("fallback") ? of("fallback") : 0.0f;
    }
    throw std::runtime_error("Unsupported provider: " + type);
}

// StoredNumberAccess: the number at `path` in the command storage `storage`, if there is one.
std::optional<double> CommandRunner::computeStored(const Json& provider) {
    const auto found = s.storage_.find("minecraft:" + stripNamespace(provider.value("storage", std::string())));
    const std::optional<NbtPath> path = parseNbtPath(provider.value("path", std::string()));
    if (found == s.storage_.end() || !path) return std::nullopt;
    const auto values = selectNbt(found->second, *path);
    if (values.empty()) return std::nullopt;
    const NbtTag& tag = *values.front();
    if (!tag.isNumber()) return std::nullopt;
    return tag.isInteger() ? static_cast<double>(tag.integer) : tag.real;
}

}  // namespace falcon
