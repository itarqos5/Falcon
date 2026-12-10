#pragma once

#include "falcon/game/recipe_book.hpp"

#include <functional>

namespace falcon {

class GuiGraphics;
class Inventory;
class ItemIcons;
class Language;
class SimpleContainer;

// The page of a crafting screen's recipe book (the game's RecipeBookComponent): 147 x 166 to the left of the window, with the
// recipes the inventory can make as a 5 x 4 page of buttons and the arrows that turn it along the bottom. The window itself
// steps to the right while the page is open, and the button beside the player's picture opens and closes it.
//
// The page is the game's own picture; each button is one of its four slot sprites (craftable once, craftable many times, or
// not craftable at all) with the recipe's result over it. Nothing here knows what is on screen: the screen says where the
// button is, hands over its crafting grid, and passes the mouse on.
class RecipeBookPanel {
public:
    // RecipeBookComponent/RecipeBookPage: the page, then five buttons across and four down, 25 apart, from (11, 31).
    static constexpr int kPageWidth = 147, kPageHeight = 166;
    static constexpr int kGridX = 11, kGridY = 31, kCell = 25, kItemInset = 4;
    static constexpr int kArrowY = 137, kArrowWidth = 12, kArrowHeight = 17, kBackX = 38, kForwardX = 93;
    static constexpr int kButtonWidth = 20, kButtonHeight = 18;
    // The filter of the page (RecipeBookComponent.filterButton): 26 x 16 at the top right, hiding what cannot be made.
    static constexpr int kFilterX = 110, kFilterY = 12, kFilterWidth = 26, kFilterHeight = 16;
    // Narrower than this there is no room for the page beside the window, so it stays shut (AbstractRecipeBookScreen.widthTooNarrow).
    static constexpr int kMinWidth = 379;

    // `gridWidth` and `gridHeight` are the crafting grid of the menu this book belongs to: 2 x 2 in the inventory, 3 x 3 at a
    // crafting table, which lists the recipes that need the bigger grid.
    RecipeBookPanel(int gridWidth, int gridHeight) : book_(gridWidth, gridHeight) {}

    [[nodiscard]] bool visible() const { return book_.open(); }
    void setVisible(bool visible, const Inventory& inventory);
    void toggle(const Inventory& inventory) { setVisible(!visible(), inventory); }
    // What can be made changed (the inventory, the grid): the page is worked out again.
    void refresh(const Inventory& inventory) { if (visible()) book_.refresh(inventory); }

    // ---- where things go ----
    // The window's left edge (RecipeBookComponent.updateScreenPosition): it steps aside for the page.
    [[nodiscard]] int screenLeft(int width, int imageWidth) const;
    [[nodiscard]] int pageLeft(int width) const;
    [[nodiscard]] int pageTop(int height) const;
    [[nodiscard]] bool pageShown(int width) const { return visible() && width >= kMinWidth; }
    [[nodiscard]] bool insidePage(int width, int height, double x, double y) const;
    [[nodiscard]] bool insideFilter(int width, int height, double x, double y) const;
    [[nodiscard]] static bool insideButton(int x, int y, double px, double py) {
        return px >= x && px < x + kButtonWidth && py >= y && py < y + kButtonHeight;
    }

    // ---- drawing ----
    // `advanced` is the F3 + H tooltip of the game: the page names the recipe under the pointer, with the item's own tooltip.
    void drawPage(GuiGraphics& graphics, ItemIcons& icons, const Inventory& inventory, const Language& language, int width, int height,
                  int mouseX, int mouseY, bool advanced = false) const;
    void drawButton(GuiGraphics& graphics, int x, int y, int mouseX, int mouseY) const;

    // ---- the mouse ----
    // A click on the page: the filter hides (or shows again) what cannot be made, an arrow turns the page, a button puts that recipe into `grid`
    // (`changed` tells the menu the grid moved). False when the point is not on the page, so the screen can go on with it.
    bool clickedPage(double x, double y, int width, int height, SimpleContainer& grid, const std::function<void()>& changed, Inventory& inventory);
    bool scrolledPage(double x, double y, double dy, int width, int height);

private:
    // The page button under the point, or -1.
    [[nodiscard]] int entryAt(int width, int height, double x, double y) const;

    RecipeBook book_;
};

}  // namespace falcon
