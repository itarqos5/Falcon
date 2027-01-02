#include "falcon/world/stations.hpp"

#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

std::optional<json> readJson(const fs::path& file) {
    std::ifstream in(file);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    return doc;
}

// An ingredient as the game's recipe files write it: "minecraft:stone", "#minecraft:stone_bricks", a list of either, or the {"item": ...} /
// {"tag": ...} form. False when it names nothing this game has.
bool readIngredient(const json& node, const ItemRegistry& items, const ItemTags& tags, Ingredient& out) {
    std::vector<std::uint16_t> ids;
    const std::function<void(const json&)> add = [&](const json& n) {
        if (n.is_string()) {
            const std::string s = n.get<std::string>();
            if (!s.empty() && s[0] == '#') {
                const std::vector<std::uint16_t>& members = tags.items(s);
                ids.insert(ids.end(), members.begin(), members.end());
            } else if (const auto item = items.find(s)) {
                ids.push_back(itemId(*item));
            }
        } else if (n.is_array()) {
            for (const json& e : n) add(e);
        } else if (n.is_object()) {
            const bool isTag = n.contains("tag");
            const char* key = isTag ? "tag" : "item";
            if (!n.contains(key) || !n[key].is_string()) return;
            std::string s = n[key].get<std::string>();
            if (isTag && (s.empty() || s[0] != '#')) s.insert(s.begin(), '#');
            add(json(s));
        }
    };
    add(node);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    out.items = std::move(ids);
    return !out.items.empty();
}

bool readResult(const json& node, const ItemRegistry& items, ItemStack& out) {
    if (!node.is_object() || !node.contains("id") || !node["id"].is_string()) return false;
    const auto item = items.find(node["id"].get<std::string>());
    if (!item) return false;
    out = ItemStack(*item, node.value("count", 1));
    return true;
}

// The colour names of the game's DyeColor, in its own order (the only colours a dye has).
bool isDyeColour(std::string_view name) {
    static constexpr const char* kColours[] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                               "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
    for (const char* colour : kColours) {
        if (name == colour) return true;
    }
    return false;
}

