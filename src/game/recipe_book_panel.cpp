#include "falcon/game/recipe_book_panel.hpp"

#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/text/language.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/world/menu.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

// RecipeBookComponent.RECIPE_BOOK_LOCATION with the page drawn from (1, 1) of that picture.
constexpr const char* kPageTexture = "gui/recipe_book.png";
constexpr float kPageTextureU = 1.0f, kPageTextureV = 1.0f;

// CraftingRecipeBookComponent.TABS: the pictures on the search tab and on each category's.
struct TabIcons {
    const char* first;
    const char* second;
};
constexpr TabIcons kTabIcons[RecipeBook::kTabs] = {
    {"minecraft:compass", nullptr},
    {"minecraft:iron_axe", "minecraft:golden_sword"},
    {"minecraft:bricks", nullptr},
    {"minecraft:lava_bucket", "minecraft:apple"},
    {"minecraft:redstone", nullptr},
};

// FurnaceRecipeBookComponent's tabs (AbstractFurnaceScreen.TABS): the search tab's compass, then the tabs of the kind in order. A tab the kind does
// not have is never shown, so its icon is not drawn.
constexpr TabIcons kFurnaceTabIcons[RecipeBook::kTabs] = {
    {"minecraft:compass", nullptr},
    {"minecraft:porkchop", nullptr},
    {"minecraft:stone", nullptr},
    {"minecraft:lava_bucket", "minecraft:emerald"},
    {"minecraft:compass", nullptr},
};
constexpr TabIcons kBlastFurnaceTabIcons[RecipeBook::kTabs] = {
    {"minecraft:compass", nullptr},
    {"minecraft:redstone_ore", nullptr},
    {"minecraft:iron_shovel", "minecraft:golden_leggings"},
    {"minecraft:compass", nullptr},
    {"minecraft:compass", nullptr},
};
constexpr TabIcons kSmokerTabIcons[RecipeBook::kTabs] = {
    {"minecraft:compass", nullptr},
    {"minecraft:porkchop", nullptr},
    {"minecraft:compass", nullptr},
    {"minecraft:compass", nullptr},
    {"minecraft:compass", nullptr},
};

const TabIcons* tabIconsOf(RecipeBookKind kind) {
    switch (kind) {
        case RecipeBookKind::Furnace: return kFurnaceTabIcons;
        case RecipeBookKind::BlastFurnace: return kBlastFurnaceTabIcons;
        case RecipeBookKind::Smoker: return kSmokerTabIcons;
        case RecipeBookKind::Crafting: break;
    }
    return kTabIcons;
}

// The filter's words in its tooltip (RecipeBookComponent.getRecipeFilterName): "Showing Craftable", or "Showing Smeltable" and so on.
const char* filterKeyOf(RecipeBookKind kind) {
    switch (kind) {
        case RecipeBookKind::Furnace: return "gui.recipebook.toggleRecipes.smeltable";
        case RecipeBookKind::BlastFurnace: return "gui.recipebook.toggleRecipes.blastable";
        case RecipeBookKind::Smoker: return "gui.recipebook.toggleRecipes.smokable";
        case RecipeBookKind::Crafting: break;
    }
    return "gui.recipebook.toggleRecipes.craftable";
}

constexpr std::uint32_t kGhostRed = 0x30FF0000u, kGhostWhite = 0x30FFFFFFu;

ItemStack named(const char* id) {
    const auto item = itemRegistry().find(id);
    return item ? ItemStack(*item, 1) : ItemStack();
}

std::string lower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

bool over(double x, double y, int left, int top, int width, int height) { return x >= left && x < left + width && y >= top && y < top + height; }

}  // namespace

RecipeBookPanel::RecipeBookPanel(int gridWidth, int gridHeight) : book_(gridWidth, gridHeight) {}
RecipeBookPanel::~RecipeBookPanel() = default;

