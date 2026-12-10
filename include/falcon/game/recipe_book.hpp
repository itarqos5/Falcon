#pragma once

#include "falcon/world/item_stack.hpp"
#include "falcon/world/recipes.hpp"

#include <functional>
#include <vector>

namespace falcon {

class Inventory;
class SimpleContainer;

// The recipe book of a crafting screen (the game's RecipeBookComponent): the recipes this grid can hold, each one laid out as the grid it
// fills, and putting one of them into that grid. The inventory's own book fills its 2 x 2 grid; the crafting table's fills a 3 x 3 one, so it
// lists more (the recipes that need it included).
//
// Which recipes are listed is the game's "known" set, approximated: a recipe is listed once the inventory holds one of the things it takes
// (the game unlocks a recipe for good when one of its ingredients is picked up; nothing here keeps that, so the book looks at what is held
// now). Recipes the inventory cannot make right now are listed greyed out, and the filter at the top of the page hides them.
//
// It knows nothing of what is on screen: the screen draws the page it asks for and tells it what was clicked.
class RecipeBook {
public:
    struct Entry {
        std::vector<ItemStack> grid;          // what each cell shows (the first item its ingredient accepts; an empty cell holds nothing)
        std::vector<Ingredient> ingredients;  // what each cell accepts, cell by cell (same length as `grid`)
        ItemStack result;
    };

    // RecipeBookPage: five buttons across the page, four down.
    static constexpr int kColumns = 5, kRows = 4, kPerPage = kColumns * kRows;

    RecipeBook(int gridWidth, int gridHeight) : gridWidth_(gridWidth), gridHeight_(gridHeight) {}

    [[nodiscard]] bool open() const { return open_; }
    // Opening looks the recipes up again, so what it lists is what the inventory holds now.
    void setOpen(bool open, const Inventory& inventory);
    void toggle(const Inventory& inventory) { setOpen(!open_, inventory); }

    // The recipes this book's grid can hold, in the game's own order (the shaped ones first), looked up again.
    void refresh(const Inventory& inventory);
    // What the page shows: every listed recipe, or only the ones the inventory can make while the filter is on.
    [[nodiscard]] const std::vector<Entry>& entries() const { return entries_; }
    // Every listed recipe, the greyed out ones included (what the filter hides).
    [[nodiscard]] const std::vector<Entry>& listed() const { return all_; }
    [[nodiscard]] int pageCount() const;
    [[nodiscard]] int page() const { return page_; }
    void scroll(int steps);
    // The filter of RecipeBookComponent: hide the recipes the inventory cannot make right now.
    [[nodiscard]] bool filterCraftable() const { return filterCraftable_; }
    void setFilterCraftable(bool on, const Inventory& inventory);
    void toggleFilter(const Inventory& inventory) { setFilterCraftable(!filterCraftable_, inventory); }
    // How many times the recipe can be made with what the inventory holds (0: not any more); the sprite on its button.
    [[nodiscard]] int craftableCount(int index, const Inventory& inventory) const;
    // Puts one of each ingredient into `grid`, taking them out of the inventory; what the grid held goes back. `changed` says the grid moved (the
    // menu works its result out again). False when the inventory no longer holds everything it takes.
    bool place(int index, SimpleContainer& grid, Inventory& inventory, const std::function<void()>& changed) const;

private:
    // How many times one recipe of a list can be made (see craftableCount).
    [[nodiscard]] static int craftableCountIn(const std::vector<Entry>& list, int index, const Inventory& inventory);
    // The listed recipes that the filter lets through, then the page kept inside the new count.
    void applyFilter(const Inventory& inventory);

    bool open_ = false;
    bool filterCraftable_ = false;
    int page_ = 0;
    int gridWidth_ = 2, gridHeight_ = 2;  // the crafting grid this book fills
    std::vector<Entry> all_;              // every recipe the book lists (greyed out ones too)
    std::vector<Entry> entries_;          // what the page shows
};

}  // namespace falcon
