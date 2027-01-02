#include "falcon/game/tutorial.hpp"

#include <cmath>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace falcon {
namespace {

// The tags the steps ask about: the trees that count for the find-tree step (a block tag and an item tag of the same name), the logs, the planks.
constexpr std::string_view kTreeTag = "minecraft:completes_find_tree_tutorial";
constexpr std::string_view kLogsTag = "minecraft:logs";
constexpr std::string_view kPlanksTag = "minecraft:planks";

// Language.getOrDefault with the translatable's arguments: each %s takes the next argument, in order.
std::string fillArgs(std::string format, const std::vector<std::string>& args) {
    std::size_t next = 0;
    std::size_t at = 0;
    while (next < args.size() && (at = format.find("%s", at)) != std::string::npos) {
        format.replace(at, 2, args[next]);
        at += args[next].size();
        ++next;
    }
    return format;
}

}  // namespace

const char* tutorialStepName(TutorialStep step) {
    switch (step) {
        case TutorialStep::Movement: return "movement";
        case TutorialStep::FindTree: return "find_tree";
        case TutorialStep::PunchTree: return "punch_tree";
        case TutorialStep::OpenInventory: return "open_inventory";
        case TutorialStep::CraftPlanks: return "craft_planks";
        case TutorialStep::None: return "none";
    }
    return "none";
}

TutorialStep tutorialStepByName(std::string_view name, TutorialStep fallback) {
    for (const TutorialStep step : {TutorialStep::Movement, TutorialStep::FindTree, TutorialStep::PunchTree, TutorialStep::OpenInventory,
                                    TutorialStep::CraftPlanks, TutorialStep::None}) {
        if (name == tutorialStepName(step)) return step;
    }
    return fallback;
}

Tutorial::Tutorial(AdvancementToastQueue& toasts, Host host) : toasts_(toasts), host_(std::move(host)) {}

// Tutorial.tick: a running step ticks while a world is loaded, and ends when it is not; without a running step, a loaded world starts the
// options' step (Tutorial.start).
void Tutorial::tick(bool inWorld, TutorialStep configured) {
    if (!active_) {
        if (inWorld) start(configured);
        return;
    }
    if (!inWorld) {
        stop();
        return;
    }
    switch (step_) {
        case TutorialStep::Movement: tickMovement(); break;
        case TutorialStep::FindTree: tickFindTree(); break;
        case TutorialStep::PunchTree: tickPunchTree(); break;
        case TutorialStep::OpenInventory: tickOpenInventory(); break;
        case TutorialStep::CraftPlanks: tickCraftPlanks(); break;
        case TutorialStep::None: break;  // CompletedTutorialStepInstance does nothing
    }
}

void Tutorial::start(TutorialStep step) {
    stop();
    active_ = true;
    step_ = step;
    resetCounters();
}

void Tutorial::stop() {
    if (!active_) return;
    clearStep();
    active_ = false;
}

// Tutorial.setStep: saved first (the game saves the options whether or not a step runs), then a running step is replaced. The steps call this
// from their own tick, so they return straight after it.
void Tutorial::setStep(TutorialStep step) {
    if (host_.saveStep) host_.saveStep(step);
    if (!active_) return;
    clearStep();
    step_ = step;
    resetCounters();
}

void Tutorial::clearStep() {
    if (moveToast_ != 0) toasts_.hideTutorial(moveToast_);
    if (lookToast_ != 0) toasts_.hideTutorial(lookToast_);
    if (toast_ != 0) toasts_.hideTutorial(toast_);
    moveToast_ = 0;
    lookToast_ = 0;
    toast_ = 0;
}

void Tutorial::resetCounters() {
    timeWaiting_ = 0;
    timeMoved_ = 0;
    timeLooked_ = 0;
    moved_ = false;
    turned_ = false;
    moveCompleted_ = -1;
    lookCompleted_ = -1;
    resetCount_ = 0;
}

bool Tutorial::hasCollectedTreeItems() { return host_.inventoryHas(kTreeTag); }