void RecipeBookPanel::bind(ContainerMenu& menu, int gridStart, int invStart, int invEnd, RecipeBookState& state, const Font& font,
                           const Language& language, RecipeBookKind kind) {
    menu_ = &menu;
    gridStart_ = gridStart;
    invStart_ = invStart;
    invEnd_ = invEnd;
    language_ = &language;
    book_.setKind(kind);
    book_.bind(&state);
    book_.matcher = [&language](const ItemStack& result, const std::string& query) {
        return lower(itemDisplayName(result, language)).find(query) != std::string::npos || result.type().name.find(query) != std::string::npos;
    };
    search_ = std::make_unique<EditBox>(font, 0, 0, kSearchWidth, kSearchHeight, language.get("gui.recipebook.search_hint"), 50);
    search_->onChange = [this](const std::string& text) { book_.setSearch(lower(text)); };
    stale_ = true;
    update();  // (what the player holds now is unlocked, whether or not the page is open)
}

// RecipeBookComponent.tick: the player's slots and the grid's are counted again, and the page follows when they changed.
void RecipeBookPanel::update() {
    if (menu_ == nullptr) return;
    RecipeBook::Stock stock;
    for (int i = invStart_; i < invEnd_; ++i) RecipeBook::addToStock(stock, menu_->slot(i).getItem());
    for (int i = gridStart_; i < gridStart_ + book_.stockSlots(); ++i) RecipeBook::addToStock(stock, menu_->slot(i).getItem());
    if (!stale_ && stock == stock_ && knownSeen_ == book_.state().knownRevision) return;
    stale_ = false;
    stock_ = std::move(stock);
    knownSeen_ = book_.state().knownRevision;
    book_.refresh(stock_);
    // RecipeBookComponent.updateCollections: a tab that holds a new recipe starts its pulse.
    for (int tab = 0; tab < RecipeBook::kTabs; ++tab) {
        if (book_.tabHighlighted(tab)) tabPulse_[tab] = kPulseTicks;
    }
}

// RecipeButton.init (RecipeBookPage.updateButtonsForPage): each button on the page that holds a new recipe it shows (one the filter lets through)
// stops it being new, and the button pulses once.
void RecipeBookPanel::showNewRecipes() {
    const std::vector<RecipeBook::Button>& buttons = book_.buttons();
    const int first = book_.page() * RecipeBook::kPerPage;
    for (int i = 0; i < RecipeBook::kPerPage && first + i < static_cast<int>(buttons.size()); ++i) {
        bool fresh = false;
        for (const int recipe : buttons[static_cast<std::size_t>(first + i)].recipes) {
            if (!book_.highlighted(recipe)) continue;
            if (book_.state().filterCraftable && !book_.craftable(recipe)) continue;
            book_.unhighlight(recipe);  // (RecipeBookPage.recipeShown: the player's own highlight is taken off)
            fresh = true;
        }
        if (fresh) pulse_[i] = kPulseTicks;
    }
}

// RecipeButton and RecipeBookTabButton draw at 1 + 0.1 * sin(animationTime / 15 * pi): a button grows as a whole about its corner (8, 12), a tab
// grows downwards only (its width stays).
static float pulseScale(float ticks) { return 1.0f + 0.1f * std::sin(ticks / 15.0f * 3.1415927f); }

void RecipeBookPanel::setVisible(bool visible) {
    book_.state().open = visible;
    overlay_.clear();
    if (search_) search_->focused = false;
    stale_ = true;
    if (visible) update();
}

// RecipeBookComponent.updateScreenPosition: with the page open (and room for it) the window sits 177 from the left of the pair
// (the page and the window, 200 of them together) rather than in the middle of the screen on its own.
int RecipeBookPanel::screenLeft(int width, int imageWidth) const {
    if (visible() && !narrow(width)) return 177 + (width - imageWidth - 200) / 2;
    return (width - imageWidth) / 2;
}

// RecipeBookComponent.getXOrigin: the page is 86 to the left of the middle, or in the middle when there is no room beside the window.
int RecipeBookPanel::pageLeft(int width) const { return (width - kPageWidth) / 2 - (narrow(width) ? 0 : 86); }

int RecipeBookPanel::pageTop(int height) const { return (height - kPageHeight) / 2; }

