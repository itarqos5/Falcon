#pragma once

// A cauldron's contents and what an item in the hand does to them (26.3): AbstractCauldronBlock and its four blocks (the plain
// cauldron, water_cauldron and powder_snow_cauldron with their `level` of 1 to 3, and lava_cauldron), the CauldronInteraction
// table of what a bucket or a bottle does, and the rain and the snow that fill one from the sky (AbstractCauldronBlock
// .handlePrecipitation). The rules are names and numbers only, so each is tested without a world (tests/test_logic_world_details.cpp);
// turning a Contents into a block state is the one place that needs the block registry.
//
// The game keeps the interaction table in code (CauldronInteraction.bootStrap), not in the data files, and the 26.3 classes are not
// on this PC to read it from: the entries below are the ones the wiki and the game's own behaviour name — a bucket of water, of lava
// or of powder snow fills an empty cauldron; an empty bucket takes one level of water, or the whole of the lava or the powder snow;
// a glass bottle takes one level of water. Everything else (a potion poured in, a dye, washing a leather tunic, a water bottle on a
// lava cauldron) is not an interaction here.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/weather.hpp"

#include <string>

namespace falcon::cauldron {

// LayeredCauldronBlock.MAX_LEVEL: a cauldron of water or of powder snow holds three levels.
inline constexpr int kMaxLevel = 3;

// What a cauldron holds. `level` counts only for Water and PowderSnow (1..3); the plain cauldron and the lava one have none.
enum class Fill : std::uint8_t { Empty, Water, Lava, PowderSnow };

struct Contents {
    Fill fill = Fill::Empty;
    int level = 0;

    [[nodiscard]] bool operator==(const Contents& other) const { return fill == other.fill && level == other.level; }
};

// The contents of a cauldron block (AbstractCauldronBlock), from its name and its `level` property. A block that is not a cauldron
// reads as an empty cauldron, which is why contentsOf() is asked only of one.
[[nodiscard]] Contents contentsOf(const BlockRegistry& registry, Block b);
// Whether the block is one of the four cauldrons at all (contentsOf() alone cannot tell an empty cauldron from a stone block).
[[nodiscard]] bool isCauldron(const BlockRegistry& registry, Block b);
// The block state those contents are, with `level` set (Block::Air when the game's files do not have that cauldron).
[[nodiscard]] Block stateOf(const BlockRegistry& registry, Contents contents);

// What a right click with an item does to a cauldron (CauldronInteraction.interact).
struct Interaction {
    bool handled = false;      // the cauldron took the click: the item is not used for anything else
    Contents contents;         // what it holds afterwards
    // The item the hand holds afterwards: "bucket", "water_bucket", "lava_bucket", "powder_snow_bucket" or "potion" (a bottle of
    // water). Empty: the hand keeps what it had.
    std::string give;
    std::string sound;         // the sound event (item.bucket.empty, item.bucket.fill, item.bottle.fill ...)
};
[[nodiscard]] Interaction interact(Contents contents, const std::string& heldItem);

// AbstractCauldronBlock.handlePrecipitation: what falling rain or snow does to a cauldron. The rain fills a water cauldron a level
// (up to kMaxLevel); a snowfall fills a powder snow cauldron a level, and an empty cauldron it lands on becomes a powder snow one with
// its first level (the data gives the water cauldron RAIN as its precipitationType and the powder snow one SNOW). Nothing else changes.
[[nodiscard]] Contents precipitationStep(Contents contents, weather::Precipitation falls);

}  // namespace falcon::cauldron
