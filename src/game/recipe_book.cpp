#include "falcon/game/recipe_book.hpp"

#include "falcon/world/inventory.hpp"
#include "falcon/world/menu.hpp"
#include "falcon/world/recipes.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace falcon {
namespace {

// The first slot of the 36 (or the offhand) holding this item, or -1.
int slotOf(const Inventory& inventory, Item item) {
    for (int slot = 0; slot < 36; ++slot) {
        const ItemStack& stack = inventory.item(slot);
        if (!stack.isEmpty() && stack.item == item) return slot;
    }
    const ItemStack& off = inventory.offhand();
    return !off.isEmpty() && off.item == item ? Inventory::kOffhand : -1;
}

bool takeOne(Inventory& inventory, Item item) {
    const int slot = slotOf(inventory, item);
    if (slot < 0) return false;
    ItemStack& stack = slot == Inventory::kOffhand ? inventory.offhand() : inventory.item(slot);
    stack.shrink(1);
    if (stack.isEmpty()) stack = ItemStack();
    return true;
}

// Which item each ingredient of a recipe would take out of the inventory: of the items the ingredient accepts, the one that the cells chosen so
// far leave the most of (a recipe can ask for the same item in two cells, which takes two). `taken` counts what the chosen cells use. False
// when one of the cells cannot be had.
bool chooseCells(const std::vector<Ingredient>& ingredients, const Inventory& inventory, std::vector<ItemStack>& out, std::map<Item, int>& taken) {
    out.assign(ingredients.size(), ItemStack());
    taken.clear();
    for (std::size_t cell = 0; cell < ingredients.size(); ++cell) {
        if (ingredients[cell].empty()) continue;
        int bestLeft = 0;
        Item best = Item::Air;
        for (const std::uint16_t id : ingredients[cell].items) {
            const Item item = static_cast<Item>(id);
            const auto used = taken.find(item);  // (find, not operator[]: an item that was only looked at must not be counted as one of the cells)
            const int left = inventory.countOf(item) - (used == taken.end() ? 0 : used->second);
            if (left > bestLeft) {
                bestLeft = left;
                best = item;
            }
        }
        if (best == Item::Air) return false;
        ++taken[best];
        out[cell] = ItemStack(best, 1);
    }
    return true;
}

bool chooseCells(const std::vector<Ingredient>& ingredients, const Inventory& inventory, std::vector<ItemStack>& out) {
    std::map<Item, int> taken;
    return chooseCells(ingredients, inventory, out, taken);
}

// What each cell shows: the first item its ingredient accepts, whether or not the inventory has it.
std::vector<ItemStack> displayGrid(const std::vector<Ingredient>& ingredients) {
    std::vector<ItemStack> grid(ingredients.size());
    for (std::size_t cell = 0; cell < ingredients.size(); ++cell) {
        if (!ingredients[cell].empty()) grid[cell] = ItemStack(static_cast<Item>(ingredients[cell].items.front()), 1);
    }
    return grid;
}

// The game's "known" set, approximated: the inventory holds at least one of the things the recipe takes.
bool knownTo(const std::vector<Ingredient>& ingredients, const Inventory& inventory) {
    for (const Ingredient& ingredient : ingredients) {
        for (const std::uint16_t id : ingredient.items) {
            if (inventory.countOf(static_cast<Item>(id)) > 0) return true;
        }
    }
    return false;
}

bool addEntry(const std::vector<Ingredient>& ingredients, int cells, const ItemStack& result, const Inventory& inventory, std::vector<RecipeBook::Entry>& out) {
    if (result.isEmpty() || ingredients.empty() || static_cast<int>(ingredients.size()) > cells) return false;
    if (!knownTo(ingredients, inventory)) return false;
    RecipeBook::Entry entry;
    entry.result = result;
    entry.ingredients = ingredients;
    entry.grid = displayGrid(ingredients);
    out.push_back(std::move(entry));
    return true;
}

}  // namespace

int RecipeBook::pageCount() const { return (static_cast<int>(entries_.size()) + kPerPage - 1) / kPerPage; }

void RecipeBook::setOpen(bool open, const Inventory& inventory) {
    open_ = open;
    page_ = 0;
    if (open) refresh(inventory);
}