int RecipeBookPanel::tabAt(double x, double y) const {
    const int left = pageLeft(width_) + kTabLeft;
    int top = pageTop(height_) + kTabTop;
    for (int tab = 0; tab < RecipeBook::kTabs; ++tab) {
        if (!book_.tabVisible(tab)) continue;
        if (over(x, y, left, top, kTabWidth, kTabHeight)) return tab;
        top += kTabHeight;
    }
    return -1;
}

bool RecipeBookPanel::insidePage(int width, int height, double x, double y) const {
    if (!visible()) return false;
    if (over(x, y, pageLeft(width), pageTop(height), kPageWidth, kPageHeight)) return true;
    return width == width_ && height == height_ && tabAt(x, y) >= 0;
}

std::pair<int, int> RecipeBookPanel::overlaySize() const {
    const int count = static_cast<int>(overlay_.size()), columns = count <= 16 ? 4 : 5;
    return {std::min(count, columns), (count + columns - 1) / columns};
}

bool RecipeBookPanel::coversSlots(double x, double y) const {
    if (!visible()) return false;
    if (narrow(width_)) return true;
    const auto [columns, rows] = overlaySize();
    return !overlay_.empty() && over(x, y, overlayX_, overlayY_, columns * 25 + 8, rows * 25 + 8);
}

int RecipeBookPanel::buttonAt(double x, double y) const {
    const int left = pageLeft(width_) + kGridX, top = pageTop(height_) + kGridY;
    if (x < left || y < top) return -1;
    const int column = static_cast<int>(x - left) / kCell, row = static_cast<int>(y - top) / kCell;
    if (column >= RecipeBook::kColumns || row >= RecipeBook::kRows) return -1;
    const int index = book_.page() * RecipeBook::kPerPage + row * RecipeBook::kColumns + column;
    return index < static_cast<int>(book_.buttons().size()) ? index : -1;
}

int RecipeBookPanel::overlayAt(double x, double y) const {
    const auto [columns, rows] = overlaySize();
    for (std::size_t i = 0; i < overlay_.size(); ++i) {
        const int n = static_cast<int>(i);
        if (over(x, y, overlayX_ + 4 + 25 * (n % columns), overlayY_ + 5 + 25 * (n / columns), 24, 24)) return n;
    }
    return -1;
}

std::size_t RecipeBookPanel::cycle() const { return static_cast<std::size_t>(millis_ / 1500.0); }

