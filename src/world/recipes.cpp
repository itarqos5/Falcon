#include "falcon/world/recipes.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/components.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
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
    if (doc.is_discarded()) return std::nullopt;
    return doc;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Tags

void ItemTags::define(const std::string& name, std::vector<std::uint16_t> items) {
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    const std::string key = std::string(stripNamespace(name));
    for (const std::uint16_t item : items) {
        std::vector<std::string>& tags = direct_[item];
        if (std::find(tags.begin(), tags.end(), key) == tags.end()) tags.push_back(key);
    }
    tags_[key] = std::move(items);
}

const std::vector<std::uint16_t>& ItemTags::items(std::string_view name) const {
    static const std::vector<std::uint16_t> kNone;
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    const auto it = tags_.find(stripNamespace(name));
    return it == tags_.end() ? kNone : it->second;
}

bool ItemTags::contains(std::string_view name) const {
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    return tags_.find(stripNamespace(name)) != tags_.end();
}

std::vector<std::string> ItemTags::names() const {
    std::vector<std::string> out;
    out.reserve(tags_.size());
    for (const auto& [name, ids] : tags_) {
        (void)ids;
        out.push_back(name);
    }
    return out;
}

std::vector<std::string> ItemTags::directTags(std::uint16_t item) const {
    const auto it = direct_.find(item);
    return it == direct_.end() ? std::vector<std::string>() : it->second;
}

ItemTags ItemTags::load(const fs::path& gameDataDir, const ItemRegistry& items, std::string& error) {
    ItemTags out;
    const fs::path root = gameDataDir / "data" / "minecraft" / "tags" / "item";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no item tags in " + root.string();
        return out;
    }
    // Raw tag files: name -> the entries ("minecraft:oak_planks", "#minecraft:logs").
    std::map<std::string, std::vector<std::string>> raw;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() != ".json") continue;
        const auto doc = readJson(it->path());
        if (!doc || !doc->is_object()) continue;
        std::string name = fs::relative(it->path(), root, ec).generic_string();
        name.erase(name.size() - 5);  // ".json"
        std::vector<std::string> values;
        if (const auto v = doc->find("values"); v != doc->end() && v->is_array()) {
            for (const json& e : *v) {
                if (e.is_string()) {
                    values.push_back(e.get<std::string>());
                } else if (e.is_object() && e.contains("id") && e["id"].is_string()) {
                    values.push_back(e["id"].get<std::string>());
                }
            }
        }
        raw[name] = std::move(values);
    }
    std::set<std::string> resolving;
    std::function<const std::vector<std::uint16_t>&(const std::string&)> resolve = [&](const std::string& name) -> const std::vector<std::uint16_t>& {
        static const std::vector<std::uint16_t> kNone;
        if (const auto done = out.tags_.find(name); done != out.tags_.end()) return done->second;
        const auto it = raw.find(name);
        if (it == raw.end() || !resolving.insert(name).second) return kNone;
        std::vector<std::uint16_t> result;
        for (const std::string& entry : it->second) {
            if (!entry.empty() && entry[0] == '#') {
                const std::vector<std::uint16_t>& nested = resolve(std::string(stripNamespace(std::string_view(entry).substr(1))));
                result.insert(result.end(), nested.begin(), nested.end());
            } else if (const auto item = items.find(entry)) {
                result.push_back(itemId(*item));
            }
        }
        resolving.erase(name);
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return out.tags_.emplace(name, std::move(result)).first->second;
    };
    for (const auto& [name, values] : raw) {
        (void)values;
        resolve(name);
    }
    // What each tag names itself (an entry that is not a "#other"): the answer to "which tags is this item in", as the game's Holder.getTags gives it.
    for (const auto& [name, values] : raw) {
        for (const std::string& entry : values) {
            if (!entry.empty() && entry.front() == '#') continue;
            if (const auto item = items.find(entry)) out.direct_[itemId(*item)].push_back(name);
        }
    }
    for (auto& [item, names] : out.direct_) {
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Matching

CraftingInput CraftingInput::fromGrid(int gridWidth, int gridHeight, const std::vector<ItemStack>& grid) {
    int minX = gridWidth, minY = gridHeight, maxX = -1, maxY = -1, count = 0;
    for (int y = 0; y < gridHeight; ++y) {
        for (int x = 0; x < gridWidth; ++x) {
            if (grid[static_cast<std::size_t>(y * gridWidth + x)].isEmpty()) continue;
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
            ++count;
        }
    }
    CraftingInput in;
    if (count == 0) return in;
    in.width = maxX - minX + 1;
    in.height = maxY - minY + 1;
    in.left = minX;
    in.top = minY;
    in.ingredientCount = count;
    for (int y = 0; y < in.height; ++y) {
        for (int x = 0; x < in.width; ++x) in.items.push_back(grid[static_cast<std::size_t>((y + minY) * gridWidth + x + minX)]);
    }
    return in;
}

namespace {
bool cellMatches(const Ingredient& ingredient, const ItemStack& stack) {
    if (ingredient.empty()) return stack.isEmpty();
    return !stack.isEmpty() && ingredient.test(stack.item);
}
}  // namespace

bool ShapedRecipe::matches(const CraftingInput& input) const {
    if (input.ingredientCount != ingredientCount || input.width != width || input.height != height) return false;
    const auto oriented = [&](bool mirrored) {
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const Ingredient& ingredient = cells[static_cast<std::size_t>(mirrored ? width - x - 1 + y * width : x + y * width)];
                if (!cellMatches(ingredient, input.at(x, y))) return false;
            }
        }
        return true;
    };
    if (!symmetrical && oriented(true)) return true;
    return oriented(false);
}

bool ShapelessRecipe::matches(const CraftingInput& input) const {
    if (input.ingredientCount != static_cast<int>(ingredients.size())) return false;
    // Every item must be given to a different ingredient that accepts it: a small bipartite matching.
    std::vector<const ItemStack*> stacks;
    for (const ItemStack& s : input.items) {
        if (!s.isEmpty()) stacks.push_back(&s);
    }
    std::vector<int> owner(ingredients.size(), -1);  // ingredient -> the stack index using it
    std::function<bool(int, std::vector<char>&)> assign = [&](int stack, std::vector<char>& seen) {
        for (std::size_t i = 0; i < ingredients.size(); ++i) {
            if (seen[i] || !ingredients[i].test(stacks[static_cast<std::size_t>(stack)]->item)) continue;
            seen[i] = 1;
            if (owner[i] == -1 || assign(owner[i], seen)) {
                owner[i] = stack;
                return true;
            }
        }
        return false;
    };
    for (std::size_t s = 0; s < stacks.size(); ++s) {
        std::vector<char> seen(ingredients.size(), 0);
        if (!assign(static_cast<int>(s), seen)) return false;
    }
    return true;
}

