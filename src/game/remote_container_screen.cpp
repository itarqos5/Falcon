#include "falcon/game/remote_container_screen.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/stations.hpp"
#include "game_session_internal.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {
constexpr std::uint32_t kLabelColor = 0xFF404040u;
}

RemoteContainerScreen::RemoteContainerScreen(ScreenNavigator& navigator, ScreenServices& services, RemoteMenu& menu, std::string title)
    : ContainerScreen(navigator, services, menu.imageWidth(), menu.imageHeight()), menu_(menu), title_(std::move(title)) {}

namespace {

// "%s . . . ?" and "Enchantment Cost: %1$d": the arguments put in the places of %s, %d, %1$s, %1$d.
std::string formatText(const std::string& pattern, const std::vector<std::string>& args) {
    std::string out;
    std::size_t next = 0;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '%' || i + 1 >= pattern.size()) {
            out += pattern[i];
            continue;
        }
        if (pattern[i + 1] == 's' || pattern[i + 1] == 'd') {
            if (next < args.size()) out += args[next++];
            ++i;
        } else if (i + 3 < pattern.size() && pattern[i + 1] >= '1' && pattern[i + 1] <= '9' && pattern[i + 2] == '$') {
            const std::size_t n = static_cast<std::size_t>(pattern[i + 1] - '1');
            if (n < args.size()) out += args[n];
            i += 3;
        } else {
            out += pattern[i];
        }
    }
    return out;
}

}  // namespace

void RemoteContainerScreen::init() {
    ContainerScreen::init();
    // CraftingMenu: the grid is slots 1-9, the player's own 36 are 10-45. AbstractFurnaceMenu: the input is slot 0 (the fuel and the result follow), the
    // player's own 36 are 3-38.
    if (recipeBookKind() == RecipeBookKind::Crafting) {
        if (hasRecipeBook()) book_.bind(menu_, 1, 10, 46, session().recipeBookState(), services_.font, services_.language);
    } else if (hasRecipeBook()) {
        book_.bind(menu_, 0, 3, 39, session().recipeBookState(), services_.font, services_.language, recipeBookKind());
    }
    layout();
    rename_ = nullptr;
    renamedFor_ = -2;
    pageBox_ = nullptr;
    titleBox_ = nullptr;
    signing_ = false;
    if (menu_.kind() == RemoteMenuKind::Anvil) {  // AnvilScreen: the name box over the picture's own
        rename_ = &addEditBox({leftPos_ + 62, topPos_ + 24, 103, 12}, "", 50);
        rename_->bordered = false;
        rename_->onChange = [this](const std::string& value) {
            if (!settingName_ && menu_.onRename) menu_.onRename(value);
        };
    }
    if (menu_.kind() == RemoteMenuKind::Book && menu_.bookEditable) {
        // BookEditScreen: the page is typed in the box the page is drawn in, and Sign asks for a title in a box of its own.
        pageBox_ = &addEditBox({leftPos_ + 40, topPos_ + 26, 112, 12}, "Page 1", 1024);
        pageBox_->bordered = false;
        pageBox_->onChange = [this](const std::string& value) {
            if (!settingPage_ && menu_.onBookPageTyped) menu_.onBookPageTyped(value);
        };
        titleBox_ = &addEditBox({leftPos_ + 46, topPos_ + 40, 100, 12}, "Title", 32);
        titleBox_->bordered = false;
        titleBox_->visible = false;
        titleBox_->active = false;
    }
    // The buttons under the book: LecternScreen's "Take Book" and "Done", BookEditScreen's "Sign" and "Done" (BookViewScreen's "Done").
    if (menu_.kind() == RemoteMenuKind::Lectern) {
        addButton(text("lectern.take_book"), {leftPos_ + 6, topPos_ + 172, 88, 16}, [this] {
            if (menu_.onTakeBook) menu_.onTakeBook();
        });
        addButton(text("gui.done"), {leftPos_ + 98, topPos_ + 172, 88, 16}, [this] {
            if (menu_.onBookDone) menu_.onBookDone();
        });
    } else if (menu_.kind() == RemoteMenuKind::Book) {
        if (menu_.bookEditable) {
            addButton(text("book.signButton"), {leftPos_ + 6, topPos_ + 172, 88, 16}, [this] {
                signing_ = true;
                if (pageBox_ != nullptr) pageBox_->visible = false;
                if (titleBox_ != nullptr) {
                    titleBox_->visible = true;
                    titleBox_->active = true;
                    setFocus(titleBox_);
                }
            });
        }
        addButton(text("gui.done"), {leftPos_ + 98, topPos_ + 172, 88, 16}, [this] {
            if (titleBox_ != nullptr && signing_ && menu_.onBookSigned) {  // (BookSignScreen's Done signs it)
                menu_.onBookSigned(titleBox_->text());
                return;
            }
            if (menu_.onBookDone) menu_.onBookDone();
        });
    }
}

// RecipeBookComponent.updateScreenPosition: the window steps aside for the page (see RecipeBookPanel).
void RemoteContainerScreen::layout() {
    leftPos_ = hasRecipeBook() ? book_.screenLeft(width_, imageWidth_) : (width_ - imageWidth_) / 2;
}

// The offers of a villager in the window's list: seven rows (MerchantScreen), a click chooses one, and the wheel moves the list.
int RemoteContainerScreen::tradeRowAt(double x, double y) const {
    for (int i = 0; i < 7; ++i) {
        const int index = scrollOff_ + i;
        if (index >= static_cast<int>(menu_.offers.size())) break;
        const double rx = leftPos_ + 5, ry = topPos_ + 18 + i * 20;
        if (x >= rx && x < rx + 88 && y >= ry && y < ry + 20) return index;
    }
    return -1;
}

void RemoteContainerScreen::selectTrade(int index) {
    if (index < 0 || index >= static_cast<int>(menu_.offers.size())) return;
    selectedTrade_ = index;
    if (menu_.onSelectTrade) menu_.onSelectTrade(index);  // (the server puts what the offer costs into the two slots)
}

// ---- the work stations ----

// StonecutterScreen: the recipes are a page of 4 x 4 buttons, 16 wide and 18 high, from (52, 14).
int RemoteContainerScreen::cutterCellAt(double x, double y) const {
    if (menu_.kind() != RemoteMenuKind::Stonecutter) return -1;
    const int total = static_cast<int>(menu_.cutterResults.size());
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const int i = (cutterScroll_ + r) * 4 + c;
            if (i >= total) break;
            const double bx = leftPos_ + 52 + c * 16, by = topPos_ + 14 + r * 18;
            if (x >= bx && x < bx + 16 && y >= by && y < by + 18) return i;
        }
    }
    return -1;
}