void RecipeBookPanel::drawBook(GuiGraphics& g, ItemIcons& icons, int mouseX, int mouseY, bool advanced) {
    const int px = pageLeft(width_), py = pageTop(height_);
    g.blit(g.textures().get(kPageTexture), px, py, kPageTextureU, kPageTextureV, kPageWidth, kPageHeight, 256, 256);
    search_->x = px + kSearchX;
    search_->y = py + kSearchY;
    search_->render(g, mouseX, mouseY);

    // The page's new recipes are shown now (RecipeButton.init), so they stop being new as the buttons are drawn.
    showNewRecipes();

    // The tabs (RecipeBookTabButton): 35 x 27, the open one two pixels further out.
    int top = py + kTabTop;
    for (int tab = 0; tab < RecipeBook::kTabs; ++tab) {
        if (!book_.tabVisible(tab)) continue;
        const bool selected = tab == book_.tab();
        const int left = px + kTabLeft, shift = selected ? -2 : 0;
        const bool pulsing = tabPulse_[tab] > 0.0f;
        if (pulsing) {  // RecipeBookTabButton.extractContents: stretched down from its middle
            g.pushPose();
            g.pose().translate(static_cast<float>(left + 8), static_cast<float>(top + 12));
            g.pose().scale(1.0f, pulseScale(tabPulse_[tab]));
            g.pose().translate(static_cast<float>(-(left + 8)), static_cast<float>(-(top + 12)));
        }
        g.blitSprite(selected ? "recipe_book/tab_selected" : "recipe_book/tab", left + shift, top, kTabWidth, kTabHeight);
        const TabIcons& t = tabIconsOf(book_.kind())[tab];
        if (t.second != nullptr) {
            drawItem(g, icons, named(t.first), left + 3 + shift, top + 5);
            drawItem(g, icons, named(t.second), left + 14 + shift, top + 5);
        } else {
            drawItem(g, icons, named(t.first), left + 9 + shift, top + 5);
        }
        if (pulsing) g.popPose();
        top += kTabHeight;
    }

    const bool filtering = book_.state().filterCraftable;
    const bool onFilter = over(mouseX, mouseY, px + kFilterX, py + kFilterY, kFilterWidth, kFilterHeight);
    // The furnace's filter has pictures of its own (FurnaceRecipeBookComponent.FILTER_SPRITES).
    const std::string filterSprite = std::string(book_.kind() == RecipeBookKind::Crafting ? "recipe_book/filter_" : "recipe_book/furnace_filter_") +
                                     (filtering ? "enabled" : "disabled") + (onFilter ? "_highlighted" : "");
    g.blitSprite(filterSprite, px + kFilterX, py + kFilterY, kFilterWidth, kFilterHeight);

    const std::vector<RecipeBook::Button>& buttons = book_.buttons();
    const int first = book_.page() * RecipeBook::kPerPage;
    for (int i = 0; i < RecipeBook::kPerPage && first + i < static_cast<int>(buttons.size()); ++i) {
        const RecipeBook::Button& button = buttons[static_cast<std::size_t>(first + i)];
        const int x = px + kGridX + (i % RecipeBook::kColumns) * kCell, y = py + kGridY + (i / RecipeBook::kColumns) * kCell;
        const bool many = button.recipes.size() > 1, can = button.craftable > 0;
        const bool pulsing = pulse_[i] > 0.0f;
        if (pulsing) {  // RecipeButton.extractWidgetRenderState: the whole button, its item too, grows about (8, 12)
            g.pushPose();
            g.pose().translate(static_cast<float>(x + 8), static_cast<float>(y + 12));
            g.pose().scale(pulseScale(pulse_[i]));
            g.pose().translate(static_cast<float>(-(x + 8)), static_cast<float>(-(y + 12)));
        }
        g.blitSprite(can ? (many ? "recipe_book/slot_many_craftable" : "recipe_book/slot_craftable")
                         : (many ? "recipe_book/slot_many_uncraftable" : "recipe_book/slot_uncraftable"),
                     x, y, kCell, kCell);
        const ItemStack& shown = book_.recipe(button.recipes[cycle() % button.recipes.size()]).result;
        const bool alike = std::all_of(button.recipes.begin(), button.recipes.end(), [&](int r) {
            return book_.recipe(r).result.item == shown.item && book_.recipe(r).result.count == shown.count;
        });
        int inset = kItemInset;
        if (many && alike) {  // RecipeButton: several ways to one thing are two of it, one behind the other
            drawItemStack(g, icons, shown, x + inset + 1, y + inset + 1);
            --inset;
        }
        drawItem(g, icons, shown, x + inset, y + inset);
        if (pulsing) g.popPose();
    }

    // The page's number and the arrows that there is a page for (RecipeBookPage).
    const int pages = book_.pageCount();
    if (pages > 1) {
        const std::string number = std::to_string(book_.page() + 1) + "/" + std::to_string(pages);
        g.text(number, static_cast<float>(px - g.textWidth(number) / 2 + 73), static_cast<float>(py + 141), 0xFFFFFFFFu);
    }
    const bool onBack = over(mouseX, mouseY, px + kBackX, py + kArrowY, kArrowWidth, kArrowHeight);
    const bool onForward = over(mouseX, mouseY, px + kForwardX, py + kArrowY, kArrowWidth, kArrowHeight);
    const bool back = pages > 1 && book_.page() > 0, forward = pages > 1 && book_.page() < pages - 1;
    if (back) g.blitSprite(onBack ? "recipe_book/page_backward_highlighted" : "recipe_book/page_backward", px + kBackX, py + kArrowY, kArrowWidth, kArrowHeight);
    if (forward) g.blitSprite(onForward ? "recipe_book/page_forward_highlighted" : "recipe_book/page_forward", px + kForwardX, py + kArrowY, kArrowWidth, kArrowHeight);

    if (!overlay_.empty()) return;  // (the list of variants is over the page: nothing under it speaks)
    const auto say = [&](const char* key) { g.setItemTooltip({{language_->get(key), 0xFFFFFFFFu}}, mouseX, mouseY); };
    if (const int hovered = buttonAt(mouseX, mouseY); hovered >= 0) {
        const RecipeBook::Button& button = buttons[static_cast<std::size_t>(hovered)];
        std::vector<TooltipLine> lines = itemTooltipLines(book_.recipe(button.recipes[cycle() % button.recipes.size()]).result, *language_, advanced);
        if (button.recipes.size() > 1) lines.push_back({language_->get("gui.recipebook.moreRecipes"), 0xFFFFFFFFu});
        g.setItemTooltip(std::move(lines), mouseX, mouseY);
    } else if (onFilter) {
        say(filtering ? filterKeyOf(book_.kind()) : "gui.recipebook.toggleRecipes.all");
    } else if (back && onBack) {
        say("gui.recipebook.previous_page");
    } else if (forward && onForward) {
        say("gui.recipebook.next_page");
    }
}

