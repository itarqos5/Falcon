#pragma once

#include "falcon/game/container_screen.hpp"
#include "falcon/game/recipe_book_panel.hpp"
#include "falcon/game/remote_menu.hpp"
#include "falcon/ui/widgets.hpp"

#include <string>

namespace falcon {

// The window of a container that a server opened (a chest, a furnace, a crafting table ...): the game's own picture for it, the slots where the game puts them, the title the server
// gave, and the player's inventory under it. Clicks are played out by the menu and told to the server (see RemoteMenu). A crafting table of a world played here also has the recipe
// book (CraftingScreen): its button under the "Crafting" label, and a 147 x 166 page that lists what the 3 x 3 grid can make and fills it.
class RemoteContainerScreen final : public ContainerScreen {
public:
    RemoteContainerScreen(ScreenNavigator& navigator, ScreenServices& services, RemoteMenu& menu, std::string title);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool mouseScrolled(double x, double y, double dy) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    // The names of enchantments by their number in the server's registry (for the clue of an enchanting table): set by the session.
    std::function<std::string(int enchantment, int level)> enchantmentName;
    StyledText styledTitle;  // a server's title with its colours and fonts (a pack draws whole menus with them); empty: the plain one

protected:
    void init() override;
    ContainerMenu& menu() override { return menu_; }
    std::vector<SlotView> slotViews() override;
    void drawBackground(GuiGraphics& graphics, int mouseX, int mouseY) override;
    void drawLabels(GuiGraphics& graphics, int mouseX, int mouseY) override;
    void slotClicked(const SlotView* view, int slotId, int button, ClickType type) override;
    void drawOverSlots(GuiGraphics& graphics, int mouseX, int mouseY) override;
    [[nodiscard]] bool slotsCovered(double x, double y) const override { return hasRecipeBook() && book_.coversSlots(x, y); }
    [[nodiscard]] bool hasClickedOutside(double x, double y) const override;

private:
    [[nodiscard]] int enchantButtonAt(double x, double y) const;  // the button of an enchanting table under the point (0-2), or -1
    [[nodiscard]] bool canEnchant(int button) const;
    [[nodiscard]] int tradeRowAt(double x, double y) const;  // the offer in the list under the point (its number), or -1
    void selectTrade(int index);
    void drawTrades(GuiGraphics& graphics, int mouseX, int mouseY);
    // ---- the work stations (stonecutter, loom, beacon) ----
    [[nodiscard]] int cutterCellAt(double x, double y) const;  // the stonecutter recipe under the point (its number), or -1
    [[nodiscard]] int loomCellAt(double x, double y) const;    // the loom pattern under the point (its number), or -1
    [[nodiscard]] int beaconPowerAt(double x, double y) const;  // one of the beacon's six power buttons (0-5), or -1
    [[nodiscard]] bool beaconConfirmAt(double x, double y) const;
    [[nodiscard]] bool beaconCancelAt(double x, double y) const;
    void drawCutterRecipes(GuiGraphics& graphics, int mouseX, int mouseY);
    void drawLoomPatterns(GuiGraphics& graphics, int mouseX, int mouseY);
    void drawBeaconPowers(GuiGraphics& graphics, int mouseX, int mouseY);
    int cutterScroll_ = 0;  // the first stonecutter row in view
    int loomScroll_ = 0;    // the first loom row in view

    // ---- the recipe book (a crafting table, this game's own or a server's) ----
    // A furnace, blast furnace or smoker has the same book for its one input (FurnaceRecipeBookComponent), listing its own cooking recipes.
    [[nodiscard]] RecipeBookKind recipeBookKind() const {
        switch (menu_.kind()) {
            case RemoteMenuKind::Furnace: return RecipeBookKind::Furnace;
            case RemoteMenuKind::BlastFurnace: return RecipeBookKind::BlastFurnace;
            case RemoteMenuKind::Smoker: return RecipeBookKind::Smoker;
            default: return RecipeBookKind::Crafting;
        }
    }
    [[nodiscard]] bool hasRecipeBook() const { return menu_.kind() == RemoteMenuKind::Crafting || recipeBookKind() != RecipeBookKind::Crafting; }
    void layout();  // the window, 177 to the right of the middle of the pair while the page is open
    // CraftingScreen: (leftPos + 5, height / 2 - 49); AbstractFurnaceScreen.getRecipeBookButtonPosition: (leftPos + 20, height / 2 - 49)
    [[nodiscard]] int bookButtonX() const { return leftPos_ + (recipeBookKind() == RecipeBookKind::Crafting ? 5 : 20); }
    [[nodiscard]] int bookButtonY() const { return topPos_ + 34; }
    [[nodiscard]] bool insideBookButton(double x, double y) const { return RecipeBookPanel::insideButton(bookButtonX(), bookButtonY(), x, y); }

    // ---- the cartography table (CartographyTableScreen), the lectern (LecternScreen) and the crafter (CrafterScreen) ----
    void drawCartography(GuiGraphics& graphics, int mouseX, int mouseY);
    void drawCrafter(GuiGraphics& graphics, int mouseX, int mouseY);
    // The book picture, the page and the arrows: LecternScreen and BookViewScreen draw the same window.
    void drawBook(GuiGraphics& graphics, int mouseX, int mouseY);
    [[nodiscard]] bool bookButtonAt(double x, double y, int& which) const;  // 0 the left arrow, 1 the right, 2 Take Book / Sign, 3 Done
    // A book in the hand that is being typed into (BookEditScreen / BookSignScreen): the page box, and the title box for the sign.
    EditBox* pageBox_ = nullptr;
    EditBox* titleBox_ = nullptr;
    bool signing_ = false;  // (the title is being asked for)
    bool settingPage_ = false;
    int pageShownFor_ = -2;  // the page the page box was filled from (and its book), so a turn refills it

    RemoteMenu& menu_;
    RecipeBookPanel book_{3, 3};
    std::string title_;
    EditBox* rename_ = nullptr;  // the anvil's name box
    int renamedFor_ = -2;        // the item whose name the box shows
    bool settingName_ = false;
    int scrollOff_ = 0;        // a villager's list: the first offer in view
    int selectedTrade_ = -1;
};

}  // namespace falcon
