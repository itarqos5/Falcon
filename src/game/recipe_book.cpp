#include "falcon/game/recipe_book.hpp"

#include "falcon/world/inventory.hpp"
#include "falcon/world/menu.hpp"
#include "falcon/world/recipes.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace falcon {
namespace {

constexpr int kStack = 64;

bool usableForCrafting(const ItemStack& stack) {
    return !stack.isEmpty() && !stack.isDamaged() && stack.components.find("enchantments\"") == std::string::npos &&
           stack.components.find("custom_name\"") == std::string::npos;
}

// The furnace book's tabs after the search tab, in order (AbstractFurnaceScreen.TABS: the furnace's food, blocks and misc; the blast furnace's blocks
// and misc; the smoker's food).
std::vector<CookingBookCategory> cookingTabs(RecipeBookKind kind) {
    switch (kind) {
        case RecipeBookKind::Furnace: return {CookingBookCategory::Food, CookingBookCategory::Blocks, CookingBookCategory::Misc};
        case RecipeBookKind::BlastFurnace: return {CookingBookCategory::Blocks, CookingBookCategory::Misc};
        case RecipeBookKind::Smoker: return {CookingBookCategory::Food};
        case RecipeBookKind::Crafting: break;
    }
    return {};
}

}  // namespace

void RecipeBook::addToStock(Stock& stock, const ItemStack& stack) {
    if (usableForCrafting(stack)) stock[stack.item] += stack.count;
}

RecipeBook::Stock RecipeBook::stockOf(const Inventory& inventory) {
    Stock stock;
    for (int slot = 0; slot < 36; ++slot) addToStock(stock, inventory.item(slot));
    return stock;
}

void RecipeBook::setKind(RecipeBookKind kind) {
    if (kind == kind_) return;
    kind_ = kind;
    if (kind != RecipeBookKind::Crafting) {  // (a furnace's input is the one cell)
        gridWidth_ = 1;
        gridHeight_ = 1;
    }
    loaded_ = nullptr;  // the recipes are read again: the other kind's
    all_.clear();
    craftable_.clear();
    buttons_.clear();
    tab_ = 0;
    page_ = 0;
}

// Every recipe the book can ever list, in the order the game's collections come in: category by category, by recipe id.
void RecipeBook::load() {
    const RecipeManager* recipes = recipeManager();
    if (recipes == loaded_) return;
    loaded_ = recipes;
    all_.clear();
    if (recipes == nullptr) return;
    if (kind_ != RecipeBookKind::Crafting) {
        // FurnaceRecipeBookComponent lists the cooking recipes of its kind only (FurnaceRecipeDisplay): smelting, blasting or smoking.
        const CookingKind cooking = kind_ == RecipeBookKind::Furnace     ? CookingKind::Smelting
                                    : kind_ == RecipeBookKind::BlastFurnace ? CookingKind::Blasting
                                                                           : CookingKind::Smoking;
        for (const CookingRecipe& r : recipes->cooking()) {
            if (r.kind != cooking) continue;
            all_.push_back({r.id, std::string(), RecipeCategory::Misc, false, 0, 0, {r.ingredient}, r.result, r.category});
        }
        std::stable_sort(all_.begin(), all_.end(), [](const Entry& a, const Entry& b) {
            return a.cookingCategory != b.cookingCategory ? a.cookingCategory < b.cookingCategory : a.id < b.id;
        });
        return;
    }
    for (const ShapedRecipe& r : recipes->shaped()) {
        all_.push_back({r.id, r.group, r.category, true, r.width, r.height, r.cells, r.result});
    }
    for (const ShapelessRecipe& r : recipes->shapeless()) {
        all_.push_back({r.id, r.group, r.category, false, 0, 0, r.ingredients, r.result});
    }
    for (const TransmuteRecipe& r : recipes->transmute()) {
        // TransmuteRecipe.display: a result with no id is the input items themselves (resultDisplay's Composite), so map_cloning shows a filled map.
        const Item shown = r.result == Item::Air && !r.input.items.empty() ? static_cast<Item>(r.input.items.front()) : r.result;
        all_.push_back({r.id, r.group, r.category, false, 0, 0, {r.input, r.material}, ItemStack(shown, 1)});
    }
    // The game lists only the recipes that are not CustomRecipe.isSpecial (RecipeManager.learnableRecipes). Of the ones that work on
    // what a stack carries, the dye recipes (DyeRecipe extends NormalCraftingRecipe) are learnable, and so is the imbue recipe
    // (ImbueRecipe, the tipped arrow, a 3 x 3 grid with the source in the middle); the others (firework, banner, shield ...) are not.
    for (const SpecialRecipe& r : recipes->special()) {
        if (r.kind != SpecialKind::Dye) continue;
        all_.push_back({r.id, r.group, r.category, false, 0, 0, r.slots, r.result});
    }
    for (const ImbueRecipe& r : recipes->imbue()) {
        std::vector<Ingredient> cells;
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 3; ++x) cells.push_back(x == 1 && y == 1 ? r.source : r.material);
        }
        all_.push_back({r.id, std::string(), RecipeCategory::Misc, true, 3, 3, std::move(cells), r.result});
    }
    std::stable_sort(all_.begin(), all_.end(), [](const Entry& a, const Entry& b) { return a.category != b.category ? a.category < b.category : a.id < b.id; });
}