// OverlayRecipeComponent: the variants of one button as 24 x 24 squares, four (or five) to a row, each showing its grid in small.
void RecipeBookPanel::drawOverlay(GuiGraphics& g, ItemIcons& icons, int mouseX, int mouseY) {
    if (overlay_.empty()) return;
    const auto [columns, rows] = overlaySize();
    g.blitSprite("recipe_book/overlay_recipe", overlayX_, overlayY_, columns * 25 + 8, rows * 25 + 8);
    const int hovered = overlayAt(mouseX, mouseY);
    const RecipeBook three(3, 3);  // (the small grid is 3 x 3 whatever the window's is)
    for (std::size_t i = 0; i < overlay_.size(); ++i) {
        const int n = static_cast<int>(i);
        const int x = overlayX_ + 4 + 25 * (n % columns), y = overlayY_ + 5 + 25 * (n / columns);
        const bool can = book_.craftable(overlay_[i]);
        const std::string sprite = std::string("recipe_book/crafting_overlay") + (can ? "" : "_disabled") + (hovered == n ? "_highlighted" : "");
        g.blitSprite(sprite, x, y, 24, 24);
        const RecipeBook::Entry& entry = book_.recipe(overlay_[i]);
        const std::vector<int> cells = three.layout(entry);
        for (std::size_t c = 0; c < cells.size(); ++c) {
            const Ingredient& ingredient = entry.ingredients[c];
            if (cells[c] < 0 || ingredient.empty()) continue;
            const ItemStack item(static_cast<Item>(ingredient.items[cycle() % ingredient.items.size()]), 1);
            g.pushPose();
            g.pose().translate(static_cast<float>(x + 2 + 3 + (cells[c] % 3) * 7), static_cast<float>(y + 2 + 3 + (cells[c] / 3) * 7));
            g.pose().scale(0.375f);
            g.pose().translate(-8.0f, -8.0f);
            drawItem(g, icons, item, 0, 0);
            g.popPose();
        }
    }
}