bool endsWith(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The tables

void StationData::defineStonecutting(std::string id, Ingredient ingredient, ItemStack result) {
    stonecutting_.push_back({std::move(id), std::move(ingredient), std::move(result)});
}

void StationData::defineSmithingTransform(std::string id, Ingredient templateItem, Ingredient base, Ingredient addition, ItemStack result) {
    smithingTransform_.push_back({std::move(id), std::move(templateItem), std::move(base), std::move(addition), std::move(result)});
}

void StationData::defineSmithingTrim(std::string id, Ingredient templateItem, Ingredient base, Ingredient addition, std::string pattern) {
    smithingTrim_.push_back({std::move(id), std::move(templateItem), std::move(base), std::move(addition), std::move(pattern)});
}

void StationData::defineBannerPattern(BannerPattern pattern) { patterns_.push_back(std::move(pattern)); }

void StationData::defineTag(std::string name, std::vector<std::uint16_t> items) {
    name = std::string(stripNamespace(name));
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    tags_[name] = std::move(items);
}

Ingredient StationData::tag(std::string_view name) const {
    Ingredient out;
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    const auto it = tags_.find(std::string(stripNamespace(name)));
    if (it != tags_.end()) out.items = it->second;
    return out;
}

std::vector<const StonecuttingRecipe*> StationData::stonecuttingFor(Item input) const {
    std::vector<const StonecuttingRecipe*> list;
    if (input == Item::Air) return list;
    for (const StonecuttingRecipe& recipe : stonecutting_) {
        if (recipe.ingredient.test(input)) list.push_back(&recipe);
    }
    return list;
}

const StonecuttingRecipe* StationData::stonecuttingById(std::string_view id) const {
    for (const StonecuttingRecipe& recipe : stonecutting_) {
        if (recipe.id == id) return &recipe;
    }
    return nullptr;
}

const SmithingTransformRecipe* StationData::findSmithingTransform(const ItemStack& templateStack, const ItemStack& base, const ItemStack& addition) const {
    if (templateStack.isEmpty() || base.isEmpty() || addition.isEmpty()) return nullptr;
    for (const SmithingTransformRecipe& recipe : smithingTransform_) {
        if (recipe.templateItem.test(templateStack.item) && recipe.base.test(base.item) && recipe.addition.test(addition.item)) return &recipe;
    }
    return nullptr;
}

const SmithingTrimRecipe* StationData::findSmithingTrim(const ItemStack& templateStack, const ItemStack& base, const ItemStack& addition) const {
    if (templateStack.isEmpty() || base.isEmpty() || addition.isEmpty()) return nullptr;
    for (const SmithingTrimRecipe& recipe : smithingTrim_) {
        if (recipe.templateItem.test(templateStack.item) && recipe.base.test(base.item) && recipe.addition.test(addition.item)) return &recipe;
    }
    return nullptr;
}

std::string StationData::trimMaterialOf(Item item) const {
    const auto it = trimMaterials_.find(itemId(item));
    return it == trimMaterials_.end() ? std::string() : it->second;
}

const BannerPattern* StationData::bannerPattern(std::string_view id) const {
    for (const BannerPattern& pattern : patterns_) {
        if (pattern.id == id) return &pattern;
    }
    return nullptr;
}

bool StationData::isPatternItem(Item item) const {
    if (item == Item::Air) return false;
    for (const BannerPattern& pattern : patterns_) {
        if (pattern.item == itemId(item)) return true;
    }
    return false;
}

bool StationData::patternUnlocked(const BannerPattern& pattern, const std::function<bool(Item)>& has) const {
    if (pattern.noItemRequired) return true;
    if (pattern.item == 0) return false;
    return has && has(static_cast<Item>(pattern.item));
}

// ---------------------------------------------------------------------------------------------------------------
// Loading

class StationBuilder {
public:
    // The recipes that live in data/minecraft/recipe beside the crafting ones. The game keeps no stonecutting or smithing folder (its
    // files are named <result>_from_<input>_stonecutting.json, or <template>_smithing[_trim].json), so every file is looked at by type.
    static void recipes(StationData& data, const fs::path& root, const ItemRegistry& items, const ItemTags& tags) {
        std::error_code ec;
        std::vector<fs::path> files;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file() && it->path().extension() == ".json") files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            const auto doc = readJson(file);
            if (!doc) continue;
            const std::string type = std::string(stripNamespace(doc->value("type", std::string())));
            const std::string id = file.stem().string();
            if (type == "stonecutting") {
                StonecuttingRecipe r;
                r.id = id;
                ItemStack out;
                if (!readIngredient(doc->value("ingredient", json()), items, tags, r.ingredient) || !readResult(doc->value("result", json()), items, out)) continue;
                r.result = std::move(out);
                data.stonecutting_.push_back(std::move(r));
            } else if (type == "smithing_transform") {
                SmithingTransformRecipe r;
                r.id = id;
                ItemStack out;
                if (!readIngredient(doc->value("template", json()), items, tags, r.templateItem) ||
                    !readIngredient(doc->value("base", json()), items, tags, r.base) ||
                    !readIngredient(doc->value("addition", json()), items, tags, r.addition) || !readResult(doc->value("result", json()), items, out)) {
                    continue;
                }
                r.result = std::move(out);
                data.smithingTransform_.push_back(std::move(r));
            } else if (type == "smithing_trim") {
                SmithingTrimRecipe r;
                r.id = id;
                const auto pattern = doc->find("pattern");
                if (pattern == doc->end() || !pattern->is_string()) continue;
                if (!readIngredient(doc->value("template", json()), items, tags, r.templateItem) ||
                    !readIngredient(doc->value("base", json()), items, tags, r.base) || !readIngredient(doc->value("addition", json()), items, tags, r.addition)) {
                    continue;
                }
                r.pattern = pattern->get<std::string>();
                data.smithingTrim_.push_back(std::move(r));
            }
        }
    }

    // data/minecraft/banner_pattern/<name>.json: the picture and the name of one pattern.
    static void patterns(StationData& data, const fs::path& root) {
        std::error_code ec;
        std::vector<fs::path> files;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file() && it->path().extension() == ".json") files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            const auto doc = readJson(file);
            if (!doc) continue;
            BannerPattern pattern;
            pattern.id = "minecraft:" + file.stem().string();
            pattern.assetId = doc->value("asset_id", pattern.id);
            pattern.translationKey = doc->value("translation_key", "block.minecraft.banner." + file.stem().string());
            data.patterns_.push_back(std::move(pattern));
        }
    }

    // data/minecraft/tags/banner_pattern: no_item_required (the patterns anyone may pick) and pattern_item/<name> (the patterns the item
    // "<name>_banner_pattern" unlocks: the tag is named after the item, not after the pattern).
    static void patternTags(StationData& data, const fs::path& root, const ItemRegistry& items) {
        std::error_code ec;
        const auto valuesOf = [](const json& doc) {
            std::vector<std::string> values;
            const auto v = doc.find("values");
            if (v == doc.end() || !v->is_array()) return values;
            for (const json& e : *v) {
                if (e.is_string()) values.push_back(e.get<std::string>());
                else if (e.is_object() && e.contains("id") && e["id"].is_string()) values.push_back(e["id"].get<std::string>());
            }
            return values;
        };
        if (const auto doc = readJson(root / "no_item_required.json")) {
            for (const std::string& id : valuesOf(*doc)) {
                for (BannerPattern& pattern : data.patterns_) {
                    if (pattern.id == id) pattern.noItemRequired = true;
                }
            }
        }
        for (fs::directory_iterator it(root / "pattern_item", ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file() || it->path().extension() != ".json") continue;
            const auto doc = readJson(it->path());
            if (!doc) continue;
            const std::string base = it->path().stem().string();
            const auto item = items.find(base + "_banner_pattern");
            if (!item) continue;  // (a pattern item this game's items do not have)
            for (const std::string& id : valuesOf(*doc)) {
                for (BannerPattern& pattern : data.patterns_) {
                    if (pattern.id == id) pattern.item = itemId(*item);
                }
            }
        }
    }

    // items.json's provides_trim_material: which material an item gives a trim (an iron ingot is the iron trim).
    static void trimMaterials(StationData& data, const fs::path& dir, const ItemRegistry& items) {
        std::ifstream in(dir / "items.json");
        if (!in) return;
        const json doc = json::parse(in, nullptr, false);
        if (doc.is_discarded() || !doc.is_object()) return;
        for (auto it = doc.begin(); it != doc.end(); ++it) {
            if (!it.value().is_object()) continue;
            const auto provided = it.value().find("minecraft:provides_trim_material");
            if (provided == it.value().end() || !provided->is_string()) continue;
            const auto item = items.find(it.key());
            if (!item) continue;
            data.trimMaterials_[itemId(*item)] = provided->get<std::string>();
        }
    }

    static void itemTags(StationData& data, const ItemTags& tags) {
        for (const char* name : {"banners", "loom_dyes", "beacon_payment_items"}) {
            data.defineTag(name, tags.items(name));
        }
        data.banners_.items = data.tag("banners").items;
        data.loomDyes_.items = data.tag("loom_dyes").items;
        data.beaconPayment_.items = data.tag("beacon_payment_items").items;
    }
};

