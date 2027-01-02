#include "falcon/game/item_tooltip.hpp"

#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/world/books.hpp"
#include "falcon/world/bundle.hpp"
#include "falcon/world/components.hpp"
#include "falcon/world/dye.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/projectile_rules.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace falcon {
namespace {

constexpr std::uint32_t kTooltipRed = 0xFFFF5555u;

// Replaces the first placeholder ("%s", "%1$s", "%2$s") of each kind in turn with the values.
std::string formatPlaceholders(std::string pattern, const std::string& a, const std::string& b = {}) {
    const std::string* values[2] = {&a, &b};
    std::size_t next = 0;
    for (std::size_t at = pattern.find('%'); at != std::string::npos; at = pattern.find('%', at)) {
        std::size_t length = 0;
        std::size_t index = next;
        if (pattern.compare(at, 2, "%s") == 0) {
            length = 2;
            ++next;
        } else if (at + 3 < pattern.size() && pattern[at + 2] == '$' && pattern[at + 3] == 's' && (pattern[at + 1] == '1' || pattern[at + 1] == '2')) {
            length = 4;
            index = static_cast<std::size_t>(pattern[at + 1] - '1');
        }
        if (length == 0 || index > 1) {
            ++at;
            continue;
        }
        pattern.replace(at, length, *values[index]);
        at += values[index]->size();
    }
    return pattern;
}

// MobEffectCategory.HARMFUL: red in a tooltip; the beneficial and the neutral ones are blue.
bool isHarmful(const std::string& id) {
    static const char* const kHarmful[] = {"slowness", "mining_fatigue", "instant_damage", "nausea", "blindness", "hunger", "weakness", "poison",
                                           "wither", "levitation", "unluck", "darkness", "wind_charged", "weaving", "oozing", "infested"};
    return std::any_of(std::begin(kHarmful), std::end(kHarmful), [&](const char* name) { return id == name; });
}

// MobEffects' attribute modifiers: the amount a level adds, and whether it is a part of the total (shown as a percentage).
struct EffectAttribute {
    const char* effect;
    const char* attribute;
    double amount;
    bool percent;
};
constexpr EffectAttribute kEffectAttributes[] = {
    {"speed", "movement_speed", 0.2, true},        {"slowness", "movement_speed", -0.15, true},  {"haste", "attack_speed", 0.1, true},
    {"mining_fatigue", "attack_speed", -0.1, true}, {"strength", "attack_damage", 3.0, false},    {"weakness", "attack_damage", -4.0, false},
    {"jump_boost", "safe_fall_distance", 1.0, false}, {"invisibility", "waypoint_transmit_range", -1.0, true},
    {"health_boost", "max_health", 4.0, false},     {"absorption", "max_absorption", 4.0, false}, {"luck", "luck", 1.0, false},
    {"unluck", "luck", -1.0, false},
};

std::string effectName(const MobEffectSpec& spec, const Language& language) {
    std::string name = language.get("effect.minecraft." + spec.id);
    if (spec.amplifier > 0) name = formatPlaceholders(language.get("potion.withAmplifier"), name, language.get("potion.potency." + std::to_string(spec.amplifier)));
    return name;
}

// PotionContents.addPotionTooltip: a line an effect with its time, "No Effects" for none, and under "When Applied:" what the effects
// change. `durationScale` is the item's potion_duration_scale.
void addPotionLines(std::vector<TooltipLine>& lines, const std::vector<MobEffectSpec>& effects, float durationScale, const Language& language) {
    if (effects.empty()) {
        lines.push_back({language.get("effect.none"), kTooltipGray});
        return;
    }
    for (const MobEffectSpec& spec : effects) {
        std::string line = effectName(spec, language);
        const int ticks = static_cast<int>(std::floor(static_cast<float>(spec.duration) * durationScale));
        if (spec.duration < 0) {
            line = formatPlaceholders(language.get("potion.withDuration"), line, language.get("effect.duration.infinite"));
        } else if (spec.duration > 20) {
            line = formatPlaceholders(language.get("potion.withDuration"), line, formatTickDuration(ticks));
        }
        lines.push_back({std::move(line), isHarmful(spec.id) ? kTooltipRed : kTooltipBlue});
    }
    bool headed = false;
    for (const MobEffectSpec& spec : effects) {
        for (const EffectAttribute& a : kEffectAttributes) {
            if (spec.id != a.effect) continue;
            if (!headed) {
                lines.push_back({"", kTooltipGray});
                lines.push_back({language.get("potion.whenDrank"), kTooltipDarkPurple});
                headed = true;
            }
            const double amount = a.amount * (spec.amplifier + 1);
            const double shown = std::abs(a.percent ? amount * 100.0 : amount);
            const std::string key = std::string("attribute.modifier.") + (amount > 0.0 ? "plus." : "take.") + (a.percent ? "2" : "0");
            lines.push_back({formatPlaceholders(language.get(key), formatTooltipNumber(shown), language.get(std::string("attribute.name.") + a.attribute)),
                             amount > 0.0 ? kTooltipBlue : kTooltipRed});
        }
    }
}

// SmithingTemplateItem.appendHoverText: what a template is for and what it takes.
void addTemplateLines(std::vector<TooltipLine>& lines, const std::string& kind, const Language& language) {
    const std::string key = "item.minecraft.smithing_template.";
    lines.push_back({language.get("item.minecraft.smithing_template"), kTooltipGray});
    lines.push_back({"", kTooltipGray});
    lines.push_back({language.get(key + "applies_to"), kTooltipGray});
    lines.push_back({" " + language.get(key + kind + ".applies_to"), kTooltipBlue});
    lines.push_back({language.get(key + "ingredients"), kTooltipGray});
    lines.push_back({" " + language.get(key + kind + ".ingredients"), kTooltipBlue});
}

// ArmorTrim.addToTooltip: "Upgrade:" in grey, then the pattern and the material, both in the material's colour. The colours are the
// data's trim_material files (description.color), which a tooltip has no other place to read from.
void addTrimLines(std::vector<TooltipLine>& lines, const ItemStack& stack, const Language& language) {
    const std::string_view trim = componentValue(stack.components, "trim");
    if (trim.empty()) return;
    const auto plain = [](std::string_view text) {
        if (text.size() >= 2 && text.front() == '"') text = text.substr(1, text.size() - 2);
        if (text.starts_with("minecraft:")) text.remove_prefix(10);
        return text;
    };
    const std::string_view material = plain(compoundField(trim, "material"));
    const std::string_view pattern = plain(compoundField(trim, "pattern"));
    struct MaterialColour {
        std::string_view id;
        std::uint32_t rgb;
    };
    static constexpr MaterialColour kColours[] = {{"amethyst", 0x9A5CC6u}, {"copper", 0xB4684Du},  {"diamond", 0x6EECD2u}, {"emerald", 0x11A036u},
                                                  {"gold", 0xDEB12Du},     {"iron", 0xECECECu},    {"lapis", 0x416E97u},   {"netherite", 0x625859u},
                                                  {"quartz", 0xE3D4C4u},   {"redstone", 0x971607u}, {"resin", 0xFC7812u}};
    const MaterialColour* colour = nullptr;
    for (const MaterialColour& c : kColours) {
        if (c.id == material) colour = &c;
    }
    if (colour == nullptr || pattern.empty()) return;
    lines.push_back({language.get("item.minecraft.smithing_template.upgrade"), kTooltipGray});
    lines.push_back({" " + language.get("trim_pattern.minecraft." + std::string(pattern)), 0xFF000000u | colour->rgb});
    lines.push_back({" " + language.get("trim_material.minecraft." + std::string(material)), 0xFF000000u | colour->rgb});
}

// The firework colours of a component's "[I;1,2]" list by the dye they came from ("Red, Custom").
std::string colorNames(std::string_view list, const Language& language) {
    std::string out;
    const std::size_t semicolon = list.find(';');
    std::size_t at = semicolon == std::string_view::npos ? 1 : semicolon + 1;
    while (at < list.size() && list[at] != ']') {
        const long value = std::strtol(std::string(list.substr(at, 16)).c_str(), nullptr, 10);
        std::string name = language.get("item.minecraft.firework_star.custom_color");
        for (int i = 0; i < 16; ++i) {
            if (dye::kFireworkColor[i] == static_cast<std::uint32_t>(value)) name = language.get(std::string("item.minecraft.firework_star.") + dye::kNames[i]);
        }
        out += out.empty() ? name : ", " + name;
        const std::size_t comma = list.find(',', at);
        if (comma == std::string_view::npos) break;
        at = comma + 1;
    }
    return out;
}

std::string shapeName(std::string_view explosion, const Language& language) {
    std::string_view shape = compoundField(explosion, "shape");
    if (shape.size() >= 2 && (shape.front() == '"' || shape.front() == '\'')) shape = shape.substr(1, shape.size() - 2);
    return language.get("item.minecraft.firework_star.shape." + std::string(shape.empty() ? "small_ball" : shape));
}

// FireworkExplosion.addAdditionalTooltip: its colours, what it fades to, and whether it trails and twinkles.
void addExplosionDetails(std::vector<TooltipLine>& lines, std::string_view explosion, const std::string& indent, const Language& language) {
    const std::string_view colors = compoundField(explosion, "colors");
    if (const std::string names = colorNames(colors, language); !names.empty()) lines.push_back({indent + names, kTooltipGray});
    if (const std::string names = colorNames(compoundField(explosion, "fade_colors"), language); !names.empty()) {
        lines.push_back({indent + language.get("item.minecraft.firework_star.fade_to") + " " + names, kTooltipGray});
    }
    const auto set = [&](const char* key) {
        const std::string_view value = compoundField(explosion, key);
        return !value.empty() && value != "0b" && value != "false";
    };
    if (set("has_trail")) lines.push_back({indent + language.get("item.minecraft.firework_star.trail"), kTooltipGray});
    if (set("has_twinkle")) lines.push_back({indent + language.get("item.minecraft.firework_star.flicker"), kTooltipGray});
}

}  // namespace