// TransmuteRecipe.matches: one input (and no second one), between minMaterials and maxMaterials materials, and nothing else in the grid.
bool TransmuteRecipe::matches(const CraftingInput& grid, int* materials) const {
    if (grid.ingredientCount < minMaterials + 1 || grid.ingredientCount > maxMaterials + 1) return false;
    const ItemStack* found = nullptr;
    int count = 0;
    for (const ItemStack& s : grid.items) {
        if (s.isEmpty()) continue;
        if (input.test(s.item)) {
            if (found != nullptr) return false;
            found = &s;
        } else if (!material.test(s.item) || ++count > maxMaterials) {
            return false;
        }
    }
    if (found == nullptr || count < minMaterials) return false;
    if (materials != nullptr) *materials = count;
    return true;
}

// ImbueRecipe.matches: a full 3 x 3, the source in the middle, the material in every other cell.
bool ImbueRecipe::matches(const CraftingInput& grid) const {
    if (grid.width != 3 || grid.height != 3 || grid.ingredientCount != 9) return false;
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 3; ++x) {
            if (!(x == 1 && y == 1 ? source : material).test(grid.at(x, y).item)) return false;
        }
    }
    return true;
}

bool RocketRecipe::matches(const CraftingInput& grid, int& fuelCount) const {
    // (a firework star may go in as well, any number of them: it is what the rocket bursts into)
    int shells = 0;
    fuelCount = 0;
    for (const ItemStack& s : grid.items) {
        if (s.isEmpty()) continue;
        if (shell.test(s.item)) ++shells;
        else if (fuel.test(s.item)) ++fuelCount;
        else if (s.type().name != "firework_star") return false;
    }
    return shells == 1 && fuelCount >= 1 && fuelCount <= 3;
}

