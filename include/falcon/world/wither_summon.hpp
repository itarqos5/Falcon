#pragma once

#include "falcon/world/chunk.hpp"

#include <array>

namespace falcon {

// WitherSkullBlock.checkSpawn: three wither skeleton skulls on a T of soul sand or soul soil, with air either side of its foot.
struct WitherPattern {
    std::array<std::array<int, 3>, 7> cells{};  // the blocks the wither is made of
    double x = 0.0, y = 0.0, z = 0.0;           // where it rises
    float yaw = 0.0f;
};

// Whether the skull just put at (x, y, z) completes the pattern.
[[nodiscard]] bool findWitherPattern(const Level& level, int x, int y, int z, WitherPattern& out);

// CarvedPumpkinBlock.trySpawnGolem: a pumpkin head over two blocks of snow, or over a T of iron blocks with air either side of its
// head and its foot.
struct GolemPattern {
    const char* species = nullptr;              // "snow_golem" or "iron_golem"
    std::array<std::array<int, 3>, 5> cells{};  // the blocks it is made of
    int count = 0;
    // A copper golem (CarvedPumpkinBlock.getWeatherStateFromPattern): the weathering stage of its copper, 0 copper block to 3 oxidized, and the copper
    // cell (cells[1]) becomes a copper chest afterwards. -1 for the other golems.
    int copperStage = -1;
    double x = 0.0, y = 0.0, z = 0.0;  // where it stands
};

// Whether the pumpkin just put at (x, y, z) completes one.
[[nodiscard]] bool findGolemPattern(const Level& level, int x, int y, int z, GolemPattern& out);

// WitherSkullBlock.canSpawnMob: the wither's base (soul blocks in a T with air at its feet) stands with its head in (x, y, z). The skull
// is not there yet: its cell is not read.
[[nodiscard]] bool witherBaseAt(const Level& level, int x, int y, int z);

}  // namespace falcon