void RecipeBook::setFilterCraftable(bool on, const Inventory& inventory) {
    filterCraftable_ = on;
    applyFilter(inventory);
}

void RecipeBook::applyFilter(const Inventory& inventory) {
    entries_.clear();
    for (int i = 0; i < static_cast<int>(all_.size()); ++i) {
        if (filterCraftable_ && craftableCountIn(all_, i, inventory) <= 0) continue;
        entries_.push_back(all_[static_cast<std::size_t>(i)]);
    }
    page_ = entries_.empty() ? 0 : std::clamp(page_, 0, std::max(0, pageCount() - 1));
}

// RecipeManager.getRecipesToDisplay plus what RecipeBookComponent shows: the recipes this grid can hold (2 x 2 in the inventory, 3 x 3 at a
// crafting table) that the inventory knows, greyed out ones included.
void RecipeBook::refresh(const Inventory& inventory) {
    all_.clear();
    const RecipeManager* recipes = recipeManager();
    if (recipes == nullptr) {
        entries_.clear();
        page_ = 0;
        return;
    }
    for (const ShapedRecipe& recipe : recipes->shaped()) {
        if (recipe.width < 1 || recipe.height < 1 || recipe.width > gridWidth_ || recipe.height > gridHeight_) continue;
        addEntry(recipe.cells, gridWidth_ * gridHeight_, recipe.result, inventory, all_);
    }
    const int cells = gridWidth_ * gridHeight_;
    for (const ShapelessRecipe& recipe : recipes->shapeless()) {
        if (static_cast<int>(recipe.ingredients.size()) > cells) continue;
        addEntry(recipe.ingredients, cells, recipe.result, inventory, all_);
    }
    applyFilter(inventory);
}

void RecipeBook::scroll(int steps) {
    const int pages = pageCount();
    if (pages <= 1) return;
    page_ = std::clamp(page_ + steps, 0, pages - 1);
}

// How many times the recipe could be made with what the inventory holds: of everything it takes, the one that runs out first. The game asks the same
// question to choose the sprite on the button.
int RecipeBook::craftableCountIn(const std::vector<Entry>& list, int index, const Inventory& inventory) {
    if (index < 0 || index >= static_cast<int>(list.size())) return 0;
    std::vector<ItemStack> cells;
    std::map<Item, int> need;
    if (!chooseCells(list[static_cast<std::size_t>(index)].ingredients, inventory, cells, need)) return 0;
    if (need.empty()) return 0;
    int times = -1;
    for (const auto& [item, count] : need) {
        if (count <= 0) continue;  // (a cell never takes nothing; never divide by it)
        const int possible = inventory.countOf(item) / count;
        times = times < 0 ? possible : std::min(times, possible);
    }
    return std::max(0, times);
}

int RecipeBook::craftableCount(int index, const Inventory& inventory) const { return craftableCountIn(entries_, index, inventory); }

bool RecipeBook::place(int index, SimpleContainer& grid, Inventory& inventory, const std::function<void()>& changed) const {
    if (index < 0 || index >= static_cast<int>(entries_.size())) return false;
    const Entry& entry = entries_[static_cast<std::size_t>(index)];
    // Which item of each ingredient to take is worked out again here: the page shows the first item an ingredient accepts, which the inventory
    // may not have (any plank will do for a stick, not just the oak one the button shows).
    std::vector<ItemStack> cells;
    if (!chooseCells(entry.ingredients, inventory, cells)) return false;
    // What the grid held goes back into the inventory first, so the ingredients can be taken out of it.
    for (int slot = 0; slot < grid.size(); ++slot) {
        if (grid.item(slot).isEmpty()) continue;
        ItemStack back = grid.item(slot);
        grid.setItem(slot, ItemStack());
        inventory.placeItemBack(std::move(back), [](const ItemStack&) {});
    }
    for (std::size_t cell = 0; cell < cells.size() && static_cast<int>(cell) < grid.size(); ++cell) {
        const ItemStack& wanted = cells[cell];
        if (!wanted.isEmpty() && takeOne(inventory, wanted.item)) grid.setItem(static_cast<int>(cell), ItemStack(wanted.item, 1));
    }
    if (changed) changed();  // the result is worked out again
    return true;
}

}  // namespace falcon