// GhostSlots: a red square under each item the recipe wants (a bigger one under a crafting table's result), the item, and a pale veil.
void RecipeBookPanel::drawGhost(GuiGraphics& g, ItemIcons& icons, int leftPos, int topPos, int mouseX, int mouseY, bool advanced) {
    if (ghost_ < 0 || menu_ == nullptr || (visible() && narrow(width_))) return;
    const RecipeBook::Entry& entry = book_.recipe(ghost_);
    const auto draw = [&](int menuSlot, const ItemStack& item, bool big) {
        const Slot& slot = menu_->slot(menuSlot);
        const int x = leftPos + slot.x, y = topPos + slot.y;
        if (big) g.fill(x - 4, y - 4, x + 20, y + 20, kGhostRed);
        else g.fill(x, y, x + 16, y + 16, kGhostRed);
        drawItem(g, icons, item, x, y);
        g.fill(x, y, x + 16, y + 16, kGhostWhite);
        if (over(mouseX, mouseY, x, y, 16, 16) && !slot.hasItem()) g.setItemTooltip(itemTooltipLines(item, *language_, advanced), mouseX, mouseY);
    };
    const std::vector<int> cells = book_.layout(entry);
    for (std::size_t c = 0; c < cells.size(); ++c) {
        const Ingredient& ingredient = entry.ingredients[c];
        if (cells[c] >= 0 && !ingredient.empty()) draw(gridStart_ + cells[c], ItemStack(static_cast<Item>(ingredient.items[cycle() % ingredient.items.size()]), 1), false);
    }
    // The result is slot 0 of a crafting menu (big when it is a crafting table's), and slot 2 of a furnace's, which is not a grid: nothing is big there.
    const bool furnace = book_.kind() != RecipeBookKind::Crafting;
    const int resultSlot = furnace ? 2 : 0;
    draw(resultSlot, entry.result, !furnace && book_.gridWidth() == 3);
    drawItemDecorations(g, entry.result, leftPos + menu_->slot(resultSlot).x, topPos + menu_->slot(resultSlot).y);
}

void RecipeBookPanel::drawPage(GuiGraphics& g, ItemIcons& icons, int width, int height, int mouseX, int mouseY, bool advanced) {
    width_ = width;
    height_ = height;
    millis_ = g.timeMillis();
    // The pulses count down in ticks of 50 ms (a frame that waited longer counts at most 15 ticks, so a pulse ends and does not jump).
    const auto elapsed = static_cast<float>(std::clamp((millis_ - pulseMillis_) / 50.0, 0.0, 15.0));
    pulseMillis_ = millis_;
    for (float& t : pulse_) t = std::max(0.0f, t - elapsed);
    for (float& t : tabPulse_) t = std::max(0.0f, t - elapsed);
    update();
    if (visible() && !narrow(width)) drawBook(g, icons, mouseX, mouseY, advanced);
}

void RecipeBookPanel::drawOverSlots(GuiGraphics& g, ItemIcons& icons, int leftPos, int topPos, int mouseX, int mouseY, bool advanced) {
    drawGhost(g, icons, leftPos, topPos, mouseX, mouseY, advanced);
    if (!visible()) return;
    if (narrow(width_)) drawBook(g, icons, mouseX, mouseY, advanced);
    drawOverlay(g, icons, mouseX, mouseY);
}

// RecipeBookComponent's own button (RECIPE_BUTTON_SPRITES): lit while the pointer is on it.
void RecipeBookPanel::drawButton(GuiGraphics& g, int x, int y, int mouseX, int mouseY) const {
    g.blitSprite(insideButton(x, y, mouseX, mouseY) ? "recipe_book/button_highlighted" : "recipe_book/button", x, y, kButtonWidth, kButtonHeight);
}

// RecipeBookComponent.tryPlaceRecipe, and what the server answers it with (the items moved, or the ghost of the recipe).
void RecipeBookPanel::choose(int recipe, bool useMax) {
    if (!book_.craftable(recipe) && recipe == lastPlaced_) return;
    lastPlaced_ = recipe;
    const bool made = book_.place(recipe, *menu_, gridStart_, invStart_, invEnd_, useMax);
    ghost_ = made ? -1 : recipe;
    stale_ = true;
    update();
}