std::string formatTickDuration(int ticks) {
    const int seconds = std::max(ticks, 0) / 20;
    char buffer[24];
    if (seconds >= 3600) {
        std::snprintf(buffer, sizeof(buffer), "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%02d:%02d", seconds / 60, seconds % 60);
    }
    return buffer;
}

void appendComponentTooltip(std::vector<TooltipLine>& lines, const ItemStack& stack, const Language& language, bool /*advanced*/, bool withPicture) {
    const std::string& name = stack.type().name;
    if (isPotionBottle(stack.item) || name == "tipped_arrow") {
        // (the potion_duration_scale of the item: a lingering cloud's share and a tipped arrow's)
        const float scale = name == "tipped_arrow" ? 0.125f : name == "lingering_potion" ? 0.25f : 1.0f;
        PotionContents potion = potionOfStack(stack);
        // (a tipped arrow is no bottle: its potion is on the stack, or written in its components)
        if (potion.isEmpty() && name == "tipped_arrow") potion = stack.potion.isEmpty() ? makePotionContents(potionFromComponents(stack.components)) : stack.potion;
        if (!potion.isEmpty()) addPotionLines(lines, potion.effects, scale, language);
    }
    if (name == "netherite_upgrade_smithing_template") {
        addTemplateLines(lines, "netherite_upgrade", language);
    } else if (name.ends_with("_armor_trim_smithing_template")) {
        addTemplateLines(lines, "armor_trim", language);
    }
    addTrimLines(lines, stack, language);
    // Fireworks.addToTooltip: how long a rocket flies.
    if (name == "firework_rocket") {
        const int flight = projectiles::rocketFlightDuration(stack.components);
        if (flight > 0) lines.push_back({formatPlaceholders(language.get("item.minecraft.firework_rocket.flight_duration"), std::to_string(flight)), kTooltipGray});
        // (the bursts, alike ones counted together)
        const std::vector<std::string_view> explosions = compoundsOf(compoundField(componentValue(stack.components, "fireworks"), "explosions"));
        for (std::size_t i = 0; i < explosions.size(); ++i) {
            if (std::find(explosions.begin(), explosions.begin() + static_cast<std::ptrdiff_t>(i), explosions[i]) != explosions.begin() + static_cast<std::ptrdiff_t>(i)) continue;
            const auto count = std::count(explosions.begin(), explosions.end(), explosions[i]);
            const std::string shape = shapeName(explosions[i], language);
            lines.push_back({count == 1 ? formatPlaceholders(language.get("item.minecraft.firework_rocket.single_star"), shape)
                                        : formatPlaceholders(language.get("item.minecraft.firework_rocket.multiple_stars"), std::to_string(count), shape),
                             kTooltipGray});
            addExplosionDetails(lines, explosions[i], "  ", language);
        }
    }
    // PotDecorations.addToTooltip: what is on the back, left, right and front of a pot.
    if (name == "decorated_pot") {
        std::string_view list = componentValue(stack.components, "pot_decorations");
        if (!list.empty()) {
            lines.push_back({"", kTooltipGray});
            for (std::size_t at = list.find("minecraft:"); at != std::string_view::npos; at = list.find("minecraft:", at + 10)) {
                std::size_t end = at + 10;
                while (end < list.size() && (std::isalnum(static_cast<unsigned char>(list[end])) != 0 || list[end] == '_')) ++end;
                lines.push_back({language.get("item.minecraft." + std::string(list.substr(at + 10, end - at - 10))), kTooltipGray});
            }
        }
    }
    // BannerPatternLayers.addToTooltip: the first six layers, each in grey, named by the pattern's key and the dye's name
    // ("block.minecraft.banner.creeper.black" is "Black Creeper Charge").
    if (name.ends_with("_banner")) {
        const std::vector<std::string_view> layers = compoundsOf(componentValue(stack.components, "banner_patterns"));
        for (std::size_t i = 0; i < layers.size() && i < 6; ++i) {
            std::string_view pattern = compoundField(layers[i], "pattern");
            std::string_view color = compoundField(layers[i], "color");
            if (pattern.size() >= 2 && pattern.front() == '"') pattern = pattern.substr(1, pattern.size() - 2);
            if (color.size() >= 2 && color.front() == '"') color = color.substr(1, color.size() - 2);
            if (pattern.starts_with("minecraft:")) pattern.remove_prefix(10);
            if (pattern.empty() || color.empty()) continue;
            lines.push_back({language.get("block.minecraft.banner." + std::string(pattern) + "." + std::string(color)), kTooltipGray});
        }
    }
    // BundleItem's tooltip: what it holds and how full it is (the game draws these as a grid and a bar; here they are lines, unless
    // bundleTooltipImage draws them).
    if (bundle::isBundle(stack) && !withPicture) {
        if (stack.contents.empty()) {
            lines.push_back({language.get("item.minecraft.bundle.empty.description"), kTooltipGray});
        } else {
            for (const ItemStack& held : stack.contents) {
                lines.push_back({formatPlaceholders(language.get("item.container.item_count"), itemDisplayName(held, language), std::to_string(held.count)), 0xFFFFFFFFu});
            }
        }
        const int weight = bundle::contentWeight(stack);
        lines.push_back({formatPlaceholders(language.get("item.minecraft.bundle.fullness"), std::to_string(weight), std::to_string(bundle::kFull)), kTooltipGray});
    }
    // ItemContainerContents.addToTooltip: the first five stacks of a shulker box, and how many more there are.
    if (name.ends_with("shulker_box") && !stack.contents.empty()) {
        int shown = 0, more = 0;
        for (const ItemStack& held : stack.contents) {
            if (held.isEmpty()) continue;
            if (shown < 5) {
                lines.push_back({formatPlaceholders(language.get("item.container.item_count"), itemDisplayName(held, language), std::to_string(held.count)), 0xFFFFFFFFu});
                ++shown;
            } else {
                ++more;
            }
        }
        if (more > 0) lines.push_back({formatPlaceholders(language.get("item.container.more_items"), std::to_string(more)), 0xFFFFFFFFu});
    }
    // (a stack from a server or the creative inventory only has this in its components' text)
    if (const std::vector<std::string_view> held = compoundsOf(componentValue(stack.components, "container")); !held.empty()) {
        constexpr std::size_t kShown = 5;
        for (std::size_t i = 0; i < held.size() && i < kShown; ++i) {
            const std::string_view item = compoundField(held[i], "item");  // ({slot:0,item:{id:..,count:..}})
            const std::string_view entry = item.empty() ? held[i] : item;
            std::string_view id = compoundField(entry, "id");
            if (id.size() >= 2 && id.front() == '"') id = id.substr(1, id.size() - 2);
            if (id.starts_with("minecraft:")) id.remove_prefix(10);
            const auto known = itemRegistry().find(std::string(id));
            if (!known) continue;
            const long count = std::max(1L, std::strtol(std::string(compoundField(entry, "count")).c_str(), nullptr, 10));
            lines.push_back({formatPlaceholders(language.get("item.container.item_count"), itemDisplayName(ItemStack(*known, 1), language), std::to_string(count)), 0xFFFFFFFFu});
        }
        if (held.size() > kShown) {
            lines.push_back({formatPlaceholders(language.get("item.container.more_items"), std::to_string(held.size() - kShown)), 0xFFFFFFFFu});
        }
    }
    // FireworkExplosion.addToTooltip: a star's own burst.
    if (name == "firework_star") {
        if (const std::string_view burst = componentValue(stack.components, "firework_explosion"); !burst.empty()) {
            lines.push_back({shapeName(burst, language), kTooltipGray});
            addExplosionDetails(lines, burst, "", language);
        }
    }
    // MapId.addToTooltip: the id is left out of a map with a custom name or a post-processing (a zoomed or a locked copy), and a locked
    // copy says so. (The game also reads the map's own locked flag; only the copy's mark is known here.)
    const std::string_view postProcessing = componentValue(stack.components, "map_post_processing");
    if (stack.mapId >= 0 && stack.customName.empty() && postProcessing.empty()) {
        lines.push_back({formatPlaceholders(language.get("filled_map.id"), std::to_string(stack.mapId)), kTooltipGray});
    }
    if (postProcessing == "lock" || postProcessing == "minecraft:lock") lines.push_back({language.get("filled_map.locked"), kTooltipGray});
    // SpawnerBlock.appendHoverText: an empty spawner says how it is set.
    if ((name == "spawner" || name == "trial_spawner") && stack.components.empty()) {
        lines.push_back({"", kTooltipGray});
        lines.push_back({language.get("block.minecraft.spawner.desc1"), kTooltipGray});
        lines.push_back({" " + language.get("block.minecraft.spawner.desc2"), kTooltipBlue});
    }
    // InstrumentComponent.addToTooltip: the call a goat horn blows (ponder unless its components say another).
    if (name == "goat_horn") {
        std::string call = "ponder";
        for (const char* other : {"sing", "seek", "feel", "admire", "call", "yearn", "dream"}) {
            if (stack.components.find(std::string(other) + "_goat_horn") != std::string::npos) call = other;
        }
        lines.push_back({language.get("instrument.minecraft." + call + "_goat_horn"), kTooltipGray});
    }
    // WrittenBookContent.addToTooltip: "by <author>" and which copy it is.
    if (name == "written_book") {
        const BookContent& book = bookOf(stack);
        if (!book.author.empty()) lines.push_back({formatPlaceholders(language.get("book.byAuthor"), book.author), kTooltipGray});
        if (book.present) lines.push_back({language.get(bookGenerationKey(book.generation)), kTooltipGray});
    }
    // ChargedProjectiles.addToTooltip: what a wound crossbow holds, three of it with multishot.
    if (name == "crossbow" && stack.charged && stack.loadedItem != Item::Air) {
        ItemStack loaded(stack.loadedItem, 1);
        loaded.potion = makePotionContents(stack.loadedPotion);
        const std::string shown = "[" + itemDisplayName(loaded, language) + "]";
        const bool multishot = std::any_of(stack.enchantments.begin(), stack.enchantments.end(), [](const AppliedEnchantment& e) { return e.id == "minecraft:multishot"; });
        lines.push_back({multishot ? formatPlaceholders(language.get("item.minecraft.crossbow.projectile.multiple"), "3", shown)
                                   : formatPlaceholders(language.get("item.minecraft.crossbow.projectile.single"), shown),
                         0xFFFFFFFFu});
    }
    // OminousBottleAmplifier.addToTooltip
    if (name == "ominous_bottle") {
        const std::string amplifier(componentValue(stack.components, "ominous_bottle_amplifier"));
        addPotionLines(lines, {{"bad_omen", 120000, static_cast<int>(std::clamp(std::strtol(amplifier.c_str(), nullptr, 10), 0L, 4L)), true, 1.0f}}, 1.0f, language);
    }
    // JukeboxPlayable.addToTooltip: the song of a disc ("C418 - cat"); DiscFragmentItem: which disc the piece is of.
    if (name.starts_with("music_disc_")) lines.push_back({language.get("jukebox_song.minecraft." + name.substr(11)), kTooltipGray});
    if (name == "disc_fragment_5") lines.push_back({language.get("item.minecraft.disc_fragment_5.desc"), kTooltipGray});
}