std::optional<CraftingMatch> RecipeManager::find(const CraftingInput& input) const {
    if (input.ingredientCount == 0) return std::nullopt;
    int index = 0;
    for (const ShapedRecipe& r : shaped_) {
        if (r.matches(input)) return CraftingMatch{r.result, index};
        ++index;
    }
    for (const ShapelessRecipe& r : shapeless_) {
        if (r.matches(input)) return CraftingMatch{r.result, index};
        ++index;
    }
    for (const TransmuteRecipe& r : transmute_) {
        const int here = index++;  // (every recipe of the list takes its place, matched or not, so the later ones keep theirs)
        int materials = 0;
        if (!r.matches(input, &materials)) continue;
        // The result item takes over the components (and name) of the item that was transmuted.
        const ItemStack* source = nullptr;
        for (const ItemStack& s : input.items) {
            if (!s.isEmpty() && r.input.test(s.item)) {
                source = &s;
                break;
            }
        }
        if (source == nullptr) continue;
        // TransmuteRecipe.computeResultSize: one result per material as well, when add_material_count_to_result says so. A result with no
        // id is the item that was transmuted itself (TransmuteResult.KEEP_INPUT_ITEM: map_cloning makes maps of the map it copies).
        ItemStack out(r.result == Item::Air ? source->item : r.result, r.addMaterialCount ? materials + r.resultCount : r.resultCount);
        out.customName = source->customName;
        out.components = source->components;
        out.contents = source->contents;  // (a dyed shulker box or bundle keeps what is in it)
        out.mapId = source->mapId;  // (a copied map is the same map: the map_id goes with the components)
        return CraftingMatch{out, here};
    }
    for (const ImbueRecipe& r : imbue_) {
        const int here = index++;
        if (!r.matches(input)) continue;
        ItemStack out = r.result;
        out.potion = potionOfStack(input.at(1, 1));  // (ImbueRecipe.assemble: the source's potion_contents)
        if (!out.potion.isEmpty()) out.tintColor = out.potion.color;
        return CraftingMatch{out, here};
    }
    for (const SpecialRecipe& r : special_) {
        CraftingMatch match;
        match.recipeIndex = index++;
        if (r.assemble(input, match.result, match.kept, curses_)) return match;
    }
    for (const RocketRecipe& r : rockets_) {
        const int here = index++;
        int fuel = 0;
        if (!r.matches(input, fuel)) continue;
        ItemStack out = r.result;
        std::string explosions;
        for (const ItemStack& s : input.items) {
            if (s.isEmpty() || s.type().name != "firework_star") continue;
            const std::string_view burst = componentValue(s.components, "firework_explosion");
            if (burst.empty()) continue;  // (a star with no explosion of its own adds none)
            explosions += explosions.empty() ? "" : ",";
            explosions += burst;
        }
        if (!explosions.empty()) {
            out.components = "{minecraft:fireworks:{flight_duration:" + std::to_string(fuel) + ",explosions:[" + explosions + "]}}";
        } else if (fuel > 1) {
            out.components = "{minecraft:fireworks:{flight_duration:" + std::to_string(fuel) + "}}";  // (1 is the item's own)
        }
        return CraftingMatch{out, here};
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------------------------
// Loading

namespace {
// EnchantmentTags.CURSE: the values of data/minecraft/tags/enchantment/curse.json (the binding and vanishing curses in 26.3). A repair keeps
// the curses of both items, as RepairItemRecipe does, whatever the list holds.
std::vector<std::string> readCurseTag(const fs::path& dir) {
    std::vector<std::string> out;
    const auto doc = readJson(dir / "data" / "minecraft" / "tags" / "enchantment" / "curse.json");
    if (!doc || !doc->is_object() || !doc->contains("values")) return out;
    for (const auto& value : (*doc)["values"]) {
        if (value.is_string()) out.push_back(value.get<std::string>());
    }
    return out;
}

constexpr char kRecipeCacheMagic[4] = {'F', 'R', 'C', 'E'};  // (E: a transmute recipe with no result id (map_cloning) is kept; D: cooking recipes keep their recipe book category; C: map extending is a recipe now; B: the transmute recipes keep material_count and add_material_count_to_result, so an older cache is rebuilt)
}  // namespace

class RecipeBuilder {
public:
    RecipeBuilder(RecipeManager& manager, const ItemRegistry& items) : m_(manager), items_(items) {}

    // ---- the binary cache: one small file instead of ~2000 small ones (which take seconds to open) ----
    struct Fingerprint {
        std::uint64_t registrySize = 0;
        std::int64_t registryTime = 0;
        std::int64_t recipeDirTime = 0;
        std::int64_t brewingDirTime = 0;
        std::int64_t tagDirTime = 0;
        std::uint32_t itemCount = 0;
        bool operator==(const Fingerprint&) const = default;
    };
    static std::optional<Fingerprint> fingerprintOf(const fs::path& dir, const ItemRegistry& items) {
        Fingerprint f;
        std::error_code ec;
        f.registrySize = fs::file_size(dir / "registries.json", ec);
        if (ec) return std::nullopt;
        f.registryTime = static_cast<std::int64_t>(fs::last_write_time(dir / "registries.json", ec).time_since_epoch().count());
        f.recipeDirTime = static_cast<std::int64_t>(fs::last_write_time(dir / "data" / "minecraft" / "recipe", ec).time_since_epoch().count());
        // (a game whose folder has no brewing recipes still caches: it just has none)
        std::error_code brewEc;
        const fs::path brewingDir = dir / "data" / "minecraft" / "recipe" / "brewing";
        if (fs::is_directory(brewingDir, brewEc)) f.brewingDirTime = static_cast<std::int64_t>(fs::last_write_time(brewingDir, brewEc).time_since_epoch().count());
        f.tagDirTime = static_cast<std::int64_t>(fs::last_write_time(dir / "data" / "minecraft" / "tags" / "item", ec).time_since_epoch().count());
        f.itemCount = static_cast<std::uint32_t>(items.size());
        return f;
    }
    template <typename T>
    static void put(std::ostream& out, const T& v) {
        out.write(reinterpret_cast<const char*>(&v), sizeof(T));
    }
    template <typename T>
    static bool get(std::istream& in, T& v) {
        in.read(reinterpret_cast<char*>(&v), sizeof(T));
        return static_cast<bool>(in);
    }
    static void putString(std::ostream& out, const std::string& s) {
        put(out, static_cast<std::uint16_t>(s.size()));
        out.write(s.data(), static_cast<std::streamsize>(s.size()));
    }
    static bool getString(std::istream& in, std::string& s) {
        std::uint16_t n = 0;
        if (!get(in, n)) return false;
        s.resize(n);
        in.read(s.data(), n);
        return static_cast<bool>(in);
    }
    static void putResult(std::ostream& out, const ItemStack& s) {
        put(out, itemId(s.item));
        put(out, static_cast<std::int32_t>(s.count));
        putString(out, s.components);
    }
    static bool getResult(std::istream& in, ItemStack& s) {
        std::uint16_t id = 0;
        std::int32_t count = 0;
        std::string components;
        if (!get(in, id) || !get(in, count) || !getString(in, components)) return false;
        s = ItemStack(static_cast<Item>(id), count);
        s.components = std::move(components);
        return true;
    }

    static void writeCache(const fs::path& path, const Fingerprint& fp, const RecipeManager& m) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        const fs::path tmp = path.string() + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        // Every distinct ingredient once; recipes point at them (0 is the empty ingredient).
        std::map<std::vector<std::uint16_t>, std::uint32_t> table;
        std::vector<const std::vector<std::uint16_t>*> ordered;
        const auto indexOf = [&](const Ingredient& ing) -> std::uint32_t {
            if (ing.empty()) return 0;
            const auto it = table.emplace(ing.items, static_cast<std::uint32_t>(table.size() + 1));
            if (it.second) ordered.push_back(&it.first->first);
            return it.first->second;
        };
        for (const ShapedRecipe& r : m.shaped_) {
            for (const Ingredient& i : r.cells) (void)indexOf(i);
        }
        for (const ShapelessRecipe& r : m.shapeless_) {
            for (const Ingredient& i : r.ingredients) (void)indexOf(i);
        }
        for (const TransmuteRecipe& r : m.transmute_) {
            (void)indexOf(r.input);
            (void)indexOf(r.material);
        }
        for (const CookingRecipe& r : m.cooking_) (void)indexOf(r.ingredient);
        for (const ImbueRecipe& r : m.imbue_) {
            (void)indexOf(r.source);
            (void)indexOf(r.material);
        }
        for (const RocketRecipe& r : m.rockets_) {
            (void)indexOf(r.shell);
            (void)indexOf(r.fuel);
        }
        for (const SpecialRecipe& r : m.special_) {
            for (const Ingredient& i : r.slots) (void)indexOf(i);
        }
        out.write(kRecipeCacheMagic, 4);
        put(out, fp);
        put(out, static_cast<std::uint32_t>(ordered.size()));
        for (const auto* items : ordered) {
            put(out, static_cast<std::uint16_t>(items->size()));
            out.write(reinterpret_cast<const char*>(items->data()), static_cast<std::streamsize>(items->size() * sizeof(std::uint16_t)));
        }
        put(out, static_cast<std::uint32_t>(m.shaped_.size()));
        for (const ShapedRecipe& r : m.shaped_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.width));
            put(out, static_cast<std::uint8_t>(r.height));
            put(out, static_cast<std::uint8_t>(r.symmetrical));
            put(out, static_cast<std::uint8_t>(r.ingredientCount));
            for (const Ingredient& i : r.cells) put(out, indexOf(i));
            putResult(out, r.result);
            putString(out, r.group);
            put(out, static_cast<std::uint8_t>(r.category));
        }
        put(out, static_cast<std::uint32_t>(m.shapeless_.size()));
        for (const ShapelessRecipe& r : m.shapeless_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.ingredients.size()));
            for (const Ingredient& i : r.ingredients) put(out, indexOf(i));
            putResult(out, r.result);
            putString(out, r.group);
            put(out, static_cast<std::uint8_t>(r.category));
        }
        put(out, static_cast<std::uint32_t>(m.transmute_.size()));
        for (const TransmuteRecipe& r : m.transmute_) {
            putString(out, r.id);
            put(out, indexOf(r.input));
            put(out, indexOf(r.material));
            put(out, itemId(r.result));
            put(out, static_cast<std::uint8_t>(r.minMaterials));
            put(out, static_cast<std::uint8_t>(r.maxMaterials));
            put(out, static_cast<std::uint8_t>(r.addMaterialCount ? 1 : 0));
            put(out, static_cast<std::uint8_t>(r.resultCount));
            putString(out, r.group);
            put(out, static_cast<std::uint8_t>(r.category));
        }
        put(out, static_cast<std::uint32_t>(m.imbue_.size()));
        for (const ImbueRecipe& r : m.imbue_) {
            putString(out, r.id);
            put(out, indexOf(r.source));
            put(out, indexOf(r.material));
            putResult(out, r.result);
        }
        put(out, static_cast<std::uint32_t>(m.rockets_.size()));
        for (const RocketRecipe& r : m.rockets_) {
            putString(out, r.id);
            put(out, indexOf(r.shell));
            put(out, indexOf(r.fuel));
            putResult(out, r.result);
        }
        put(out, static_cast<std::uint32_t>(m.special_.size()));
        for (const SpecialRecipe& r : m.special_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.kind));
            put(out, static_cast<std::uint8_t>(r.slots.size()));
            for (const Ingredient& i : r.slots) put(out, indexOf(i));
            putResult(out, r.result);
            putString(out, r.group);
            put(out, static_cast<std::uint8_t>(r.category));
        }
        put(out, static_cast<std::uint32_t>(m.cooking_.size()));
        for (const CookingRecipe& r : m.cooking_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.kind));
            put(out, indexOf(r.ingredient));
            putResult(out, r.result);
            put(out, static_cast<std::int32_t>(r.cookingTime));
            put(out, r.experience);
            put(out, static_cast<std::uint8_t>(r.category));
        }
        put(out, static_cast<std::uint32_t>(m.brewing_.size()));
        for (const BrewingRecipe& r : m.brewing_) {
            putString(out, r.id);
            put(out, itemId(r.input));
            putString(out, r.inputPotion);
            put(out, static_cast<std::uint16_t>(r.reagent.size()));
            out.write(reinterpret_cast<const char*>(r.reagent.data()), static_cast<std::streamsize>(r.reagent.size() * sizeof(std::uint16_t)));
            put(out, itemId(r.output));
            putString(out, r.outputPotion);
        }
        out.close();
        if (out) {
            fs::rename(tmp, path, ec);
            if (ec) fs::remove(tmp, ec);
        }
    }

    // The group and the recipe book category of a crafting recipe.
    static bool getBook(std::ifstream& in, std::string& group, RecipeCategory& category) {
        std::uint8_t c = 0;
        if (!getString(in, group) || !get(in, c) || c > static_cast<std::uint8_t>(RecipeCategory::Redstone)) return false;
        category = static_cast<RecipeCategory>(c);
        return true;
    }

    static bool readCache(const fs::path& path, const Fingerprint& fp, RecipeManager& m) {
        std::ifstream in(path, std::ios::binary);
        char magic[4] = {};
        Fingerprint stored;
        std::uint32_t tableSize = 0;
        if (!in.read(magic, 4) || std::memcmp(magic, kRecipeCacheMagic, 4) != 0 || !get(in, stored) || !(stored == fp) || !get(in, tableSize) || tableSize > 100000) return false;
        std::vector<Ingredient> table(tableSize + 1);
        for (std::uint32_t i = 1; i <= tableSize; ++i) {
            std::uint16_t n = 0;
            if (!get(in, n)) return false;
            table[i].items.resize(n);
            in.read(reinterpret_cast<char*>(table[i].items.data()), static_cast<std::streamsize>(n * sizeof(std::uint16_t)));
            if (!in) return false;
        }
        const auto ingredientAt = [&](std::uint32_t index, Ingredient& out) {
            if (index > tableSize) return false;
            out = table[index];
            return true;
        };
        std::uint32_t count = 0;
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            ShapedRecipe r;
            std::uint8_t w = 0, h = 0, sym = 0, ing = 0;
            if (!getString(in, r.id) || !get(in, w) || !get(in, h) || !get(in, sym) || !get(in, ing)) return false;
            r.width = w;
            r.height = h;
            r.symmetrical = sym != 0;
            r.ingredientCount = ing;
            r.cells.resize(static_cast<std::size_t>(w * h));
            for (Ingredient& cell : r.cells) {
                std::uint32_t index = 0;
                if (!get(in, index) || !ingredientAt(index, cell)) return false;
            }
            if (!getResult(in, r.result) || !getBook(in, r.group, r.category)) return false;
            m.shaped_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            ShapelessRecipe r;
            std::uint8_t n = 0;
            if (!getString(in, r.id) || !get(in, n)) return false;
            r.ingredients.resize(n);
            for (Ingredient& cell : r.ingredients) {
                std::uint32_t index = 0;
                if (!get(in, index) || !ingredientAt(index, cell)) return false;
            }
            if (!getResult(in, r.result) || !getBook(in, r.group, r.category)) return false;
            m.shapeless_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            TransmuteRecipe r;
            std::uint32_t a = 0, b = 0;
            std::uint16_t result = 0;
            std::uint8_t minMaterials = 0, maxMaterials = 0, addCount = 0, resultCount = 0;
            if (!getString(in, r.id) || !get(in, a) || !get(in, b) || !get(in, result) || !ingredientAt(a, r.input) || !ingredientAt(b, r.material)) return false;
            if (!get(in, minMaterials) || !get(in, maxMaterials) || !get(in, addCount) || !get(in, resultCount)) return false;
            r.result = static_cast<Item>(result);
            r.minMaterials = minMaterials;
            r.maxMaterials = maxMaterials;
            r.addMaterialCount = addCount != 0;
            r.resultCount = resultCount;
            if (!getBook(in, r.group, r.category)) return false;
            m.transmute_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            ImbueRecipe r;
            std::uint32_t a = 0, b = 0;
            if (!getString(in, r.id) || !get(in, a) || !get(in, b) || !ingredientAt(a, r.source) || !ingredientAt(b, r.material) || !getResult(in, r.result)) return false;
            m.imbue_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            RocketRecipe r;
            std::uint32_t a = 0, b = 0;
            if (!getString(in, r.id) || !get(in, a) || !get(in, b) || !ingredientAt(a, r.shell) || !ingredientAt(b, r.fuel) || !getResult(in, r.result)) return false;
            m.rockets_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            SpecialRecipe r;
            std::uint8_t kind = 0, n = 0;
            if (!getString(in, r.id) || !get(in, kind) || kind >= kSpecialKinds || !get(in, n)) return false;
            r.kind = static_cast<SpecialKind>(kind);
            r.slots.resize(n);
            for (Ingredient& slot : r.slots) {
                std::uint32_t a = 0;
                if (!get(in, a) || !ingredientAt(a, slot)) return false;
            }
            if (!getResult(in, r.result) || !getBook(in, r.group, r.category)) return false;
            m.special_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            CookingRecipe r;
            std::uint8_t kind = 0;
            std::uint32_t a = 0;
            std::int32_t time = 0;
            std::uint8_t book = 0;
            if (!getString(in, r.id) || !get(in, kind) || kind > 3 || !get(in, a) || !ingredientAt(a, r.ingredient) || !getResult(in, r.result) || !get(in, time) || !get(in, r.experience) ||
                !get(in, book) || book > static_cast<std::uint8_t>(CookingBookCategory::Misc))
                return false;
            r.kind = static_cast<CookingKind>(kind);
            r.cookingTime = time;
            r.category = static_cast<CookingBookCategory>(book);
            m.cooking_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            BrewingRecipe r;
            std::uint16_t input = 0, output = 0, reagents = 0;
            if (!getString(in, r.id) || !get(in, input) || !getString(in, r.inputPotion) || !get(in, reagents) || reagents > 4096) return false;
            r.reagent.resize(reagents);
            in.read(reinterpret_cast<char*>(r.reagent.data()), static_cast<std::streamsize>(reagents * sizeof(std::uint16_t)));
            if (!in) return false;
            if (!get(in, output) || !getString(in, r.outputPotion)) return false;
            r.input = static_cast<Item>(input);
            r.output = static_cast<Item>(output);
            m.brewing_.push_back(std::move(r));
        }
        return true;
    }

    // An ingredient: an item id, "#tag", a list of them, or the game's {"item": ...} / {"tag": ...} form (what a brewing
    // recipe's reagent is written as). False if it names nothing that exists.
    bool ingredient(const json& node, Ingredient& out) const {
        std::vector<std::uint16_t> items;
        const std::function<void(const json&)> add = [&](const json& n) {
            if (n.is_string()) {
                const std::string s = n.get<std::string>();
                if (!s.empty() && s[0] == '#') {
                    const auto& tagItems = m_.tags_.items(s);
                    items.insert(items.end(), tagItems.begin(), tagItems.end());
                } else if (const auto item = items_.find(s)) {
                    items.push_back(itemId(*item));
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
        std::sort(items.begin(), items.end());
        items.erase(std::unique(items.begin(), items.end()), items.end());
        out.items = std::move(items);
        return !out.items.empty();
    }

    bool result(const json& node, ItemStack& out) const {
        if (!node.is_object() || !node.contains("id") || !node["id"].is_string()) return false;
        const auto item = items_.find(node["id"].get<std::string>());
        if (!item) return false;
        out = ItemStack(*item, node.value("count", 1));
        // (a result may carry components of its own: the flower's effect in a suspicious stew)
        if (const auto components = node.find("components"); components != node.end() && components->is_object()) out.components = components->dump();
        return true;
    }

    static RecipeCategory categoryOf(const json& doc) {
        const std::string name = doc.value("category", std::string());
        if (name == "equipment") return RecipeCategory::Equipment;
        if (name == "building") return RecipeCategory::Building;
        if (name == "redstone") return RecipeCategory::Redstone;
        return RecipeCategory::Misc;
    }

    // The furnace book's tab of a cooking recipe ("food" and "blocks" in the game's data; anything else is misc).
    static CookingBookCategory cookingCategoryOf(const json& doc) {
        const std::string name = doc.value("category", std::string());
        if (name == "food") return CookingBookCategory::Food;
        if (name == "blocks") return CookingBookCategory::Blocks;
        return CookingBookCategory::Misc;
    }

    void shaped(const std::string& id, const json& doc) const {
        if (!doc.contains("pattern") || !doc["pattern"].is_array() || !doc.contains("key") || !doc["key"].is_object()) return;
        ShapedRecipe r;
        r.id = id;
        r.group = doc.value("group", std::string());
        r.category = categoryOf(doc);
        std::vector<std::string> rows;
        for (const json& row : doc["pattern"]) {
            if (!row.is_string()) return;
            rows.push_back(row.get<std::string>());
        }
        if (rows.empty()) return;
        r.height = static_cast<int>(rows.size());
        for (const std::string& row : rows) r.width = std::max(r.width, static_cast<int>(row.size()));
        std::map<char, Ingredient> key;
        for (auto it = doc["key"].begin(); it != doc["key"].end(); ++it) {
            Ingredient ing;
            if (it.key().size() != 1 || !ingredient(it.value(), ing)) return;
            key[it.key()[0]] = std::move(ing);
        }
        r.cells.resize(static_cast<std::size_t>(r.width * r.height));
        for (int y = 0; y < r.height; ++y) {
            for (int x = 0; x < r.width; ++x) {
                const char c = x < static_cast<int>(rows[static_cast<std::size_t>(y)].size()) ? rows[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] : ' ';
                if (c == ' ') continue;
                const auto k = key.find(c);
                if (k == key.end()) return;
                r.cells[static_cast<std::size_t>(y * r.width + x)] = k->second;
                ++r.ingredientCount;
            }
        }
        r.symmetrical = true;
        for (int y = 0; y < r.height && r.symmetrical; ++y) {
            for (int x = 0; x < r.width; ++x) {
                if (r.cells[static_cast<std::size_t>(y * r.width + x)].items != r.cells[static_cast<std::size_t>(y * r.width + r.width - x - 1)].items) {
                    r.symmetrical = false;
                    break;
                }
            }
        }
        if (!result(doc.value("result", json()), r.result)) return;
        m_.shaped_.push_back(std::move(r));
    }

    void shapeless(const std::string& id, const json& doc) const {
        if (!doc.contains("ingredients") || !doc["ingredients"].is_array()) return;
        ShapelessRecipe r;
        r.id = id;
        r.group = doc.value("group", std::string());
        r.category = categoryOf(doc);
        for (const json& n : doc["ingredients"]) {
            Ingredient ing;
            if (!ingredient(n, ing)) return;
            r.ingredients.push_back(std::move(ing));
        }
        if (r.ingredients.empty() || r.ingredients.size() > 9) return;
        if (!result(doc.value("result", json()), r.result)) return;
        m_.shapeless_.push_back(std::move(r));
    }

    void transmute(const std::string& id, const json& doc) const {
        TransmuteRecipe r;
        r.id = id;
        r.group = doc.value("group", std::string());
        r.category = categoryOf(doc);
        if (!doc.contains("input") || !doc.contains("material") || !ingredient(doc["input"], r.input) || !ingredient(doc["material"], r.material)) return;
        // TransmuteRecipe.MATERIAL_COUNT_BOUNDS: a number is the exact count, an object gives min and max (1 to 8 at the most; one by default).
        if (const auto counts = doc.find("material_count"); counts != doc.end()) {
            if (counts->is_number_integer()) {
                r.minMaterials = r.maxMaterials = counts->get<int>();
            } else if (counts->is_object()) {
                r.minMaterials = counts->value("min", 1);
                r.maxMaterials = counts->value("max", 8);
            }
        }
        r.minMaterials = std::clamp(r.minMaterials, 1, 8);
        r.maxMaterials = std::clamp(r.maxMaterials, r.minMaterials, 8);
        r.addMaterialCount = doc.value("add_material_count_to_result", false);
        // TransmuteResult: a result object with no id keeps the input's item (Item::Air here, see RecipeManager::find).
        const json resultDoc = doc.value("result", json());
        if (resultDoc.is_object() && !resultDoc.contains("id")) {
            r.result = Item::Air;
            r.resultCount = resultDoc.value("count", 1);
        } else {
            ItemStack out;
            if (!result(resultDoc, out)) return;
            r.result = out.item;
            r.resultCount = out.count;
        }
        m_.transmute_.push_back(std::move(r));
    }

    void imbue(const std::string& id, const json& doc) const {
        ImbueRecipe r;
        r.id = id;
        if (!doc.contains("source") || !doc.contains("material") || !ingredient(doc["source"], r.source) || !ingredient(doc["material"], r.material)) return;
        if (!result(doc.value("result", json()), r.result)) return;
        m_.imbue_.push_back(std::move(r));
    }

    void rocket(const std::string& id, const json& doc) const {
        RocketRecipe r;
        r.id = id;
        if (!doc.contains("shell") || !doc.contains("fuel") || !ingredient(doc["shell"], r.shell) || !ingredient(doc["fuel"], r.fuel)) return;
        if (!result(doc.value("result", json()), r.result)) return;
        m_.rockets_.push_back(std::move(r));
    }

    // A special recipe: the ingredients under `keys`, in that order (one the file does not name stays empty), and its result.
    void special(const std::string& id, SpecialKind kind, const json& doc, std::initializer_list<const char*> keys) const {
        SpecialRecipe r;
        r.id = id;
        r.kind = kind;
        for (const char* key : keys) {
            Ingredient ing;
            if (const auto node = doc.find(key); node != doc.end()) {
                (void)ingredient(*node, ing);
            } else if (const auto shapes = doc.find("shapes"); shapes != doc.end()) {  // (a firework star's, one level down)
                if (const auto shape = shapes->find(key); shape != shapes->end()) (void)ingredient(*shape, ing);
            }
            r.slots.push_back(std::move(ing));
        }
        if (doc.contains("result")) (void)result(doc["result"], r.result);
        r.group = doc.value("group", std::string());
        r.category = categoryOf(doc);
        m_.special_.push_back(std::move(r));
    }

    void cooking(const std::string& id, CookingKind kind, const json& doc) const {
        CookingRecipe r;
        r.id = id;
        r.kind = kind;
        if (!doc.contains("ingredient") || !ingredient(doc["ingredient"], r.ingredient)) return;
        if (!result(doc.value("result", json()), r.result)) return;
        r.cookingTime = doc.value("cookingtime", 200);
        r.experience = doc.value("experience", 0.0f);
        r.category = cookingCategoryOf(doc);
        m_.cooking_.push_back(std::move(r));
    }

    // A brewing recipe (the game's type "minecraft:brewing"): a bottle holding one potion and one reagent make a bottle of
    // another potion. Written as {"input": {"item": ..., "potion_contents": {"potions": ...}}, "reagent": {"item": ...},
    // "output": {"id": ..., "components": {"minecraft:potion_contents": {"potion": ...}}}}.
    void brewing(const std::string& id, const json& doc) const {
        if (!doc.contains("input") || !doc["input"].is_object() || !doc.contains("reagent") || !doc.contains("output")) return;
        const json& in = doc["input"];
        if (!in.contains("item") || !in["item"].is_string()) return;
        const auto bottle = items_.find(in["item"].get<std::string>());
        if (!bottle) return;
        Ingredient reagent;
        if (!ingredient(doc["reagent"], reagent)) return;
        const json& out = doc["output"];
        const auto itemOut = out.contains("id") && out["id"].is_string() ? items_.find(out["id"].get<std::string>()) : std::nullopt;
        if (!itemOut) return;
        // The potion of a side: the input keeps it in its own potion_contents, the output under its components (where the key has its
        // namespace, "minecraft:potion_contents"); either one string or a list of them.
        const auto potionOf = [](const json& node) -> std::string {
            if (!node.is_object()) return {};
            const json* holder = &node;
            if (const auto components = node.find("components"); components != node.end() && components->is_object()) holder = &*components;
            for (auto it = holder->begin(); it != holder->end(); ++it) {
                std::string_view key = it.key();
                if (key.size() < 15 || key.substr(key.size() - 15) != "potion_contents" || !it.value().is_object()) continue;
                for (const char* name : {"potion", "potions"}) {
                    const auto value = it.value().find(name);
                    if (value == it.value().end()) continue;
                    if (value->is_string()) return value->get<std::string>();
                    if (value->is_array() && !value->empty() && (*value)[0].is_string()) return (*value)[0].get<std::string>();
                }
            }
            return {};
        };
        BrewingRecipe r;
        r.id = id;
        r.input = *bottle;
        r.inputPotion = std::string(stripNamespace(potionOf(in)));
        r.reagent = reagent.items;
        r.output = *itemOut;
        r.outputPotion = std::string(stripNamespace(potionOf(out)));
        if (r.outputPotion.empty()) return;
        m_.brewing_.push_back(std::move(r));
    }

    static void addShaped(RecipeManager& m, ShapedRecipe r) { m.shaped_.push_back(std::move(r)); }    static void addCooking(RecipeManager& m, CookingRecipe r) { m.cooking_.push_back(std::move(r)); }
    static void addShapeless(RecipeManager& m, ShapelessRecipe r) { m.shapeless_.push_back(std::move(r)); }
    static void addBrewing(RecipeManager& m, BrewingRecipe r) { m.brewing_.push_back(std::move(r)); }
    static ItemTags& tags(RecipeManager& m) { return m.tags_; }

private:
    RecipeManager& m_;
    const ItemRegistry& items_;
};

std::shared_ptr<const RecipeManager> RecipeManager::loadFromGameData(const fs::path& dir, const fs::path& cacheDir, const ItemRegistry& items, std::string& error) {
    auto manager = std::make_shared<RecipeManager>();
    const auto fingerprint = RecipeBuilder::fingerprintOf(dir, items);
    const fs::path cachePath = cacheDir / "recipes.cache";
    if (fingerprint && RecipeBuilder::readCache(cachePath, *fingerprint, *manager)) {
        manager->fromGameData_ = true;
        manager->fromCache_ = true;
        manager->curses_ = readCurseTag(dir);  // (the cache keeps no tags, so the curses are read again)
        return manager;
    }
    manager = std::make_shared<RecipeManager>();
    std::string tagError;
    manager->tags_ = ItemTags::load(dir, items, tagError);
    manager->curses_ = readCurseTag(dir);
    const fs::path root = dir / "data" / "minecraft" / "recipe";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no recipes in " + root.string();
        return nullptr;
    }
    std::vector<fs::path> files;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file() && it->path().extension() == ".json") files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    RecipeBuilder builder(*manager, items);
    for (const fs::path& file : files) {
        const auto doc = readJson(file);
        if (!doc || !doc->is_object()) continue;
        const std::string type = std::string(stripNamespace(doc->value("type", std::string())));
        const std::string id = file.stem().string();
        if (type == "crafting_shaped") {
            builder.shaped(id, *doc);
        } else if (type == "crafting_shapeless") {
            builder.shapeless(id, *doc);
        } else if (type == "crafting_transmute") {
            builder.transmute(id, *doc);
        } else if (type == "crafting_imbue") {
            builder.imbue(id, *doc);
        } else if (type == "crafting_special_firework_rocket") {
            builder.rocket(id, *doc);
        } else if (type == "crafting_dye") {
            builder.special(id, SpecialKind::Dye, *doc, {"target", "dye"});
        } else if (type == "crafting_special_mapextending") {
            builder.special(id, SpecialKind::MapExtend, *doc, {"map", "material"});
        } else if (type == "crafting_decorated_pot") {
            builder.special(id, SpecialKind::Pot, *doc, {"back", "left", "right", "front"});
        } else if (type == "crafting_special_bannerduplicate") {
            builder.special(id, SpecialKind::BannerCopy, *doc, {"banner"});
        } else if (type == "crafting_special_bookcloning") {
            builder.special(id, SpecialKind::BookCloning, *doc, {"source", "material"});
        } else if (type == "crafting_special_shielddecoration") {
            builder.special(id, SpecialKind::Shield, *doc, {"target", "banner"});
        } else if (type == "crafting_special_repairitem") {
            builder.special(id, SpecialKind::Repair, *doc, {});
        } else if (type == "crafting_special_firework_star_fade") {
            builder.special(id, SpecialKind::StarFade, *doc, {"target", "dye"});
        } else if (type == "crafting_special_firework_star") {
            builder.special(id, SpecialKind::Star, *doc, {"dye", "fuel", "large_ball", "burst", "star", "creeper", "trail", "twinkle"});
        } else if (type == "smelting") {
            builder.cooking(id, CookingKind::Smelting, *doc);
        } else if (type == "blasting") {
            builder.cooking(id, CookingKind::Blasting, *doc);
        } else if (type == "smoking") {
            builder.cooking(id, CookingKind::Smoking, *doc);
        } else if (type == "campfire_cooking") {
            builder.cooking(id, CookingKind::Campfire, *doc);
        } else if (type == "brewing") {
            builder.brewing(id, *doc);
        }
    }
    // The game keeps its brewing recipes in a folder of their own (data/minecraft/recipe/brewing): 279 small files.
    std::error_code brewEc;
    const fs::path brewingRoot = root / "brewing";
    std::vector<fs::path> brewFiles;
    for (fs::directory_iterator it(brewingRoot, brewEc), end; !brewEc && it != end; it.increment(brewEc)) {
        if (it->is_regular_file() && it->path().extension() == ".json") brewFiles.push_back(it->path());
    }
    std::sort(brewFiles.begin(), brewFiles.end());
    for (const fs::path& file : brewFiles) {
        const auto doc = readJson(file);
        if (!doc || !doc->is_object()) continue;
        if (std::string(stripNamespace(doc->value("type", std::string()))) != "brewing") continue;
        builder.brewing(file.stem().string(), *doc);
    }
    if (manager->recipeCount() == 0) {
        error = "no crafting recipe could be read from " + root.string();
        return nullptr;
    }
    manager->fromGameData_ = true;
    if (fingerprint) RecipeBuilder::writeCache(cachePath, *fingerprint, *manager);
    return manager;
}

