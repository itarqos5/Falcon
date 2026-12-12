#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace falcon {

// Buildings on the generated terrain: the game's structures, drawn one by one in code.
//
// Where a structure stands is the game's own rule: every structure's `structure_set` file gives the spacing, separation,
// frequency and salt of the grid it sits on, and its biome tag gives the biomes it may stand in, so a world has about as
// many of them as the game's does and in the same kinds of place (a witch hut in a swamp, a monument under a deep ocean).
// The stronghold is the one structure that is not on a grid: it stands on the game's rings (ConcentricRingsStructurePlacement:
// 128 strongholds round the world's middle, three to a ring, each ring further out). Deterministic: the same seed always puts
// the same buildings in the same spots.
//
// The villages are not drawn in code any more: they are assembled from the game's own structure templates, its template
// pools, its processors and its jigsaw connectors (worldgen/structure_jigsaw.hpp), so a village here is the village the game
// builds. The end city is made of the game's own templates too (structure/end_city/*.nbt), stacked by this client's own rule
// because the game assembles it in code (EndCityPieces) and not through a template pool. Everything else below is this
// client's own approximation of its shape: the placement is the game's, the geometry is not.
//
// What is here: desert pyramid, igloo, the five villages, swamp hut (swamp hut), pillager outpost, desert well, ruined portal (its
// land variants), woodland mansion, jungle pyramid, trail ruins, abandoned camp, mineshaft, monster room (dungeon), ocean monument,
// shipwreck (and the beached one), the ocean ruins and buried treasure (the Overworld); the stronghold (the Overworld, on its rings);
// the nether fortress (the Nether); the end city and its ship (the End).
// What is NOT: bastions, ancient cities, trial chambers, nether fossils, and the Nether's and the End's ruins.
//
// The inside of a building is bare: a chest placed here is empty, because the game's loot tables are not read yet.
class Structures {
public:
    // `dimension` is 0 for the Overworld, 1 for the Nether and 2 for the End: each one has its own generator (so its own biomes)
    // and its own set of structures, and a building is only ever placed in the dimension it belongs to.
    Structures(std::filesystem::path dataRoot, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension = 0);

    // The blocks of every structure whose middle falls in this chunk. Applied after the decoration, so a building clears the grass
    // and trees where it stands.
    void decorate(Chunk& chunk, int chunkX, int chunkZ) const;

    // The kinds that were read from the data, for the log and the tests ("desert_pyramid", "village_plains", "stronghold").
    [[nodiscard]] const std::vector<std::string>& kinds() const { return kindNames_; }

private:
    // One block of a building, in the chunk's own coordinates.
    struct Edit {
        std::uint8_t x, z;
        std::int16_t y;
        Block block;
        bool air;  // a hole: only where there is something to take away
    };

    // How a building meets the ground: on dry land, on the floor of the sea, buried in the stone, on a shore, in the open middle of
    // the Nether (the fortress stands at a fixed height there) or on the ground of one of the End's outer islands.
    enum class Anchor { Surface, SeaFloor, Underground, Beach, Nether, EndIsland };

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
        // Whether a part of the building that covers this local box reaches into the chunk being drawn. A big building (a
        // stronghold, an end city) asks before it draws a room, so a chunk pays for the rooms it holds and not for all of them.
        [[nodiscard]] bool touches(int lx0, int lz0, int lx1, int lz1) const;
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
        // How far out the biome is asked about. A building that has to stand on dry land asks at the corners of its own footprint
        // (a village must not straddle a border into the sea); the two dimensions' buildings are large and stand on ground that is
        // broken up anyway (the Nether's lava sea, the End's islands), so they ask nearer their middle.
        int biomeRadius = 8;
        // The share of its set's roll this structure takes. One set can hold several structures and the game picks between them
        // by weight (the Nether's `nether_complexes` holds fortresses at 2 and bastions at 3): the kinds drawn here take their
        // weight's share of a place, so a world has the game's number of fortresses even though no bastion is drawn.
        float share = 1.0f;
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

    // The stronghold's set is not a grid at all (ConcentricRingsStructurePlacement): `count` strongholds on rings round the
    // world's middle, `spread` to a ring, the first ring `4 * distance` chunks out and every ring after it `6 * distance`
    // chunks further, each one jittered, and each one moved to the nearest place whose biome the game prefers.
    struct Rings {
        int count = 0;
        int distance = 32;
        int spread = 3;
        std::uint64_t salt = 0;
        std::vector<bool> preferred;  // the preferred_biomes tag, as a mark per biome id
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

    // ---- the structures of the dimensions (structure_stronghold.cpp, structure_nether_end.cpp) ----
    // A stronghold: a spiral stair up to the surface, stone-brick corridors and rooms off it, and the end portal room with its twelve
    // frames. Its rooms are the game's set of rooms in the game's materials; the layout is this client's own (StrongholdPieces is code,
    // and its bytecode was not at hand).
    void stronghold(Placer& at) const;
    // The nether fortress: two bridges of nether bricks crossing over the lava sea, the rooms at their ends and the blaze spawner in
    // one of them. An approximation of NetherFortressPieces, not a port (see the note in its file and in docs/GAMEPLAY.md).
    void fortress(Placer& at) const;
    // The end city: the game's own templates (structure/end_city/*.nbt) stacked into a tower, the bridges out of it, and the ship at
    // the end of one of them. The pieces are the game's; the assembly is this client's reading of EndCityPieces.
    void endCity(Placer& at) const;
    // One of the game's templates, its corner at (dx, dy, dz) from the middle of the building, turned `rotation` quarter turns,
    // with the air the template lists cleared as well. Its size is left in `size`. False when the data set has no such file.
    bool placeTemplate(Placer& at, const char* name, int dx, int dy, int dz, int rotation, std::array<int, 3>& size) const;

    [[nodiscard]] std::vector<std::string> readBiomes(const std::string& structure) const;
    [[nodiscard]] bool readSet(Group& group) const;
    // The stronghold's rings, read from `structure_set/strongholds.json`; false when there is no such file or it is not a ring.
    [[nodiscard]] bool readRings(Rings& rings) const;
    // The strongholds of this seed, put on their rings. Called once, from the constructor.
    void placeStrongholds();
    // The share of `set`'s dice a kind takes, by the weights in the set's file (1.0 when the set names only one structure).
    [[nodiscard]] float shareOf(const std::string& set, const std::string& structure) const;
    // The blocks of the strongholds whose middle falls in this chunk.
    void decorateStrongholds(Chunk& chunk, int chunkX, int chunkZ) const;
    // One layer of a roof: the edge of the rectangle is `stair` turned outward (its low step pointing away from the middle) and
    // everything inside it is `fill`.
    void roofEdge(Placer& at, int x0, int z0, int x1, int z1, int y, const char* stair, Block fill) const;

    std::filesystem::path root_;
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_ = 0;
    int dimension_ = 0;
    std::vector<Group> groups_;
    std::vector<std::string> kindNames_;
    Rings rings_;                       // (count 0: the stronghold is not placed)
    std::vector<std::array<int, 2>> strongholds_;  // the world x and z of the middle of each
};

}  // namespace falcon