// LoomScreen: the patterns are a page of 4 x 4 pictures, 14 x 14, from (60, 13).
int RemoteContainerScreen::loomCellAt(double x, double y) const {
    if (menu_.kind() != RemoteMenuKind::Loom) return -1;
    const int total = static_cast<int>(menu_.loomChoices.size());
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const int i = (loomScroll_ + r) * 4 + c;
            if (i >= total) break;
            const double bx = leftPos_ + 60 + c * 14, by = topPos_ + 13 + r * 14;
            if (x >= bx && x < bx + 14 && y >= by && y < by + 14) return i;
        }
    }
    return -1;
}

// BeaconScreen: two rows of three 22 x 22 power buttons. The row of button frames baked into the picture is the second one (its pixels are at
// (38, 108)); the game's class is not on this PC to copy the first row from, so it is drawn directly above it.
int RemoteContainerScreen::beaconPowerAt(double x, double y) const {
    if (menu_.kind() != RemoteMenuKind::Beacon) return -1;
    for (int i = 0; i < 6; ++i) {
        const double bx = leftPos_ + 38 + (i % 3) * 22, by = topPos_ + (i < 3 ? 64 : 108);
        if (x >= bx && x < bx + 22 && y >= by && y < by + 22) return i;
    }
    return -1;
}

bool RemoteContainerScreen::beaconConfirmAt(double x, double y) const {
    return menu_.kind() == RemoteMenuKind::Beacon && x >= leftPos_ + 164 && x < leftPos_ + 186 && y >= topPos_ + 107 && y < topPos_ + 129;
}
bool RemoteContainerScreen::beaconCancelAt(double x, double y) const {
    return menu_.kind() == RemoteMenuKind::Beacon && x >= leftPos_ + 190 && x < leftPos_ + 212 && y >= topPos_ + 107 && y < topPos_ + 129;
}

bool RemoteContainerScreen::mouseScrolled(double x, double y, double dy) {
    if (menu_.kind() == RemoteMenuKind::Merchant && menu_.offers.size() > 7) {
        scrollOff_ = std::clamp(scrollOff_ - static_cast<int>(dy > 0 ? 1 : -1), 0, static_cast<int>(menu_.offers.size()) - 7);
        return true;
    }
    if (menu_.kind() == RemoteMenuKind::Stonecutter && menu_.cutterResults.size() > 16) {
        const int rows = (static_cast<int>(menu_.cutterResults.size()) + 3) / 4;
        cutterScroll_ = std::clamp(cutterScroll_ - static_cast<int>(dy > 0 ? 1 : -1), 0, rows - 4);
        return true;
    }
    if (menu_.kind() == RemoteMenuKind::Loom && menu_.loomChoices.size() > 16) {
        const int rows = (static_cast<int>(menu_.loomChoices.size()) + 3) / 4;
        loomScroll_ = std::clamp(loomScroll_ - static_cast<int>(dy > 0 ? 1 : -1), 0, rows - 4);
        return true;
    }
    return ContainerScreen::mouseScrolled(x, y, dy);
}

void RemoteContainerScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    if (menu_.kind() == RemoteMenuKind::Merchant && selectedTrade_ < 0 && !menu_.offers.empty()) selectTrade(0);  // the first offer is chosen when they come
    if (rename_ != nullptr) {  // the box shows the name of the thing in the first slot, and can be used only when there is one
        const ItemStack& first = menu_.slot(0).getItem();
        const int key = first.isEmpty() ? -1 : static_cast<int>(first.item);
        if (key != renamedFor_) {
            renamedFor_ = key;
            settingName_ = true;
            rename_->setText(first.isEmpty() ? std::string() : itemDisplayName(first, services_.language));
            settingName_ = false;
            if (!first.isEmpty()) setFocus(rename_);
        }
        rename_->active = !first.isEmpty();
    }
    if (pageBox_ != nullptr && !signing_) {
        // A writable book: the box holds the page that is shown, and is refilled whenever the page turns.
        const int key = menu_.bookPage + 1;
        if (key != pageShownFor_) {
            pageShownFor_ = key;
            settingPage_ = true;
            pageBox_->setText(plainText(menu_.bookText));
            settingPage_ = false;
            pageBox_->visible = true;
            pageBox_->active = true;
            setFocus(pageBox_);
        }
    }
    ContainerScreen::render(g, mouseX, mouseY, time);
}

bool RemoteContainerScreen::keyPressed(int key, int mods) {
    if (hasRecipeBook() && book_.keyPressed(key, mods, bound("key.chat", key))) {
        layout();
        return true;
    }
    if (rename_ != nullptr && rename_->focused && key != GLFW_KEY_ESCAPE) {  // typing a name: the keys are the box's (E must not close the window)
        if (rename_->keyPressed(key, mods)) return true;
        return true;
    }
    // A book being typed into: the box that has the focus takes the keys (Escape leaves it, as the game's editor does).
    for (EditBox* box : {pageBox_, titleBox_}) {
        if (box == nullptr || !box->visible || !box->focused) continue;
        if (key == GLFW_KEY_ESCAPE) {
            box->focused = false;
            return true;
        }
        if (box->keyPressed(key, mods)) return true;
        return true;
    }
    // A book's pages turn with the left and right arrows as the game's do (BookViewScreen's KeyMapping of the page buttons).
    if ((menu_.kind() == RemoteMenuKind::Lectern || menu_.kind() == RemoteMenuKind::Book) && !signing_) {
        if (key == GLFW_KEY_LEFT && menu_.onBookPageTurned) {
            menu_.onBookPageTurned(-1);
            return true;
        }
        if (key == GLFW_KEY_RIGHT && menu_.onBookPageTurned) {
            menu_.onBookPageTurned(1);
            return true;
        }
    }
    return ContainerScreen::keyPressed(key, mods);
}

void RemoteContainerScreen::charTyped(unsigned int codePoint) {
    if (hasRecipeBook() && book_.charTyped(codePoint)) return;
    if (rename_ != nullptr && rename_->focused) {
        rename_->charTyped(codePoint);
        return;
    }
    for (EditBox* box : {pageBox_, titleBox_}) {
        if (box == nullptr || !box->visible || !box->focused) continue;
        box->charTyped(codePoint);
        return;
    }
    ContainerScreen::charTyped(codePoint);
}