const CookingRecipe* RecipeManager::findCooking(CookingKind kind, const ItemStack& input) const {
    if (input.isEmpty()) return nullptr;
    for (const CookingRecipe& r : cooking_) {
        if (r.kind == kind && r.ingredient.test(input.item)) return &r;
    }
    return nullptr;
}

std::shared_ptr<const RecipeManager> RecipeManager::makeMinimal(const ItemRegistry& items) {
    auto manager = std::make_shared<RecipeManager>();
    const auto id = [&](const char* name) { return itemId(items.find(name).value_or(Item::Air)); };
    ItemTags& tags = RecipeBuilder::tags(*manager);
    tags.define("planks", {id("oak_planks")});
    tags.define("oak_logs", {id("oak_log")});
    Ingredient planks;
    planks.items = tags.items("planks");
    Ingredient logs;
    logs.items = tags.items("oak_logs");
    const auto stack = [&](const char* name, int count) { return ItemStack(items.find(name).value_or(Item::Air), count); };

    ShapelessRecipe oakPlanks;
    oakPlanks.id = "oak_planks";
    oakPlanks.ingredients = {logs};
    oakPlanks.result = stack("oak_planks", 4);
    RecipeBuilder::addShapeless(*manager, oakPlanks);

    ShapedRecipe sticks;
    sticks.id = "stick";
    sticks.width = 1;
    sticks.height = 2;
    sticks.cells = {planks, planks};
    sticks.symmetrical = true;
    sticks.ingredientCount = 2;
    sticks.result = stack("stick", 4);
    RecipeBuilder::addShaped(*manager, sticks);

    ShapedRecipe table;
    table.id = "crafting_table";
    table.width = 2;
    table.height = 2;
    table.cells = {planks, planks, planks, planks};
    table.symmetrical = true;
    table.ingredientCount = 4;
    table.result = stack("crafting_table", 1);
    RecipeBuilder::addShaped(*manager, table);

    const auto single = [&](const char* name) {
        Ingredient i;
        i.items = {id(name)};
        return i;
    };
    ShapelessRecipe whiteDye;
    whiteDye.id = "white_dye";
    whiteDye.ingredients = {single("bone_meal")};
    whiteDye.result = stack("white_dye", 1);
    RecipeBuilder::addShapeless(*manager, whiteDye);

    ShapelessRecipe magenta;
    magenta.id = "magenta_dye_from_blue_red_pink";
    magenta.ingredients = {single("blue_dye"), single("red_dye"), single("pink_dye")};
    magenta.result = stack("magenta_dye", 3);
    RecipeBuilder::addShapeless(*manager, magenta);

    // Something to cook (the furnace tests): cobblestone in a furnace or a blast furnace (not in a smoker, which only takes food).
    const auto cook = [&](const char* from, const char* to, CookingKind kind, int time, float xp) {
        if (!items.find(from) || !items.find(to)) return;
        CookingRecipe r;
        r.id = std::string(to) + "_from_" + from + (kind == CookingKind::Blasting ? "_blasting" : "");
        r.kind = kind;
        r.ingredient = single(from);
        r.result = stack(to, 1);
        r.cookingTime = time;
        r.experience = xp;
        r.category = CookingBookCategory::Blocks;  // (the game's stone recipes are in the furnace's blocks tab)
        RecipeBuilder::addCooking(*manager, std::move(r));
    };
    cook("cobblestone", "stone", CookingKind::Smelting, 200, 0.1f);
    cook("cobblestone", "stone", CookingKind::Blasting, 200, 0.1f);  // (the game's blasting recipes say 200 too: the blast furnace goes through it twice as fast)

    // Three brewing recipes (the game's own): a water bottle and nether wart make an awkward potion, that and blaze powder
    // make one of strength, and gunpowder turns a potion of strength into a splash potion of it.
    const auto brew = [&](const char* inputItem, const char* inputPotion, const char* reagent, const char* outputItem, const char* outputPotion) {
        if (!items.find(inputItem) || !items.find(reagent) || !items.find(outputItem)) return;
        BrewingRecipe r;
        r.id = std::string(outputPotion) + "_from_" + inputPotion;
        r.input = *items.find(inputItem);
        r.inputPotion = inputPotion;
        r.reagent = {itemId(*items.find(reagent))};
        r.output = *items.find(outputItem);
        r.outputPotion = outputPotion;
        RecipeBuilder::addBrewing(*manager, std::move(r));
    };
    brew("potion", "water", "nether_wart", "potion", "awkward");
    brew("potion", "awkward", "blaze_powder", "potion", "strength");
    brew("potion", "strength", "gunpowder", "splash_potion", "strength");
    return manager;
}

