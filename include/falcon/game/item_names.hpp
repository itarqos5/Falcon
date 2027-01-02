#pragma once

#include "falcon/text/language.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_stack.hpp"

#include <string>
#include <vector>

namespace falcon {

// The anvil name if there is one, else the name of the item ("Diamond Pickaxe") in the player's language.
[[nodiscard]] std::string itemDisplayName(const ItemStack& stack, const Language& language);

// ItemStack.getRarity: an enchanted stack is one step rarer than its item (common and uncommon become rare, rare becomes epic). Only the
// stack's own enchantments count: an enchanted book keeps its stored ones apart (STORED_ENCHANTMENTS), so it is not made rarer.
[[nodiscard]] Rarity stackRarity(const ItemStack& stack);

// The same name as styled text: a custom name with the colours it came with (in italics, as the game shows it), else the
// item's own name in `defaultRgb` (its rarity colour).
[[nodiscard]] StyledText itemNameStyled(const ItemStack& stack, const Language& language, std::uint32_t defaultRgb);

// ItemStack.getTooltipLines for the lines Falcon knows: the name in the colour of its rarity; what an enchanting table put on it
// ("Sharpness III", in the order the game's tooltip_order tag gives, the curses in red); for tools and armor the
// "When in Main Hand:" attribute lines; with `advanced` (F3 + H) the item id and the durability. `extra` lines (the blue creative
// tab names) go right after the name, like the game inserts them. `enchantments` (may be null) is read for that order.
// `withPicture`: the caller draws a bundle's picture (bundleTooltipImage), which shows what it holds, so the text leaves that out.
// `creative`: the creative player's tooltip flag, which shows what a tooltip_display hide_tooltip would hide (no lines at all otherwise).
[[nodiscard]] std::vector<TooltipLine> itemTooltipLines(const ItemStack& stack, const Language& language, bool advanced,
                                                        const std::vector<TooltipLine>& extra = {},
                                                        const EnchantmentRegistry* enchantments = nullptr, bool withPicture = false,
                                                        bool creative = false);

// 5592405 and friends: the colours the tooltip lines use (ChatFormatting).
inline constexpr std::uint32_t kTooltipGray = 0xFFAAAAAAu;
inline constexpr std::uint32_t kTooltipDarkGray = 0xFF555555u;
inline constexpr std::uint32_t kTooltipBlue = 0xFF5555FFu;
inline constexpr std::uint32_t kTooltipDarkGreen = 0xFF00AA00u;
inline constexpr std::uint32_t kTooltipDarkPurple = 0xFFAA00AAu;

// A number the way the tooltips write it: at most two decimals, none when it is whole ("7", "1.6").
[[nodiscard]] std::string formatTooltipNumber(double value);

}  // namespace falcon
