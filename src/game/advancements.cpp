#include "falcon/game/advancements.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>

namespace falcon {
namespace {

std::string withoutNamespace(const std::string& id) { return id.compare(0, 10, "minecraft:") == 0 ? id.substr(10) : id; }

std::optional<nlohmann::json> readJson(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    std::stringstream text;
    text << in.rdbuf();
    nlohmann::json json = nlohmann::json::parse(text.str(), nullptr, false);
    if (json.is_discarded()) return std::nullopt;
    return json;
}

// The items a tag (or an item) names: "minecraft:stone" is itself, "#minecraft:logs" is every item of that tag (tags may name other tags).
void collectItems(const std::filesystem::path& dataDir, const std::string& entry, std::set<std::string>& out, int depth = 0) {
    if (entry.empty() || depth > 6) return;
    if (entry[0] != '#') {
        out.insert(withoutNamespace(entry));
        return;
    }
    const std::string name = withoutNamespace(entry.substr(1));
    for (const char* folder : {"item", "items"}) {
        const auto json = readJson(dataDir / "minecraft" / "tags" / folder / (name + ".json"));
        if (!json || !json->contains("values") || !(*json)["values"].is_array()) continue;
        for (const auto& value : (*json)["values"]) {
            if (value.is_string()) collectItems(dataDir, value.get<std::string>(), out, depth + 1);
            else if (value.is_object() && value.contains("id") && value["id"].is_string()) collectItems(dataDir, value["id"].get<std::string>(), out, depth + 1);
        }
        return;
    }
}

void collectItemsOf(const std::filesystem::path& dataDir, const nlohmann::json& value, std::set<std::string>& out) {
    if (value.is_string()) collectItems(dataDir, value.get<std::string>(), out);
    else if (value.is_array()) {
        for (const auto& v : value) {
            if (v.is_string()) collectItems(dataDir, v.get<std::string>(), out);
        }
    }
}

// The names a condition allows: an id, a list of them, or a #tag of the given folder.
void collectNames(const std::filesystem::path& base, const char* folder, const nlohmann::json& value, std::set<std::string>& out, int depth = 0) {
    if (value.is_array()) {
        for (const auto& v : value) collectNames(base, folder, v, out, depth);
        return;
    }
    if (value.is_object()) {
        if (value.contains("id")) collectNames(base, folder, value["id"], out, depth);
        return;
    }
    if (!value.is_string()) return;
    const std::string entry = value.get<std::string>();
    if (entry.empty() || entry[0] != '#') {
        out.insert(withoutNamespace(entry));
        return;
    }
    if (depth > 4) return;
    const auto json = readJson(base / "minecraft" / "tags" / folder / (withoutNamespace(entry.substr(1)) + ".json"));
    if (json && json->contains("values")) collectNames(base, folder, (*json)["values"], out, depth + 1);
}

// An entity condition Falcon can check: the type, and the facts the event gives about the entity (`facts`: is_baby, and the components such as a
// frog's variant). `adults`: "is_baby: false" is let through too, for an event that is only ever sent about grown ones.
bool entityTypeOnly(const std::filesystem::path& base, const nlohmann::json& condition, std::set<std::string>& out, bool adults = false, std::set<std::string>* facts = nullptr) {
    if (condition.is_array()) {
        for (const auto& c : condition) {
            if (!entityTypeOnly(base, c, out, adults, facts)) return false;
        }
        return true;
    }
    if (!condition.is_object()) return false;
    const nlohmann::json& predicate = condition.contains("predicate") ? condition["predicate"] : condition;
    for (const auto& [key, value] : predicate.items()) {
        if (adults && key == "minecraft:flags" && value == nlohmann::json{{"is_baby", false}}) continue;
        if (facts != nullptr && key == "minecraft:flags" && value.is_object() && value.size() == 1 && value.contains("is_baby") && value["is_baby"].is_boolean()) {
            facts->insert(value["is_baby"].get<bool>() ? "is_baby=true" : "is_baby=false");  // (EntityFlagsPredicate: the baby flag)
            continue;
        }
        if (facts != nullptr && key == "minecraft:equipment" && value.is_object() && value.size() == 1 && value.contains("head") && value["head"].is_object()) {
            // (a raid captain's head: the white banner with the ominous banner's name, Raid.getOminousBannerInstance, as the fact "ominous_banner_head")
            const nlohmann::json& head = value["head"];
            const bool banner = head.value("items", std::string()) == "minecraft:white_banner";
            const bool ominous = head.contains("components") && head["components"].is_object() && head["components"].contains("minecraft:item_name") &&
                                 head["components"]["minecraft:item_name"].value("translate", std::string()) == "block.minecraft.ominous_banner";
            if (!banner || !ominous) return false;
            facts->insert("ominous_banner_head");
            continue;
        }
        if (facts != nullptr && key == "minecraft:equipment" && value.is_object() && value.size() == 1 && value.contains("body") && value["body"].is_object()) {
            // (a wolf's armour in the body slot with no damage: repair_wolf_armor, as the fact "body_armor_undamaged=wolf_armor")
            const nlohmann::json& body = value["body"];
            std::set<std::string> items;
            if (body.size() != 2 || !body.contains("items") || !body.contains("components") || body["components"] != nlohmann::json{{"minecraft:damage", 0}}) return false;
            collectNames(base, "item", body["items"], items);
            if (items.size() != 1) return false;
            facts->insert("body_armor_undamaged=" + *items.begin());
            continue;
        }
        if (facts != nullptr && key == "minecraft:components" && value.is_object()) {  // (DataComponentPredicate: a variant, as "minecraft:frog/variant=minecraft:cold")
            for (const auto& [component, want] : value.items()) facts->insert(component + "=" + (want.is_string() ? want.get<std::string>() : want.dump()));
            continue;
        }
        if (key != "minecraft:entity_type" && key != "type") return false;
        collectNames(base, "entity_type", value, out);
    }
    return !out.empty();
}

// A holder set Falcon can check by its names alone: one id or a list of them (a #tag is not known here).
bool plainNames(const nlohmann::json& value, std::set<std::string>& out) {
    if (value.is_string()) {
        const std::string entry = value.get<std::string>();
        if (entry.empty() || entry[0] == '#') return false;
        out.insert(withoutNamespace(entry));
        return true;
    }
    if (!value.is_array() || value.empty()) return false;
    for (const auto& v : value) {
        if (!plainNames(v, out)) return false;
    }
    return true;
}

// A block state predicate ("state": {"lit": "true"}): each property must have the value given. The event gives the block's properties as
// "state:lit=true" facts (GameSession's blockStateFacts), so the criterion's are listed the same way.
bool stateFacts(const nlohmann::json& state, std::set<std::string>& facts) {
    if (!state.is_object()) return false;
    for (const auto& [name, want] : state.items()) {
        if (!want.is_string()) return false;
        facts.insert("state:" + name + "=" + want.get<std::string>());
    }
    return true;
}

// A location that is only "this block" (a match_block with its blocks and, optionally, the state it must be in): the blocks Falcon can check. Any_of / all_of is not known here.
bool matchBlockOnly(const std::filesystem::path& base, const nlohmann::json& location, std::set<std::string>& out, std::set<std::string>& facts) {
    if (!location.is_object() || !location.contains("blocks")) return false;
    if (!location.contains("type") || location["type"] != "minecraft:match_block") return false;
    for (const auto& [key, value] : location.items()) {
        if (key == "type" || key == "blocks") continue;
        if (key != "state" || !stateFacts(value, facts)) return false;
    }
    collectNames(base, "block", location["blocks"], out);
    return !out.empty();
}

// item_used_on_block's location: an all_of of a location_check (a block named, and nothing else in its predicate) and a match_tool (the items, and nothing else).
bool useOnBlockOnly(const std::filesystem::path& base, const nlohmann::json& location, AdvancementDef::Criterion& c) {
    if (!location.is_object() || location.value("type", std::string()) != "minecraft:all_of" || !location.contains("terms") || !location["terms"].is_array()) return false;
    for (const auto& term : location["terms"]) {
        if (!term.is_object() || !term.contains("predicate") || !term["predicate"].is_object()) return false;
        const nlohmann::json& predicate = term["predicate"];
        const std::string type = term.value("type", std::string());
        if (type == "minecraft:location_check") {
            if (predicate.size() != 1 || !predicate.contains("block") || !predicate["block"].is_object()) return false;
            const nlohmann::json& block = predicate["block"];
            if (!block.contains("blocks")) return false;
            for (const auto& [key, value] : block.items()) {
                if (key == "blocks") continue;
                if (key != "state" || !stateFacts(value, c.facts)) return false;
            }
            collectNames(base, "block", block["blocks"], c.blocks);
        } else if (type == "minecraft:match_tool") {
            if (predicate.size() != 1 || !predicate.contains("items")) return false;
            collectNames(base, "item", predicate["items"], c.items);
        } else {
            return false;
        }
    }
    return !c.blocks.empty() && !c.items.empty();
}

// A location predicate as a tree: the all_of and any_of of match_block, location_check (an offset from the event's block, with its block and its biome) and
// match_tool (the item used). Heart Transplanter and Read Power of Chiseled Bookshelf place blocks next to each other in any_of groups; the meadow jukebox
// asks for the biome of the block clicked. Any other predicate is not known here, and the criterion stays unchecked.
bool locationTree(const std::filesystem::path& base, const nlohmann::json& location, LocationTerm& t, int depth = 0) {
    if (!location.is_object() || !location.contains("type") || !location["type"].is_string() || depth > 8) return false;
    const std::string type = location["type"].get<std::string>();
    if (type == "minecraft:all_of" || type == "minecraft:any_of") {
        if (location.size() != 2 || !location.contains("terms") || !location["terms"].is_array() || location["terms"].empty()) return false;
        t.kind = type == "minecraft:all_of" ? LocationTerm::Kind::All : LocationTerm::Kind::Any;
        for (const auto& term : location["terms"]) {
            LocationTerm sub;
            if (!locationTree(base, term, sub, depth + 1)) return false;
            t.terms.push_back(std::move(sub));
        }
        return true;
    }
    if (type == "minecraft:match_block") {  // (the event's own block, in the state named)
        if (!matchBlockOnly(base, location, t.blocks, t.facts)) return false;
        t.kind = LocationTerm::Kind::Check;
        return true;
    }
    if (type == "minecraft:location_check") {
        for (const auto& [key, value] : location.items()) {
            if (key == "type" || key == "predicate") continue;
            if (key != "offsetX" && key != "offsetY" && key != "offsetZ") return false;
            if (!value.is_number_integer()) return false;
            const int offset = value.get<int>();
            if (key == "offsetX") t.dx = offset;
            else if (key == "offsetY") t.dy = offset;
            else t.dz = offset;
        }
        if (!location.contains("predicate") || !location["predicate"].is_object()) return false;
        for (const auto& [key, value] : location["predicate"].items()) {
            if (key == "biomes") {
                if (!plainNames(value, t.biomes)) return false;  // (a #tag of biomes is not known here)
            } else if (key == "block") {
                if (!value.is_object() || !value.contains("blocks")) return false;
                for (const auto& [part, what] : value.items()) {
                    if (part == "blocks") continue;
                    if (part != "state" || !stateFacts(what, t.facts)) return false;
                }
                collectNames(base, "block", value["blocks"], t.blocks);
            } else {
                return false;
            }
        }
        if (t.blocks.empty() && t.biomes.empty()) return false;
        t.kind = LocationTerm::Kind::Check;
        return true;
    }
    if (type == "minecraft:match_tool") {
        if (location.size() != 2 || !location.contains("predicate") || !location["predicate"].is_object()) return false;
        // (minecraft:jukebox_playable is the music discs: the caller says the item is one, as a fact)
        for (const auto& [key, value] : location["predicate"].items()) {
            if (key == "items") {
                collectNames(base, "item", value, t.items);
            } else if (key == "predicates" && value.is_object() && value.size() == 1 && value.contains("minecraft:jukebox_playable") &&
                       value["minecraft:jukebox_playable"].is_object() && value["minecraft:jukebox_playable"].empty()) {
                t.facts.insert("jukebox_playable");
            } else {
                return false;
            }
        }
        t.kind = LocationTerm::Kind::Tool;
        return !t.items.empty() || !t.facts.empty();
    }
    return false;
}

// Whether a location tree holds for the event: the blocks around it come from `around`, the item is the one used, and `facts` are the event's facts.
bool meetsLocation(const LocationTerm& t, const LocationLookup& around, const std::string& item, const std::set<std::string>& facts) {
    switch (t.kind) {
        case LocationTerm::Kind::Check: {
            const LocationView view = around(t.dx, t.dy, t.dz);
            if (!t.blocks.empty() && t.blocks.count(view.block) == 0) return false;
            if (!t.biomes.empty() && t.biomes.count(view.biome) == 0) return false;
            return std::includes(view.facts.begin(), view.facts.end(), t.facts.begin(), t.facts.end());
        }
        case LocationTerm::Kind::Tool:
            if (!t.items.empty() && t.items.count(item) == 0) return false;
            return std::includes(facts.begin(), facts.end(), t.facts.begin(), t.facts.end());
        case LocationTerm::Kind::All:
            for (const LocationTerm& sub : t.terms) {
                if (!meetsLocation(sub, around, item, facts)) return false;
            }
            return true;
        case LocationTerm::Kind::Any:
            for (const LocationTerm& sub : t.terms) {
                if (meetsLocation(sub, around, item, facts)) return true;
            }
            return false;
    }
    return false;
}

// A location trigger's player predicate, when it is only a minecraft:location with biomes, a dimension and a y range (the other keys are not known here).
bool locationOnly(const std::filesystem::path& base, const nlohmann::json& player, AdvancementDef::Criterion& c) {
    if (!player.is_object() || !player.contains("predicate") || !player["predicate"].is_object()) return false;
    const nlohmann::json& predicate = player["predicate"];
    if (predicate.size() != 1 || !predicate.contains("minecraft:location") || !predicate["minecraft:location"].is_object()) return false;
    const nlohmann::json& location = predicate["minecraft:location"];
    for (const auto& [key, value] : location.items()) {
        if (key == "biomes") {
            if (!plainNames(value, c.biomes)) return false;  // (a #tag of biomes is not known here)
        } else if (key == "dimension") {
            if (!value.is_string()) return false;
            c.dimension = withoutNamespace(value.get<std::string>());
        } else if (key == "position") {
            if (!value.is_object() || value.size() != 1 || !value.contains("y") || !value["y"].is_object()) return false;
            const nlohmann::json& y = value["y"];
            c.yMin = -1e9;  // (a bound that is not named is no bound: "min" alone is a height at or above it)
            c.yMax = 1e9;
            for (const auto& [bound, number] : y.items()) {
                if (!number.is_number()) return false;
                if (bound == "min") c.yMin = number.get<double>();
                else if (bound == "max") c.yMax = number.get<double>();
                else return false;
            }
            c.hasY = true;
        } else if (key == "structures") {  // LocationPredicate.structure: one structure (a #tag of them is not known here)
            if (!value.is_string() || value.get<std::string>().rfind('#', 0) == 0) return false;
            c.structures.insert(withoutNamespace(value.get<std::string>()));
        } else {
            return false;
        }
    }
    return !c.biomes.empty() || !c.dimension.empty() || c.hasY || !c.structures.empty();
}

// A damage condition: what the blow came from directly (its entity type, and what that holds), how much was dealt (read as the event's
// distance) and that a shield took it. The damage type's tags are not read: the direct entity the caller names already says which blow it was.
bool damageOnly(const std::filesystem::path& base, const nlohmann::json& damage, AdvancementDef::Criterion& c) {
    if (!damage.is_object()) return false;
    for (const auto& [key, value] : damage.items()) {
        if (key == "blocked") {
            if (value != true) return false;
        } else if (key == "dealt" && value.is_object()) {
            c.horizontalMin = value.value("min", 0.0);
        } else if (key == "type" && value.is_object()) {
            for (const auto& [part, what] : value.items()) {
                if (part == "tags") continue;
                if (part != "direct_entity" || !what.is_object()) return false;
                for (const auto& [field, names] : what.items()) {
                    if (field == "minecraft:entity_type") collectNames(base, "entity_type", names, c.entities);
                    else if (field == "minecraft:equipment" && names.contains("mainhand") && names["mainhand"].contains("items")) collectNames(base, "item", names["mainhand"]["items"], c.items);
                    else return false;
                }
            }
        } else {
            return false;
        }
    }
    return true;
}

// The player's side of a using_item, item_durability_changed or ride_entity_in_lava condition: what they ride, the dimension, what they look at.
bool playerStateOnly(const std::filesystem::path& base, const nlohmann::json& player, AdvancementDef::Criterion& c) {
    if (!player.is_object() || !player.contains("predicate") || !player["predicate"].is_object()) return false;
    for (const auto& [key, value] : player["predicate"].items()) {
        if (key == "minecraft:vehicle") {
            // (started_riding: a vehicle with a passenger of some type, such as the goat in ride_a_boat_with_a_goat, is the fact "passenger=<type>")
            nlohmann::json vehicle = value;
            if (vehicle.is_object() && vehicle.contains("minecraft:passenger")) {
                const nlohmann::json passenger = vehicle["minecraft:passenger"];
                vehicle.erase("minecraft:passenger");
                std::set<std::string> passengerTypes;
                if (!passenger.is_object() || passenger.size() != 1 || !passenger.contains("minecraft:entity_type")) return false;
                collectNames(base, "entity_type", passenger["minecraft:entity_type"], passengerTypes);
                if (passengerTypes.size() != 1) return false;
                c.facts.insert("passenger=" + *passengerTypes.begin());
            }
            if (!entityTypeOnly(base, vehicle, c.entities)) return false;
        } else if (key == "minecraft:location" && value.is_object() && value.size() == 1 && value.contains("dimension")) {
            c.dimension = withoutNamespace(value["dimension"].get<std::string>());  // (the caller only sends the event where the game's data asks for it)
        } else if (key == "minecraft:type_specific/player" && value.is_object() && value.size() == 1 && value.contains("looking_at")) {
            if (!entityTypeOnly(base, value["looking_at"], c.entities)) return false;
        } else {
            return false;
        }
    }
    return true;
}

// A location trigger's player predicate that asks what is on the feet and what the player stands on (walk_on_powder_snow_with_leather_boots):
// the feet's item, and the block under them, and nothing else.
bool steppingOnly(const std::filesystem::path& base, const nlohmann::json& player, AdvancementDef::Criterion& c) {
    if (!player.is_object() || !player.contains("predicate") || !player["predicate"].is_object()) return false;
    const nlohmann::json& predicate = player["predicate"];
    if (predicate.size() != 2 || !predicate.contains("minecraft:equipment") || !predicate.contains("minecraft:stepping_on")) return false;
    const nlohmann::json& equipment = predicate["minecraft:equipment"];
    const nlohmann::json& stepping = predicate["minecraft:stepping_on"];
    if (!equipment.is_object() || equipment.size() != 1 || !equipment.contains("feet") || !equipment["feet"].is_object() || equipment["feet"].size() != 1 || !equipment["feet"].contains("items")) return false;
    if (!stepping.is_object() || stepping.size() != 1 || !stepping.contains("block") || !stepping["block"].is_object() || stepping["block"].size() != 1 || !stepping["block"].contains("blocks")) return false;
    collectNames(base, "item", equipment["feet"]["items"], c.feetItems);
    collectNames(base, "block", stepping["block"]["blocks"], c.steppingOn);
    return !c.feetItems.empty() && !c.steppingOn.empty();
}

// What an event must be about, from a criterion's conditions.
void readEventConditions(const std::filesystem::path& base, const nlohmann::json& conditions, AdvancementDef::Criterion& c) {
    for (const auto& [key, value] : conditions.items()) {
        const bool piglinBarter = c.trigger == "minecraft:thrown_item_picked_up_by_entity" || c.trigger == "minecraft:player_interacted_with_entity";
        if (key == "entity" && c.trigger == "minecraft:player_killed_entity" && value.is_object() && value.contains("predicate") && value["predicate"].is_object() &&
            value["predicate"].contains("minecraft:distance")) {
            // The victim's distance from the player (its horizontal min), and its type. The distance is the player's at the kill (happened's distance).
            const nlohmann::json& distance = value["predicate"]["minecraft:distance"];
            if (!distance.is_object() || distance.size() != 1 || !distance.contains("horizontal") || !distance["horizontal"].is_object() ||
                distance["horizontal"].size() != 1 || !distance["horizontal"].contains("min")) {
                c.unchecked = true;
            } else {
                c.horizontalMin = distance["horizontal"]["min"].get<double>();
                nlohmann::json typeOnly = value;
                typeOnly["predicate"].erase("minecraft:distance");
                if (!entityTypeOnly(base, typeOnly, c.entities)) c.unchecked = true;
            }
        } else if (key == "killing_blow" && c.trigger == "minecraft:player_killed_entity") {  // the blow: a projectile (direct_entity, and the is_projectile tag)
            bool known = value.is_object() && !value.empty();
            for (const auto& [part, what] : value.items()) {
                if (part == "direct_entity" && what.is_object() && what.size() == 1 && what.contains("minecraft:entity_type")) {
                    collectNames(base, "entity_type", what["minecraft:entity_type"], c.directs);
                } else if (part == "tags" && what.is_array() && what.size() == 1 && what[0].is_object() && what[0].size() == 2 && what[0].value("expected", false) &&
                           what[0].value("id", std::string()) == "#minecraft:is_projectile") {
                    c.projectileBlow = true;
                } else {
                    known = false;
                }
            }
            if (!known) c.unchecked = true;
        } else if (key == "entity" || key == "child") {
            if (!entityTypeOnly(base, value, c.entities, piglinBarter, &c.facts)) c.unchecked = true;
        } else if (key == "damage" && (c.trigger == "minecraft:player_hurt_entity" || c.trigger == "minecraft:entity_hurt_player")) {
            if (!damageOnly(base, value, c)) c.unchecked = true;
        } else if (key == "player" && (c.trigger == "minecraft:using_item" || c.trigger == "minecraft:item_durability_changed" || c.trigger == "minecraft:ride_entity_in_lava" || c.trigger == "minecraft:started_riding")) {
            if (!playerStateOnly(base, value, c)) c.unchecked = true;
        } else if (key == "player" && piglinBarter && value.dump().find("piglin_safe_armor") != std::string::npos) {
            // (not in gold armour: the callers send nothing about a piglin while some is worn)
        } else if (key == "source" && c.trigger == "minecraft:effects_changed") {  // EffectsChangedTrigger: the entity that gave the effect (the axolotl's Regeneration)
            if (!entityTypeOnly(base, value, c.entities)) c.unchecked = true;
        } else if (key == "bystander" && c.trigger == "minecraft:lightning_strike") {
            if (!entityTypeOnly(base, value, c.entities)) c.unchecked = true;
        } else if (key == "lightning" && c.trigger == "minecraft:lightning_strike") {  // set nothing on fire (the event's value); the 30 blocks are the caller's
            c.levelMin = c.levelMax = 0;
            c.hasLevel = true;
        } else if (key == "cause" && c.trigger == "minecraft:fall_after_explosion") {
            if (!entityTypeOnly(base, value, c.entities)) c.unchecked = true;
        } else if (key == "item" && value.is_object() && value.size() == 1 && value.contains("items")) {
            collectNames(base, "item", value["items"], c.items);
        } else if (key == "location") {  // (placed_block: the block placed is the one named; item_used_on_block: the block clicked and the item held)
            // (allay_drop_item_on_block's location is the same all_of of the block and the tool as item_used_on_block's)
            const bool useOnBlock = c.trigger == "minecraft:item_used_on_block" || c.trigger == "minecraft:allay_drop_item_on_block";
            bool known = useOnBlock ? useOnBlockOnly(base, value, c) : matchBlockOnly(base, value, c.blocks, c.facts);
            if (!known && (useOnBlock || c.trigger == "minecraft:placed_block")) {
                LocationTerm tree;
                if (locationTree(base, value, tree)) {
                    c.location = tree;
                    known = true;
                }
            }
            if (!known) c.unchecked = true;
        } else if (key == "player" && (c.trigger == "minecraft:location" || c.trigger == "minecraft:fall_from_height" || c.trigger == "minecraft:villager_trade")) {  // LocationTrigger, the player where a fall ends, and the trader's height
            if (!locationOnly(base, value, c) && !steppingOnly(base, value, c)) c.unchecked = true;
        } else if (key == "projectile") {  // TargetBlockTrigger: the projectile's distance from its origin, and nothing else
            const nlohmann::json& predicate = value.is_object() && value.contains("predicate") ? value["predicate"] : nlohmann::json();
            if (!predicate.is_object() || predicate.size() != 1 || !predicate.contains("minecraft:distance")) {
                c.unchecked = true;
            } else {
                const nlohmann::json& distance = predicate["minecraft:distance"];
                if (!distance.is_object() || distance.size() != 1 || !distance.contains("horizontal") || !distance["horizontal"].is_object() ||
                    distance["horizontal"].size() != 1 || !distance["horizontal"].contains("min")) {
                    c.unchecked = true;
                } else {
                    c.horizontalMin = distance["horizontal"]["min"].get<double>();
                }
            }
        } else if (key == "distance" && (c.trigger == "minecraft:levitation" || c.trigger == "minecraft:fall_from_height" || c.trigger == "minecraft:fall_after_explosion")) {  // LevitationTrigger, FallFromHeightTrigger, DistanceTrigger: the height gained or fallen, and nothing else
            if (!value.is_object() || value.size() != 1 || !value.contains("y") || !value["y"].is_object() || value["y"].size() != 1 || !value["y"].contains("min")) {
                c.unchecked = true;
            } else {
                c.verticalMin = value["y"]["min"].get<double>();
            }
        } else if (key == "effects" && c.trigger == "minecraft:effects_changed") {  // EffectsChangedTrigger: each effect named must be on (a condition on its amplifier is not known here)
            if (!value.is_object()) {
                c.unchecked = true;
            } else {
                for (const auto& [name, condition] : value.items()) {
                    if (!condition.is_object() || !condition.empty()) c.unchecked = true;
                    c.effects.insert(withoutNamespace(name));
                }
                c.hasEffects = !c.effects.empty();
            }
        } else if (key == "distance" && (c.trigger == "minecraft:nether_travel" || c.trigger == "minecraft:ride_entity_in_lava")) {  // DistanceTrigger: the horizontal distance, and nothing else
            if (!value.is_object() || value.size() != 1 || !value.contains("horizontal") || !value["horizontal"].is_object() || value["horizontal"].size() != 1 ||
                !value["horizontal"].contains("min")) {
                c.unchecked = true;
            } else {
                c.horizontalMin = value["horizontal"]["min"].get<double>();
            }
        } else if (key == "start_position" && c.trigger == "minecraft:fall_from_height") {  // the fall began high: position.y min, and nothing else
            const nlohmann::json& position = value.is_object() && value.contains("position") ? value["position"] : nlohmann::json();
            if (!position.is_object() || value.size() != 1 || position.size() != 1 || !position.contains("y") || position["y"].size() != 1 || !position["y"].contains("min")) {
                c.unchecked = true;
            } else {
                c.startYMin = position["y"]["min"].get<double>();
                c.hasStartY = true;
            }
        } else if (key == "fired_from_weapon" && c.trigger == "minecraft:killed_by_arrow") {  // KilledByArrowTrigger: the weapon that fired it
            if (!value.is_object() || value.size() != 1 || !value.contains("items")) c.unchecked = true;
            else collectNames(base, "item", value["items"], c.items);
        } else if (key == "item" && c.trigger == "minecraft:bee_nest_destroyed" && value.is_object() && value.contains("predicates")) {  // BeeNestDestroyedTrigger: the tool's enchantments
            // (minecraft:enchantments: each one named, at level 1 or more, which is all this file asks for)
            const nlohmann::json& predicates = value["predicates"];
            bool known = predicates.is_object() && predicates.size() == 1 && predicates.contains("minecraft:enchantments") && predicates["minecraft:enchantments"].is_array();
            if (known) {
                for (const auto& e : predicates["minecraft:enchantments"]) {
                    if (!e.is_object() || !e.contains("enchantments") || !e["enchantments"].is_string() || e.size() != 2 || !e.contains("levels") || e["levels"] != nlohmann::json{{"min", 1}}) {
                        known = false;
                        break;
                    }
                    c.enchantments.insert(withoutNamespace(e["enchantments"].get<std::string>()));
                }
            }
            if (!known) c.unchecked = true;
        } else if (key == "num_bees_inside" && c.trigger == "minecraft:bee_nest_destroyed" && value.is_number_integer()) {  // the bees inside, exactly
            c.levelMin = c.levelMax = value.get<int>();
            c.hasLevel = true;
        } else if (key == "signal_strength" && value.is_number_integer()) {
            c.levelMin = c.levelMax = value.get<int>();
            c.hasLevel = true;
        } else if (key == "level") {  // ConstructBeaconTrigger: the beacon's level, exact or a min and max
            if (value.is_number_integer()) {
                c.levelMin = c.levelMax = value.get<int>();
            } else if (value.is_object()) {
                c.levelMin = value.value("min", 0);
                c.levelMax = value.value("max", 1000000);
            } else {
                c.unchecked = true;
                return;
            }
            c.hasLevel = true;
        } else if (key == "victims" && c.trigger == "minecraft:killed_by_arrow") {  // KilledByArrowTrigger: each predicate needs a victim of its own
            if (!value.is_array()) {
                c.unchecked = true;
            } else {
                for (const auto& victim : value) {
                    std::set<std::string> types;
                    if (!entityTypeOnly(base, victim, types)) {
                        c.unchecked = true;
                        break;
                    }
                    c.victims.push_back(types);
                }
            }
        } else if (key == "unique_entity_types" && c.trigger == "minecraft:killed_by_arrow" && value.is_number_integer()) {  // the victims' different types
            c.uniqueTypes = value.get<int>();
        } else if (key == "victims") {  // (one victim, named by its type: a list of two needs two different ones, which an event does not say)
            if (!value.is_array() || value.size() != 1 || !entityTypeOnly(base, value[0], c.entities)) c.unchecked = true;
        } else if (key == "loot_tables") {  // ContainerLootTrigger: the loot tables named
            if (!plainNames(value, c.lootTables)) c.unchecked = true;
        } else if (key == "count" && c.trigger == "minecraft:spear_mobs" && value.is_number_integer()) {  // SpearMobsTrigger: at least this many
            c.levelMin = value.get<int>();
            c.levelMax = 1000000;
            c.hasLevel = true;
        } else if (key == "ingredients" && c.trigger == "minecraft:recipe_crafted" && conditions.value("recipes", nlohmann::json()) == "minecraft:decorated_pot") {
            // (the pot of sherds: the crafting hook sends this recipe only for a pot with four of them)
        } else if (key == "recipes") {  // RecipeCraftedTrigger: the recipe ids named in "recipes"
            if (!plainNames(value, c.recipes)) c.unchecked = true;
        } else if ((key == "parent" || key == "partner") && c.trigger == "minecraft:bred_animals") {  // BredAnimalsTrigger: the species of each parent
            if (!entityTypeOnly(base, value, key == "parent" ? c.parents : c.partners)) c.unchecked = true;
        } else if (key == "blocks") {
            collectNames(base, "block", value, c.blocks);
        } else if (key == "potion" && value.is_object() && value.size() == 1 && value.contains("potions")) {
            // BrewedPotionTrigger's PotionsPredicate: the potions named in "potions" (anything else is not checked)
            if (!plainNames(value["potions"], c.potions)) c.unchecked = true;
        } else {
            c.unchecked = true;
        }
    }
}

bool met(const AdvancementDef::Criterion& c, const AdvancementContext& context) {
    if (c.trigger == "minecraft:tick") return !c.unchecked;
    if (c.trigger == "minecraft:effects_changed") {
        if (c.unchecked || !c.hasEffects) return false;
        for (const std::string& effect : c.effects) {
            if (context.effects.count(effect) == 0) return false;
        }
        return true;
    }
    if (c.trigger == "minecraft:location") {  // (an unchecked one asks for something Falcon cannot see, so it is never met)
        // LocationTrigger with minecraft:stepping_on: the boots on the feet and the block under them (the player on the ground, as Entity.mainSupportingBlockPos).
        if (!c.steppingOn.empty()) return !c.unchecked && c.feetItems.count(context.feet) != 0 && c.steppingOn.count(context.steppingOn) != 0;
        if (c.unchecked || (c.biomes.empty() && c.dimension.empty() && !c.hasY && c.structures.empty())) return false;
        if (!c.biomes.empty() && c.biomes.count(context.biome) == 0) return false;
        if (!c.dimension.empty() && c.dimension != context.dimension) return false;
        // LocationPredicate.structure: a piece of the structure holds the player's feet (StructureManager.getStructureWithPieceAt)
        if (!c.structures.empty()) {
            bool inStructure = false;
            for (const std::string& name : c.structures) inStructure = inStructure || context.structures.count(name) != 0;
            if (!inStructure) return false;
        }
        return !c.hasY || (context.y >= c.yMin && context.y <= c.yMax);
    }
    if (c.trigger == "minecraft:changed_dimension") return !c.dimension.empty() && c.dimension == context.dimension;
    if (c.trigger == "minecraft:enter_block") return context.inWater && c.blocks.count("water") != 0;  // (EnterBlockTrigger: the body in water, the boat recipes)
    if (c.trigger == "minecraft:inventory_changed") {
        if (c.itemSets.empty() && c.slotsMin == 0) return false;
        if (context.occupiedSlots < c.slotsMin) return false;  // (the slots asked for, occupied: the chest recipe's ten)
        for (const std::set<std::string>& wanted : c.itemSets) {
            bool found = false;
            for (const std::string& item : context.items) {
                if (wanted.count(item) != 0) {
                    found = true;
                    break;
                }
            }
            if (!found) return false;
        }
        return true;
    }
    return false;  // a trigger Falcon has no events for
}

// The criteria of an advancement or a recipe (its trigger and what it asks for) and its requirements (each group needs one of its names; with no list,
// every criterion is needed).
void readCriteria(const nlohmann::json& json, const std::filesystem::path& base, AdvancementDef& d) {
    if (json.contains("criteria") && json["criteria"].is_object()) {
        for (const auto& [name, criterion] : json["criteria"].items()) {
            AdvancementDef::Criterion c;
            c.trigger = criterion.value("trigger", std::string());
            if (criterion.contains("conditions") && criterion["conditions"].is_object()) {
                const nlohmann::json& conditions = criterion["conditions"];
                if (conditions.contains("items") && conditions["items"].is_array()) {
                    for (const auto& predicate : conditions["items"]) {
                        if (!predicate.is_object() || !predicate.contains("items")) continue;
                        std::set<std::string> set;
                        collectItemsOf(base, predicate["items"], set);
                        if (!set.empty()) c.itemSets.push_back(std::move(set));
                    }
                }
                // (inventory_changed's slots: how many are occupied, at least this many)
                if (conditions.contains("slots") && conditions["slots"].is_object() && conditions["slots"].contains("occupied") && conditions["slots"]["occupied"].is_object()) {
                    c.slotsMin = conditions["slots"]["occupied"].value("min", 0);
                }
                if (conditions.contains("to") && conditions["to"].is_string()) c.dimension = withoutNamespace(conditions["to"].get<std::string>());
                if (c.trigger != "minecraft:inventory_changed" && c.trigger != "minecraft:changed_dimension") readEventConditions(base, conditions, c);
            }
            d.criteria[name] = std::move(c);
        }
    }
    if (json.contains("requirements") && json["requirements"].is_array()) {
        for (const auto& group : json["requirements"]) {
            std::vector<std::string> names;
            if (group.is_array()) {
                for (const auto& n : group) {
                    if (n.is_string()) names.push_back(n.get<std::string>());
                }
            }
            d.requirements.push_back(std::move(names));
        }
    } else {
        for (const auto& [name, c] : d.criteria) d.requirements.push_back({name});  // (no list: every criterion is needed)
    }
}

// The tidy layout of a tree: a leaf takes the next row, a parent stands in the middle of its first and last child, and every step down is one column across.
void layout(std::vector<AdvancementDef>& defs, int node, int depth, float& nextRow) {
    AdvancementDef& d = defs[static_cast<std::size_t>(node)];
    d.x = static_cast<float>(depth);
    if (d.children.empty()) {
        d.y = nextRow;
        nextRow += 1.0f;
        return;
    }
    for (const int child : d.children) layout(defs, child, depth + 1, nextRow);
    d.y = (defs[static_cast<std::size_t>(d.children.front())].y + defs[static_cast<std::size_t>(d.children.back())].y) / 2.0f;
}

}  // namespace

std::string AdvancementDef::titleKey() const {
    std::string key = "advancements.";
    for (const char c : id) key += c == '/' ? '.' : c;
    return key + ".title";
}

std::string AdvancementDef::descriptionKey() const {
    std::string key = "advancements.";
    for (const char c : id) key += c == '/' ? '.' : c;
    return key + ".description";
}

std::shared_ptr<const AdvancementTree> AdvancementTree::load(const std::filesystem::path& dataDir) {
    auto tree = std::make_shared<AdvancementTree>();
    std::error_code ec;
    // (The data folder is the one that holds minecraft/, or the one that holds data/.)
    const std::filesystem::path base = std::filesystem::is_directory(dataDir / "minecraft" / "advancement", ec) ? dataDir : dataDir / "data";
    const std::filesystem::path root = base / "minecraft" / "advancement";
    for (const char* tab : {"story", "nether", "end", "adventure", "husbandry"}) {
        const std::filesystem::path folder = root / tab;
        if (!std::filesystem::is_directory(folder, ec)) continue;
        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(folder, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == ".json") files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (const std::filesystem::path& file : files) {
            const auto json = readJson(file);
            if (!json || !json->contains("display") || !(*json)["display"].is_object()) continue;  // (the recipes have none)
            AdvancementDef d;
            d.id = std::filesystem::relative(file, root, ec).generic_string();
            d.id = d.id.substr(0, d.id.size() - 5);
            d.tab = tab;
            if (json->contains("parent") && (*json)["parent"].is_string()) d.parent = withoutNamespace((*json)["parent"].get<std::string>());
            const nlohmann::json& display = (*json)["display"];
            if (display.contains("icon") && display["icon"].is_object() && display["icon"].contains("id")) d.icon = withoutNamespace(display["icon"]["id"].get<std::string>());
            if (display.contains("frame") && display["frame"].is_string()) d.frame = display["frame"].get<std::string>();
            if (display.contains("background") && display["background"].is_string()) d.background = withoutNamespace(display["background"].get<std::string>());
            d.hidden = display.value("hidden", false);
            d.showToast = display.value("show_toast", true);
            readCriteria(*json, base, d);
            tree->defs_.push_back(std::move(d));
        }
    }
    // The recipe advancements: no display, and rewards.recipes. Their criteria unlock the recipes (evaluateRecipes), they are not shown in a tab.
    const std::filesystem::path recipeFolder = root / "recipes";
    if (std::filesystem::is_directory(recipeFolder, ec)) {
        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(recipeFolder, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == ".json") files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (const std::filesystem::path& file : files) {
            const auto json = readJson(file);
            if (!json || !json->contains("rewards") || !(*json)["rewards"].is_object() || !(*json)["rewards"].contains("recipes") || !(*json)["rewards"]["recipes"].is_array()) continue;
            AdvancementDef d;
            d.id = std::filesystem::relative(file, root, ec).generic_string();
            d.id = d.id.substr(0, d.id.size() - 5);
            d.tab = "recipes";
            for (const auto& recipe : (*json)["rewards"]["recipes"]) {
                if (recipe.is_string()) d.rewardRecipes.push_back(withoutNamespace(recipe.get<std::string>()));
            }
            readCriteria(*json, base, d);
            tree->recipes_.push_back(std::move(d));
        }
    }
    // The links: children in file order, and a tab for every root.
    std::map<std::string, int> index;
    for (std::size_t i = 0; i < tree->defs_.size(); ++i) index[tree->defs_[i].id] = static_cast<int>(i);
    for (std::size_t i = 0; i < tree->defs_.size(); ++i) {
        const AdvancementDef& d = tree->defs_[i];
        const auto parent = index.find(d.parent);
        if (d.parent.empty() || parent == index.end()) tree->roots_.push_back(static_cast<int>(i));
        else tree->defs_[static_cast<std::size_t>(parent->second)].children.push_back(static_cast<int>(i));
    }
    for (const int r : tree->roots_) {
        float row = 0.0f;
        layout(tree->defs_, r, 0, row);
    }
    return tree;
}

int AdvancementTree::indexOf(const std::string& id) const {
    for (std::size_t i = 0; i < defs_.size(); ++i) {
        if (defs_[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

std::vector<int> AdvancementTree::tabOf(int root) const {
    std::vector<int> out;
    std::vector<int> stack{root};
    while (!stack.empty()) {
        const int n = stack.back();
        stack.pop_back();
        out.push_back(n);
        const auto& children = defs_[static_cast<std::size_t>(n)].children;
        for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back(*it);
    }
    return out;
}

void AdvancementTree::evaluate(std::set<std::string>& progress, const AdvancementContext& context, const std::function<void(const AdvancementDef&)>& onDone) const {
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        for (const auto& [name, criterion] : d.criteria) {
            const std::string key = d.id + "#" + name;
            if (progress.count(key) == 0 && met(criterion, context)) progress.insert(key);
        }
        complete(progress, d, onDone);
    }
}

void AdvancementTree::evaluateRecipes(std::set<std::string>& progress, const AdvancementContext& context) const {
    for (const AdvancementDef& d : recipes_) {
        if (progress.count(d.id) != 0) continue;
        for (const auto& [name, criterion] : d.criteria) {
            const std::string key = d.id + "#" + name;
            if (progress.count(key) == 0 && met(criterion, context)) progress.insert(key);
        }
        complete(progress, d, {});  // (a recipe is no tab's advancement: nothing is told)
    }
}

std::set<std::string> AdvancementTree::unlockedRecipes(const std::set<std::string>& progress) const {
    std::set<std::string> out;
    for (const AdvancementDef& d : recipes_) {
        if (progress.count(d.id) != 0) out.insert(d.rewardRecipes.begin(), d.rewardRecipes.end());
    }
    return out;
}

void AdvancementTree::complete(std::set<std::string>& progress, const AdvancementDef& d, const std::function<void(const AdvancementDef&)>& onDone) const {
    bool done = !d.requirements.empty();
    for (const auto& group : d.requirements) {
        bool any = false;
        for (const std::string& name : group) any = any || progress.count(d.id + "#" + name) != 0;
        done = done && any;
    }
    if (done) {
        progress.insert(d.id);
        if (onDone) onDone(d);
    }
}

void AdvancementTree::fell(std::set<std::string>& progress, double startY, double endY, double distance, const std::function<void(const AdvancementDef&)>& onDone) const {
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        bool changed = false;
        for (const auto& [name, c] : d.criteria) {
            if (c.trigger != "minecraft:fall_from_height" || c.unchecked) continue;
            if (c.verticalMin > 0.0 && distance < c.verticalMin) continue;
            if (c.hasStartY && startY < c.startYMin) continue;
            if (c.hasY && (endY < c.yMin || endY > c.yMax)) continue;
            changed = progress.insert(d.id + "#" + name).second || changed;
        }
        if (changed) complete(progress, d, onDone);
    }
}

// Whether each of `wanted` (from `i` on) can be given a victim of its own: a depth-first search over the victims not yet taken.
static bool victimsMatch(const std::vector<std::set<std::string>>& wanted, const std::vector<std::string>& victims, std::size_t i, std::vector<bool>& taken) {
    if (i == wanted.size()) return true;
    for (std::size_t v = 0; v < victims.size(); ++v) {
        if (taken[v] || wanted[i].count(victims[v]) == 0) continue;
        taken[v] = true;
        const bool rest = victimsMatch(wanted, victims, i + 1, taken);
        taken[v] = false;
        if (rest) return true;
    }
    return false;
}

void AdvancementTree::killedByArrow(std::set<std::string>& progress, const std::vector<std::string>& victims, const std::string& weapon,
                                    const std::function<void(const AdvancementDef&)>& onDone) const {
    if (victims.empty()) return;
    const std::size_t distinct = std::set<std::string>(victims.begin(), victims.end()).size();
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        bool changed = false;
        for (const auto& [name, c] : d.criteria) {
            if (c.trigger != "minecraft:killed_by_arrow" || c.unchecked) continue;
            if (!c.items.empty() && c.items.count(weapon) == 0) continue;  // fired_from_weapon
            if (c.uniqueTypes > 0 && distinct < static_cast<std::size_t>(c.uniqueTypes)) continue;
            std::vector<bool> taken(victims.size(), false);
            if (!victimsMatch(c.victims, victims, 0, taken)) continue;
            changed = progress.insert(d.id + "#" + name).second || changed;
        }
        if (changed) complete(progress, d, onDone);
    }
}

void AdvancementTree::happened(std::set<std::string>& progress, const std::string& trigger, const std::string& entity, const std::string& item, const std::string& block,
                               const std::function<void(const AdvancementDef&)>& onDone, const std::string& potion, const std::string& recipe, const std::string& lootTable, int value, double distance, const std::string& direct,
                               const std::set<std::string>& facts, const LocationLookup& around) const {
    const std::string full = "minecraft:" + trigger;
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        bool changed = false;
        for (const auto& [name, c] : d.criteria) {
            if (c.trigger != full || c.unchecked) continue;
            if (c.hasEffects) continue;  // (effects_changed with effects: met() looks at the effects the player has, not at the event)
            if (c.hasY || !c.parents.empty() || !c.partners.empty()) continue;  // (a height, or the parents of a breeding: bred() and traded() are told those)
            if (!c.entities.empty() && c.entities.count(entity) == 0) continue;
            if (!std::includes(facts.begin(), facts.end(), c.facts.begin(), c.facts.end())) continue;  // (the entity is a baby, or has the variant, that the criterion asks for)
            if (c.location && (!around || !meetsLocation(*c.location, around, item, facts))) continue;  // (the blocks next to the event, read by the caller)
            if (!c.items.empty() && c.items.count(item) == 0) continue;
            if (!c.blocks.empty() && c.blocks.count(block) == 0) continue;
            if (!c.potions.empty() && c.potions.count(potion) == 0) continue;
            if (!c.recipes.empty() && c.recipes.count(recipe) == 0) continue;
            if (!c.lootTables.empty() && c.lootTables.count(withoutNamespace(lootTable)) == 0) continue;
            if (c.hasLevel && (value < c.levelMin || value > c.levelMax)) continue;
            if (c.horizontalMin > 0.0 && distance < c.horizontalMin) continue;
            if (c.verticalMin > 0.0 && distance < c.verticalMin) continue;
            if (!c.directs.empty() && c.directs.count(direct) == 0) continue;  // killing_blow: the projectile that made the kill
            if (c.projectileBlow && direct.empty()) continue;                 // (a blow that was no projectile's)
            changed = progress.insert(d.id + "#" + name).second || changed;
        }
        if (changed) complete(progress, d, onDone);
    }
}

void AdvancementTree::bred(std::set<std::string>& progress, const std::string& child, const std::string& parent, const std::string& partner,
                           const std::function<void(const AdvancementDef&)>& onDone) const {
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        bool changed = false;
        for (const auto& [name, c] : d.criteria) {
            if (c.trigger != "minecraft:bred_animals" || c.unchecked) continue;
            if (!c.entities.empty() && c.entities.count(child) == 0) continue;
            if (!c.parents.empty() && c.parents.count(parent) == 0) continue;
            if (!c.partners.empty() && c.partners.count(partner) == 0) continue;
            changed = progress.insert(d.id + "#" + name).second || changed;
        }
        if (changed) complete(progress, d, onDone);
    }
}