bool RecipeBook::fits(const Entry& entry) const {
    if (entry.result.isEmpty() || entry.ingredients.empty()) return false;
    if (entry.shaped) return entry.width >= 1 && entry.height >= 1 && entry.width <= gridWidth_ && entry.height <= gridHeight_;
    return static_cast<int>(entry.ingredients.size()) <= gridWidth_ * gridHeight_;
}

// One item for each cell that takes one, each with `times` of it to spare: the cells with the fewest choices pick first. Empty when a cell
// cannot be had.
std::vector<Item> RecipeBook::chooseItems(const Entry& entry, const Stock& stock, int times) {
    std::vector<std::size_t> order(entry.ingredients.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return entry.ingredients[a].items.size() < entry.ingredients[b].items.size(); });
    std::vector<Item> chosen(entry.ingredients.size(), Item::Air);
    Stock taken;
    for (const std::size_t cell : order) {
        const Ingredient& ingredient = entry.ingredients[cell];
        if (ingredient.empty()) continue;
        int bestLeft = 0;
        Item best = Item::Air;
        for (const std::uint16_t id : ingredient.items) {
            const auto have = stock.find(static_cast<Item>(id));
            if (have == stock.end()) continue;
            const auto used = taken.find(have->first);
            const int left = have->second - (used == taken.end() ? 0 : used->second);
            if (left >= times && left > bestLeft && ItemStack(have->first, 1).maxStackSize() >= times) {
                bestLeft = left;
                best = have->first;
            }
        }
        if (best == Item::Air) return {};
        taken[best] += times;
        chosen[cell] = best;
    }
    return chosen;
}

int RecipeBook::timesCraftable(const Entry& entry, const Stock& stock) {
    int times = 0;
    while (times < kStack && !chooseItems(entry, stock, times + 1).empty()) ++times;
    return times;
}

void RecipeBook::refresh(const Stock& stock) {
    load();
    craftable_.assign(all_.size(), 0);
    for (std::size_t i = 0; i < all_.size(); ++i) {
        const Entry& entry = all_[i];
        if (state().known.count(entry.id) == 0) continue;  // (not unlocked: the game's advancement has not been done, so nothing of it is listed)
        if (fits(entry)) craftable_[i] = chooseItems(entry, stock, 1).empty() ? 0 : 1;
    }
    applyView();
}

// The tab's own entries: a crafting category, or for a furnace the cooking category its tabs name.
bool RecipeBook::inTab(const Entry& entry, int tab) const {
    if (tab == 0) return true;
    if (kind_ == RecipeBookKind::Crafting) return static_cast<int>(entry.category) == tab - 1;
    const std::vector<CookingBookCategory> tabs = cookingTabs(kind_);
    return tab >= 1 && static_cast<std::size_t>(tab) <= tabs.size() && entry.cookingCategory == tabs[static_cast<std::size_t>(tab - 1)];
}

bool RecipeBook::tabVisible(int tab) const {
    if (tab == 0) return true;
    for (const Entry& entry : all_) {
        if (inTab(entry, tab) && fits(entry) && state().known.count(entry.id) != 0) return true;
    }
    return false;
}

