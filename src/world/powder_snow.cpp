#include "falcon/world/powder_snow.hpp"

#include <algorithm>

namespace falcon::powdersnow {

int freezeStep(int freezeTime, bool inPowderSnow, bool canFreeze) {
    freezeTime = std::max(freezeTime, 0);
    if (!inPowderSnow || !canFreeze) return std::max(0, freezeTime - kThawPerTick);
    // (the cold does not build past a body that is already frozen: the damage comes from the tick count, not from it growing)
    return std::min(freezeTime + 1, kFreezeTicks);
}

bool frozen(int freezeTime) { return freezeTime >= kFreezeTicks; }

bool freezeHurts(int freezeTime, long long tick) { return frozen(freezeTime) && tick % kDamageInterval == 0; }

bool freezeImmuneBoots(const std::string& feet) { return feet == "leather_boots"; }  // (#minecraft:freeze_immune_wearables holds the one pair)

}  // namespace falcon::powdersnow