bool RecipeBookPanel::clicked(double x, double y, int button, bool shift) {
    if (!visible() || menu_ == nullptr) return false;
    // The list of variants takes every click while it is open (RecipeBookPage.mouseClicked).
    if (!overlay_.empty()) {
        const int chosen = button == 0 ? overlayAt(x, y) : -1;
        const int recipe = chosen >= 0 ? overlay_[static_cast<std::size_t>(chosen)] : -1;
        overlay_.clear();
        if (recipe >= 0) choose(recipe, shift);
        return true;
    }
    const int px = pageLeft(width_), py = pageTop(height_);
    search_->x = px + kSearchX;
    search_->y = py + kSearchY;
    search_->focused = false;
    if (!insidePage(width_, height_, x, y)) return narrow(width_);
    if (const int index = buttonAt(x, y); index >= 0) {
        const RecipeBook::Button& entry = book_.buttons()[static_cast<std::size_t>(index)];
        if (button == 0) {
            choose(entry.recipes[cycle() % entry.recipes.size()], shift);
        } else if (button == 1 && entry.recipes.size() > 1) {
            overlay_ = entry.recipes;
            // OverlayRecipeComponent.init: by its button, pulled back where it would run too far right, down or up of the page's middle.
            const int n = index - book_.page() * RecipeBook::kPerPage;
            overlayX_ = px + kGridX + (n % RecipeBook::kColumns) * kCell;
            overlayY_ = py + kGridY + (n / RecipeBook::kColumns) * kCell;
            const auto [columns, rows] = overlaySize();
            const float centreX = static_cast<float>(px + kPageWidth / 2), centreY = static_cast<float>(py + 13 + kPageHeight / 2);
            const float right = static_cast<float>(overlayX_ + columns * 25), bottom = static_cast<float>(overlayY_ + rows * 25);
            if (right > centreX + 50.0f) overlayX_ -= 25 * static_cast<int>((right - (centreX + 50.0f)) / 25.0f);
            if (bottom > centreY + 50.0f) overlayY_ -= 25 * static_cast<int>(std::ceil((bottom - (centreY + 50.0f)) / 25.0f));
            if (static_cast<float>(overlayY_) < centreY - 100.0f) overlayY_ -= 25 * static_cast<int>(std::ceil((static_cast<float>(overlayY_) - (centreY - 100.0f)) / 25.0f));
        }
        return true;
    }
    if (button != 0) return true;
    // The magnifier beside the box focuses it too.
    if (over(x, y, px + 8, py + kSearchY, kSearchX - 8, kSearchHeight)) {
        search_->focused = true;
        return true;
    }
    if (search_->contains(x, y)) {
        search_->mouseClicked(x, y, button);
        search_->focused = true;
        return true;
    }
    if (over(x, y, px + kFilterX, py + kFilterY, kFilterWidth, kFilterHeight)) {
        book_.toggleFilter();
    } else if (over(x, y, px + kBackX, py + kArrowY, kArrowWidth, kArrowHeight)) {
        book_.scroll(-1);
    } else if (over(x, y, px + kForwardX, py + kArrowY, kArrowWidth, kArrowHeight)) {
        book_.scroll(1);
    } else if (const int tab = tabAt(x, y); tab >= 0) {
        book_.selectTab(tab);
    }
    return true;  // (the page covers the world behind it: a click on it puts nothing down)
}

void RecipeBookPanel::slotClicked(int menuSlot) {
    if (menuSlot >= 0 && menuSlot < gridStart_ + book_.stockSlots()) {
        ghost_ = -1;
        lastPlaced_ = -1;
    }
}

// RecipeBookComponent.keyPressed: the search box's keys are its own (the inventory key types its letter), Escape shuts a page that covers
// the window, and the chat key puts the keyboard in the box.
bool RecipeBookPanel::keyPressed(int key, int mods, bool chatKey) {
    if (!visible() || !search_) return false;
    if (key == GLFW_KEY_ESCAPE && narrow(width_)) {
        setVisible(false);
        return true;
    }
    if (search_->focused) {
        if (key == GLFW_KEY_ESCAPE) return false;
        search_->keyPressed(key, mods);
        return true;
    }
    if (chatKey) {
        search_->focused = true;
        swallowChar_ = true;
        return true;
    }
    return false;
}

bool RecipeBookPanel::charTyped(unsigned int codePoint) {
    if (swallowChar_) {  // the letter of the chat key that focused the box is not part of the search
        swallowChar_ = false;
        return true;
    }
    if (!visible() || !search_ || !search_->focused) return false;
    search_->charTyped(codePoint);
    return true;
}

}  // namespace falcon