int RemoteContainerScreen::enchantButtonAt(double x, double y) const {
    for (int i = 0; i < 3; ++i) {
        const double bx = leftPos_ + 60, by = topPos_ + 14 + 19 * i;
        if (x >= bx && x < bx + 108 && y >= by && y < by + 19) return i;
    }
    return -1;
}

// EnchantmentMenu.clickMenuButton: the button has an offer, the lapis is there (one, two or three for the three buttons) and so are the levels (or the player builds freely).
bool RemoteContainerScreen::canEnchant(int button) const {
    const int cost = menu_.data(button);
    if (cost <= 0) return false;
    if (menu_.player().infiniteMaterials) return true;
    const int lapis = menu_.slot(1).getItem().isEmpty() ? 0 : menu_.slot(1).getItem().count;
    return lapis >= button + 1 && menu_.experienceLevel && menu_.experienceLevel() >= cost;
}

bool RemoteContainerScreen::mouseClicked(double x, double y, int button) {
    if (menu_.kind() == RemoteMenuKind::Merchant && button == 0) {
        const int row = tradeRowAt(x, y);
        if (row >= 0) {
            selectTrade(row);
            return true;
        }
    }
    if (menu_.kind() == RemoteMenuKind::Stonecutter && button == 0) {
        const int cell = cutterCellAt(x, y);
        if (cell >= 0) {
            if (menu_.onRecipeSelected) menu_.onRecipeSelected(cell);  // (the session puts what it makes in the result slot)
            return true;
        }
    }
    if (menu_.kind() == RemoteMenuKind::Loom && button == 0) {
        const int cell = loomCellAt(x, y);
        if (cell >= 0) {
            if (menu_.onPatternSelected) menu_.onPatternSelected(cell);
            return true;
        }
    }
    if (menu_.kind() == RemoteMenuKind::Beacon && button == 0) {
        const int power = beaconPowerAt(x, y);
        if (power >= 0) {
            if (menu_.onBeaconPower) menu_.onBeaconPower(power);
            return true;
        }
        if (beaconConfirmAt(x, y)) {
            if (menu_.onBeaconConfirm) menu_.onBeaconConfirm();
            return true;
        }
        if (beaconCancelAt(x, y)) {  // BeaconScreen's cancel: the window shuts, and the payment stays in the beacon
            session().requestContainerClose();
            return true;
        }
    }
    if (menu_.kind() == RemoteMenuKind::Enchanting && button == 0) {
        const int which = enchantButtonAt(x, y);
        if (which >= 0) {
            if (canEnchant(which) && menu_.onButton) menu_.onButton(which);
            return true;
        }
    }
    if ((menu_.kind() == RemoteMenuKind::Lectern || menu_.kind() == RemoteMenuKind::Book) && button == 0) {
        int which = -1;
        if (bookButtonAt(x, y, which)) {
            if (which == 0 || which == 1) {
                if (menu_.onBookPageTurned) menu_.onBookPageTurned(which == 0 ? -1 : 1);
            } else if (which == 2) {
                if (menu_.kind() == RemoteMenuKind::Lectern) {
                    if (menu_.onTakeBook) menu_.onTakeBook();
                } else if (menu_.bookEditable) {
                    signing_ = true;  // (the Sign button is a widget of its own; this is the same thing reached through the picture)
                }
            } else if (menu_.onBookDone) {
                menu_.onBookDone();
            }
            return true;
        }
    }
    if (hasRecipeBook()) {
        const bool covered = book_.visible() && book_.narrow(width_);
        if (!covered && button == 0 && insideBookButton(x, y)) {
            book_.toggle();
            layout();
            ignoreNextRelease();
            return true;
        }
        if (book_.clicked(x, y, button, navigator_.isShiftDown())) {
            ignoreNextRelease();
            return true;
        }
    }
    return ContainerScreen::mouseClicked(x, y, button);
}

void RemoteContainerScreen::slotClicked(const SlotView* view, int slotId, int button, ClickType type) {
    // CrafterScreen.slotClicked: a click on an empty slot of the grid switches it off (with nothing on the cursor) or back on, and goes on to
    // the ordinary click.
    if (menu_.kind() == RemoteMenuKind::Crafter && view != nullptr && slotId >= 0 && slotId < 9 && !menu_.slot(slotId).hasItem() &&
        type == ClickType::Pickup && (menu_.crafterSlotDisabled(slotId) || menu_.carried().isEmpty())) {
        if (menu_.onCrafterToggle) menu_.onCrafterToggle(slotId);
    }
    ContainerScreen::slotClicked(view, slotId, button, type);
    if (hasRecipeBook()) book_.slotClicked(slotId);
}

std::vector<SlotView> RemoteContainerScreen::slotViews() {
    std::vector<SlotView> views;
    if (menu_.kind() == RemoteMenuKind::Lectern) return views;  // (the lectern's book is its page, not a slot: nothing to click)
    for (int i = 0; i < menu_.slotCount(); ++i) views.push_back({&menu_.slot(i), menu_.slot(i).x, menu_.slot(i).y});
    return views;
}

void RemoteContainerScreen::drawOverSlots(GuiGraphics& g, int mouseX, int mouseY) {
    if (hasRecipeBook()) book_.drawOverSlots(g, session().itemIcons(), leftPos_, topPos_, mouseX, mouseY, session().advancedTooltips());
}

bool RemoteContainerScreen::hasClickedOutside(double x, double y) const {
    return ContainerScreen::hasClickedOutside(x, y) && !(hasRecipeBook() && book_.insidePage(width_, height_, x, y));
}

