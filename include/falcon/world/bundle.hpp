#pragma once

#include "falcon/world/item_stack.hpp"

// Bundles (BundleItem, BundleContents): a bundle holds a mixed pile of stacks, ItemStack::contents, the newest first. How much fits is
// counted by weight, here in sixty-fourths: an item takes 1/(its stack size) of a bundle, a bundle inside one a sixteenth and its own.

namespace falcon::bundle {

inline constexpr int kFull = 64;

[[nodiscard]] bool isBundle(const ItemStack& stack);
// What one of this item weighs in a bundle.
[[nodiscard]] int weightOf(const ItemStack& stack);
// What a bundle's contents weigh together (0 empty, kFull full).
[[nodiscard]] int contentWeight(const ItemStack& bundle);
// Moves as many of `from` into the bundle as fit and returns how many went. Shulker boxes do not go in (canFitInsideContainerItems).
int insert(ItemStack& bundle, ItemStack& from);
// Takes the selected stack out of the bundle, or the top one when none is selected (BundleContents.Mutable.removeOne), and clears the
// selection; empty when there is none.
[[nodiscard]] ItemStack takeOne(ItemStack& bundle);
// BundleItem.toggleSelectedItem: selecting the selected stack, or an index out of the bundle's range, clears the selection.
void toggleSelected(ItemStack& bundle, int index);
// How many stacks the tooltip's grid shows (BundleItem.getNumberOfItemsToShow): all of them up to 12, then 11 with a surplus.
[[nodiscard]] int numberOfItemsToShow(const ItemStack& bundle);

}  // namespace falcon::bundle