std::shared_ptr<const StationData> StationData::loadFromGameData(const fs::path& dataRoot, const ItemRegistry& items, std::string& error) {
    const fs::path minecraft = dataRoot / "data" / "minecraft";
    std::error_code ec;
    if (!fs::is_directory(minecraft, ec)) {
        error = "no data/minecraft in " + dataRoot.string();
        return nullptr;
    }
    auto data = std::make_shared<StationData>();
    std::string tagError;
    const ItemTags tags = ItemTags::load(dataRoot, items, tagError);
    if (!tagError.empty()) falcon::log::line("stations: %s (the beacon's payment and the loom's slots take nothing)\n", tagError.c_str());
    StationBuilder::itemTags(*data, tags);
    StationBuilder::recipes(*data, minecraft / "recipe", items, tags);
    StationBuilder::patterns(*data, minecraft / "banner_pattern");
    StationBuilder::patternTags(*data, minecraft / "tags" / "banner_pattern", items);
    StationBuilder::trimMaterials(*data, dataRoot, items);
    if (data->size() == 0) {
        error = "no stonecutting or smithing recipe and no banner pattern could be read from " + minecraft.string();
        return nullptr;
    }
    data->fromGameData_ = true;
    return data;
}

// ---------------------------------------------------------------------------------------------------------------
// The tables that are installed (read on the loading thread at start-up)

namespace {
std::mutex g_stationsMutex;
std::shared_ptr<const StationData> g_stations;
}  // namespace

void installStationData(std::shared_ptr<const StationData> data) {
    std::lock_guard<std::mutex> lock(g_stationsMutex);
    g_stations = std::move(data);
}
const StationData* stationDataInstalled() {
    std::lock_guard<std::mutex> lock(g_stationsMutex);
    return g_stations.get();
}
std::shared_ptr<const StationData> currentStationData() {
    std::lock_guard<std::mutex> lock(g_stationsMutex);
    return g_stations;
}

// ---------------------------------------------------------------------------------------------------------------
// The loom

std::string dyeColour(std::string_view itemName) {
    const std::string_view bare = stripNamespace(itemName);
    if (!endsWith(bare, "_dye")) return {};
    const std::string colour(bare.substr(0, bare.size() - 4));
    return isDyeColour(colour) ? colour : std::string();
}

