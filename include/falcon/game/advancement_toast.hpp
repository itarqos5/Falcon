#pragma once

#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

class ItemIcons;

// The picture of a tutorial card (TutorialToast.Icons): a 20 by 20 sprite at the card's left.
enum class TutorialIcon { MovementKeys, Mouse, Tree, RecipeBook, WoodenPlanks };

// The advancement toast (AdvancementToast, run by ToastManager): a card 160 by 32 pixels that slides in from the right edge of the screen when an
// advancement is made. It shows the frame's name ("Advancement Made!", "Goal Reached!" or "Challenge Complete!") and the advancement's title, with its
// icon on the left. It stays for five seconds times the notification display time, then slides out. Five slots of 32 pixels stack the cards from the top;
// a card that finds no free slot waits in the queue until one is freed.
//
// The same queue holds the recipe toast (RecipeToast): one card for all the recipes unlocked together, which shows each of them in turn.
class AdvancementToastQueue {
public:
    static constexpr int kWidth = 160;
    static constexpr int kHeight = 32;

    // AdvancementToast's constructor: the name of the frame, the translated title, the icon, and whether the frame is a challenge (its name and its
    // sound are the challenge ones).
    void add(std::string typeName, std::string title, ItemStack icon, bool challenge);
    // RecipeToast.addOrUpdate: a recipe unlocked. A card that is up (or waiting) takes it; otherwise a card is made. `title` and `hint` are the
    // translated "New Recipe(s) Unlocked!" and "Check your recipe book"; `station` is the item the recipe is made at and `result` what it makes.
    void addRecipe(std::string title, std::string hint, ItemStack station, ItemStack result);
    // TutorialToast's constructor: a card with the title (purple) and the description (black) under it, and the picture. A progressable card has a bar
    // along its foot that shows the progress (0..1) set by setTutorialProgress, easing towards it over 100 ms. The card stays until hideTutorial.
    // Returns the card's id for those two calls.
    std::uint32_t addTutorial(TutorialIcon icon, std::string title, std::string description, bool progressable);
    // TutorialToast.hide: the card slides out (a card still waiting for a slot is dropped).
    void hideTutorial(std::uint32_t id);
    // TutorialToast.updateProgress.
    void setTutorialProgress(std::uint32_t id, float progress);
    void clear();
    [[nodiscard]] bool empty() const { return visible_.empty() && queued_.empty(); }

    // ToastManager.update: moves the cards along (slide in, stay, slide out) at `nowMillis`, a steady clock in milliseconds. Returns the sound events
    // to play this tick: a card's visibility change ("ui.toast.in" or "ui.toast.out", one for the whole tick) and a challenge's "ui.toast.challenge_complete"
    // when it gets its slot.
    [[nodiscard]] std::vector<std::string> update(double nowMillis, double displayTime);

    // ToastManager.extractRenderState: the cards at the top right of a GUI `guiWidth` wide. Nothing is drawn while the HUD is hidden (the caller decides).
    void draw(GuiGraphics& g, ItemIcons& icons, int guiWidth) const;

private:
    // ToastManager.ToastInstance: where a card is and what it is doing. `shown` is its visibility (SHOW when true).
    struct Card {
        std::string typeName;
        std::string title;
        ItemStack icon;
        bool challenge = false;
        int firstSlot = 0;
        int slots = 1;
        bool started = false;
        double animationStart = 0.0;
        double becameFullyVisibleAt = 0.0;
        double fullyVisibleFor = 0.0;
        double visiblePortion = 0.0;
        bool shown = false;
        // A recipe card (RecipeToast): `typeName` is its title and `title` its hint. `recipes` holds (station, result) for each recipe unlocked.
        bool recipe = false;
        std::vector<std::pair<ItemStack, ItemStack>> recipes;
        bool changed = false;  // RecipeToast.addItem: the list grew since the last update
        double lastChanged = 0.0;
        int displayedIndex = 0;  // RecipeToast.displayedRecipeIndex: the recipe shown now
        // A tutorial card (TutorialToast): `typeName` is its title and `title` its description. It has no timer: it stays until hideRequested.
        bool tutorial = false;
        std::uint32_t id = 0;
        TutorialIcon tutorialIcon = TutorialIcon::Tree;
        bool progressable = false;
        bool hideRequested = false;
        float progress = 0.0f;
        float smoothedProgress = 0.0f;  // the bar's own position, easing towards `progress`
        double lastSmoothing = 0.0;
    };

    // ToastInstance.update: true when the card has slid out and can go.
    bool tick(Card& card, double now, double displayTime);
    [[nodiscard]] int findFreeSlots(int count) const;
    // TutorialToast.extractRenderState: the background, the picture, the two kinds of line and the progress bar.
    void drawTutorial(GuiGraphics& g, const Card& card) const;

    std::deque<Card> visible_;
    std::deque<Card> queued_;
    std::array<bool, 5> occupied_{};
    std::uint32_t nextTutorialId_ = 1;
};

}  // namespace falcon
