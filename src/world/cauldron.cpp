#include "falcon/world/cauldron.hpp"

#include <algorithm>
#include <cstdlib>
#include <string_view>

namespace falcon::cauldron {
namespace {

// The level a bucket fills a cauldron to: a bucket holds a cauldron's whole three levels, as the game's own fillBucket does with the
// block's full state.
constexpr int kBucketLevel = kMaxLevel;

int clampLevel(int level) { return std::clamp(level, 0, kMaxLevel); }

}  // namespace

Contents contentsOf(const BlockRegistry& registry, Block b) {
    const std::string& name = registry.type(b).name;
    Contents out;
    if (name == "water_cauldron") out.fill = Fill::Water;
    else if (name == "lava_cauldron") out.fill = Fill::Lava;
    else if (name == "powder_snow_cauldron") out.fill = Fill::PowderSnow;
    if (out.fill == Fill::Water || out.fill == Fill::PowderSnow) {
        const std::string_view level = registry.get(b, "level");
        out.level = clampLevel(level.empty() ? 1 : std::atoi(std::string(level).c_str()));
        if (out.level <= 0) out = Contents{};  // (a level of zero is not a state the game has: it is an empty cauldron)
    }
    return out;
}

bool isCauldron(const BlockRegistry& registry, Block b) {
    const std::string& name = registry.type(b).name;
    return name == "cauldron" || name == "water_cauldron" || name == "lava_cauldron" || name == "powder_snow_cauldron";
}

Block stateOf(const BlockRegistry& registry, Contents contents) {
    const char* name = contents.fill == Fill::Water        ? "water_cauldron"
                       : contents.fill == Fill::Lava       ? "lava_cauldron"
                       : contents.fill == Fill::PowderSnow ? "powder_snow_cauldron"
                                                           : "cauldron";
    const auto block = registry.find(name);
    if (!block) return Block::Air;
    if (contents.fill != Fill::Water && contents.fill != Fill::PowderSnow) return *block;
    const int level = std::clamp(contents.level, 1, kMaxLevel);
    return registry.with(*block, "level", std::to_string(level));
}

// CauldronInteraction.bootStrap's four maps, as the item in the hand finds them.
Interaction interact(Contents contents, const std::string& heldItem) {
    Interaction out;
    out.contents = contents;
    if (heldItem.empty()) return out;
    switch (contents.fill) {
        case Fill::Empty:
            if (heldItem == "water_bucket") {
                out.handled = true;
                out.contents = {Fill::Water, kBucketLevel};
                out.give = "bucket";
                out.sound = "item.bucket.empty";
            } else if (heldItem == "lava_bucket") {
                out.handled = true;
                out.contents = {Fill::Lava, 0};
                out.give = "bucket";
                out.sound = "item.bucket.empty_lava";
            } else if (heldItem == "powder_snow_bucket") {
                out.handled = true;
                out.contents = {Fill::PowderSnow, kBucketLevel};
                out.give = "bucket";
                out.sound = "item.bucket.empty_powder_snow";
            }
            return out;
        case Fill::Water: {
            const int level = clampLevel(contents.level);
            // The bucket takes a level, and the cauldron is empty once the last one goes.
            if (heldItem == "bucket") {
                out.handled = true;
                out.contents = level > 1 ? Contents{Fill::Water, level - 1} : Contents{};
                out.give = "water_bucket";
                out.sound = "item.bucket.fill";
            } else if (heldItem == "glass_bottle") {
                out.handled = true;
                out.contents = level > 1 ? Contents{Fill::Water, level - 1} : Contents{};
                out.give = "potion";  // (a bottle of water, which the caller pours in)
                out.sound = "item.bottle.fill";
            } else if (heldItem == "water_bucket" && level < kMaxLevel) {
                out.handled = true;  // (a bucket tops a cauldron up, as EMPTY's own fill entry would)
                out.contents = {Fill::Water, kMaxLevel};
                out.give = "bucket";
                out.sound = "item.bucket.empty";
            }
            return out;
        }
        case Fill::Lava:
            if (heldItem == "bucket") {
                out.handled = true;
                out.contents = Contents{};
                out.give = "lava_bucket";
                out.sound = "item.bucket.fill_lava";
            }
            return out;
        case Fill::PowderSnow:
            if (heldItem == "bucket") {
                out.handled = true;
                out.contents = Contents{};
                out.give = "powder_snow_bucket";
                out.sound = "item.bucket.fill_powder_snow";
            }
            return out;
    }
    return out;
}

Contents precipitationStep(Contents contents, weather::Precipitation falls) {
    if (falls == weather::Precipitation::Rain) {
        // CauldronBlock.handlePrecipitation: rain on an empty cauldron makes it a water one at the first level.
        if (contents.fill == Fill::Empty) return Contents{Fill::Water, 1};
        if (contents.fill == Fill::Water && contents.level < kMaxLevel) contents.level = clampLevel(contents.level) + 1;
    } else if (falls == weather::Precipitation::Snow) {
        // (the data gives the water cauldron RAIN as its precipitationType and the powder snow one SNOW: a snowfall fills the
        // second a level at a time, and an empty cauldron it lands on becomes a powder snow one)
        if (contents.fill == Fill::Empty) return Contents{Fill::PowderSnow, 1};
        if (contents.fill == Fill::PowderSnow && contents.level < kMaxLevel) contents.level = clampLevel(contents.level) + 1;
    }
    return contents;
}

}  // namespace falcon::cauldron