std::string bannerColour(std::string_view itemName) {
    const std::string_view bare = stripNamespace(itemName);
    if (!endsWith(bare, "_banner")) return {};
    const std::string colour(bare.substr(0, bare.size() - 7));
    return isDyeColour(colour) ? colour : std::string();
}

std::string withBannerPattern(const std::string& components, const std::string& patternId, const std::string& colour) {
    const std::string entry = "{pattern:\"" + patternId + "\",color:\"" + colour + "\"}";
    const std::string key = "banner_patterns";
    const std::size_t at = components.find(key);
    if (at == std::string::npos) {
        // No layer yet: the component goes in beside whatever the item already carries.
        std::string rest = components;
        if (!rest.empty() && rest.front() == '{') rest.erase(rest.begin());
        if (!rest.empty() && rest.back() == '}') rest.pop_back();
        return "{" + (rest.empty() ? std::string() : rest + ",") + key + ":[" + entry + "]}";
    }
    // A layer is added to the list that is there ("banner_patterns: [...]").
    const std::size_t open = components.find('[', at);
    if (open == std::string::npos) return components;
    const std::size_t close = components.find(']', open);
    if (close == std::string::npos) return components;
    const bool listEmpty = components.find_first_not_of(" \t\r\n", open + 1) == close;
    std::string out = components;
    out.insert(close, (listEmpty ? "" : ",") + entry);
    return out;
}

std::string withTrim(const std::string& components, const std::string& pattern, const std::string& material) {
    const std::string trim = "{trim:{material:\"" + material + "\",pattern:\"" + pattern + "\"}}";
    std::string rest = components;
    if (!rest.empty() && rest.front() == '{') rest.erase(rest.begin());
    if (!rest.empty() && rest.back() == '}') rest.pop_back();
    if (rest.find("trim:") != std::string::npos) return components;  // (a trim of its own is not replaced: the game keeps the first)
    return "{" + (rest.empty() ? std::string() : rest + ",") + trim.substr(1);
}

