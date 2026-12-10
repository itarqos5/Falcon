#include "falcon/game/recipe_book_panel.hpp"

#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/menu.hpp"

#include <algorithm>

namespace falcon {
namespace {

// RecipeBookComponent.RECIPE_BOOK_LOCATION with the page drawn from (1, 1) of that picture, and the page's own size (the game
// blits 147 x 166 at that offset).
constexpr const char* kPageTexture = "gui/recipe_book.png";
constexpr float kPageTextureU = 1.0f, kPageTextureV = 1.0f;

}  // namespace

void RecipeBookPanel::setVisible(bool visible, const Inventory& inventory) {
    book_.setOpen(visible, inventory);
}

// RecipeBookComponent.updateScreenPosition: with the page open (and room for it) the window sits 177 from the left of the pair
// (the page and the window, 200 of them together) rather than in the middle of the screen on its own.
int RecipeBookPanel::screenLeft(int width, int imageWidth) const {
    if (pageShown(width)) return 177 + (width - imageWidth - 200) / 2;
    return (width - imageWidth) / 2;
}

// RecipeBookComponent.getXOrigin: the page is 86 to the left of the window's place, or in the middle when the window has no room for it.
int RecipeBookPanel::pageLeft(int width) const { return (width - kPageWidth) / 2 - (pageShown(width) ? 86 : 0); }

int RecipeBookPanel::pageTop(int height) const { return (height - kPageHeight) / 2; }

bool RecipeBookPanel::insidePage(int width, int height, double x, double y) const {
    if (!pageShown(width)) return false;
    const int px = pageLeft(width), py = pageTop(height);
    return x >= px && x < px + kPageWidth && y >= py && y < py + kPageHeight;
}

// The filter at the top right of the page (RecipeBookComponent: a 26 x 16 button there, its own sprites for either state).
bool RecipeBookPanel::insideFilter(int width, int height, double x, double y) const {
    if (!insidePage(width, height, x, y)) return false;
    const int px = pageLeft(width) + kFilterX, py = pageTop(height) + kFilterY;
    return x >= px && x < px + kFilterWidth && y >= py && y < py + kFilterHeight;
}

int RecipeBookPanel::entryAt(int width, int height, double x, double y) const {
    if (!insidePage(width, height, x, y)) return -1;
    const int px = pageLeft(width), py = pageTop(height);
    const int column = static_cast<int>(x - px - kGridX) / kCell;
    const int row = static_cast<int>(y - py - kGridY) / kCell;
    if (column < 0 || column >= RecipeBook::kColumns || row < 0 || row >= RecipeBook::kRows) return -1;
    const int index = book_.page() * RecipeBook::kPerPage + row * RecipeBook::kColumns + column;
    return index < static_cast<int>(book_.entries().size()) ? index : -1;
}

// RecipeBookComponent.render: the page, then each of its buttons (RecipeButton: a 25 x 25 sprite with the result 16 x 16 over it at
// four in), then the two arrows that turn it (RecipeBookPage: 12 x 17 at 137 down the page, 38 and 93 along it). The page names the
// recipe under the pointer.
void RecipeBookPanel::drawPage(GuiGraphics& g, ItemIcons& icons, const Inventory& inventory, const Language& language, int width, int height,
                               int mouseX, int mouseY, bool advanced) const {
    if (!pageShown(width)) return;
    const int px = pageLeft(width), py = pageTop(height);
    g.blit(g.textures().get(kPageTexture), px, py, kPageTextureU, kPageTextureV, kPageWidth, kPageHeight, 256, 256);
    // The filter: lit while it hides what cannot be made, and brighter while the pointer is on it.
    const bool over = insideFilter(width, height, static_cast<double>(mouseX), static_cast<double>(mouseY));
    g.blitSprite(book_.filterCraftable() ? (over ? "recipe_book/filter_enabled_highlighted" : "recipe_book/filter_enabled")
                                         : (over ? "recipe_book/filter_disabled_highlighted" : "recipe_book/filter_disabled"),
                 px + kFilterX, py + kFilterY, kFilterWidth, kFilterHeight);
    const std::vector<RecipeBook::Entry>& entries = book_.entries();
    const int first = book_.page() * RecipeBook::kPerPage;
    for (int i = 0; i < RecipeBook::kPerPage && first + i < static_cast<int>(entries.size()); ++i) {
        const int x = px + kGridX + (i % RecipeBook::kColumns) * kCell;
        const int y = py + kGridY + (i / RecipeBook::kColumns) * kCell;
        const int times = book_.craftableCount(first + i, inventory);
        g.blitSprite(times <= 0 ? "recipe_book/slot_uncraftable" : times == 1 ? "recipe_book/slot_craftable" : "recipe_book/slot_many_craftable",
                     x, y, kCell, kCell);
        drawItem(g, icons, entries[static_cast<std::size_t>(first + i)].result, x + kItemInset, y + kItemInset);
    }
    // The two arrows, in the colours the sprites name: the highlighted (coloured) one where there is a page that way, the plain grey one where there is not
    // (the filter sprites read the same way: the coloured one is the state that does something). Both are always drawn.
    const bool back = book_.page() > 0, forward = book_.page() < book_.pageCount() - 1;
    g.blitSprite(back ? "recipe_book/page_backward_highlighted" : "recipe_book/page_backward", px + kBackX, py + kArrowY, kArrowWidth, kArrowHeight);
    g.blitSprite(forward ? "recipe_book/page_forward_highlighted" : "recipe_book/page_forward", px + kForwardX, py + kArrowY, kArrowWidth, kArrowHeight);
    if (const int hovered = entryAt(width, height, mouseX, mouseY); hovered >= 0) {
        const ItemStack& stack = entries[static_cast<std::size_t>(hovered)].result;
        g.setItemTooltip(itemTooltipLines(stack, language, advanced), mouseX, mouseY);
    }
}

// RecipeBookComponent's own button (RECIPE_BUTTON_SPRITES): lit while the page is open or the pointer is on it.
void RecipeBookPanel::drawButton(GuiGraphics& g, int x, int y, int mouseX, int mouseY) const {
    const bool lit = visible() || insideButton(x, y, mouseX, mouseY);
    g.blitSprite(lit ? "recipe_book/button_highlighted" : "recipe_book/button", x, y, kButtonWidth, kButtonHeight);
}

bool RecipeBookPanel::clickedPage(double x, double y, int width, int height, SimpleContainer& grid, const std::function<void()>& changed,
                                  Inventory& inventory) {
    if (!insidePage(width, height, x, y)) return false;
    const int px = pageLeft(width), py = pageTop(height);
    if (insideFilter(width, height, x, y)) {
        book_.toggleFilter(inventory);  // (the page is worked out again: it may now be shorter)
        return true;
    }
    if (book_.pageCount() > 1 && y >= py + kArrowY && y < py + kArrowY + kArrowHeight) {
        const auto over = [&](int arrowX) { return x >= px + arrowX && x < px + arrowX + kArrowWidth; };
        if (over(kBackX)) {
            book_.scroll(-1);
            return true;
        }
        if (over(kForwardX)) {
            book_.scroll(1);
            return true;
        }
    }
    if (const int entry = entryAt(width, height, x, y); entry >= 0) {
        if (book_.place(entry, grid, inventory, changed)) book_.refresh(inventory);
    }
    return true;  // (the page covers the world behind it: a click on it puts nothing down)
}

bool RecipeBookPanel::scrolledPage(double x, double y, double dy, int width, int height) {
    if (!insidePage(width, height, x, y)) return false;
    book_.scroll(dy > 0.0 ? -1 : dy < 0.0 ? 1 : 0);
    return true;
}

}  // namespace falcon