// RecipeBookTabButton.startAnimation: the collections of the tab, as the filter lets them through (the craftable ones when it is on), holding a recipe
// the book has highlighted. The search tab holds every recipe.
bool RecipeBook::tabHighlighted(int tab) const {
    for (std::size_t i = 0; i < all_.size(); ++i) {
        if (!inTab(all_[i], tab)) continue;
        if (filterSetting() && (i >= craftable_.size() || craftable_[i] == 0)) continue;
        if (state().highlight.count(all_[i].id) != 0) return true;
    }
    return false;
}

void RecipeBook::applyView() {
    if (!tabVisible(tab_)) tab_ = 0;
    // The collections: a group's recipes of one category share a button, where the first of them stands.
    std::vector<std::vector<int>> collections;
    std::map<std::pair<int, std::string>, std::size_t> groups;
    for (int i = 0; i < static_cast<int>(all_.size()); ++i) {
        const Entry& entry = all_[static_cast<std::size_t>(i)];
        if (!inTab(entry, tab_)) continue;
        if (!fits(entry) || state().known.count(entry.id) == 0) continue;
        if (entry.group.empty()) {
            collections.push_back({i});
            continue;
        }
        const auto [at, fresh] = groups.try_emplace({static_cast<int>(entry.category), entry.group}, collections.size());
        if (fresh) collections.push_back({});
        collections[at->second].push_back(i);
    }
    buttons_.clear();
    for (std::vector<int>& recipes : collections) {
        if (!search_.empty()) {
            const bool found = std::any_of(recipes.begin(), recipes.end(), [&](int i) {
                const ItemStack& result = recipe(i).result;
                return matcher ? matcher(result, search_) : result.type().name.find(search_) != std::string::npos;
            });
            if (!found) continue;
        }
        Button button;
        std::stable_partition(recipes.begin(), recipes.end(), [&](int i) { return craftable(i); });
        button.craftable = static_cast<int>(std::count_if(recipes.begin(), recipes.end(), [&](int i) { return craftable(i); }));
        if (filterSetting()) {
            if (button.craftable == 0) continue;
            recipes.resize(static_cast<std::size_t>(button.craftable));
        }
        button.recipes = std::move(recipes);
        buttons_.push_back(std::move(button));
    }
    if (page_ >= pageCount()) page_ = 0;
}

void RecipeBook::selectTab(int tab) {
    if (tab == tab_ || !tabVisible(tab)) return;
    tab_ = tab;
    page_ = 0;
    applyView();
}

void RecipeBook::setSearch(const std::string& text) {
    if (text == search_) return;
    search_ = text;
    page_ = 0;
    applyView();
}

void RecipeBook::toggleFilter() {
    filterSetting() = !filterSetting();
    applyView();
}

int RecipeBook::pageCount() const { return (static_cast<int>(buttons_.size()) + kPerPage - 1) / kPerPage; }

void RecipeBook::scroll(int steps) {
    page_ = std::clamp(page_ + steps, 0, std::max(0, pageCount() - 1));
}

// PlaceRecipeHelper.placeRecipe: a shaped recipe smaller than the grid is put in the middle of it where it is less than half as wide
// (or tall), otherwise at the left (or top); a shapeless one fills the cells in turn.
std::vector<int> RecipeBook::layout(const Entry& entry) const {
    std::vector<int> cells(entry.ingredients.size(), -1);
    const int width = entry.shaped ? entry.width : gridWidth_, height = entry.shaped ? entry.height : gridHeight_;
    std::size_t next = 0;
    int cell = 0;
    for (int gridY = 0; gridY < gridHeight_; ++gridY) {
        const bool centerY = static_cast<float>(height) < static_cast<float>(gridHeight_) / 2.0f;
        const int startY = static_cast<int>(std::floor(static_cast<float>(gridHeight_) / 2.0f - static_cast<float>(height) / 2.0f));
        if (centerY && startY > gridY) {
            cell += gridWidth_;
            ++gridY;
        }
        for (int gridX = 0; gridX < gridWidth_; ++gridX) {
            if (next >= entry.ingredients.size()) return cells;
            const bool centerX = static_cast<float>(width) < static_cast<float>(gridWidth_) / 2.0f;
            const int startX = static_cast<int>(std::floor(static_cast<float>(gridWidth_) / 2.0f - static_cast<float>(width) / 2.0f));
            int totalWidth = width;
            bool add = gridX < width;
            if (centerX) {
                totalWidth = startX + width;
                add = startX <= gridX && gridX < startX + width;
            }
            if (add) {
                if (!entry.ingredients[next].empty()) cells[next] = cell;
                ++next;
            } else if (totalWidth == gridX) {
                cell += gridWidth_ - gridX;
                break;
            }
            ++cell;
        }
    }
    return cells;
}

