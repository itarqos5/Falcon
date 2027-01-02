#pragma once

#include "falcon/world/item_stack.hpp"
#include "falcon/world/recipes.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace falcon {

class ContainerMenu;
class Inventory;

// Which recipes a book lists: a crafting grid's (the inventory's and the crafting table's), or a furnace's, blast furnace's or smoker's
// (FurnaceRecipeBookComponent): one ingredient cooked into one result, in the tabs the game gives each kind (AbstractFurnaceScreen.TABS).
enum class RecipeBookKind : std::uint8_t { Crafting, Furnace, BlastFurnace, Smoker };

// What the recipe book keeps from one opening to the next (the game's RecipeBookSettings and the player's unlocked recipes). The session
// holds one; nothing of it is saved.
struct RecipeBookState {
    bool open = false;             // the crafting book (RecipeBookKind::Crafting)
    bool filterCraftable = false;
    // The furnace, blast furnace and smoker books keep their own open flag and filter (the game's RecipeBookSettings has one pair per book type),
    // by the kind less one: Furnace, BlastFurnace, Smoker.
    std::array<bool, 3> furnaceOpen{};
    std::array<bool, 3> furnaceFilterCraftable{};
    std::set<std::string> known;  // ids of the recipes unlocked so far
    // The recipes unlocked since the book last showed them (ClientRecipeBook.highlight): their button pulses once when its page is shown, and
    // the recipe stops being new then (RecipeButton.init calls RecipeBookPage.recipeShown).
    std::set<std::string> highlight;
    unsigned knownRevision = 0;  // counts the changes to known, so that an open book is filled again
};

// The recipe book of a crafting screen (the game's RecipeBookComponent without its picture): the recipes this grid can hold, grouped into
// the buttons of the page as the game's RecipeCollections are, the tabs, the search, the filter, and putting a recipe into the grid.
//
// Which recipes are listed is the game's "known" set: the session fills it from the recipe advancements (data/minecraft/advancement/recipes, their
// rewards.recipes, unlocked when an ingredient is picked up) and from the recipes the player was given; a recipe stays unlocked.
class RecipeBook {
public:
    struct Entry {
        std::string id;
        std::string group;
        RecipeCategory category = RecipeCategory::Misc;
        bool shaped = false;
        int width = 0, height = 0;            // of a shaped recipe's pattern
        std::vector<Ingredient> ingredients;  // cell by cell of the pattern (shaped), or one after another (shapeless)
        ItemStack result;
        CookingBookCategory cookingCategory = CookingBookCategory::Misc;  // (a furnace's book: the tab of a cooking recipe)
    };

    // One button of the page: the recipes of a group (one, when it has none) that this grid can hold and the player knows.
    struct Button {
        std::vector<int> recipes;  // indices for recipe(): the ones that can be made first
        int craftable = 0;         // how many of them can be made
    };

    // RecipeBookPage: five buttons across the page, four down.
    static constexpr int kColumns = 5, kRows = 4, kPerPage = kColumns * kRows;
    // The tabs: 0 is the search tab (every recipe), then one for each RecipeCategory (a furnace's book: the tabs of its CookingBookCategory, in order).
    static constexpr int kTabs = 5;

    // The furnace's input, fuel and result: all three count towards what can be made (the block entity's fillStackedContents counts every slot).
    static constexpr int kFurnaceSlots = 3;

    // How many of each item a recipe could be made from.
    using Stock = std::map<Item, int>;
    // Adds a stack to a stock, unless it is one the game never crafts with (Inventory.isUsableForCrafting: damaged, enchanted or named).
    static void addToStock(Stock& stock, const ItemStack& stack);
    [[nodiscard]] static Stock stockOf(const Inventory& inventory);

    RecipeBook(int gridWidth, int gridHeight) : gridWidth_(gridWidth), gridHeight_(gridHeight) {}

    // The book lists a furnace's recipes (kind is not Crafting) instead of the crafting ones: its grid is then the furnace's one input cell, and
    // what it can make counts all of the furnace's slots (kFurnaceSlots). Crafting is the default, and the grid given to the constructor stays.
    void setKind(RecipeBookKind kind);
    [[nodiscard]] RecipeBookKind kind() const { return kind_; }

