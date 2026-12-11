#pragma once

// Powder snow, as a thing a body can be in: an entity that walks into it sinks (the block has no collision shape of its own: the game's
// collision data says so, so the player's own fall takes them in), starts freezing, and is hurt once it has been in it long enough. The
// numbers are Entity.freezeTime's: 140 ticks (seven seconds) in the snow is frozen, and from then on a point of damage every 40 ticks (two
// seconds); out of it the cold runs off twice as fast as it built. The rules are numbers only, so they are tested without a world
// (tests/test_logic_world_details.cpp); GameSession::tickFreezing() is where they reach the player.
//
// The two exceptions the game has: the boots in #minecraft:freeze_immune_wearables (the leather ones) let their wearer walk on top of powder
// snow instead of sinking, and keep the cold off them; and powder snow puts a burning body out (PowderSnowBlock.entityInside's clearFire).

#include <string>

namespace falcon::powdersnow {

// Entity: the ticks of cold that make a body frozen (seven seconds in the snow).
inline constexpr int kFreezeTicks = 140;
// The ticks between two points of freeze damage once it is frozen (two seconds).
inline constexpr int kDamageInterval = 40;
// How much the cold runs off a tick out of the snow (it builds one at a time and goes two at a time).
inline constexpr int kThawPerTick = 2;

// One tick of the cold: the time frozen afterwards. Inside powder snow, a body that can freeze takes one on; anything else
// lets the cold run off. `canFreeze` is false for a spectator and for a body in the boots of #minecraft:freeze_immune_wearables.
[[nodiscard]] int freezeStep(int freezeTime, bool inPowderSnow, bool canFreeze);
// Entity.isFullyFrozen.
[[nodiscard]] bool frozen(int freezeTime);
// The damage a frozen body takes this tick: from the moment it is frozen, a point every kDamageInterval ticks.
[[nodiscard]] bool freezeHurts(int freezeTime, long long tick);
// PowderSnowBlock.canEntityWalkOnPowderSnow: the boots of the freeze immune tag. `feet` is the item in the feet slot ("" for none).
[[nodiscard]] bool freezeImmuneBoots(const std::string& feet);

}  // namespace falcon::powdersnow
