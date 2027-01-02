#include "falcon/world/breeding.hpp"
#include "falcon/world/sulfur_cube.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <functional>
#include <initializer_list>

namespace falcon {
namespace fs = std::filesystem;

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

}  // namespace

const std::vector<AnimalRule>& animalRules() {
    // One row for each species Falcon has that the game lets breed or tame, named after the game's class that decides it (Cow.isFood, Wolf.mobInteract,
    // Cat.mobInteract, Parrot.mobInteract, AbstractHorse.mobInteract). Mooshrooms eat their cow's food; a donkey and a mule eat a horse's.
    static const std::vector<AnimalRule> table = {
        {"pig", "pig_food", nullptr, false, 0, false},
        {"cow", "cow_food", nullptr, false, 0, false},
        {"mooshroom", "cow_food", nullptr, false, 0, false},
        {"sheep", "sheep_food", nullptr, false, 0, false},
        {"chicken", "chicken_food", nullptr, false, 0, false},
        {"rabbit", "rabbit_food", nullptr, false, 0, false},
        {"goat", "goat_food", nullptr, false, 0, false},
        {"fox", "fox_food", nullptr, false, 0, false},
        {"panda", "panda_food", nullptr, false, 0, false},
        {"turtle", "turtle_food", nullptr, false, 0, false},
        {"strider", "strider_food", nullptr, false, 0, false},
        {"hoglin", "hoglin_food", nullptr, false, 0, false},
        {"sniffer", "sniffer_food", nullptr, false, 0, false},
        {"frog", "frog_food", nullptr, false, 0, false},
        {"axolotl", "axolotl_food", nullptr, false, 0, false},
        {"armadillo", "armadillo_food", nullptr, false, 0, false},
        {"camel_husk", "camel_husk_food", nullptr, false, 0, false},
        {"camel", "camel_food", nullptr, false, 0, false},
        {"wolf", "wolf_food", "bone", false, 3, false},
        {"cat", "cat_food", "cat_food", true, 3, false},
        {"ocelot", "ocelot_food", "cat_food", true, 3, false},
        {"parrot", "parrot_food", "parrot_food", true, 10, false},
        {"horse", "horse_food", nullptr, false, 3, true},
        {"donkey", "horse_food", nullptr, false, 3, true},
        {"mule", "horse_food", nullptr, false, 3, true},
        {"llama", "llama_food", nullptr, false, 3, true},
        {"nautilus", "nautilus_food", "nautilus_taming_items", true, 3, false},
        {"zombie_nautilus", nullptr, "nautilus_taming_items", true, 3, false},
    };
    return table;
}

const AnimalRule* animalRule(std::string_view species) {
    for (const AnimalRule& rule : animalRules()) {
        if (species == rule.species) return &rule;
    }
    return nullptr;
}

std::string woolItemName(int dye) {
    if (dye < 0 || dye >= static_cast<int>(kAnimalDyes.size())) return {};
    return std::string(kAnimalDyes[static_cast<std::size_t>(dye)].name) + "_wool";
}