bool Tutorial::hasPunchedTreesPreviously() { return host_.minedAnyBlockIn(kTreeTag); }

// MovementTutorialStepInstance.tick: 40 ticks of walking and 40 of looking make each part done; the hints come 100 ticks in (the move) and 20 after
// the move is done (the look). Both are done, the step moves on to the find-tree step when the player is in survival.
void Tutorial::tickMovement() {
    ++timeWaiting_;
    if (moved_) {
        ++timeMoved_;
        moved_ = false;
    }
    if (turned_) {
        ++timeLooked_;
        turned_ = false;
    }
    if (moveCompleted_ == -1 && timeMoved_ > 40) {
        if (moveToast_ != 0) {
            toasts_.hideTutorial(moveToast_);
            moveToast_ = 0;
        }
        moveCompleted_ = timeWaiting_;
    }
    if (lookCompleted_ == -1 && timeLooked_ > 40) {
        if (lookToast_ != 0) {
            toasts_.hideTutorial(lookToast_);
            lookToast_ = 0;
        }
        lookCompleted_ = timeWaiting_;
    }
    if (moveCompleted_ != -1 && lookCompleted_ != -1) {
        setStep(host_.isSurvival() ? TutorialStep::FindTree : TutorialStep::None);
        return;
    }
    if (moveToast_ != 0) toasts_.setTutorialProgress(moveToast_, static_cast<float>(timeMoved_) / 40.0f);
    if (lookToast_ != 0) toasts_.setTutorialProgress(lookToast_, static_cast<float>(timeLooked_) / 40.0f);
    if (timeWaiting_ >= 100) {
        if (moveCompleted_ == -1 && moveToast_ == 0) {
            moveToast_ = toasts_.addTutorial(TutorialIcon::MovementKeys,
                                             fillArgs(host_.text("tutorial.move.title"),
                                                      {host_.keyName("key.forward"), host_.keyName("key.left"), host_.keyName("key.back"), host_.keyName("key.right")}),
                                             fillArgs(host_.text("tutorial.move.description"), {host_.keyName("key.jump")}), true);
        } else if (moveCompleted_ != -1 && timeWaiting_ - moveCompleted_ >= 20 && lookCompleted_ == -1 && lookToast_ == 0) {
            lookToast_ = toasts_.addTutorial(TutorialIcon::Mouse, host_.text("tutorial.look.title"), host_.text("tutorial.look.description"), true);
        }
    }
}

// FindTreeTutorialStepInstance.tick: a player who already has tree items, or has punched one, skips to crafting; after 6000 ticks the hint comes.
void Tutorial::tickFindTree() {
    ++timeWaiting_;
    if (!host_.isSurvival()) {
        setStep(TutorialStep::None);
        return;
    }
    if (timeWaiting_ == 1 && (hasCollectedTreeItems() || hasPunchedTreesPreviously())) {
        setStep(TutorialStep::CraftPlanks);
        return;
    }
    if (timeWaiting_ >= 6000 && toast_ == 0) {
        toast_ = toasts_.addTutorial(TutorialIcon::Tree, host_.text("tutorial.find_tree.title"), host_.text("tutorial.find_tree.description"), false);
    }
}

// PunchTreeTutorialStepInstance.tick: a player who has logs, or has punched a tree before, skips to crafting; the hint to hold attack comes after 600
// ticks and four broken-off punches.
void Tutorial::tickPunchTree() {
    ++timeWaiting_;
    if (!host_.isSurvival()) {
        setStep(TutorialStep::None);
        return;
    }
    if (timeWaiting_ == 1 && (host_.inventoryHas(kLogsTag) || hasPunchedTreesPreviously())) {
        setStep(TutorialStep::CraftPlanks);
        return;
    }
    if (timeWaiting_ >= 600 && resetCount_ > 3 && toast_ == 0) {
        toast_ = toasts_.addTutorial(TutorialIcon::Tree, host_.text("tutorial.punch_tree.title"),
                                     fillArgs(host_.text("tutorial.punch_tree.description"), {host_.keyName("key.attack")}), true);
    }
}