std::optional<LoomResult> loomResult(const ItemStack& banner, const ItemStack& dye, const BannerPattern& pattern, const ItemRegistry& items) {
    if (banner.isEmpty() || dye.isEmpty()) return std::nullopt;
    const std::string colour = dyeColour(items.item(dye.item).name);
    if (colour.empty()) return std::nullopt;
    // The game keeps at most 20 layers on a banner (LoomMenu / BannerItem): past that the loom makes nothing.
    int layers = 0;
    for (std::size_t at = banner.components.find("\"pattern\":"); at != std::string::npos; at = banner.components.find("\"pattern\":", at + 10)) ++layers;
    if (layers >= 20) return std::nullopt;
    LoomResult out;
    out.stack = banner;
    out.stack.count = 1;
    out.stack.components = withBannerPattern(banner.components, pattern.id, colour);
    // The game names a patterned banner after its last layer and the colour of it ("Red Field Masoned"); the key is the pattern's own, with the
    // dye's colour on the end.
    const std::string base = pattern.translationKey.empty() ? "block.minecraft.banner." + std::string(stripNamespace(pattern.assetId)) : pattern.translationKey;
    out.nameKey = base + "." + colour;
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// The grindstone

GrindstoneResult grindstoneResult(const ItemStack& first, const ItemStack& second, const EnchantmentRegistry* enchantments) {
    GrindstoneResult out;
    if (first.isEmpty() && second.isEmpty()) return out;
    // GrindstoneMenu.computeResult: nothing is ground unless both inputs have at most one item each.
    if (first.count > 1 || second.count > 1) return out;
    const ItemStack& single = first.isEmpty() ? second : first;
    if (first.isEmpty() || second.isEmpty()) {
        // One item is ground only when it has an enchantment to take off (an enchanted book included, which is not worn). Nothing is repaired:
        // GrindstoneMenu.removeNonCursesFrom only takes enchantments off.
        if (single.enchantments.empty()) return out;
        out.result = single.copy();
        out.result.count = 1;
    } else {
        // GrindstoneMenu.mergeItems: two of one kind. Worn items become one with both of their wear left added up, plus a twentieth of
        // their length (as the anvil repairs). Items that do not wear stack up to two, and only when they match.
        if (first.item != second.item) return out;
        if (first.isDamageable()) {
            const int max = first.maxDamage();
            const int remaining = (max - first.damage) + (max - second.damage) + max * 5 / 100;
            out.result = first.copy();
            out.result.count = 1;
            out.result.damage = std::max(0, max - remaining);
        } else {
            if (first.maxStackSize() < 2 || !isSameItemSameComponents(first, second)) return out;
            out.result = first.copy();
            out.result.count = 2;
        }
    }
    // EnchantmentHelper's rules for a grindstone: every enchantment that is no curse is taken off (and paid for), the curses stay.
    std::vector<AppliedEnchantment> kept;
    for (const ItemStack* source : {&first, &second}) {
        if (source->isEmpty()) continue;
        for (const AppliedEnchantment& e : source->enchantments) {
            const EnchantmentDef* def = enchantments != nullptr ? enchantments->find(e.id) : nullptr;
            const bool curse = def != nullptr && def->curse;
            if (enchantments != nullptr) out.experience += curse ? 0 : def != nullptr ? def->minCost.at(e.level) : 0;
            if (curse) {
                bool already = false;
                for (const AppliedEnchantment& k : kept) already = already || k.id == e.id;
                if (!already) kept.push_back(e);
            }
        }
    }
    out.result.enchantments = std::move(kept);
    // GrindstoneMenu.removeNonCursesFrom: an enchanted book with nothing left on it is a plain book again.
    if (out.result.type().name == "enchanted_book" && out.result.enchantments.empty()) {
        if (const auto book = itemRegistry().find("book")) out.result.item = *book;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// The smithing table

ItemStack smithingTransformResult(const SmithingTransformRecipe& recipe, const ItemStack& base) {
    ItemStack out = recipe.result;
    out.count = recipe.result.count;
    // SmithingTransformRecipe.assemble: the result takes over what the base was (a named, worn or enchanted sword keeps all of it).
    if (!base.isEmpty()) {
        out.customName = base.customName;
        out.components = base.components;
        out.damage = base.damage;
        out.workPenalty = base.workPenalty;
        out.enchantments = base.enchantments;
        out.variantName = base.variantName;
    }
    return out;
}

ItemStack smithingTrimResult(const SmithingTrimRecipe& recipe, const ItemStack& base, const std::string& material) {
    ItemStack out = base.copy();
    out.count = 1;
    out.components = withTrim(base.components, recipe.pattern, material);
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// The beacon

const std::vector<BeaconPower>& beaconPowers() {
    // MobEffect's own colours (MobEffect's constructor: the 0xRRGGBB a beacon's beam takes). Any of the six can be the power a beacon gives; `secondary`
    // marks the one the game only ever gives as a second power (regeneration, at level 4).
    static const std::vector<BeaconPower> kPowers = {
        {"speed", 1, false, 0x7CAFC6u},
        {"haste", 1, false, 0xD9C043u},
        {"resistance", 2, false, 0x9146F5u},
        {"jump_boost", 2, false, 0x22FF4Cu},
        {"strength", 3, false, 0x932423u},
        {"regeneration", 4, true, 0xCD5CABu},
    };
    return kPowers;
}

const BeaconPower* beaconPowerById(std::string_view id) {
    for (const BeaconPower& power : beaconPowers()) {
        if (power.id == id) return &power;
    }
    return nullptr;
}

bool beaconPowerAllowed(const BeaconPower& power, int level) { return level >= power.level; }

int beaconLevelOf(const std::function<bool(int dx, int dy, int dz)>& isBase) {
    // BeaconBlockEntity.updateBase: up to four layers under the beacon, each a square 2*layer+1 wide, its inside being the layer above it. A layer
    // that is not whole stops the count. `isBase` is asked for the ring of each layer only — but for the first layer that is all nine cells, the block
    // the beacon stands on included (only the inside of a layer from the second one up has already been checked, as the layer above it).
    int level = 0;
    for (int layer = 1; layer <= 4; ++layer) {
        bool whole = true;
        for (int dz = -layer; dz <= layer && whole; ++dz) {
            for (int dx = -layer; dx <= layer; ++dx) {
                if (layer > 1 && std::abs(dx) != layer && std::abs(dz) != layer) continue;
                if (!isBase(dx, layer, dz)) {
                    whole = false;
                    break;
                }
            }
        }
        if (!whole) break;
        level = layer;
    }
    return level;
}

int beaconRadius(int level) { return level <= 0 ? 0 : level * 10 + 10; }

int beaconDuration(int level) { return level <= 0 ? 0 : (9 + level * 2) * 20; }

int beaconAmplifier(int level, std::string_view primary, std::string_view secondary) {
    return level >= 4 && !primary.empty() && primary == secondary ? 1 : 0;
}

}  // namespace falcon