    void bind(RecipeBookState* state) { bound_ = state; }
    [[nodiscard]] RecipeBookState& state() { return bound_ != nullptr ? *bound_ : own_; }
    [[nodiscard]] const RecipeBookState& state() const { return bound_ != nullptr ? *bound_ : own_; }
    // Whether this kind's book is open, and its filter (hiding what cannot be made): the crafting book's are the state's own.
    [[nodiscard]] bool& openSetting() { return kind_ == RecipeBookKind::Crafting ? state().open : state().furnaceOpen[furnaceIndex()]; }
    [[nodiscard]] bool openSetting() const { return kind_ == RecipeBookKind::Crafting ? state().open : state().furnaceOpen[furnaceIndex()]; }
    [[nodiscard]] bool& filterSetting() {
        return kind_ == RecipeBookKind::Crafting ? state().filterCraftable : state().furnaceFilterCraftable[furnaceIndex()];
    }
    [[nodiscard]] bool filterSetting() const {
        return kind_ == RecipeBookKind::Crafting ? state().filterCraftable : state().furnaceFilterCraftable[furnaceIndex()];
    }
    [[nodiscard]] bool open() const { return openSetting(); }
    [[nodiscard]] int gridWidth() const { return gridWidth_; }
    [[nodiscard]] int gridHeight() const { return gridHeight_; }
    // How many slots of the screen's menu, from the grid's first, count towards what can be made (the grid's cells; the furnace's three slots).
    [[nodiscard]] int stockSlots() const { return kind_ == RecipeBookKind::Crafting ? gridWidth_ * gridHeight_ : kFurnaceSlots; }

    // Whether the result of a recipe answers a search (the screen knows the items' names). Without one the item's id is searched.
    std::function<bool(const ItemStack& result, const std::string& query)> matcher;

    // The stock changed (or the book was just made): what is known and what can be made is worked out again.
    void refresh(const Stock& stock);
    void refresh(const Inventory& inventory) { refresh(stockOf(inventory)); }

    [[nodiscard]] const std::vector<Button>& buttons() const { return buttons_; }  // the current tab's, over all its pages
    [[nodiscard]] const Entry& recipe(int index) const { return all_[static_cast<std::size_t>(index)]; }
    [[nodiscard]] int size() const { return static_cast<int>(all_.size()); }  // every recipe there is (recipe(0) .. recipe(size() - 1))
    [[nodiscard]] bool craftable(int index) const { return craftable_[static_cast<std::size_t>(index)] != 0; }
    [[nodiscard]] bool tabVisible(int tab) const;
    // ClientRecipeBook.willHighlight: the recipe is new (not yet shown). tabHighlighted: a tab has one among the recipes its filter lets through
    // (RecipeBookTabButton.startAnimation), so the tab pulses.
    [[nodiscard]] bool highlighted(int index) const { return state().highlight.count(all_[static_cast<std::size_t>(index)].id) != 0; }
    void unhighlight(int index) { state().highlight.erase(all_[static_cast<std::size_t>(index)].id); }  // ClientRecipeBook.removeHighlight
    [[nodiscard]] bool tabHighlighted(int tab) const;
    [[nodiscard]] int tab() const { return tab_; }
    void selectTab(int tab);
    [[nodiscard]] const std::string& search() const { return search_; }
    void setSearch(const std::string& text);
    void toggleFilter();
    [[nodiscard]] int pageCount() const;
    [[nodiscard]] int page() const { return page_; }
    void scroll(int steps);

    // The cell of this grid each ingredient of a recipe goes into, or -1 for an empty cell of its pattern (the game's PlaceRecipeHelper).
    [[nodiscard]] std::vector<int> layout(const Entry& entry) const;
    // How many times over a recipe can be made of a stock, at most a stack.
    [[nodiscard]] static int timesCraftable(const Entry& entry, const Stock& stock);

    // The game's ServerPlaceRecipe, played out as clicks of `menu` (so that a server moves the same items): what the grid held goes back,
    // one of each ingredient is put in (one more each time the same recipe is chosen again; as many as there are with `useMax`). The grid is
    // the menu's slots from `gridStart`, the player's own slots are [invStart, invEnd). False when the recipe cannot be made: the grid is
    // emptied all the same, and the screen shows the ghost of the recipe.
    bool place(int index, ContainerMenu& menu, int gridStart, int invStart, int invEnd, bool useMax);

private:
    void load();
    void applyView();
    [[nodiscard]] bool fits(const Entry& entry) const;
    [[nodiscard]] bool inTab(const Entry& entry, int tab) const;  // whether the entry is listed under the tab (0 is the search tab: every one)
    [[nodiscard]] std::size_t furnaceIndex() const { return static_cast<std::size_t>(kind_) - 1; }  // (not for the crafting book)
    [[nodiscard]] static std::vector<Item> chooseItems(const Entry& entry, const Stock& stock, int times);

    RecipeBookState* bound_ = nullptr;
    RecipeBookState own_;
    RecipeBookKind kind_ = RecipeBookKind::Crafting;
    int gridWidth_ = 2, gridHeight_ = 2;  // the crafting grid this book fills
    const RecipeManager* loaded_ = nullptr;
    std::vector<Entry> all_;       // every recipe there is, by category and then by id
    std::vector<char> craftable_;  // for each of all_
    std::vector<Button> buttons_;
    int tab_ = 0;
    int page_ = 0;
    std::string search_;
};

}  // namespace falcon