bool RecipeBook::place(int index, ContainerMenu& menu, int gridStart, int invStart, int invEnd, bool useMax) {
    if (index < 0 || index >= static_cast<int>(all_.size())) return false;
    const Entry entry = all_[static_cast<std::size_t>(index)];
    const int gridSize = gridWidth_ * gridHeight_;
    const std::vector<int> cells = layout(entry);

    Stock stock;
    for (int i = invStart; i < invEnd; ++i) addToStock(stock, menu.slot(i).getItem());
    for (int i = gridStart; i < gridStart + stockSlots(); ++i) addToStock(stock, menu.slot(i).getItem());
    const int most = timesCraftable(entry, stock);

    // Is the grid holding this recipe already? Then one more of each goes in.
    int held = kStack;
    bool same = true;
    for (int cell = 0; cell < gridSize && same; ++cell) {
        const ItemStack& stack = menu.slot(gridStart + cell).getItem();
        const auto at = std::find(cells.begin(), cells.end(), cell);
        if (at == cells.end()) {
            same = stack.isEmpty();
        } else {
            same = !stack.isEmpty() && entry.ingredients[static_cast<std::size_t>(at - cells.begin())].test(stack.item);
            if (same) held = std::min(held, stack.count);
        }
    }
    const int times = useMax ? most : std::min(most, same ? held + 1 : 1);

    const auto click = [&](int slot, int button) { menu.clicked(slot, button, ClickType::Pickup); };
    const auto emptySlot = [&] {
        for (int i = invStart; i < invEnd; ++i) {
            if (!menu.slot(i).hasItem()) return i;
        }
        return -1;
    };
    // What is on the cursor waits in a free slot: the clicks below need the cursor.
    int parked = -1;
    if (!menu.carried().isEmpty()) {
        parked = emptySlot();
        if (parked < 0) return true;
        click(parked, 0);
        if (!menu.carried().isEmpty()) return true;
    }
    // The slots ServerPlaceRecipe empties: a crafting grid's, and for a furnace its input and its result (AbstractFurnaceMenu.placeRecipe:
    // slots 0 and 2; the fuel stays).
    std::vector<int> clearing;
    if (kind_ == RecipeBookKind::Crafting) {
        for (int i = 0; i < gridSize; ++i) clearing.push_back(gridStart + i);
    } else {
        clearing = {gridStart, gridStart + 2};
    }
    bool cleared = true;
    for (const int i : clearing) {
        if (menu.slot(i).hasItem()) menu.clicked(i, 0, ClickType::QuickMove);
        cleared = cleared && !menu.slot(i).hasItem();
    }
    std::vector<Item> items;
    if (cleared && times > 0) {
        Stock free;
        for (int i = invStart; i < invEnd; ++i) {
            if (i != parked) addToStock(free, menu.slot(i).getItem());
        }
        items = chooseItems(entry, free, times);
    }
    for (std::size_t n = 0; n < items.size(); ++n) {
        if (items[n] == Item::Air || cells[n] < 0) continue;
        const int target = gridStart + cells[n];
        int need = times;
        for (int source = invStart; source < invEnd && need > 0; ++source) {
            const ItemStack& stack = menu.slot(source).getItem();
            if (source == parked || !usableForCrafting(stack) || stack.item != items[n]) continue;
            click(source, 0);
            const int count = menu.carried().count;
            if (count <= need) {
                click(target, 0);
                need -= count;
            } else if (need <= count - need) {  // the fewer clicks: put in what is wanted, or put back what is not
                for (; need > 0; --need) click(target, 1);
                click(source, 0);
            } else {
                for (int back = count - need; back > 0; --back) click(source, 1);
                click(target, 0);
                need = 0;
            }
        }
    }
    if (parked >= 0) click(parked, 0);
    return most > 0;
}

}  // namespace falcon
