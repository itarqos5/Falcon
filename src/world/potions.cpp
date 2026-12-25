#include "falcon/world/potions.hpp"

#include <algorithm>
#include <array>
#include <cctype>

namespace falcon {

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

// MobEffects.<effect>'s own colour, and the three potion-like effects' too. Only the effects a potion holds are here:
// a splash potion's colour is the average of them (Potion.getColor), and nothing else in Falcon asks for one.
struct EffectColor {
    std::string_view id;
    int color;
};
constexpr EffectColor kEffectColors[] = {
    {"speed", 0x7CAFC6},
    {"slowness", 0x5A6C81},
    {"strength", 0x932423},
    {"instant_health", 0xF82423},
    {"instant_damage", 0x430A09},
    {"jump_boost", 0x22FF4C},
    {"regeneration", 0xCD5CAB},
    {"resistance", 0x99453A},
    {"fire_resistance", 0xFF9900},
    {"water_breathing", 0x2E5299},
    {"invisibility", 0x7F8392},
    {"night_vision", 0x1F1FA1},
    {"weakness", 0x484D48},
    {"poison", 0x4E9331},
    {"saturation", 0xF82423},
    {"luck", 0x339900},
    {"slow_falling", 0xF7F8E0},
    {"oozing", 0x99FFA3},
    {"infested", 0x8C9B8C},
    {"weaving", 0x786297},
    {"haste", 0xD9C043},
    {"mining_fatigue", 0x4A4217},
    {"nausea", 0x551D4A},
    {"blindness", 0x1F1F23},
    {"hunger", 0x587653},
    {"wither", 0x736156},
    {"health_boost", 0xF87D23},
    {"absorption", 0x2552A5},
    {"glowing", 0x94A061},
    {"levitation", 0xCEFFFF},
    {"unluck", 0xC0A44D},
    {"darkness", 0x292721},
    {"conduit_power", 0x1DC2D1},
    {"dolphins_grace", 0x88A3BE},
    {"bad_omen", 0x0B6138},
    {"hero_of_the_village", 0x44FF44},
    {"trial_omen", 0x16A6A6},
    {"raid_omen", 0xDE4058},
};

constexpr int kWindChargedColor = 0xBDC9FF;  // (not in the array above: its colour is not one this table knew from before)

}  // namespace

int mobEffectColor(std::string_view id) {
    if (id == "wind_charged") return kWindChargedColor;
    for (const EffectColor& e : kEffectColors) {
        if (e.id == id) return e.color;
    }
    return 0xFFFFFF;
}

// ---------------------------------------------------------------------------------------------------------------
// The potions of the game (Potions.bootstrap), each with the effects its bottle holds.

namespace {

MobEffectSpec effect(const char* id, int duration, int amplifier = 0) { return MobEffectSpec{id, duration, amplifier, true, 1.0f}; }

// The average of the effects' colours, which is what Potion.getColor works out for a bottle.
int averageColor(const std::vector<MobEffectSpec>& effects) {
    if (effects.empty()) return kWaterPotionColor;
    long long sum[3] = {0, 0, 0};
    for (const MobEffectSpec& e : effects) {
        const int rgb = mobEffectColor(e.id);
        sum[0] += (rgb >> 16) & 0xFF;
        sum[1] += (rgb >> 8) & 0xFF;
        sum[2] += rgb & 0xFF;
    }
    const long long n = static_cast<long long>(effects.size());
    return static_cast<int>(((sum[0] / n) << 16) | ((sum[1] / n) << 8) | (sum[2] / n));
}

struct PotionRecipe {
    std::string_view id;
    std::vector<MobEffectSpec> effects;
};

// Durations in ticks, as Potions.bootstrap writes them (a second is 20): 3600 is three minutes, 9600 eight, 1800 ninety
// seconds, and the "strong" ones half (or less, for poison and regeneration, whose 21.6 and 22.5 seconds are the 900 and
// 400/450 that a doubled effect makes).
const std::vector<PotionType>& buildPotionTypes() {
    static const std::vector<PotionType> kPotions = [] {
        const std::vector<PotionRecipe> recipes = {
            {"water", {}},
            {"mundane", {}},
            {"thick", {}},
            {"awkward", {}},
            {"night_vision", {effect("night_vision", 3600)}},
            {"long_night_vision", {effect("night_vision", 9600)}},
            {"invisibility", {effect("invisibility", 3600)}},
            {"long_invisibility", {effect("invisibility", 9600)}},
            {"leaping", {effect("jump_boost", 3600)}},
            {"long_leaping", {effect("jump_boost", 9600)}},
            {"strong_leaping", {effect("jump_boost", 1800, 1)}},
            {"fire_resistance", {effect("fire_resistance", 3600)}},
            {"long_fire_resistance", {effect("fire_resistance", 9600)}},
            {"swiftness", {effect("speed", 3600)}},
            {"long_swiftness", {effect("speed", 9600)}},
            {"strong_swiftness", {effect("speed", 1800, 1)}},
            {"slowness", {effect("slowness", 1800)}},
            {"long_slowness", {effect("slowness", 4800)}},
            {"strong_slowness", {effect("slowness", 800, 3)}},
            {"water_breathing", {effect("water_breathing", 3600)}},
            {"long_water_breathing", {effect("water_breathing", 9600)}},
            {"healing", {effect("instant_health", 1)}},
            {"strong_healing", {effect("instant_health", 1, 1)}},
            {"harming", {effect("instant_damage", 1)}},
            {"strong_harming", {effect("instant_damage", 1, 1)}},
            {"poison", {effect("poison", 900)}},
            {"long_poison", {effect("poison", 1800)}},
            {"strong_poison", {effect("poison", 432, 1)}},
            {"regeneration", {effect("regeneration", 900)}},
            {"long_regeneration", {effect("regeneration", 1800)}},
            {"strong_regeneration", {effect("regeneration", 450, 1)}},
            {"strength", {effect("strength", 3600)}},
            {"long_strength", {effect("strength", 9600)}},
            {"strong_strength", {effect("strength", 1800, 1)}},
            {"weakness", {effect("weakness", 1800)}},
            {"long_weakness", {effect("weakness", 4800)}},
            {"luck", {effect("luck", 6000)}},
            {"slow_falling", {effect("slow_falling", 1800)}},
            {"long_slow_falling", {effect("slow_falling", 4800)}},
            {"turtle_master", {effect("slowness", 400, 3), effect("resistance", 400, 2)}},
            {"long_turtle_master", {effect("slowness", 1200, 3), effect("resistance", 1200, 2)}},
            {"strong_turtle_master", {effect("slowness", 400, 5), effect("resistance", 400, 3)}},
            {"oozing", {effect("oozing", 3600)}},
            {"infested", {effect("infested", 3600)}},
            {"weaving", {effect("weaving", 3600)}},
            {"wind_charged", {effect("wind_charged", 3600)}},
        };
        std::vector<PotionType> out;
        out.reserve(recipes.size());
        for (const PotionRecipe& r : recipes) out.push_back(PotionType{r.id, r.effects, averageColor(r.effects)});
        return out;
    }();
    return kPotions;
}

}  // namespace

