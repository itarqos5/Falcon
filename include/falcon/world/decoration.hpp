#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/lod_surface.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>

namespace falcon {

class Features;

// What grows on the generated terrain, by biome: the game's own placed features (world/features.hpp), then the buildings.
//
// This used to be this client's own approximation of the decoration (position-hashed trees and patches chosen by biome).
// It is now a port of ChunkGenerator.addVanillaDecorations: the same features, in the same steps, at the same positions,
// because a seed and a chunk decide every tree's place. The LODs still draw a forest of their own from the biome's tree
// counts (worldgen/lod_trees.hpp), which is an approximation of these trees at distance, not their positions.
class Decorator {
public:
    // `dataRoot` is the folder that holds data/minecraft/worldgen (empty: taken from the generator).
    Decorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, std::filesystem::path dataRoot = {});

    // What a biome grows, for the far levels of detail: how many trees a chunk of it has, the kind of the commonest
    // (0 none, 1 oak, 2 birch, 3 spruce, 4 acacia, 5 jungle, 6 cherry, 7 dark oak) and how tall such a tree usually is.
    [[nodiscard]] worldgen::LodTrees treeFacts(worldgen::BiomeId biome) const;

    // Decorates a freshly generated chunk (before it is shared with other threads).
    void decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const;

    // The feature table, for the probe tool (null when the game's data was not there).
    [[nodiscard]] const Features* features() const { return features_.get(); }

private:
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_;
    Structures structures_;              // the buildings on the ground (after the plants, so they clear them)
    std::shared_ptr<const Features> features_;
};

}  // namespace falcon