void RemoteContainerScreen::drawBackground(GuiGraphics& g, int mouseX, int mouseY) {
    if (hasRecipeBook()) book_.drawPage(g, session().itemIcons(), width_, height_, mouseX, mouseY, session().advancedTooltips());
    const auto picture = [&](const char* name) { g.blit(g.textures().get(name), leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, imageHeight_, 256, 256); };
    switch (menu_.kind()) {        case RemoteMenuKind::Chest: {  // ContainerScreen: the top (the rows) and the bottom (the inventory) of the same picture
            const Texture2D& texture = g.textures().get("gui/container/generic_54.png");
            const int rowsHeight = menu_.rows() * 18 + 17;
            g.blit(texture, leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, rowsHeight, 256, 256);
            g.blit(texture, leftPos_, topPos_ + rowsHeight, 0.0f, 126.0f, imageWidth_, 96, 256, 256);
            break;
        }
        case RemoteMenuKind::Shulker: picture("gui/container/shulker_box.png"); break;
        case RemoteMenuKind::Dispenser: picture("gui/container/dispenser.png"); break;
        case RemoteMenuKind::Hopper: picture("gui/container/hopper.png"); break;
        case RemoteMenuKind::Crafting:
            picture("gui/container/crafting_table.png");
            book_.drawButton(g, bookButtonX(), bookButtonY(), mouseX, mouseY);  // CraftingScreen: the book's button under the label
            break;
        case RemoteMenuKind::BrewingStand: {
            picture("gui/container/brewing_stand.png");
            // BrewingStandScreen: how much fuel is left as a bar (18 x 4, filled from its left), and the brew that is going as the
            // column of bubbles at (97, 16) — the bubbles' bottom part as far as it has got, and the drops above it.
            const int fuel = std::clamp(menu_.data(1), 0, kBrewingPerPowder);
            const int filled = std::clamp((18 * fuel + kBrewingPerPowder - 1) / kBrewingPerPowder, 0, 18);
            if (filled > 0) g.blitSpriteRegion("container/brewing_stand/fuel_length", 0, 0, filled, 4, leftPos_ + 60, topPos_ + 44, filled, 4);
            const int brew = std::clamp(menu_.data(0), 0, kBrewingTicks);
            if (brew > 0) {
                const int height = static_cast<int>(28.0f * (1.0f - static_cast<float>(brew) / static_cast<float>(kBrewingTicks)));
                if (height > 0) {
                    g.blitSpriteRegion("container/brewing_stand/bubbles", 0, 29 - height, 12, height, leftPos_ + 97, topPos_ + 16, 12, height);
                    g.blitSpriteRegion("container/brewing_stand/brew_progress", 0, 0, 9, height, leftPos_ + 97, topPos_ + 16, 9, height);
                }
            }
            break;
        }
        case RemoteMenuKind::Merchant: {
            g.blit(g.textures().get("gui/container/villager.png"), leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, imageHeight_, 512, 256);
            drawTrades(g, mouseX, mouseY);
            break;
        }
        case RemoteMenuKind::Anvil: {
            picture("gui/container/anvil.png");
            const bool hasFirst = menu_.slot(0).hasItem();
            g.blitSprite(hasFirst ? "container/anvil/text_field" : "container/anvil/text_field_disabled", leftPos_ + 59, topPos_ + 20, 110, 16);
            if ((hasFirst || menu_.slot(1).hasItem()) && !menu_.slot(2).hasItem()) g.blitSprite("container/anvil/error", leftPos_ + 99, topPos_ + 45, 28, 21);  // nothing can be made of these
            break;
        }
        case RemoteMenuKind::Enchanting: {
            picture("gui/container/enchanting_table.png");
            for (int i = 0; i < 3; ++i) {  // EnchantmentScreen: a button for each offer: its level icon and what it costs in levels
                const int cost = menu_.data(i);
                const int bx = leftPos_ + 60, by = topPos_ + 14 + 19 * i;
                if (cost <= 0) {
                    g.blitSprite("container/enchanting_table/enchantment_slot_disabled", bx, by, 108, 19);
                    continue;
                }
                const bool can = canEnchant(i);
                const bool over = enchantButtonAt(mouseX, mouseY) == i;
                g.blitSprite(!can ? "container/enchanting_table/enchantment_slot_disabled" : over ? "container/enchanting_table/enchantment_slot_highlighted" : "container/enchanting_table/enchantment_slot", bx, by, 108, 19);
                g.blitSprite(std::string("container/enchanting_table/level_") + std::to_string(i + 1) + (can ? "" : "_disabled"), bx + 1, by + 1, 16, 16);
                const std::string number = std::to_string(cost);
                g.text(number, static_cast<float>(bx + 106 - g.textWidth(number)), static_cast<float>(by + 9), can ? 0xFF80FF20u : 0xFF407F10u, /*shadow=*/true);
            }
            break;
        }
        case RemoteMenuKind::Furnace:
        case RemoteMenuKind::BlastFurnace:
        case RemoteMenuKind::Smoker: {
            const char* texture = menu_.kind() == RemoteMenuKind::Furnace ? "gui/container/furnace.png" : menu_.kind() == RemoteMenuKind::BlastFurnace ? "gui/container/blast_furnace.png" : "gui/container/smoker.png";
            const char* sprites = menu_.kind() == RemoteMenuKind::Furnace ? "container/furnace/" : menu_.kind() == RemoteMenuKind::BlastFurnace ? "container/blast_furnace/" : "container/smoker/";
            picture(texture);
            book_.drawButton(g, bookButtonX(), bookButtonY(), mouseX, mouseY);  // AbstractFurnaceScreen: the book's button at the furnace's left, under the top
            // AbstractFurnaceScreen: the flame (14 x 14, shrinking from the top as the fuel runs down) and the arrow (24 x 16, filling from the left as the food cooks).
            if (menu_.data(0) > 0) {
                const int total = menu_.data(1) == 0 ? 200 : menu_.data(1);
                const float lit = std::clamp(static_cast<float>(menu_.data(0)) / static_cast<float>(total), 0.0f, 1.0f);
                const int k = static_cast<int>(std::ceil(lit * 13.0f)) + 1;
                g.pushScissor(leftPos_ + 56, topPos_ + 36 + 14 - k, leftPos_ + 56 + 14, topPos_ + 36 + 14);
                g.blitSprite(std::string(sprites) + "lit_progress", leftPos_ + 56, topPos_ + 36, 14, 14);
                g.popScissor();
            }
            const int cookingTotal = menu_.data(3) == 0 ? 200 : menu_.data(3);
            const float burn = std::clamp(static_cast<float>(menu_.data(2)) / static_cast<float>(cookingTotal), 0.0f, 1.0f);
            const int width = static_cast<int>(std::ceil(burn * 24.0f));
            if (width > 0) {
                g.pushScissor(leftPos_ + 79, topPos_ + 34, leftPos_ + 79 + width, topPos_ + 34 + 16);
                g.blitSprite(std::string(sprites) + "burn_progress", leftPos_ + 79, topPos_ + 34, 24, 16);
                g.popScissor();
            }
            break;
        }
        case RemoteMenuKind::Stonecutter: {  // StonecutterScreen: the item, the list of what it can be cut into, and the chosen one
            picture("gui/container/stonecutter.png");
            drawCutterRecipes(g, mouseX, mouseY);
            break;
        }
        case RemoteMenuKind::Loom: {  // LoomScreen: the banner, dye and pattern item, the patterns to pick from, and what they make
            picture("gui/container/loom.png");
            drawLoomPatterns(g, mouseX, mouseY);
            if (menu_.localLoom() && !menu_.slot(3).hasItem() && (menu_.slot(0).hasItem() || menu_.slot(1).hasItem())) {
                g.blitSprite("container/loom/error", leftPos_ + 138, topPos_ + 52, 26, 26);  // nothing can be made of these
            }
            break;
        }
        case RemoteMenuKind::Grindstone: {  // GrindstoneScreen: the two things, the wheel and what they make
            picture("gui/container/grindstone.png");
            if (menu_.localGrindstone() && !menu_.slot(2).hasItem() && (menu_.slot(0).hasItem() || menu_.slot(1).hasItem())) {
                g.blitSprite("container/grindstone/error", leftPos_ + 92, topPos_ + 29, 28, 21);
            }
            break;
        }
        case RemoteMenuKind::Smithing: {  // SmithingScreen: the template, the base and the addition, and what they make
            picture("gui/container/smithing.png");
            if (menu_.localSmithing() && !menu_.slot(3).hasItem() && (menu_.slot(0).hasItem() || menu_.slot(1).hasItem() || menu_.slot(2).hasItem())) {
                g.blitSprite("container/smithing/error", leftPos_ + 99, topPos_ + 33, 28, 21);
            }
            break;
        }
        case RemoteMenuKind::Cartography: {  // CartographyTableScreen: the map, what is put with it, and what it becomes
            picture("gui/container/cartography_table.png");
            drawCartography(g, mouseX, mouseY);
            break;
        }
        case RemoteMenuKind::Beacon: {  // BeaconScreen: the two rows of powers, the payment and the confirm and cancel buttons
            picture("gui/container/beacon.png");
            drawBeaconPowers(g, mouseX, mouseY);
            break;
        }
        case RemoteMenuKind::Crafter: {  // CrafterScreen: the grid with a switch on each slot, the arrow and what a pulse would make
            picture("gui/container/crafter.png");
            drawCrafter(g, mouseX, mouseY);
            break;
        }
        case RemoteMenuKind::Lectern:  // LecternScreen: the book picture with the page and the arrows (no window round it)
        case RemoteMenuKind::Book:     // BookViewScreen / BookEditScreen: the same picture, without the lectern's Take Book
            drawBook(g, mouseX, mouseY);
            break;
    }
}

