#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace falcon {

// Buildings on the generated terrain: the Overworld's structures, drawn one by one in code.
//
// Where a structure stands is the game's own rule: every structure's `structure_set` file gives the spacing, separation,
// frequency and salt of the grid it sits on, and its biome tag gives the biomes it may stand in, so a world has about as
// many of them as the game's does and in the same kinds of place (a witch hut in a swamp, a monument under a deep ocean).
// Deterministic: the same seed always puts the same buildings in the same spots.
//
// The villages are not drawn in code any more: they are assembled from the game's own structure templates, its template
// pools, its processors and its jigsaw connectors (worldgen/structure_jigsaw.hpp), so a village here is the village the game
// builds. The other kinds below are still this client's own approximations of their shape: their placement is the game's,
// their geometry is not yet.
//
// What is here: desert pyramid, igloo, the five villages, witch hut (swamp hut), pillager outpost, desert well, ruined portal (its
// land variants), woodland mansion, jungle pyramid, trail ruins, abandoned camp, mineshaft, monster room (dungeon), ocean monument,
// shipwreck (and the beached one), the ocean ruins and buried treasure.
// What is NOT: the Nether's and the End's (fortress, bastion, end city, nether fossil, ancient city, trial chambers), which need the
// other dimensions' terrain here, and the stronghold, which the game places on rings around the world's middle rather than on a grid.
//
// The inside of a building is bare: a chest placed here is empty, because the game's loot tables are not read yet.
class Structures {
public:
    Structures(std::filesystem::path dataRoot, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed);

    // The blocks of every structure whose middle falls in this chunk. Applied after the decoration, so a building clears the grass
    // and trees where it stands.
    void decorate(Chunk& chunk, int chunkX, int chunkZ) const;

    // The kinds that were read from the data, for the log and the tests ("desert_pyramid", "village_plains").
    [[nodiscard]] const std::vector<std::string>& kinds() const { return kindNames_; }

private:
    // One block of a building, in the chunk's own coordinates.
    struct Edit {
        std::uint8_t x, z;
        std::int16_t y;
        Block block;
        bool air;  // a hole: only where there is something to take away
    };

    // How a building meets the ground: on dry land, on the floor of the sea, buried in the stone, or on a shore.
    enum class Anchor { Surface, SeaFloor, Underground, Beach };

    struct Kind;

    // What a building writes through: blocks by the offset from the middle of its footprint, and the ground of a column.
    struct Placer {
        const Structures& self;
        Chunk& chunk;
        int chunkX, chunkZ;
        int ox, oy, oz;  // the middle of the footprint, at the ground level the building stands on
        std::vector<Edit> edits;
        // The building's own dice, seeded from the seed and the place, so every chunk that draws a part of the same building
        // draws the same building (a chunk only keeps the edits that fall inside it).
        std::uint64_t rng = 1;

        [[nodiscard]] int groundAt(int lx, int lz) const { return self.generator_.surfaceHeightAt(ox + lx, oz + lz); }
        [[nodiscard]] bool biomeIs(int lx, int lz, const std::string& name) const;
        void put(int lx, int ly, int lz, Block block) const;
        void clear(int lx, int ly, int lz) const;
        void box(int x0, int y0, int z0, int x1, int y1, int z1, Block block) const;
        void hollow(int x0, int y0, int z0, int x1, int y1, int z1) const;
        // A post from `ly` down to the ground, so what stands on legs reaches the ground whatever the ground is doing.
        void post(int lx, int ly, int lz, Block block, int stopAboveGround = 0) const;
        // Writes into the chunk's sections, once, when the whole building is drawn.
        void apply();

        [[nodiscard]] int nextInt(int bound);
        [[nodiscard]] float nextFloat();
        [[nodiscard]] bool chance(float p) { return nextFloat() < p; }
    };

    struct Kind {
        std::string name;  // the game's structure id, "desert_pyramid"
        std::vector<std::string> biomes;  // fully qualified, from tags/worldgen/biome/has_structure/<tag>
        std::vector<bool> allowed;        // the same biomes as a mark per biome id, so a site is tested by one lookup
        Anchor anchor = Anchor::Surface;
        int radius = 8;  // how far it reaches from the middle: the chunk margin and the corners the biome is asked about
        std::function<void(const Structures&, Placer&)> build;
    };

    // A structure set: one grid of places, shared by the kinds that may stand on it (the game picks one of them by biome).
    struct Group {
        std::string set;  // "villages"
        std::uint64_t salt = 0;
        int spacing = 32, separation = 8;
        float frequency = 1.0f;  // the share of the grid's places that hold anything at all (0.2 for an outpost, 0.004 for a mineshaft)
        std::vector<Kind> kinds;
    };

    // ---- the buildings (structure_buildings.cpp) ----
    void pyramid(Placer& at) const;
    void igloo(Placer& at) const;
    void village(Placer& at, const std::string& variant) const;
    // The village from the game's own structure templates (worldgen/structure_jigsaw.hpp); false when the data set has no
    // templates, and the hand-made village below is drawn instead.
    bool villageFromTemplates(Placer& at, const std::string& variant) const;
    void villageApproximation(Placer& at, const std::string& variant) const;
    void swampHut(Placer& at) const;
    void pillagerOutpost(Placer& at) const;
    void desertWell(Placer& at) const;
    void ruinedPortal(Placer& at, const std::string& variant) const;
    void mansion(Placer& at) const;
    void junglePyramid(Placer& at) const;
    void trailRuins(Placer& at) const;
    void abandonedCamp(Placer& at) const;
    void mineshaft(Placer& at) const;
    void monsterRoom(Placer& at) const;
    void monument(Placer& at) const;
    void shipwreck(Placer& at, bool beached) const;
    void oceanRuin(Placer& at, bool warm) const;
    void buriedTreasure(Placer& at) const;

    [[nodiscard]] std::vector<std::string> readBiomes(const std::string& structure) const;
    [[nodiscard]] bool readSet(Group& group) const;
    // One layer of a roof: the edge of the rectangle is `stair` turned outward (its low step pointing away from the middle) and
    // everything inside it is `fill`.
    void roofEdge(Placer& at, int x0, int z0, int x1, int z1, int y, const char* stair, Block fill) const;

    std::filesystem::path root_;
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_ = 0;
    std::vector<Group> groups_;
    std::vector<std::string> kindNames_;
};

}  // namespace falcon
