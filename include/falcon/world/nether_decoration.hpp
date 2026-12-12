#pragma once

// What the Nether and the End have on top of their generated terrain. The Nether's ores are the game's own placed features
// (world/features.hpp: only the minecraft:ore / minecraft:scattered_ore features of the nether biomes, with the game's
// seeds, so quartz, gold, magma, blackstone, soul sand, gravel and ancient debris are where a seed puts them); the rest is
// Falcon's own approximation of the game's features for the two dimensions (like world/decoration.hpp is for the Overworld).
// The Nether: glowstone hanging from the ceiling, fire and mushrooms on the floor, roots, fungi and vines in the two forests,
// and columns of basalt in the deltas. The End: the ten obsidian pillars round the main island, two of them in iron cages.
// Everything is decided from the seed and the chunk, so a chunk looks the same whenever it is made, and each chunk only
// writes inside itself.
//
// The dimensions' structures go on last, as the Overworld's do (world/structures.hpp): the nether fortress on its grid in the Nether, the
// end city and its ship in the End, each one placed by the game's own structure_set and biomes.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace falcon {

// The ten pillars of the End: where each stands, how wide and how tall, and whether it is in a cage (EndSpikeFeature.SpikeCacheLoader).
struct EndSpike {
    int centerX = 0, centerZ = 0, radius = 2, height = 76;
    bool guarded = false;
};
[[nodiscard]] std::array<EndSpike, 10> endSpikes(std::int64_t seed);

class NetherDecorator {
public:
    // `dimension` is 1 for the Nether and 2 for the End; `dataRoot` is the folder that holds the game's `data/` (the structures of the
    // dimension are placed from its structure sets, as the Overworld's are).
    NetherDecorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension, std::filesystem::path dataRoot = {});
    void decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const;

private:
    struct Blocks {
        Block air, netherrack, glowstone, fire, soulFire, brownMushroom, redMushroom, crimsonRoots, warpedRoots, crimsonFungus, warpedFungus, sprouts, crimsonStem,
            warpedStem, wartBlock, warpedWartBlock, shroomlight, weepingVines, twistingVines, basalt, crimsonNylium, warpedNylium, soulSand, soulSoil, lava, obsidian, bedrock, ironBars, endStone,
            chorusPlant, chorusFlower;
    };
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_;
    int dimension_;
    Blocks b_{};
    std::array<EndSpike, 10> spikes_{};
    std::shared_ptr<const Features> features_;  // the Nether's own placed features (its ores), read from the game's data
    Structures structures_;  // the dimension's own buildings (the fortress, the end city), placed after its features
};

}  // namespace falcon