// MerchantScreen: the list of offers (the thing paid, a second one, an arrow, what is given), the scroller, the villager's level bar and the sign when the chosen offer is used up.
void RemoteContainerScreen::drawTrades(GuiGraphics& g, int mouseX, int mouseY) {
    ItemIcons& icons = session().itemIcons();
    const int total = static_cast<int>(menu_.offers.size());
    std::vector<TooltipLine> tip;
    for (int i = 0; i < 7; ++i) {
        const int index = scrollOff_ + i;
        if (index >= total) break;
        const net::TradeOffer& offer = menu_.offers[static_cast<std::size_t>(index)];
        const int x = leftPos_ + 5, y = topPos_ + 18 + i * 20;
        const bool over = tradeRowAt(mouseX, mouseY) == index;
        g.fill(x, y, x + 88, y + 20, index == selectedTrade_ ? 0x60FFFFFFu : over ? 0x40FFFFFFu : 0x18FFFFFFu);
        // the price as the game works it out: the count, a share of it by the demand, and the special price of this player (TradeOffer.getCostA)
        ItemStack cost = offer.costA;
        const int share = std::max(0, static_cast<int>(std::floor(static_cast<float>(cost.count * offer.demand) * offer.priceMultiplier)));
        cost.count = std::clamp(cost.count + share + offer.specialPriceDiff, 1, std::max(1, cost.maxStackSize()));
        drawItemStack(g, icons, cost, x + 5, y + 2);
        if (!offer.costB.isEmpty()) drawItemStack(g, icons, offer.costB, x + 28, y + 2);
        g.blitSprite(offer.outOfStock ? "container/villager/trade_arrow_out_of_stock" : "container/villager/trade_arrow", x + 52, y + 6, 10, 9);
        drawItemStack(g, icons, offer.result, x + 68, y + 2);
        if (over) {  // what the pointer is on, by name
            const auto named = [&](const ItemStack& s, int ix) {
                if (!s.isEmpty() && mouseX >= ix && mouseX < ix + 16 && mouseY >= y + 2 && mouseY < y + 18) tip.push_back({itemDisplayName(s, services_.language), 0xFFFFFFFFu});
            };
            named(cost, x + 5);
            named(offer.costB, x + 28);
            named(offer.result, x + 68);
        }
    }
    // the scroller: 27 high, a travel of 113 over the list (disabled when it all fits)
    const int extra = total - 6;
    if (extra > 1) {
        const int l = 139 - (27 + (extra - 1) * 139 / extra);
        const int step = 1 + l / extra + 139 / extra;
        int travel = std::min(113, scrollOff_ * step);
        if (scrollOff_ == extra - 1) travel = 113;
        g.blitSprite("container/villager/scroller", leftPos_ + 94, topPos_ + 18 + travel, 6, 27);
    } else {
        g.blitSprite("container/villager/scroller_disabled", leftPos_ + 94, topPos_ + 18, 6, 27);
    }
    // the villager's level bar: from where this level starts to where the next begins
    const int level = menu_.traderLevel;
    if (menu_.showProgress && level >= 1 && level < 5) {
        static const int kMin[] = {0, 10, 70, 150, 250}, kMax[] = {10, 70, 150, 250};
        const int low = kMin[level - 1], high = kMax[level - 1];
        g.blitSprite("container/villager/experience_bar_background", leftPos_ + 136, topPos_ + 16, 102, 5);
        if (menu_.traderXp >= low) {
            const int width = std::min(100, static_cast<int>(std::floor(100.0f / static_cast<float>(high - low) * static_cast<float>(menu_.traderXp - low)))) + 1;
            g.pushScissor(leftPos_ + 136, topPos_ + 16, leftPos_ + 136 + width, topPos_ + 21);
            g.blitSprite("container/villager/experience_bar_current", leftPos_ + 136, topPos_ + 16, 102, 5);
            g.popScissor();
        }
    }
    if (selectedTrade_ >= 0 && selectedTrade_ < total && menu_.offers[static_cast<std::size_t>(selectedTrade_)].outOfStock) g.blitSprite("container/villager/out_of_stock", leftPos_ + 186, topPos_ + 35, 28, 21);
    if (!tip.empty()) g.setItemTooltip(tip, mouseX, mouseY);
}

