#pragma once

#include "falcon/text/font.hpp"
#include "falcon/text/language.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/item_stack.hpp"

#include <string>
#include <vector>

namespace falcon {

class ItemIcons;

// The tooltip lines an item's components add (ItemStack.addDetailsToTooltip), between its name and its enchantments: what a potion does,
// what a music disc plays, and the rest of the components Falcon knows. `withPicture`: a bundle's contents and fullness are left out,
// since bundleTooltipImage draws them.
void appendComponentTooltip(std::vector<TooltipLine>& lines, const ItemStack& stack, const Language& language, bool advanced,
                            bool withPicture = false);
// DyedItemColor.addToTooltip: "Dyed", or the colour in hex when advanced. It comes after the enchantments (ItemStack.addDetailsToTooltip).
void appendDyedTooltip(std::vector<TooltipLine>& lines, const ItemStack& stack, const Language& language, bool advanced);
// Item.getTooltipLines' unbreakable line: after the attribute modifiers, before the advanced lines.
void appendUnbreakableTooltip(std::vector<TooltipLine>& lines, const ItemStack& stack, const Language& language);

// BundleItem's tooltip picture (ClientBundleTooltip), 96 wide: the stacks it holds in a grid four across, filled from the bottom right
// (the newest stack is the last one filled); with more than twelve, the corner cell says how many are left out. The selected stack is
// outlined, and its name is drawn above the picture as a tooltip of its own. Under the grid, the bar says how full the bundle is, or
// that it is empty (then the grey description of an empty bundle takes the grid's place). `font` measures the words, `icons` draws
// the stacks, `language` gives the words.
[[nodiscard]] TooltipImage bundleTooltipImage(const ItemStack& bundle, const Font& font, ItemIcons& icons, const Language& language);

// StringUtil.formatTickDuration at twenty ticks a second: "03:00", or "1:00:00" from an hour on.
[[nodiscard]] std::string formatTickDuration(int ticks);

}  // namespace falcon