void AdvancementTree::beeNestDestroyed(std::set<std::string>& progress, const std::string& block, const std::set<std::string>& enchantments, int bees,
                                       const std::function<void(const AdvancementDef&)>& onDone) const {
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        bool changed = false;
        for (const auto& [name, c] : d.criteria) {
            if (c.trigger != "minecraft:bee_nest_destroyed" || c.unchecked) continue;
            if (!c.blocks.empty() && c.blocks.count(block) == 0) continue;
            bool hasAll = true;
            for (const std::string& wanted : c.enchantments) hasAll = hasAll && enchantments.count(wanted) != 0;
            if (!hasAll) continue;
            if (c.hasLevel && (bees < c.levelMin || bees > c.levelMax)) continue;
            changed = progress.insert(d.id + "#" + name).second || changed;
        }
        if (changed) complete(progress, d, onDone);
    }
}

void AdvancementTree::traded(std::set<std::string>& progress, double y, const std::function<void(const AdvancementDef&)>& onDone) const {
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        bool changed = false;
        for (const auto& [name, c] : d.criteria) {
            if (c.trigger != "minecraft:villager_trade" || c.unchecked) continue;
            if (c.hasY && (y < c.yMin || y > c.yMax)) continue;  // (the player's feet, as the predicate's position)
            changed = progress.insert(d.id + "#" + name).second || changed;
        }
        if (changed) complete(progress, d, onDone);
    }
}

bool AdvancementTree::visible(int index, const std::set<std::string>& progress) const {
    const AdvancementDef& d = defs_[static_cast<std::size_t>(index)];
    if (progress.count(d.id) != 0) return true;
    if (d.hidden) return false;
    if (d.parent.empty()) return true;
    if (progress.count(d.parent) != 0) return true;
    const int p = indexOf(d.parent);
    if (p < 0) return true;
    const AdvancementDef& parent = defs_[static_cast<std::size_t>(p)];
    return parent.parent.empty() || progress.count(parent.parent) != 0;  // (a root's children show at once; the others two steps from what is done)
}

std::pair<int, int> AdvancementTree::count(int root, const std::set<std::string>& progress) const {
    int done = 0, total = 0;
    for (const int n : tabOf(root)) {
        ++total;
        done += progress.count(defs_[static_cast<std::size_t>(n)].id) != 0 ? 1 : 0;
    }
    return {done, total};
}

}  // namespace falcon