// StonecutterScreen: a page of 4 x 4 recipe buttons from (52, 14), 16 x 18 each with the result drawn in it, and the scroller from (119, 15).
// A click on one chooses it; the session then puts what it makes in the result slot on the right.
void RemoteContainerScreen::drawCutterRecipes(GuiGraphics& g, int mouseX, int mouseY) {
    ItemIcons& icons = session().itemIcons();
    const int total = static_cast<int>(menu_.cutterResults.size());
    std::vector<TooltipLine> tip;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const int i = (cutterScroll_ + r) * 4 + c;
            if (i >= total) break;
            const int x = leftPos_ + 52 + c * 16, y = topPos_ + 14 + r * 18;
            const bool selected = i == menu_.cutterSelected;
            const bool over = cutterCellAt(mouseX, mouseY) == i;
            g.blitSprite(selected ? "container/stonecutter/recipe_selected" : over ? "container/stonecutter/recipe_highlighted" : "container/stonecutter/recipe",
                         x, y, 16, 18);
            const ItemStack& result = menu_.cutterResults[static_cast<std::size_t>(i)];
            drawItemStack(g, icons, result, x, y + 1);
            if (over && !result.isEmpty()) tip.push_back({itemDisplayName(result, services_.language), 0xFFFFFFFFu});
        }
    }
    // The scroller: 15 high in a 56 high track, its travel shared over the rows that are out of view.
    const int rows = (total + 3) / 4;
    if (rows > 4) {
        const int travel = std::min(41, (cutterScroll_ * 41) / (rows - 4));
        g.blitSprite("container/stonecutter/scroller", leftPos_ + 119, topPos_ + 15 + travel, 12, 15);
    } else {
        g.blitSprite("container/stonecutter/scroller_disabled", leftPos_ + 119, topPos_ + 15, 12, 15);
    }
    if (!tip.empty()) g.setItemTooltip(tip, mouseX, mouseY);
}

// LoomScreen: a page of 4 x 4 pattern pictures from (60, 13), 14 x 14 each, the pattern's own picture (textures/entity/banner) over a button
// sprite, and the scroller from (118, 14).
void RemoteContainerScreen::drawLoomPatterns(GuiGraphics& g, int mouseX, int mouseY) {
    const int total = static_cast<int>(menu_.loomChoices.size());
    std::vector<TooltipLine> tip;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const int i = (loomScroll_ + r) * 4 + c;
            if (i >= total) break;
            const int x = leftPos_ + 60 + c * 14, y = topPos_ + 13 + r * 14;
            const RemoteMenu::PatternChoice& choice = menu_.loomChoices[static_cast<std::size_t>(i)];
            const bool selected = i == menu_.loomSelected;
            const bool over = loomCellAt(mouseX, mouseY) == i;
            g.blitSprite(selected ? "container/loom/pattern_selected" : over ? "container/loom/pattern_highlighted" : "container/loom/pattern", x, y, 14, 14);
            try {  // the pattern's own picture, a white mask over the button
                const Texture2D& pattern = g.textures().get("entity/banner/" + choice.assetId + ".png");
                g.blit(pattern, x + 1, y + 1, 0.0f, 0.0f, 12, 12, pattern.width(), pattern.height());
            } catch (const std::exception&) {
            }
            if (over) tip.push_back({text(choice.nameKey), choice.unlocked ? 0xFFFFFFFFu : 0xFF808080u});
        }
    }
    const int rows = (total + 3) / 4;
    if (rows > 4) {
        const int travel = std::min(41, (loomScroll_ * 41) / (rows - 4));
        g.blitSprite("container/loom/scroller", leftPos_ + 119, topPos_ + 14 + travel, 12, 15);
    } else {
        g.blitSprite("container/loom/scroller_disabled", leftPos_ + 119, topPos_ + 14, 12, 15);
    }
    if (!tip.empty()) g.setItemTooltip(tip, mouseX, mouseY);
}

// BeaconScreen: the six powers as two rows of three buttons (the second row is the one whose button frames are in the picture, at (38, 108); the
// first is drawn directly above it), the confirm and cancel buttons. A power the pyramid is too low for is drawn disabled, and the one that was
// chosen (as the power the beacon gives, or at level 4 as its second one) is drawn selected. Only a beacon of this world has its choices here; a
// server's window shows the payment slot alone.
void RemoteContainerScreen::drawBeaconPowers(GuiGraphics& g, int mouseX, int mouseY) {
    const int level = menu_.data(0);
    std::vector<TooltipLine> tip;
    if (menu_.localBeacon()) {
        for (int i = 0; i < 6; ++i) {
            const BeaconPower& power = beaconPowers()[static_cast<std::size_t>(i)];
            const int x = leftPos_ + 38 + (i % 3) * 22, y = topPos_ + (i < 3 ? 64 : 108);
            const bool allowed = level >= power.level;
            const bool chosen = menu_.data(1) == i + 1 || menu_.data(2) == i + 1;
            const bool over = beaconPowerAt(mouseX, mouseY) == i;
            g.blitSprite(!allowed                           ? "container/beacon/button_disabled"
                         : chosen                          ? "container/beacon/button_selected"
                         : over                            ? "container/beacon/button_highlighted"
                                                           : "container/beacon/button",
                         x, y, 22, 22);
            try {
                const Texture2D& icon = g.textures().get("mob_effect/" + power.id + ".png");
                g.blit(icon, x + 3, y + 3, 0.0f, 0.0f, 16, 16, icon.width(), icon.height(), allowed ? 0xFFFFFFFFu : 0xFF707070u);
            } catch (const std::exception&) {
            }
            if (over) tip.push_back({text("effect.minecraft." + power.id), allowed ? 0xFFFFFFFFu : 0xFF808080u});
        }
        for (const int bx : {164, 190}) {  // BeaconScreenButton: the 22 x 22 frame with its picture inside
            const bool over = bx == 164 ? beaconConfirmAt(mouseX, mouseY) : beaconCancelAt(mouseX, mouseY);
            g.blitSprite(over ? "container/beacon/button_highlighted" : "container/beacon/button", leftPos_ + bx, topPos_ + 107, 22, 22);
            g.blitSprite(bx == 164 ? "container/beacon/confirm" : "container/beacon/cancel", leftPos_ + bx + 2, topPos_ + 109, 18, 18);
        }
    }
    if (!tip.empty()) g.setItemTooltip(tip, mouseX, mouseY);
}