const PotionType* potionType(std::string_view id) {
    id = stripNamespace(id);
    const std::vector<PotionType>& all = buildPotionTypes();
    for (const PotionType& p : all) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

PotionContents makePotionContents(std::string_view id) {
    PotionContents out;
    if (const PotionType* p = potionType(id); p != nullptr) {
        out.type = std::string(p->id);
        out.effects = p->effects;
        out.color = p->color;
    }
    return out;
}

std::string_view potionBaseType(std::string_view id) {
    id = stripNamespace(id);
    for (const std::string_view prefix : {std::string_view("long_"), std::string_view("strong_")}) {
        if (id.substr(0, prefix.size()) == prefix) {
            // (only the length prefixes of a potion this table has: "stronghold"-like names are left alone)
            const std::string_view rest = id.substr(prefix.size());
            if (potionType(rest) != nullptr) return rest;
        }
    }
    return id;
}

std::string potionNameKey(std::string_view bottleItem, std::string_view id) {
    const std::string_view base = potionBaseType(id);
    return "item.minecraft." + std::string(bottleItem) + ".effect." + std::string(base);
}

std::string potionFromComponents(std::string_view components) {
    // The component as the game's SNBT or the creative inventory's text writes it: minecraft:potion_contents:{potion:"minecraft:strength"}.
    std::size_t at = components.find("potion_contents");
    if (at == std::string_view::npos) return std::string();
    at = components.find("potion", at + 16);
    if (at == std::string_view::npos) return std::string();
    at = components.find(':', at + 6);
    if (at == std::string_view::npos) return std::string();
    ++at;
    while (at < components.size() && (components[at] == ' ' || components[at] == '"' || components[at] == '\'')) ++at;
    std::size_t end = at;
    while (end < components.size() && (std::isalnum(static_cast<unsigned char>(components[end])) != 0 || components[end] == '_' || components[end] == ':' ||
                                       components[end] == '.' || components[end] == '-')) {
        ++end;
    }
    if (end == at) return std::string();
    return std::string(stripNamespace(components.substr(at, end - at)));
}

bool isPotionBottle(Item item) {
    const std::string& name = itemRegistry().item(item).name;
    return name == "potion" || name == "splash_potion" || name == "lingering_potion";
}

PotionContents potionOfStack(const ItemStack& stack) {
    if (stack.isEmpty() || !isPotionBottle(stack.item)) return PotionContents{};
    if (!stack.potion.isEmpty()) return stack.potion;
    // (a stack from a server or the creative inventory: the potion is only written in its components)
    return makePotionContents(potionFromComponents(stack.components));
}

// ---------------------------------------------------------------------------------------------------------------

const BrewingRecipe* findBrewing(const std::vector<BrewingRecipe>& recipes, Item bottle, std::string_view potion, Item reagent) {
    if (bottle == Item::Air || reagent == Item::Air) return nullptr;
    for (const BrewingRecipe& r : recipes) {
        if (r.input != bottle || r.inputPotion != potion) continue;
        if (std::binary_search(r.reagent.begin(), r.reagent.end(), itemId(reagent))) return &r;
    }
    return nullptr;
}

bool isBrewingIngredient(const std::vector<BrewingRecipe>& recipes, Item reagent) {
    if (reagent == Item::Air) return false;
    for (const BrewingRecipe& r : recipes) {
        if (std::binary_search(r.reagent.begin(), r.reagent.end(), itemId(reagent))) return true;
    }
    return false;
}

float splashScale(double distance) {
    if (distance >= kSplashRadius) return 0.0f;
    if (distance < 0.0) distance = 0.0;
    return static_cast<float>(1.0 - distance / kSplashRadius);
}

int splashDuration(int duration, double distance) {
    const float scale = splashScale(distance);
    if (scale <= 0.0f) return 0;
    const int ticks = static_cast<int>(static_cast<float>(duration) * scale + 0.5f);  // (the game's (int)(f * duration + 0.5))
    return ticks > kSplashMinTicks ? ticks : 0;
}

}  // namespace falcon