// OpenInventoryTutorialStep.tick: the hint about the inventory key comes after 600 ticks.
void Tutorial::tickOpenInventory() {
    ++timeWaiting_;
    if (!host_.isSurvival()) {
        setStep(TutorialStep::None);
        return;
    }
    if (timeWaiting_ >= 600 && toast_ == 0) {
        toast_ = toasts_.addTutorial(TutorialIcon::RecipeBook, host_.text("tutorial.open_inventory.title"),
                                     fillArgs(host_.text("tutorial.open_inventory.description"), {host_.keyName("key.inventory")}), false);
    }
}

// CraftPlanksTutorialStep.tick: a player with planks, or who has crafted some, is done; the recipe-book hint comes after 1200 ticks.
void Tutorial::tickCraftPlanks() {
    ++timeWaiting_;
    if (!host_.isSurvival()) {
        setStep(TutorialStep::None);
        return;
    }
    if (timeWaiting_ == 1 && (host_.inventoryHas(kPlanksTag) || host_.craftedAnyItemIn(kPlanksTag))) {
        setStep(TutorialStep::None);
        return;
    }
    if (timeWaiting_ >= 1200 && toast_ == 0) {
        toast_ = toasts_.addTutorial(TutorialIcon::WoodenPlanks, host_.text("tutorial.craft_planks.title"), host_.text("tutorial.craft_planks.description"), false);
    }
}

void Tutorial::onInput(bool forward, bool backward, bool left, bool right, bool jump) {
    if (active_ && step_ == TutorialStep::Movement && (forward || backward || left || right || jump)) moved_ = true;
}

// MovementTutorialStepInstance.onMouse: a move of more than 0.01 on either axis counts as a look.
void Tutorial::onMouse(double dx, double dy) {
    if (active_ && step_ == TutorialStep::Movement && (std::fabs(dx) > 0.01 || std::fabs(dy) > 0.01)) turned_ = true;
}

void Tutorial::onLookAtBlock(std::size_t blockIndex) {
    if (active_ && step_ == TutorialStep::FindTree && host_.blockIsTagged(blockIndex, kTreeTag)) setStep(TutorialStep::PunchTree);
}

// PunchTreeTutorialStepInstance.onDestroyBlock: a log being broken shows its progress on the card; at full progress the inventory is next. A punch
// that stops short of the log (or any punch at a log that does not break) counts towards the hint.
void Tutorial::onDestroyBlock(std::size_t blockIndex, float progress) {
    if (!active_ || step_ != TutorialStep::PunchTree) return;
    const bool isLog = host_.blockIsTagged(blockIndex, kLogsTag);
    if (isLog && progress > 0.0f) {
        if (toast_ != 0) toasts_.setTutorialProgress(toast_, progress);
        if (progress >= 1.0f) setStep(TutorialStep::OpenInventory);
        return;
    }
    if (toast_ != 0) toasts_.setTutorialProgress(toast_, 0.0f);
    if (isLog) ++resetCount_;
}

void Tutorial::onOpenInventory() {
    if (active_ && step_ == TutorialStep::OpenInventory) setStep(TutorialStep::CraftPlanks);
}

void Tutorial::onGetItem(const ItemStack& stack) {
    if (!active_) return;
    switch (step_) {
        case TutorialStep::FindTree:
            if (host_.itemIsTagged(stack, kTreeTag)) setStep(TutorialStep::CraftPlanks);
            break;
        case TutorialStep::PunchTree:
            if (host_.itemIsTagged(stack, kLogsTag)) setStep(TutorialStep::CraftPlanks);
            break;
        case TutorialStep::CraftPlanks:
            if (host_.itemIsTagged(stack, kPlanksTag)) setStep(TutorialStep::None);
            break;
        default: break;
    }
}

}  // namespace falcon