void appendUnbreakableTooltip(std::vector<TooltipLine>& lines, const ItemStack& stack, const Language& language) {
    // UNBREAKABLE_TOOLTIP (ItemStack.addDetailsToTooltip): after the attribute modifiers, in blue.
    if (stack.components.find("unbreakable") != std::string::npos) lines.push_back({language.get("item.unbreakable"), kTooltipBlue});
}

void appendDyedTooltip(std::vector<TooltipLine>& lines, const ItemStack& stack, const Language& language, bool advanced) {
    // DyedItemColor.addToTooltip
    // (advanced: the colour in hex, "Color: #RRGGBB"; otherwise "Dyed" in grey italics)
    if (const int rgb = dye::dyedColor(stack.components); rgb >= 0) {
        if (advanced) {
            char hex[16];
            std::snprintf(hex, sizeof hex, "#%06X", static_cast<unsigned>(rgb) & 0xFFFFFFu);
            lines.push_back({formatPlaceholders(language.get("item.color"), hex), kTooltipGray});
        } else {
            TooltipLine dyed{language.get("item.dyed"), kTooltipGray};
            TextSpan span;
            span.text = dyed.text;
            span.rgb = 0xAAAAAAu;
            span.hasColor = true;
            span.italic = true;
            dyed.styled = {span};
            lines.push_back(std::move(dyed));
        }
    }
}

