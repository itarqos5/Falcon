#pragma once

#include <string_view>

namespace falcon {

// TutorialSteps: the steps in the order a new player meets them, then None (the tutorial is done, or it was switched off). The step is the
// options' "tutorialStep"; the game's default is the first one.
enum class TutorialStep { Movement, FindTree, PunchTree, OpenInventory, CraftPlanks, None };

// TutorialSteps.getName: "movement", "find_tree", "punch_tree", "open_inventory", "craft_planks" or "none".
[[nodiscard]] const char* tutorialStepName(TutorialStep step);
// TutorialSteps.getByName: the step with that name, or `fallback` when no step has it (the options read a bad value as the default).
[[nodiscard]] TutorialStep tutorialStepByName(std::string_view name, TutorialStep fallback);

}  // namespace falcon