// CartographyTableScreen: the map that is in the first slot drawn in the box the game puts it in (66 x 66 at (67, 13)), its padlock when it
// is locked, and the crossed-out arrow when the two slots make nothing. The picture is the map's own pixels, so the map that is copied,
// zoomed or locked is drawn as it is.
void RemoteContainerScreen::drawCartography(GuiGraphics& g, int mouseX, int mouseY) {
    const ItemStack& map = menu_.slot(0).getItem();
    if (!menu_.slot(2).hasItem() && menu_.slot(1).hasItem() && !map.isEmpty() && menu_.cartographyOperation.empty()) {
        g.blitSprite("container/cartography_table/error", leftPos_ + 143, topPos_ + 36, 28, 21);  // (nothing can be made of these: the game's crossed-out arrow)
    }
    if (map.isEmpty() || map.type().name != "filled_map" || map.mapId < 0) return;
    if (const Texture2D* texture = session().mapTexture(map.mapId)) {
        g.blit(*texture, leftPos_ + 67, topPos_ + 13, 0.0f, 0.0f, 66, 66, texture->width(), texture->height());
    }
    if (session().mapLocked(map.mapId)) g.blitSprite("container/cartography_table/locked", leftPos_ + 77, topPos_ + 59, 10, 14);
    (void)mouseX;
    (void)mouseY;
}

// CrafterScreen: the switch in the corner of every slot of the grid (on: the slot takes part in the craft, off: it is left out), the arrow
// that turns red while a pulse is crafting, and the preview of the recipe the grid makes over it.
void RemoteContainerScreen::drawCrafter(GuiGraphics& g, int mouseX, int mouseY) {
    for (int i = 0; i < 9; ++i) {
        const int x = leftPos_ + 26 + (i % 3) * 18, y = topPos_ + 17 + (i / 3) * 18;
        const bool on = !menu_.crafterSlotDisabled(i);
        if (!on) g.blitSprite("container/crafter/disabled_slot", x, y, 18, 18);
    }
    // The arrow: the preview of the recipe the grid makes, on top of the arrow sprite the picture has, which turns red while a pulse is
    // crafting.
    if (menu_.crafterTriggered) g.blitSprite("container/crafter/powered_redstone", leftPos_ + 90, topPos_ + 35, 16, 16);
    if (!menu_.crafterPreview.isEmpty()) {
        drawItem(g, session().itemIcons(), menu_.crafterPreview, leftPos_ + 90, topPos_ + 35);
        if (mouseX >= leftPos_ + 90 && mouseX < leftPos_ + 106 && mouseY >= topPos_ + 35 && mouseY < topPos_ + 51) {
            std::vector<TooltipLine> tip;
            tip.push_back({itemDisplayName(menu_.crafterPreview, services_.language), 0xFFFFFFFFu});
            g.setItemTooltip(tip, mouseX, mouseY);
        }
    }
}

// LecternScreen and BookViewScreen: the book picture (192 x 192), the page inside it, the page number under it, and the two arrows. A
// writable book's page is typed in the box the page is drawn in (BookEditScreen), and its Sign asks for a title over the page.
void RemoteContainerScreen::drawBook(GuiGraphics& g, int mouseX, int mouseY) {
    const Texture2D& texture = g.textures().get("gui/book.png");
    const int left = leftPos_, top = topPos_;
    g.blit(texture, left, top, 0.0f, 0.0f, 192, 192, 256, 256);
    // The page: the picture's own page is 114 x 128 at (36, 32); the text starts a little inside it.
    const int pageX = left + 42, pageY = top + 38, pageWidth = 102;
    if (signing_ && titleBox_ != nullptr) {
        // BookSignScreen: the title box and the warning the game gives ("Note: When you finish writing, you may not be able to edit...")
        g.text(text("book.editTitle"), static_cast<float>(left + 36), static_cast<float>(top + 34), 0xFF000000u, false);
        g.text(text("book.finalizeWarning"), static_cast<float>(left + 36), static_cast<float>(top + 60), 0xFF606060u, false);
        return;
    }
    // The page's text, wrapped to the page and cut to what fits (the game cuts a page at 16 lines), with the colours its spans carry. A
    // page that is being typed is drawn by its box instead.
    int lines = 0;
    const bool typed = pageBox_ != nullptr && pageBox_->visible;
    if (!typed && !menu_.bookText.empty()) {
        for (const StyledText& line : wrapStyledText(g.font(), menu_.bookText, pageWidth, 16)) {
            float x = static_cast<float>(pageX);
            const float y = static_cast<float>(pageY + lines * 9);
            for (const TextSpan& span : line) {
                g.text(span.text, x, y, span.hasColor ? 0xFF000000u | span.rgb : 0xFF000000u, false, span.underlined, span.bold);
                x += static_cast<float>(g.textWidth(span.text, span.bold));
            }
            ++lines;
        }
    }
    // The page number under the page, and the arrows beside it (LecternScreen and BookViewScreen put them in the same place).
    const std::string indicator = formatText(text("book.pageIndicator"), {std::to_string(menu_.bookPage + 1), std::to_string(std::max(1, menu_.bookPages))});
    g.text(indicator, static_cast<float>(left + 192 / 2 - g.textWidth(indicator) / 2), static_cast<float>(top + 156), 0xFF000000u, false);
    // BookEditScreen.updateButtonVisibility only hides the back arrow: a writable book's forward arrow always shows, as it adds a page.
    const bool back = menu_.bookPage > 0, forward = menu_.bookPage < menu_.bookPages - 1 || menu_.bookEditable;
    // PageButton: not there at all when there is no page that way, lit under the pointer.
    int hovered = -1;
    bookButtonAt(mouseX, mouseY, hovered);
    if (back) g.blitSprite(hovered == 0 ? "widget/page_backward_highlighted" : "widget/page_backward", left + 110, top + 154, 23, 13);
    if (forward) g.blitSprite(hovered == 1 ? "widget/page_forward_highlighted" : "widget/page_forward", left + 146, top + 154, 23, 13);
    if (menu_.kind() == RemoteMenuKind::Lectern) {  // (the book's own title and who wrote it, over the page)
        if (!menu_.bookTitle.empty()) g.text(menu_.bookTitle, static_cast<float>(pageX), static_cast<float>(top + 20), 0xFF000000u, false);
        if (!menu_.bookAuthor.empty()) {
            g.text(formatText(text("book.byAuthor"), {menu_.bookAuthor}), static_cast<float>(pageX), static_cast<float>(top + 20 + 9), 0xFF404040u, false);
        }
    }
    (void)mouseX;
    (void)mouseY;
}