namespace {

// ClientBundleTooltip's sizes: GRID_WIDTH, SLOT_SIZE, PROGRESSBAR_HEIGHT and PROGRESSBAR_FILL_MAX.
constexpr int kBundleWidth = 96;
constexpr int kBundleSlot = 24;
constexpr int kBundleBarHeight = 13;
constexpr int kBundleBarFillMax = 94;

// Bundle.getSlotCount: the grid shows at most twelve stacks, four a row; Mth.positiveCeilDiv(slots, 4) rows.
int bundleRows(const ItemStack& bundle) {
    const int slots = std::min(12, static_cast<int>(bundle.contents.size()));
    return (slots + 3) / 4;
}

// ClientBundleTooltip.extractBundleWithItemsTooltip's grid: the stacks from the bottom right, the last one filled first, so the newest
// (the first in the bundle) is the last cell. With more than twelve stacks, the corner cell (1, 1) says how many are left out.
void drawBundleGrid(GuiGraphics& g, int x, int y, const ItemStack& bundle, ItemIcons& icons) {
    const std::vector<ItemStack>& held = bundle.contents;
    const int size = static_cast<int>(held.size());
    const int shown = std::min(size, bundle::numberOfItemsToShow(bundle));  // getShownItems: the first ones
    int hidden = 0;  // getAmountOfHiddenItems: the counts of the stacks after the shown ones
    for (int i = shown; i < size; ++i) hidden += held[static_cast<std::size_t>(i)].count;
    const bool surplus = size > 12;
    const int rows = bundleRows(bundle);
    const int gridRight = x + kBundleWidth;  // (the content offset is 0 at the picture's width of 96)
    const int gridBottom = y + rows * kBundleSlot;
    int next = 1;  // counted from the end of the shown stacks, as the game's extractSlot index is
    for (int row = 1; row <= rows; ++row) {
        for (int col = 1; col <= 4; ++col) {
            const int cellX = gridRight - col * kBundleSlot;
            const int cellY = gridBottom - row * kBundleSlot;
            if (surplus && col * row == 1) {
                // extractCount: "+N" centred at (12, 10) of the cell, white.
                const std::string count = "+" + std::to_string(hidden);
                g.text(count, static_cast<float>(cellX + kBundleSlot / 2 - g.textWidth(count) / 2), static_cast<float>(cellY + 10), kWhite);
            } else if (next <= shown) {
                const std::size_t which = static_cast<std::size_t>(shown - next);
                const bool selected = bundle.bundleSelected == static_cast<int>(which);
                g.blitSprite(selected ? "container/bundle/slot_highlight_back" : "container/bundle/slot_background", cellX, cellY, kBundleSlot,
                             kBundleSlot);
                drawItemStack(g, icons, held[which], cellX + 4, cellY + 4);  // (the stack sits 4 pixels in, as in the game)
                if (selected) g.blitSprite("container/bundle/slot_highlight_front", cellX, cellY, kBundleSlot, kBundleSlot);
                ++next;
            }
        }
    }
}

// ClientBundleTooltip.extractSelectedItemTooltip: the selected stack's name, its own tooltip centred 15 pixels above the grid. The
// anchor is the cursor position the default positioner takes (it adds 12 to x and subtracts 12 from y).
void drawSelectedName(GuiGraphics& g, int x, int y, const ItemStack& bundle, const Language& language) {
    if (bundle.bundleSelected < 0 || bundle.bundleSelected >= static_cast<int>(bundle.contents.size())) return;
    const std::vector<TooltipLine> lines = itemTooltipLines(bundle.contents[static_cast<std::size_t>(bundle.bundleSelected)], language, false);
    if (lines.empty()) return;
    const TooltipLine& name = lines.front();
    int width = 0;
    if (name.styled.empty()) {
        width = g.font().width(name.text);
    } else {
        for (const TextSpan& span : name.styled) width += g.font().width(span.text, span.bold);
    }
    g.setItemTooltip({name}, x + kBundleWidth / 2 - 12 - width / 2, y - 15);
    g.renderTooltip();
}

// ClientBundleTooltip.extractProgressbar: the fill (at most 94 pixels, with a full sprite once the bundle is full), the border over
// the 96 pixels, and "Empty" or "Full" in white in the middle of it; nothing between the two.
void drawBundleBar(GuiGraphics& g, int x, int y, int weight, const Language& language) {
    const int fill = std::clamp(weight * kBundleBarFillMax / bundle::kFull, 0, kBundleBarFillMax);
    if (fill > 0) {
        g.blitSprite(weight >= bundle::kFull ? "container/bundle/bundle_progressbar_full" : "container/bundle/bundle_progressbar_fill", x + 1, y,
                     fill, kBundleBarHeight);
    }
    g.blitSprite("container/bundle/bundle_progressbar_border", x, y, kBundleWidth, kBundleBarHeight);
    std::string label;
    if (weight <= 0) {
        label = language.get("item.minecraft.bundle.empty");
    } else if (weight >= bundle::kFull) {
        label = language.get("item.minecraft.bundle.full");
    }
    if (!label.empty()) g.text(label, static_cast<float>(x + kBundleWidth / 2 - g.textWidth(label) / 2), static_cast<float>(y + 3), kWhite);
}

}  // namespace

