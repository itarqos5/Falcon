#include "falcon/world/bundle.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace falcon::bundle {

bool isBundle(const ItemStack& stack) {
    if (stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    return name == "bundle" || name.ends_with("_bundle");
}

int weightOf(const ItemStack& stack) {
    if (stack.isEmpty()) return 0;
    if (isBundle(stack)) return kFull / 16 + contentWeight(stack);  // (BUNDLE_IN_BUNDLE_WEIGHT)
    return std::max(1, kFull / std::max(1, stack.maxStackSize()));
}

int contentWeight(const ItemStack& bundle) {
    int weight = 0;
    for (const ItemStack& held : bundle.contents) weight += weightOf(held) * std::max(held.count, 0);
    return weight;
}

int insert(ItemStack& bundle, ItemStack& from) {
    if (!isBundle(bundle) || from.isEmpty() || from.type().name.ends_with("shulker_box")) return 0;
    const int moved = std::min(from.count, std::max(0, kFull - contentWeight(bundle)) / weightOf(from));
    if (moved <= 0) return 0;
    ItemStack put = from.copyWithCount(moved);
    // A stack like it that is there already takes it and comes to the top.
    for (auto it = bundle.contents.begin(); it != bundle.contents.end(); ++it) {
        if (it->isStackable() && isSameItemSameComponents(*it, put) && it->count + put.count <= it->maxStackSize()) {
            put.count += it->count;
            bundle.contents.erase(it);
            break;
        }
    }
    bundle.contents.insert(bundle.contents.begin(), std::move(put));
    from.shrink(moved);
    if (from.isEmpty()) from = ItemStack();
    return moved;
}

namespace {
bool outsideBundle(const ItemStack& bundle, int index) { return index < 0 || index >= static_cast<int>(bundle.contents.size()); }
}  // namespace

ItemStack takeOne(ItemStack& bundle) {
    if (bundle.contents.empty()) return ItemStack();
    // BundleContents.Mutable.removeOne: the selected stack goes, else the first one; the selection is cleared after it.
    const std::size_t index = outsideBundle(bundle, bundle.bundleSelected) ? 0 : static_cast<std::size_t>(bundle.bundleSelected);
    ItemStack out = std::move(bundle.contents[index]);
    bundle.contents.erase(bundle.contents.begin() + static_cast<std::ptrdiff_t>(index));
    bundle.bundleSelected = -1;
    return out;
}

void toggleSelected(ItemStack& bundle, int index) {
    // BundleContents.Mutable.toggleSelectedItem: the same index again, or one out of range, means nothing is selected.
    bundle.bundleSelected = bundle.bundleSelected != index && !outsideBundle(bundle, index) ? index : -1;
}

int numberOfItemsToShow(const ItemStack& bundle) {
    // BundleContents.getNumberOfItemsToShow: the grid is four wide and three high; with more than twelve stacks it shows eleven (the
    // last cell tells how many are left), and a row that is not full shows only the stacks it has.
    const int count = static_cast<int>(bundle.contents.size());
    const int available = count > 12 ? 11 : 12;
    const int onLastRow = count % 4;
    const int emptyOnLastRow = onLastRow == 0 ? 0 : 4 - onLastRow;
    return std::min(count, available - emptyOnLastRow);
}

}  // namespace falcon::bundle
