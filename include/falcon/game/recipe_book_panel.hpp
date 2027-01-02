#pragma once

#include "falcon/game/recipe_book.hpp"

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace falcon {

class ContainerMenu;
class EditBox;
class Font;
class GuiGraphics;
class ItemIcons;
class Language;

// The recipe book of a crafting screen (the game's RecipeBookComponent): the 147 x 166 page to the left of the window with its tabs down
// the side, the search box, the filter, the 5 x 4 page of buttons, the list of variants a right click opens, and the ghost of a recipe that
// cannot be made. The window itself steps to the right while the page is open.
//
// The screen says which menu it is for, draws the page and the parts over its slots, and passes the mouse and the keys on.
class RecipeBookPanel {
public:
    // RecipeBookComponent/RecipeBookPage: the page, then five buttons across and four down, 25 apart, from (11, 31).
    static constexpr int kPageWidth = 147, kPageHeight = 166;
    static constexpr int kGridX = 11, kGridY = 31, kCell = 25, kItemInset = 4;
    static constexpr int kArrowY = 137, kArrowWidth = 12, kArrowHeight = 17, kBackX = 38, kForwardX = 93;
    static constexpr int kButtonWidth = 20, kButtonHeight = 18;
    // The filter of the page (RecipeBookComponent.filterButton): 26 x 16 at the top right, hiding what cannot be made.
    static constexpr int kFilterX = 110, kFilterY = 12, kFilterWidth = 26, kFilterHeight = 16;
    // The search box, and the tabs that hang off the page's left edge (RecipeBookTabButton).
    static constexpr int kSearchX = 25, kSearchY = 13, kSearchWidth = 81, kSearchHeight = 14;
    static constexpr int kTabLeft = -30, kTabTop = 3, kTabWidth = 35, kTabHeight = 27;
    // Narrower than this there is no room for the page beside the window, so it covers it (AbstractRecipeBookScreen.widthTooNarrow).
    static constexpr int kMinWidth = 379;

    // `gridWidth` and `gridHeight` are the crafting grid of the menu this book belongs to: 2 x 2 in the inventory, 3 x 3 at a
    // crafting table.
    RecipeBookPanel(int gridWidth, int gridHeight);
    ~RecipeBookPanel();

    // The screen's menu: its grid starts at `gridStart`, the player's own slots are [invStart, invEnd). `kind` says which recipes the page lists: a
    // furnace's menu has its input at `gridStart` (and its fuel and result after it), which is why the furnace's book is one cell.
    void bind(ContainerMenu& menu, int gridStart, int invStart, int invEnd, RecipeBookState& state, const Font& font, const Language& language,
              RecipeBookKind kind = RecipeBookKind::Crafting);

    [[nodiscard]] bool visible() const { return book_.open(); }
    void setVisible(bool visible);
    void toggle() { setVisible(!visible()); }

    // ---- where things go ----
    // The window's left edge (RecipeBookComponent.updateScreenPosition): it steps aside for the page.
    [[nodiscard]] int screenLeft(int width, int imageWidth) const;
    [[nodiscard]] int pageLeft(int width) const;
    [[nodiscard]] int pageTop(int height) const;
    [[nodiscard]] bool narrow(int width) const { return width < kMinWidth; }
    [[nodiscard]] bool insidePage(int width, int height, double x, double y) const;  // the page or one of its tabs
    [[nodiscard]] static bool insideButton(int x, int y, double px, double py) {
        return px >= x && px < x + kButtonWidth && py >= y && py < y + kButtonHeight;
    }
    // Whether the screen's slot at this point is under the page or the list of variants.
    [[nodiscard]] bool coversSlots(double x, double y) const;

    // ---- drawing ----
    // The page, under the window's slots (`width`, `height`: the screen's, in GUI units).
    void drawPage(GuiGraphics& graphics, ItemIcons& icons, int width, int height, int mouseX, int mouseY, bool advanced);
    // Over the slots: the ghost recipe, the list of variants, and the whole page on a screen too narrow to have it beside the window.
    void drawOverSlots(GuiGraphics& graphics, ItemIcons& icons, int leftPos, int topPos, int mouseX, int mouseY, bool advanced);
    void drawButton(GuiGraphics& graphics, int x, int y, int mouseX, int mouseY) const;
    // RecipeButton.animationTime / RecipeBookTabButton.animationTime: 15 ticks from when a new recipe is shown, counted down in real time.
    static constexpr float kPulseTicks = 15.0f;

    // ---- the mouse and the keys ----
    // False when the point is not the book's, so the screen can go on with it.
    bool clicked(double x, double y, int button, bool shift);
    void slotClicked(int menuSlot);  // a slot of the screen was clicked: a ghost recipe goes with a click on the grid
    bool keyPressed(int key, int mods, bool chatKey);
    bool charTyped(unsigned int codePoint);

private:
    void update();  // the stock again, when it has changed
    void choose(int recipe, bool useMax);
    void drawBook(GuiGraphics& graphics, ItemIcons& icons, int mouseX, int mouseY, bool advanced);
    void drawOverlay(GuiGraphics& graphics, ItemIcons& icons, int mouseX, int mouseY);
    void drawGhost(GuiGraphics& graphics, ItemIcons& icons, int leftPos, int topPos, int mouseX, int mouseY, bool advanced);
    void showNewRecipes();  // RecipeButton.init: the page's new recipes stop being new, and their buttons pulse
    [[nodiscard]] int tabAt(double x, double y) const;     // the tab under the point, or -1
    [[nodiscard]] int buttonAt(double x, double y) const;  // the page's button under the point (of all pages), or -1
    [[nodiscard]] int overlayAt(double x, double y) const;  // the variant under the point, or -1
    [[nodiscard]] std::pair<int, int> overlaySize() const;  // columns and rows of the list of variants
    [[nodiscard]] std::size_t cycle() const;                // which of several is shown (SlotSelectTime: the next every second and a half)

    RecipeBook book_;
    ContainerMenu* menu_ = nullptr;
    const Language* language_ = nullptr;
    int gridStart_ = 0, invStart_ = 0, invEnd_ = 0;
    std::unique_ptr<EditBox> search_;
    RecipeBook::Stock stock_;
    bool stale_ = true;
    int width_ = 0, height_ = 0;  // of the screen, as last drawn
    double millis_ = 0.0;
    std::vector<int> overlay_;  // the variants on show (none: the list is shut)
    int overlayX_ = 0, overlayY_ = 0;
    int ghost_ = -1;       // the recipe shown as a ghost
    int lastPlaced_ = -1;  // (a recipe that cannot be made does nothing when chosen twice)
    float pulse_[RecipeBook::kPerPage] = {};  // ticks left of each button's pulse (by its place on the page)
    float tabPulse_[RecipeBook::kTabs] = {};  // ticks left of each tab's pulse
    double pulseMillis_ = 0.0;                // when the pulses were last counted down
    unsigned knownSeen_ = 0;                  // the book's knownRevision the page was last filled for
    bool swallowChar_ = false;
};

}  // namespace falcon