TooltipImage bundleTooltipImage(const ItemStack& bundle, const Font& font, ItemIcons& icons, const Language& language) {
    const bool empty = bundle.contents.empty();
    // The words of an empty bundle, wrapped to the grid's width: 9 pixels a line.
    const int descriptionLines = empty ? static_cast<int>(wrapText(font, language.get("item.minecraft.bundle.empty.description"), kBundleWidth).size()) : 0;
    // ClientBundleTooltip.getHeight: the grid (or the words) and the bar, with 4 pixels above the bar and 4 below it.
    const int body = empty ? descriptionLines * 9 : bundleRows(bundle) * kBundleSlot;
    TooltipImage image;
    image.width = kBundleWidth;
    image.height = body + 4 + kBundleBarHeight + 4;
    image.draw = [stack = bundle, &icons, &language](GuiGraphics& g, int x, int y) {
        if (stack.contents.empty()) {
            // extractEmptyBundleDescriptionText: the words in grey, then the bar 4 pixels below them (as it is empty, at zero).
            const std::vector<std::string> words = wrapText(g.font(), language.get("item.minecraft.bundle.empty.description"), kBundleWidth);
            int lineY = y;
            for (const std::string& word : words) {
                g.text(word, static_cast<float>(x), static_cast<float>(lineY), kTooltipGray);
                lineY += 9;
            }
            drawBundleBar(g, x, lineY + 4, 0, language);
            return;
        }
        drawBundleGrid(g, x, y, stack, icons);
        drawSelectedName(g, x, y, stack, language);
        drawBundleBar(g, x, y + bundleRows(stack) * kBundleSlot + 4, bundle::contentWeight(stack), language);
    };
    return image;
}

}  // namespace falcon
