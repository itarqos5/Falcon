#pragma once

#include "falcon/world/block_registry.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace falcon::worldgen {

class OverworldGenerator;

// What the game does to the rock after the terrain is shaped and its surface laid, and before the plants:
//
//  * The carvers (NoiseBasedChunkGenerator.applyCarvers): classic caves and the deeper "extra underground" caves, and canyons. These are the game's algorithms
//    (CaveWorldCarver, CanyonWorldCarver, WorldCarver.carveEllipsoid) with the game's own random numbers (LegacyRandomSource, setLargeFeatureSeed) and the settings
//    of data/minecraft/worldgen/carver/*.json (NOT yet checked against what the real game cuts for a seed): every chunk replays the carvers of the 17 x 17 chunks round it and keeps what reaches into itself, so caves cross
//    chunk borders without a seam. Not the game's: the fluid in a cave. The game asks its aquifers; here a cave is lava below y -56, water under an ocean (below sea
//    level, in a column that has water above) and air otherwise.
//
// The ores are NOT here any more: they are the game's own placed features (minecraft:ore / minecraft:scattered_ore, their
// targets, sizes, heights and discard chance), run by world/features.cpp in the game's decoration loop with the game's
// seeded random (UNDERGROUND_ORES and UNDERGROUND_DECORATION). This class is the carvers only.
class Underground {
public:
    Underground(const BlockRegistry& registry, std::int64_t seed);
    ~Underground();
    Underground(const Underground&) = delete;
    Underground& operator=(const Underground&) = delete;

    // Thread-safe: the workers that make chunks call it at the same time (they share the plans of the carvers, see SourcePlan in the .cpp).
    // `blocks` is the chunk as the generator holds it while it works: index (y - minY) + 384 * (x + 16 * z), x and z local to the chunk, minY -64.
    // (`generator` is kept for the call sites that pass it; the carvers no longer read it.)
    void apply(std::vector<Block>& blocks, int chunkX, int chunkZ, const OverworldGenerator& generator) const;

    static constexpr int kMinY = -64;
    static constexpr int kHeight = 384;

private:
    struct Context;
    struct SourcePlan;  // the walks of the carvers that start in one chunk, made once and shared by the chunks they reach into
    class PlanCache;
    [[nodiscard]] std::shared_ptr<const SourcePlan> planFor(int sourceX, int sourceZ) const;
    [[nodiscard]] std::shared_ptr<const SourcePlan> makePlan(int sourceX, int sourceZ) const;
    template <class Skip>
    void carveEllipsoid(Context& c, double x, double y, double z, double hr, double vr, const Skip& skip) const;
    void carve(Context& c, int sourceX, int sourceZ) const;

    const BlockRegistry& registry_;
    std::int64_t seed_;
    std::vector<std::uint8_t> carvable_;     // by block (not state): the carvers may replace it
    std::vector<std::uint8_t> surfaceKind_;  // by block: 1 grass block, 2 mycelium (the soil that shows at the top of the world)
    struct Blocks {
        Block lava, water, grass, mycelium, dirt;  // (the blocks the carvers leave behind; carvable_ names the rest)
    } b_;
    std::unique_ptr<PlanCache> plans_;  // (shared by the threads; what it holds is a pure function of the seed and the chunk)
};

}  // namespace falcon::worldgen
