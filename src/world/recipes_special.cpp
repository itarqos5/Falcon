#include "falcon/world/recipes.hpp"

#include "falcon/world/components.hpp"
#include "falcon/world/dye.hpp"

#include <algorithm>
#include <string>
#include <vector>

// The results of the recipes that read what their ingredients carry (the game's crafting_dye and the CustomRecipe subclasses).

namespace falcon {
namespace {

// The cells of the grid that hold something, in order.
std::vector<int> filledCells(const CraftingInput& input) {
    std::vector<int> cells;
    for (std::size_t i = 0; i < input.items.size(); ++i) {
        if (!input.items[i].isEmpty()) cells.push_back(static_cast<int>(i));
    }
    return cells;
}

const ItemStack& cellOf(const CraftingInput& input, int cell) { return input.items[static_cast<std::size_t>(cell)]; }

// DyeRecipe: one target and at least one dye; the target keeps all it carries and takes the mixed colour (DyedItemColor.applyDyes).
bool dyeItem(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out) {
    const ItemStack* target = nullptr;
    std::vector<std::uint32_t> colors;
    for (const int cell : filledCells(input)) {
        const ItemStack& s = cellOf(input, cell);
        if (r.slots[1].test(s.item)) {
            const int color = dye::indexOfItem(s.type().name);
            if (color < 0) return false;
            colors.push_back(dye::kTextureColor[color]);
        } else if (r.slots[0].test(s.item) && target == nullptr) {
            target = &s;
        } else {
            return false;
        }
    }
    if (target == nullptr || colors.empty()) return false;
    out = r.result;
    out.damage = target->damage;
    out.customName = target->customName;
    out.enchantments = target->enchantments;
    out.workPenalty = target->workPenalty;
    const int already = dye::dyedColor(target->components);
    if (already >= 0) colors.push_back(static_cast<std::uint32_t>(already));
    const std::uint32_t mixed = dye::mix(colors);
    out.components = withComponent(target->components, "dyed_color", std::to_string(mixed));
    out.tintColor = static_cast<int>(mixed);
    return true;
}

// The text of a list of colours, as a firework's components write it.
std::string colorList(const std::vector<std::uint32_t>& colors) {
    std::string out = "[I;";
    for (const std::uint32_t c : colors) {
        if (out.back() != ';') out += ',';
        out += std::to_string(c);
    }
    return out + "]";
}

// FireworkStarRecipe: gunpowder and at least one dye, with at most one of a shape (a fire charge, a feather, a gold nugget, a head), of
// glowstone dust (twinkle) and of a diamond (trail). Slots: dye, fuel, large_ball, burst, star, creeper, trail, twinkle.
bool star(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out) {
    static constexpr const char* kShapes[4] = {"large_ball", "burst", "star", "creeper"};
    std::vector<std::uint32_t> colors;
    const char* shape = nullptr;
    bool fuel = false, trail = false, twinkle = false;
    for (const int cell : filledCells(input)) {
        const ItemStack& s = cellOf(input, cell);
        if (r.slots[0].test(s.item)) {
            const int color = dye::indexOfItem(s.type().name);
            if (color < 0) return false;
            colors.push_back(dye::kFireworkColor[color]);
            continue;
        }
        if (r.slots[1].test(s.item)) {
            if (fuel) return false;
            fuel = true;
        } else if (r.slots[6].test(s.item)) {
            if (trail) return false;
            trail = true;
        } else if (r.slots[7].test(s.item)) {
            if (twinkle) return false;
            twinkle = true;
        } else {
            std::size_t which = 0;
            while (which < 4 && !r.slots[2 + which].test(s.item)) ++which;
            if (which == 4 || shape != nullptr) return false;
            shape = kShapes[which];
        }
    }
    if (!fuel || colors.empty()) return false;
    std::string explosion = std::string("{shape:\"") + (shape != nullptr ? shape : "small_ball") + "\",colors:" + colorList(colors);
    if (trail) explosion += ",has_trail:1b";
    if (twinkle) explosion += ",has_twinkle:1b";
    explosion += '}';
    out = r.result;
    out.components = withComponent({}, "firework_explosion", explosion);
    return true;
}

// FireworkStarFadeRecipe: one star and at least one dye give the star the colours it fades to.
bool starFade(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out) {
    const ItemStack* target = nullptr;
    std::vector<std::uint32_t> colors;
    for (const int cell : filledCells(input)) {
        const ItemStack& s = cellOf(input, cell);
        if (r.slots[1].test(s.item)) {
            const int color = dye::indexOfItem(s.type().name);
            if (color < 0) return false;
            colors.push_back(dye::kFireworkColor[color]);
        } else if (r.slots[0].test(s.item) && target == nullptr) {
            target = &s;
        } else {
            return false;
        }
    }
    if (target == nullptr || colors.empty()) return false;
    // FireworkStarFadeRecipe.assemble: a star with no explosion of its own gets FireworkExplosion.DEFAULT (a small ball, no colours) and the fade.
    const std::string_view own = componentValue(target->components, "firework_explosion");
    const std::string explosion = own.empty() ? std::string("{shape:\"small_ball\",colors:[I;]}") : std::string(own);
    out = *target;
    out.count = 1;
    // (the explosion's own fields, with the fade colours put in or replaced)
    std::string faded = withoutComponent(explosion, "fade_colors");
    if (faded.empty()) return false;
    faded.insert(faded.size() - 1, ",fade_colors:" + colorList(colors));
    out.components = withComponent(target->components, "firework_explosion", faded);
    return true;
}

// RepairItemRecipe: two of the same damageable item make one with what both have left and a twentieth of its full durability more.
// Enchantments are lost, curses are not.
bool repair(const CraftingInput& input, ItemStack& out, const std::vector<std::string>& curses) {
    const std::vector<int> cells = filledCells(input);
    if (cells.size() != 2) return false;
    const ItemStack& a = cellOf(input, cells[0]);
    const ItemStack& b = cellOf(input, cells[1]);
    if (a.item != b.item || a.count != 1 || b.count != 1 || !a.isDamageable()) return false;
    const int full = a.maxDamage();
    const int left = (full - a.damage) + (full - b.damage) + full * 5 / 100;
    out = ItemStack(a.item, 1);
    out.damage = std::max(full - left, 0);
    for (const ItemStack* s : {&a, &b}) {
        for (const AppliedEnchantment& e : s->enchantments) {
            // RepairItemRecipe: the curses of both stacks are kept (EnchantmentTags.CURSE, the tag's own list), the others are lost.
            if (std::find(curses.begin(), curses.end(), e.id) == curses.end()) continue;
            const auto same = std::find_if(out.enchantments.begin(), out.enchantments.end(), [&](const AppliedEnchantment& o) { return o.id == e.id; });
            if (same == out.enchantments.end()) out.enchantments.push_back(e);
            else same->level = std::max(same->level, e.level);
        }
    }
    return true;
}

// ShieldDecorationRecipe: a plain shield and a banner give the shield the banner's colour and patterns.
bool shield(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out) {
    const std::vector<int> cells = filledCells(input);
    if (cells.size() != 2) return false;
    const ItemStack* target = nullptr;
    const ItemStack* banner = nullptr;
    for (const int cell : cells) {
        const ItemStack& s = cellOf(input, cell);
        if (r.slots[0].test(s.item)) target = &s;
        else if (r.slots[1].test(s.item)) banner = &s;
    }
    if (target == nullptr || banner == nullptr) return false;
    // (ShieldDecorationRecipe.matches: a shield is clear when it has no patterns; the base colour it carries does not stop a new banner)
    if (!componentValue(target->components, "banner_patterns").empty()) return false;
    std::string_view color = banner->type().name;
    if (!color.ends_with("_banner")) return false;
    color.remove_suffix(7);
    out = *target;
    out.count = 1;
    out.components = withComponent(target->components, "base_color", "\"" + std::string(color) + "\"");
    if (const std::string_view patterns = componentValue(banner->components, "banner_patterns"); !patterns.empty()) {
        out.components = withComponent(out.components, "banner_patterns", patterns);
    }
    return true;
}

// BookCloningRecipe: a written book and any number of blank books give that many copies of the next generation; a copy of a copy
// cannot be copied. The original stays in the grid.
bool cloneBook(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out, int& kept) {
    const ItemStack* source = nullptr;
    int blanks = 0, at = -1;
    for (const int cell : filledCells(input)) {
        const ItemStack& s = cellOf(input, cell);
        if (r.slots[0].test(s.item) && s.book.written()) {
            if (source != nullptr) return false;
            source = &s;
            at = cell;
        } else if (r.slots[1].test(s.item)) {
            ++blanks;
        } else {
            return false;
        }
    }
    if (source == nullptr || blanks == 0 || source->book.generation >= BookGeneration::CopyOfCopy) return false;
    out = *source;
    out.count = blanks;
    out.book.generation = source->book.generation == BookGeneration::Original ? BookGeneration::Copy : BookGeneration::CopyOfCopy;
    kept = at;
    return true;
}

// BannerDuplicateRecipe: a patterned banner (six layers at the most) and a blank one of its colour give a second patterned one. The
// original stays in the grid.
bool copyBanner(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out, int& kept) {
    const std::vector<int> cells = filledCells(input);
    if (cells.size() != 2) return false;
    const ItemStack& a = cellOf(input, cells[0]);
    const ItemStack& b = cellOf(input, cells[1]);
    if (a.item != b.item || !r.slots[0].test(a.item)) return false;
    const std::string_view first = componentValue(a.components, "banner_patterns");
    const std::string_view second = componentValue(b.components, "banner_patterns");
    if (first.empty() == second.empty()) return false;
    const std::string_view patterns = first.empty() ? second : first;
    if (std::count(patterns.begin(), patterns.end(), '{') > 6) return false;
    kept = first.empty() ? cells[1] : cells[0];
    out = first.empty() ? b : a;
    out.count = 1;
    return true;
}

// DecoratedPotRecipe: a brick or a sherd on each side of a diamond in a 3 x 3 grid (back, left, right, front). Slots in that order.
bool pot(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out) {
    if (input.width != 3 || input.height != 3 || input.ingredientCount != 4) return false;
    static constexpr int kCells[4] = {1, 3, 5, 7};
    std::string sherds;
    bool plain = true;
    for (std::size_t side = 0; side < 4; ++side) {
        const ItemStack& s = cellOf(input, kCells[side]);
        if (s.isEmpty() || !r.slots[side].test(s.item)) return false;
        sherds += side == 0 ? "[\"minecraft:" : ",\"minecraft:";
        sherds += s.type().name + "\"";
        plain = plain && s.type().name == "brick";
    }
    out = r.result;
    if (!plain) out.components = withComponent({}, "pot_decorations", sherds + "]");  // (four bricks make the plain pot)
    return true;
}

// MapExtendingRecipe: a filled map with paper on all eight sides. The result is marked, and the map itself is made one scale further out
// once it is in the player's inventory (MapItem.onCraftedPostProcess; game_session_stations.cpp).
bool extendMap(const SpecialRecipe& r, const CraftingInput& input, ItemStack& out) {
    if (input.width != 3 || input.height != 3 || input.ingredientCount != 9) return false;
    for (int cell = 0; cell < 9; ++cell) {
        const ItemStack& s = cellOf(input, cell);
        if (s.isEmpty() || !r.slots[cell == 4 ? 0 : 1].test(s.item)) return false;
    }
    const ItemStack& map = cellOf(input, 4);
    out = map;
    out.count = 1;
    out.components = withComponent(map.components, "map_post_processing", "1");
    return true;
}

}  // namespace

bool SpecialRecipe::assemble(const CraftingInput& input, ItemStack& out, int& kept, const std::vector<std::string>& curses) const {
    kept = -1;
    switch (kind) {
        case SpecialKind::Dye: return slots.size() == 2 && dyeItem(*this, input, out);
        case SpecialKind::Star: return slots.size() == 8 && star(*this, input, out);
        case SpecialKind::StarFade: return slots.size() == 2 && starFade(*this, input, out);
        case SpecialKind::Repair: return repair(input, out, curses);
        case SpecialKind::Shield: return slots.size() == 2 && shield(*this, input, out);
        case SpecialKind::BookCloning: return slots.size() == 2 && cloneBook(*this, input, out, kept);
        case SpecialKind::BannerCopy: return slots.size() == 1 && copyBanner(*this, input, out, kept);
        case SpecialKind::Pot: return slots.size() == 4 && pot(*this, input, out);
        case SpecialKind::MapExtend: return slots.size() == 2 && extendMap(*this, input, out);
    }
    return false;
}

}  // namespace falcon