int dyeOfItem(std::string_view itemName) {
    constexpr std::string_view kSuffix = "_dye";
    if (itemName.size() <= kSuffix.size() || itemName.compare(itemName.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0) return -1;
    const std::string_view colour = itemName.substr(0, itemName.size() - kSuffix.size());
    for (std::size_t i = 0; i < kAnimalDyes.size(); ++i) {
        if (colour == kAnimalDyes[i].name) return static_cast<int>(i);
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------------------------
// The foods

void AnimalFoods::define(std::string_view tag, std::vector<std::uint16_t> items) {
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    tags_[std::string(stripNamespace(tag))] = std::move(items);
}

bool AnimalFoods::hasTag(std::string_view tag) const { return tags_.find(stripNamespace(tag)) != tags_.end(); }

const std::vector<std::uint16_t>& AnimalFoods::tag(std::string_view tag) const {
    static const std::vector<std::uint16_t> kNone;
    const auto it = tags_.find(stripNamespace(tag));
    return it == tags_.end() ? kNone : it->second;
}

bool AnimalFoods::inTag(std::string_view tag, Item item) const {
    const std::vector<std::uint16_t>& items = this->tag(tag);
    return std::binary_search(items.begin(), items.end(), itemId(item));
}

bool AnimalFoods::breeds(std::string_view species) const {
    const AnimalRule* rule = animalRule(species);
    return rule != nullptr && rule->food != nullptr && !tag(rule->food).empty();
}

bool AnimalFoods::isFood(std::string_view species, Item item) const {
    const AnimalRule* rule = animalRule(species);
    return rule != nullptr && rule->food != nullptr && inTag(rule->food, item);
}

AnimalFoods AnimalFoods::builtIn(const ItemRegistry& items) {
    AnimalFoods out;
    const auto give = [&](const char* tag, std::initializer_list<const char*> names) {
        std::vector<std::uint16_t> ids;
        for (const char* name : names) {
            if (const auto id = items.find(name)) ids.push_back(itemId(*id));
        }
        out.define(tag, std::move(ids));
    };
    // What data/minecraft/tags/item holds in 26.3, tag by tag.
    give("cow_food", {"wheat"});
    give("sheep_food", {"wheat"});
    give("goat_food", {"wheat"});
    give("pig_food", {"carrot", "potato", "beetroot"});
    give("chicken_food", {"wheat_seeds", "melon_seeds", "pumpkin_seeds", "beetroot_seeds", "torchflower_seeds", "pitcher_pod"});
    give("parrot_food", {"wheat_seeds", "melon_seeds", "pumpkin_seeds", "beetroot_seeds", "torchflower_seeds", "pitcher_pod"});
    give("rabbit_food", {"carrot", "golden_carrot", "dandelion"});
    give("cat_food", {"cod", "salmon"});
    give("ocelot_food", {"cod", "salmon"});
    give("wolf_food", {"beef", "chicken", "cooked_beef", "cooked_chicken", "cooked_mutton", "cooked_porkchop", "cooked_rabbit", "mutton", "porkchop", "rabbit", "rotten_flesh",
                       "cod", "cooked_cod", "salmon", "cooked_salmon", "tropical_fish", "pufferfish", "rabbit_stew"});
    give("horse_food", {"wheat", "sugar", "hay_block", "apple", "carrot", "golden_carrot", "golden_apple", "enchanted_golden_apple"});
    give("llama_food", {"wheat", "hay_block"});
    give("fox_food", {"sweet_berries", "glow_berries"});
    give("panda_food", {"bamboo"});
    give("turtle_food", {"seagrass"});
    give("strider_food", {"warped_fungus"});
    give("hoglin_food", {"crimson_fungus"});
    give("sniffer_food", {"torchflower_seeds"});
    give("frog_food", {"slime_ball"});
    give("axolotl_food", {"tropical_fish_bucket"});
    give("armadillo_food", {"spider_eye"});
    give("camel_husk_food", {"rabbit_foot"});
    give("camel_food", {"cactus"});
    give("nautilus_food", {"cod", "salmon", "cooked_cod", "cooked_salmon", "tropical_fish", "pufferfish", "cod_bucket", "salmon_bucket", "tropical_fish_bucket", "pufferfish_bucket"});
    give("nautilus_taming_items", {"pufferfish", "pufferfish_bucket"});
    return out;
}

AnimalFoods AnimalFoods::load(const fs::path& gameDataDir, const ItemRegistry& items, std::string& error) {
    AnimalFoods out = builtIn(items);
    const fs::path root = gameDataDir / "data" / "minecraft" / "tags" / "item";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no item tags in " + root.string();
        return out;
    }
    // One tag file, and the tags inside it (#minecraft:meat), read from the same folder; a depth of eight is as deep as the game's own tags go.
    std::function<std::vector<std::uint16_t>(const std::string&, int)> resolve = [&](const std::string& tagName, int depth) {
        std::vector<std::uint16_t> ids;
        if (depth > 8) return ids;
        std::ifstream in(root / (tagName + ".json"));
        if (!in) return ids;
        const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
        if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return ids;
        for (const nlohmann::json& entry : doc["values"]) {
            std::string name;
            if (entry.is_string()) {
                name = entry.get<std::string>();
            } else if (entry.is_object() && entry.contains("id") && entry["id"].is_string()) {
                name = entry["id"].get<std::string>();  // (a tag entry with "required": false reads the same)
            } else {
                continue;
            }
            if (!name.empty() && name.front() == '#') {
                const std::vector<std::uint16_t> nested = resolve(std::string(stripNamespace(std::string_view(name).substr(1))), depth + 1);
                ids.insert(ids.end(), nested.begin(), nested.end());
            } else if (const auto id = items.find(name)) {
                ids.push_back(itemId(*id));
            }
        }
        return ids;
    };
    int read = 0;
    for (const AnimalRule& rule : animalRules()) {
        if (rule.food == nullptr) continue;
        std::vector<std::uint16_t> ids = resolve(rule.food, 0);
        if (ids.empty()) continue;
        out.define(rule.food, std::move(ids));
        ++read;
    }
    for (const SulfurArchetype& kind : kSulfurArchetypes) {  // (what a sulfur cube swallows)
        if (std::vector<std::uint16_t> ids = resolve(kind.tag, 0); !ids.empty()) out.define(kind.tag, std::move(ids));
    }
    if (read == 0) error = "no animal food tags in " + root.string();
    // DyeColor.getMixedColor: a sheep's lamb takes the colour two dyes make by one of the game's two-dye crafting recipes (blue and white make light
    // blue, red and yellow make orange). The mixing recipes are named after their result ("..._dye_from_..."), so only the files with "dye" in their name are read.
    std::error_code recipeError;
    const fs::path recipes = gameDataDir / "data" / "minecraft" / "recipe";
    for (fs::directory_iterator it(recipes, recipeError), end; !recipeError && it != end; it.increment(recipeError)) {
        const fs::path file = it->path();
        if (file.extension() != ".json" || file.filename().string().find("dye") == std::string::npos) continue;
        std::ifstream recipeFile(file);
        if (!recipeFile) continue;
        const nlohmann::json doc = nlohmann::json::parse(recipeFile, nullptr, false);
        if (!doc.is_object() || doc.value("type", std::string()) != "minecraft:crafting_shapeless" || !doc.contains("ingredients") ||
            !doc["ingredients"].is_array() || doc["ingredients"].size() != 2 || !doc.contains("result")) {
            continue;
        }
        const auto dyeOf = [](const nlohmann::json& entry) {
            if (!entry.is_string()) return -1;
            const std::string name = entry.get<std::string>();
            return dyeOfItem(stripNamespace(name));
        };
        const nlohmann::json& result = doc["result"];
        std::string resultId;
        if (result.is_string()) resultId = result.get<std::string>();
        if (result.is_object() && result.contains("id") && result["id"].is_string()) resultId = result["id"].get<std::string>();
        const int first = dyeOf(doc["ingredients"][0]), second = dyeOf(doc["ingredients"][1]);
        const int made = dyeOfItem(stripNamespace(resultId));
        if (first >= 0 && second >= 0 && made >= 0) out.defineMix(first, second, made);
    }
    return out;
}

void AnimalFoods::defineMix(int first, int second, int result) {
    mixes_.emplace(std::make_pair(first, second), result);  // (emplace keeps the first recipe found for a pair)
    mixes_.emplace(std::make_pair(second, first), result);
}

int AnimalFoods::mixDyes(int first, int second) const {
    const auto it = mixes_.find(std::make_pair(first, second));
    return it == mixes_.end() ? -1 : it->second;
}

bool animalTameItem(const AnimalRule& rule, const AnimalFoods& foods, std::string_view itemName, Item item) {
    if (rule.tameItem == nullptr) return false;
    if (rule.tameIsTag) return foods.inTag(rule.tameItem, item);
    return itemName == rule.tameItem;
}

}  // namespace falcon
