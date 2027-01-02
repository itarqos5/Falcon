#pragma once

#include "falcon/world/chunk.hpp"
#include "falcon/world/day_cycle.hpp"

#include <algorithm>
#include <array>

namespace falcon {

// DifficultyInstance (net/minecraft/world/DifficultyInstance): the difficulty of one place. It is the world's difficulty (0 peaceful, 1 easy,
// 2 normal, 3 hard: Difficulty.getId) scaled by how long the world has run (the overworld clock), how long the chunk of the place has been lived
// in, and the phase of the moon. The mobs that are spawned, and the ones that hit, are rolled against it (getSpecialMultiplier and
// getEffectiveDifficulty), so the same world is harder in a chunk a player has lived in for an hour than in a new one.
class DifficultyInstance {
public:
    DifficultyInstance(int difficulty, long long overworldTime, long long inhabitedTime, float moonBrightness)
        : difficulty_(difficulty), effective_(calculate(difficulty, overworldTime, inhabitedTime, moonBrightness)) {}

    [[nodiscard]] int difficulty() const { return difficulty_; }
    [[nodiscard]] float effectiveDifficulty() const { return effective_; }
    // Difficulty.HARD.ordinal() is 3.
    [[nodiscard]] bool isHard() const { return effective_ >= 3.0f; }
    [[nodiscard]] bool isHarderThan(float required) const { return effective_ > required; }
    // Nothing on Peaceful, then rising from 0 to 1 between an effective difficulty of 2 and 4.
    [[nodiscard]] float specialMultiplier() const {
        if (effective_ < 2.0f) return 0.0f;
        return effective_ > 4.0f ? 1.0f : (effective_ - 2.0f) / 2.0f;
    }

    // DimensionType.MOON_BRIGHTNESS_PER_PHASE, indexed by the moon phase (0 full moon .. 4 new moon).
    static constexpr std::array<float, 8> kMoonBrightness = {1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};

private:
    // DifficultyInstance.calculateDifficulty, in the game's float arithmetic.
    static float calculate(int difficulty, long long totalGameTime, long long localGameTime, float moonBrightness) {
        if (difficulty <= 0) return 0.0f;
        const bool isHardWorld = difficulty >= 3;
        float scale = 0.75f;
        const float globalScale = std::clamp((static_cast<float>(totalGameTime) + -72000.0f) / 1440000.0f, 0.0f, 1.0f) * 0.25f;
        scale += globalScale;
        float localScale = 0.0f;
        localScale += std::clamp(static_cast<float>(localGameTime) / 3600000.0f, 0.0f, 1.0f) * (isHardWorld ? 1.0f : 0.75f);
        localScale += std::clamp(moonBrightness * 0.25f, 0.0f, globalScale);
        if (difficulty == 1) localScale *= 0.5f;  // Easy halves what the time adds
        scale += localScale;
        return static_cast<float>(difficulty) * scale;
    }

    int difficulty_;
    float effective_;
};

// ServerLevel.getCurrentDifficultyAt for the block column (x, z) of a dimension: the world's difficulty, the overworld clock, the inhabited time of
// the chunk the column stands in (none: 0) and the moon. The Nether and the End set no moon phase, so the game reads them as a full moon.
// `inhabited` is the dimension's map (null: no chunk has been lived in).
[[nodiscard]] inline DifficultyInstance difficultyAt(int difficulty, long long overworldTime, int dimension, const InhabitedTimes* inhabited, int x, int z) {
    long long lived = 0;
    if (inhabited != nullptr) {
        const auto it = inhabited->find(ChunkPos{chunkOf(x), chunkOf(z)});
        if (it != inhabited->end()) lived = it->second;
    }
    const float moon = dimension == 0 ? DifficultyInstance::kMoonBrightness[static_cast<std::size_t>(daycycle::moonPhase(overworldTime))] : 1.0f;
    return DifficultyInstance(difficulty, overworldTime, lived, moon);
}

}  // namespace falcon