// ---------------------------------------------------------------------------------------------------------------
// The mods' recipes

namespace {

// The items one of a mod's ingredients names: an item id ("minecraft:stick", "examplemod:ruby") or an item tag ("#minecraft:planks"). False when it names
// nothing that exists: the whole recipe is then dropped, because one of its cells could never be filled.
bool extraIngredient(const ExtraIngredient& names, const ItemRegistry& items, const ItemTags& tags, Ingredient& out) {
    std::vector<std::uint16_t> ids;
    for (const std::string& name : names) {
        if (!name.empty() && name.front() == '#') {
            const std::vector<std::uint16_t>& members = tags.items(name);
            ids.insert(ids.end(), members.begin(), members.end());
        } else if (const auto item = items.find(name)) {
            ids.push_back(itemId(*item));
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    out.items = std::move(ids);
    return !out.items.empty();
}

bool namesTag(const ExtraIngredient& names) {
    for (const std::string& name : names) {
        if (!name.empty() && name.front() == '#') return true;
    }
    return false;
}

// A mod names a bottle by its item ("minecraft:potion"); what a brewing stand takes is one of the game's three.
bool isBottleName(const ItemRegistry& items, const std::string& name) {
    const auto item = items.find(name);
    if (!item) return false;
    const std::string& bare = items.item(*item).name;
    return bare == "potion" || bare == "splash_potion" || bare == "lingering_potion";
}

Item resultItemOf(const ItemRegistry& items, const std::string& name) { return items.find(name).value_or(Item::Air); }

}  // namespace

std::shared_ptr<const RecipeManager> RecipeManager::extended(const RecipeManager& base, const ExtraRecipes& extra, const ItemRegistry& items,
                                                             const fs::path& gameDataDir, std::size_t& dropped) {
    dropped = 0;
    if (extra.empty()) return std::make_shared<const RecipeManager>(base);
    auto m = std::make_shared<RecipeManager>(base);
    // A manager read from the cache keeps no tags, and a mod's "#minecraft:planks" needs them: they are read from the game's own folder here, once, only when a
    // recipe names one.
    bool needsTags = false;
    for (const ExtraShapedRecipe& r : extra.shaped) {
        for (const auto& key : r.key) needsTags = needsTags || namesTag(key.second);
    }
    for (const ExtraShapelessRecipe& r : extra.shapeless) {
        for (const ExtraIngredient& names : r.ingredients) needsTags = needsTags || namesTag(names);
    }
    for (const ExtraCookingRecipe& r : extra.cooking) needsTags = needsTags || namesTag(r.ingredient);
    for (const ExtraBrewingRecipe& r : extra.brewing) needsTags = needsTags || namesTag(r.reagent);
    if (needsTags && m->tags_.size() == 0) {
        std::string error;
        m->tags_ = ItemTags::load(gameDataDir, items, error);
    }
    const ItemTags& tags = m->tags_;

    for (const ExtraShapedRecipe& def : extra.shaped) {
        if (def.pattern.empty() || def.pattern.size() > 3) {
            ++dropped;
            continue;
        }
        ShapedRecipe r;
        r.id = def.id;
        r.group = def.group;
        r.height = static_cast<int>(def.pattern.size());
        for (const std::string& row : def.pattern) r.width = std::max(r.width, static_cast<int>(row.size()));
        if (r.width < 1 || r.width > 3) {
            ++dropped;
            continue;
        }
        std::map<char, Ingredient> key;
        bool ok = true;
        for (const auto& [c, names] : def.key) {
            Ingredient ingredient;
            if (!extraIngredient(names, items, tags, ingredient)) {
                ok = false;
                break;
            }
            key[c] = std::move(ingredient);
        }
        if (!ok) {
            ++dropped;
            continue;
        }
        r.cells.resize(static_cast<std::size_t>(r.width * r.height));
        for (int y = 0; y < r.height && ok; ++y) {
            const std::string& row = def.pattern[static_cast<std::size_t>(y)];
            for (int x = 0; x < r.width; ++x) {
                const char c = x < static_cast<int>(row.size()) ? row[static_cast<std::size_t>(x)] : ' ';
                if (c == ' ') continue;
                const auto ingredient = key.find(c);
                if (ingredient == key.end()) {  // a pattern character with no key: the recipe says nothing about that cell
                    ok = false;
                    break;
                }
                r.cells[static_cast<std::size_t>(y * r.width + x)] = ingredient->second;
                ++r.ingredientCount;
            }
        }
        const Item result = resultItemOf(items, def.result);
        if (!ok || r.ingredientCount == 0 || result == Item::Air) {
            ++dropped;
            continue;
        }
        r.result = ItemStack(result, std::clamp(def.count, 1, 99));
        // The mirror image trick the game's own loader uses (ShapedRecipe.pattern): a pattern that equals its mirror cannot match anything new.
        r.symmetrical = true;
        for (int y = 0; y < r.height && r.symmetrical; ++y) {
            for (int x = 0; x < r.width; ++x) {
                if (r.cells[static_cast<std::size_t>(y * r.width + x)].items != r.cells[static_cast<std::size_t>(y * r.width + r.width - x - 1)].items) {
                    r.symmetrical = false;
                    break;
                }
            }
        }
        m->shaped_.push_back(std::move(r));
    }

    for (const ExtraShapelessRecipe& def : extra.shapeless) {
        ShapelessRecipe r;
        r.id = def.id;
        r.group = def.group;
        bool ok = !def.ingredients.empty() && def.ingredients.size() <= 9;
        for (const ExtraIngredient& names : def.ingredients) {
            Ingredient ingredient;
            if (!ok || !extraIngredient(names, items, tags, ingredient)) {
                ok = false;
                break;
            }
            r.ingredients.push_back(std::move(ingredient));
        }
        const Item result = resultItemOf(items, def.result);
        if (!ok || result == Item::Air) {
            ++dropped;
            continue;
        }
        r.result = ItemStack(result, std::clamp(def.count, 1, 99));
        m->shapeless_.push_back(std::move(r));
    }

    for (const ExtraCookingRecipe& def : extra.cooking) {
        CookingRecipe r;
        r.id = def.id;
        r.kind = def.kind;
        const Item result = resultItemOf(items, def.result);
        if (!extraIngredient(def.ingredient, items, tags, r.ingredient) || result == Item::Air) {
            ++dropped;
            continue;
        }
        r.result = ItemStack(result, std::clamp(def.count, 1, 99));
        r.cookingTime = std::max(def.cookingTime, 1);
        r.experience = std::max(def.experience, 0.0f);
        m->cooking_.push_back(std::move(r));
    }

    for (const ExtraBrewingRecipe& def : extra.brewing) {
        BrewingRecipe r;
        r.id = def.id;
        r.input = resultItemOf(items, def.input);
        r.output = resultItemOf(items, def.output);
        if (!isBottleName(items, def.input) || !isBottleName(items, def.output) || def.outputPotion.empty()) {
            ++dropped;
            continue;
        }
        Ingredient reagent;
        if (!extraIngredient(def.reagent, items, tags, reagent)) {
            ++dropped;
            continue;
        }
        r.inputPotion = std::string(stripNamespace(def.inputPotion));
        r.outputPotion = std::string(stripNamespace(def.outputPotion));
        r.reagent = std::move(reagent.items);
        m->brewing_.push_back(std::move(r));
    }
    return m;
}

// ---------------------------------------------------------------------------------------------------------------

namespace {
// The session installs the recipes from a loading thread while the main thread already plays.
std::mutex g_recipesMutex;
std::shared_ptr<const RecipeManager> g_recipes;
}  // namespace

void installRecipeManager(std::shared_ptr<const RecipeManager> manager) {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    g_recipes = std::move(manager);
}
Item craftingRemainder(Item item) {
    if (item == Item::Air) return Item::Air;
    const std::string& name = itemRegistry().item(item).name;
    const char* left = name == "water_bucket" || name == "lava_bucket" || name == "milk_bucket" ? "bucket"
                       : name == "honey_bottle" || name == "dragon_breath"                     ? "glass_bottle"
                                                                                               : nullptr;
    if (left == nullptr) return Item::Air;
    return itemRegistry().find(left).value_or(Item::Air);
}

const RecipeManager* recipeManager() {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    return g_recipes.get();
}
std::shared_ptr<const RecipeManager> currentRecipeManager() {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    return g_recipes;
}

}  // namespace falcon
