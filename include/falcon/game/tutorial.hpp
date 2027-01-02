#pragma once

#include "falcon/game/advancement_toast.hpp"
#include "falcon/game/tutorial_step.hpp"
#include "falcon/world/item_stack.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace falcon {

// The tutorial (client/tutorial: Tutorial and its steps). It runs in a survival world and teaches, one step at a time, to walk and look, to punch a
// tree, to open the inventory and to craft planks. Each step watches what the player does, and shows its TutorialToast card with a hint after a
// while; a step that is done moves on to the next one, and the step is saved in the options, so the tutorial resumes where it was left. In a
// creative (or any non-survival) world the steps end at once.
//
// The steps' checks of the world and the player (tags, statistics, the inventory) are asked through `Host`, so this class needs no game state.
class Tutorial {
public:
    // What the game answers for the steps: Tutorial.isSurvival, ItemStack.is and Inventory.contains on an item tag, BlockState.is on a block tag,
    // the BLOCK_MINED and ITEM_CRAFTED statistics of the tag's members, and the texts and key names of the language.
    struct Host {
        std::function<bool()> isSurvival;
        std::function<bool(const ItemStack& stack, std::string_view itemTag)> itemIsTagged;
        std::function<bool(std::string_view itemTag)> inventoryHas;
        std::function<bool(std::string_view blockTag)> minedAnyBlockIn;
        std::function<bool(std::string_view itemTag)> craftedAnyItemIn;
        std::function<bool(std::size_t blockIndex, std::string_view blockTag)> blockIsTagged;
        std::function<std::string(std::string_view languageKey)> text;  // the translated text, with its %s still in it
        std::function<std::string(std::string_view action)> keyName;    // the name of the key an action ("key.jump") is bound to
        std::function<void(TutorialStep step)> saveStep;               // Tutorial.setStep: the options' tutorialStep, then Options.save
    };

    Tutorial(AdvancementToastQueue& toasts, Host host);

    // Tutorial.tick, once a tick: while a world is loaded the step runs (and is started from `configured`, the options' step, when none runs yet);
    // without a world the step ends.
    void tick(bool inWorld, TutorialStep configured);
    // Tutorial.start: the step `step` begins, the one before it (if any) ends.
    void start(TutorialStep step);
    // Tutorial.stop: the step ends and its card goes away.
    void stop();
    // Tutorial.setStep: the step is saved in the options, and a running step is replaced by `step`.
    void setStep(TutorialStep step);
    [[nodiscard]] TutorialStep step() const { return step_; }
    [[nodiscard]] bool running() const { return active_; }

    // The player's input of a tick (Tutorial.onInput: ClientInput.keyPresses), the mouse's movement (Tutorial.onMouse), the block the player
    // looks at (Tutorial.onLookAt, only when it is a block), a block broken with its progress (Tutorial.onDestroyBlock), the inventory being
    // opened (Tutorial.onOpenInventory) and a stack picked up or taken (Tutorial.onGetItem).
    void onInput(bool forward, bool backward, bool left, bool right, bool jump);
    void onMouse(double dx, double dy);
    void onLookAtBlock(std::size_t blockIndex);
    void onDestroyBlock(std::size_t blockIndex, float progress);
    void onOpenInventory();
    void onGetItem(const ItemStack& stack);

private:
    void tickMovement();
    void tickFindTree();
    void tickPunchTree();
    void tickOpenInventory();
    void tickCraftPlanks();
    void clearStep();     // TutorialStepInstance.clear: every card the step showed goes away
    void resetCounters();
    [[nodiscard]] bool hasCollectedTreeItems();     // FindTreeTutorialStepInstance.hasCollectedTreeItems
    [[nodiscard]] bool hasPunchedTreesPreviously(); // FindTreeTutorialStepInstance.hasPunchedTreesPreviously

    AdvancementToastQueue& toasts_;
    Host host_;
    bool active_ = false;
    TutorialStep step_ = TutorialStep::None;
    int timeWaiting_ = 0;  // the ticks this step has run

    // MovementTutorialStepInstance: the ticks the player moved (more than 40 is done) and looked around, and what happened since the last tick.
    int timeMoved_ = 0;
    int timeLooked_ = 0;
    bool moved_ = false;
    bool turned_ = false;
    int moveCompleted_ = -1;  // the tick the move was done (-1 while it is not)
    int lookCompleted_ = -1;
    std::uint32_t moveToast_ = 0;  // the card id (0 = none), shared by the steps' single cards
    std::uint32_t lookToast_ = 0;

    // PunchTreeTutorialStepInstance: the times the player stopped punching a log before it broke (the hint comes after three).
    int resetCount_ = 0;

    // The card of the step that has one (the find-tree, punch-tree, open-inventory and craft-planks hints).
    std::uint32_t toast_ = 0;
};

}  // namespace falcon