// Where a click on the book picture lands: 0 the page back, 1 the page forward, 2 the left button (Take Book or Sign), 3 the right button
// (Done). False for a click that is none of them.
bool RemoteContainerScreen::bookButtonAt(double x, double y, int& which) const {
    const int left = leftPos_, top = topPos_;
    if (y >= top + 154 && y < top + 167) {
        if (x >= left + 110 && x < left + 133) {
            which = 0;
            return true;
        }
        if (x >= left + 146 && x < left + 169) {
            which = 1;
            return true;
        }
    }
    if (y >= top + 172 && y < top + 188) {
        if (x >= left + 6 && x < left + 94) {
            which = 2;
            return true;
        }
        if (x >= left + 98 && x < left + 186) {
            which = 3;
            return true;
        }
    }
    return false;
}

void RemoteContainerScreen::drawLabels(GuiGraphics& g, int mouseX, int mouseY) {    if (menu_.kind() == RemoteMenuKind::Merchant) {  // the villager's name (with its level) over the slots, "Trades" over the list, "Inventory" in its place
        std::string title = title_;
        if (menu_.showProgress && menu_.traderLevel >= 1 && menu_.traderLevel <= 5) title = formatText(text("merchant.title"), {title_, text("merchant.level." + std::to_string(menu_.traderLevel))});
        g.text(title, static_cast<float>(leftPos_ + 49 + imageWidth_ / 2 - g.textWidth(title) / 2), static_cast<float>(topPos_ + 6), kLabelColor, /*shadow=*/false);
        const std::string trades = text("merchant.trades");
        g.text(trades, static_cast<float>(leftPos_ + 5 - g.textWidth(trades) / 2 + 48), static_cast<float>(topPos_ + 6), kLabelColor, /*shadow=*/false);
        g.text(text("container.inventory"), static_cast<float>(leftPos_ + 107), static_cast<float>(topPos_ + imageHeight_ - 94), kLabelColor, /*shadow=*/false);
        return;
    }
    if (menu_.kind() == RemoteMenuKind::Anvil) {  // AnvilScreen: the cost, in green, or red when it cannot be paid or is too much
        const int cost = menu_.data(0);
        if (cost > 0) {
            std::uint32_t color = 0xFF80FF20u;
            std::string label = formatText(text("container.repair.cost"), {std::to_string(cost)});
            bool show = true;
            if (cost >= 40 && !menu_.player().infiniteMaterials) {
                label = text("container.repair.expensive");
                color = 0xFFFF6060u;
            } else if (!menu_.slot(2).hasItem()) {
                show = false;
            } else if (!menu_.slot(2).mayPickup(menu_.player())) {
                color = 0xFFFF6060u;
            }
            if (show) {
                const int x = imageWidth_ - 8 - g.textWidth(label) - 2;
                g.fill(leftPos_ + x - 2, topPos_ + 67, leftPos_ + imageWidth_ - 8, topPos_ + 79, 0x4F000000u);
                g.text(label, static_cast<float>(leftPos_ + x), static_cast<float>(topPos_ + 69), color, /*shadow=*/true);
            }
        }
    }
    if (menu_.kind() == RemoteMenuKind::Enchanting) {  // the clue of an offer, its cost in lapis and levels, when the pointer is on it
        const int which = enchantButtonAt(mouseX, mouseY);
        if (which >= 0 && menu_.data(which) > 0) {
            std::vector<TooltipLine> lines;
            const int enchantment = menu_.data(4 + which), level = menu_.data(7 + which);
            if (enchantment >= 0 && enchantmentName) {
                lines.push_back({formatText(text("container.enchant.clue"), {enchantmentName(enchantment, level)}), 0xFFFFFFFFu});
            }
            if (!menu_.player().infiniteMaterials) {
                const int cost = menu_.data(which), lapis = menu_.slot(1).getItem().isEmpty() ? 0 : menu_.slot(1).getItem().count;
                const int need = which + 1;
                lines.push_back({need == 1 ? text("container.enchant.lapis.one") : formatText(text("container.enchant.lapis.many"), {std::to_string(need)}), lapis >= need ? 0xFFAAAAAAu : 0xFFFF5555u});
                lines.push_back({need == 1 ? text("container.enchant.level.one") : formatText(text("container.enchant.level.many"), {std::to_string(need)}), 0xFFAAAAAAu});
                if (menu_.experienceLevel && menu_.experienceLevel() < cost) lines.push_back({formatText(text("container.enchant.level.requirement"), {std::to_string(cost)}), 0xFFFF5555u});
            }
            if (!lines.empty()) g.setItemTooltip(lines, mouseX, mouseY);
        }
    }
    (void)mouseY;
    const bool centered = menu_.kind() == RemoteMenuKind::Dispenser || menu_.kind() == RemoteMenuKind::Furnace || menu_.kind() == RemoteMenuKind::BlastFurnace ||
                          menu_.kind() == RemoteMenuKind::Smoker;
    // (a book's window is the book's own picture: its title is written on the page, and it has no inventory label)
    if (menu_.kind() == RemoteMenuKind::Lectern || menu_.kind() == RemoteMenuKind::Book) return;
    const int titleX = menu_.kind() == RemoteMenuKind::Anvil ? 60 : menu_.kind() == RemoteMenuKind::Crafting ? 29 : centered ? (imageWidth_ - (styledTitle.empty() ? g.textWidth(title_) : styledWidth(g, styledTitle))) / 2 : 8;  // (the anvil's title is beside its hammer)
    if (styledTitle.empty()) g.text(title_, static_cast<float>(leftPos_ + titleX), static_cast<float>(topPos_ + 6), kLabelColor, /*shadow=*/false);
    else drawStyled(g, styledTitle, static_cast<float>(leftPos_ + titleX), static_cast<float>(topPos_ + 6), kLabelColor & 0xFFFFFFu, false);
    const std::string inventory = text("container.inventory");
    // (the beacon's window is 230 wide and its inventory 36 in: BeaconScreen puts the label there)
    const int inventoryX = menu_.kind() == RemoteMenuKind::Beacon ? 36 : 8;
    g.text(inventory, static_cast<float>(leftPos_ + inventoryX), static_cast<float>(topPos_ + imageHeight_ - 94), kLabelColor, /*shadow=*/false);
}

}  // namespace falcon
