#pragma once

// What a mod may change and ask of the world, in one small vetted place.
//
// This is a façade and nothing more: every write goes through the systems the game itself uses (GameSession::setBlock for a block, so that the
// neighbours, the water, the redstone, the falling blocks and the mesh all hear of it; BlockPhysics::explode for a bang; Mobs::spawn for a mob,
// which is what /summon calls; ItemEntities::spawn for an item; the world's own light and raycast for the questions). Nothing here is a second
// implementation of the game, and nothing here reaches into the renderer, the files or the network.
//
// The client fills the Host with what only the playing session can do (the four lines that own a world), and a host-function layer (mods/wasm)
// turns a mod's numbers into these calls. Every call lands on the game thread, inside a mod's own host function.
//
// Two rules hold for every write:
//   * a chunk that is not loaded, or a place outside the build height, is answered NotLoaded / OutOfWorld and NOTHING is written - a mod is
//     never given a crash, and a fill never leaves half a wall behind;
//   * a write bigger than a cap (a fill's volume, a bang's power) is refused whole, so that a mod cannot freeze the client with one call.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

// What a mod's call answers. A refused call has done nothing at all.
enum class ModWorldStatus : std::int32_t {
    Ok = 0,
    NotLoaded = 1,     // the chunk is not in memory (or the world has not finished loading): nothing was written
    OutOfWorld = 2,    // above or below the build height (-64..319)
    UnknownBlock = 3,  // no block of that name, or of that state
    UnknownItem = 4,
    UnknownMob = 5,    // no such entity type (or this world has no mobs: a server's are the server's)
    TooBig = 6,        // over one of the caps below
    Unavailable = 7,   // no world is open, the world refused the change, or the feature is not there
};

struct ModWorldResult {
    ModWorldStatus status = ModWorldStatus::Ok;
    int changed = 0;   // how many blocks were written (a fill says how many it changed)
    int entityId = 0;  // the id of the mob or the item that was spawned, 0 for none
    [[nodiscard]] bool ok() const { return status == ModWorldStatus::Ok; }
};

// The modes of the game's /fill: <from> <to> <block> [destroy|hollow|keep|outline|replace [filter]]. Replace with a filter writes only over the
// blocks the filter names.
enum class FillMode : std::int32_t {
    Replace = 0,
    Keep = 1,     // only into air (and the blocks a placement replaces)
    Outline = 2,  // only the walls of the box
    Hollow = 3,   // the walls of the box, and air inside
    Destroy = 4,  // whatever stood there is broken first (and drops what its loot table says)
};

// The caps. They are the only thing between a mod and one call that freezes the client, so they are part of the interface and not a setting.
inline constexpr int kModMaxFillVolume = 32768;          // the game's own default of the game rule max_block_modifications
inline constexpr float kModMaxExplosionPower = 16.0f;    // four TNT (a TNT is 4, a charged creeper 6): 4096 rays, a few ten thousand blocks at most
inline constexpr int kModMaxItemCount = 64;              // one stack (ItemEntity)
inline constexpr double kModMaxRaycastReach = 64.0;      // blocks; the game's own pick reaches 5 (creative), a mod may look further, no further than this

// A block state as a mod sees it: the name the game gives it ("minecraft:oak_stairs") and its properties, in the game's own order.
struct ModBlockState {
    Block state = Block::Air;
    std::string name;
    std::vector<std::pair<std::string, std::string>> properties;
};

// What the game knows about a state: what it takes to break it, what it takes to get it, and what it gives off.
struct ModBlockFacts {
    std::string name;
    float hardness = 0.0f;  // < 0: unbreakable
    float explosionResistance = 0.0f;
    bool requiresTool = false;  // the tool rule: without the right tool the block gives nothing
    int light = 0;              // the block light it gives off, 0..15
    std::string sound;          // its sound set ("stone", "wood", ...)
};

// What a line through the world met (world/raycast.hpp's BlockHit): the block, the face it was hit on, and how far along the line it was.
struct ModRayHit {
    int x = 0, y = 0, z = 0;
    int face = 0;  // Face: the side that was hit, so the cell a block would be placed in is next to it
    double distance = 0.0;
    ModBlockState block;
    std::array<int, 3> placePosition{};  // where a block put against that face would go
};

// The player, as a mod asks where they are and where they look.
struct ModPlayerLook {
    double x = 0.0, y = 0.0, z = 0.0;      // their feet
    std::array<double, 3> eye{};           // their eyes
    std::array<double, 3> look{};          // the unit vector they look along (x, y, z)
    float yaw = 0.0f, pitch = 0.0f;        // degrees
};

// The events a mod hears of. Every write through this façade tells them; a host-function layer decides which mods hear it (and when: never
// back into a mod that is still inside a call of its own). A host layer that wires these must not deliver the same change twice: the session's own
// setBlock and breakBlockAt already tell the mod host of a block the player (or a command) changed, when no mod is inside a call.
struct ModWorldEvents {
    std::function<void(int x, int y, int z, const std::string& block)> blockPlaced;
    std::function<void(int x, int y, int z, const std::string& block)> blockBroken;
    std::function<void(double x, double y, double z, float power, int blocks)> exploded;
};

// What only a playing session can do. Every entry that is not set answers Unavailable, so a test can leave out what it does not need.
struct ModWorldHost {
    // the game's own block change: the neighbours, the water, the redstone, the mesh (false when the world refused it)
    std::function<bool(int x, int y, int z, Block block)> setBlock;
    // A block taken out of the world with what it leaves behind: its sound, its particles and, in a world that drops, its loot
    std::function<bool(int x, int y, int z)> breakBlock;
    // BlockPhysics::explode: how many blocks it blew up (-1 when the world has no physics)
    std::function<int(double x, double y, double z, float power, bool fire)> explode;
    // Mobs::spawn (what /summon calls): the mob's id, 0 when there is no such species or no mob system
    std::function<int(const std::string& type, double x, double y, double z)> summonMob;
    // ItemEntities::spawn: the item entity's id
    std::function<int(const ItemStack& stack, double x, double y, double z)> spawnItem;
    // A sound of the world, heard from where the player stands (the volume falls with the distance)
    std::function<void(const std::string& event, float volume, float pitch, double x, double y, double z)> sound;
    // The light stored at a cell (the sky's as it is now, and the blocks')
    std::function<void(int x, int y, int z, int& sky, int& block)> light;
    // Level.getBiome's name at a cell, false where the world does not know
    std::function<bool(int x, int y, int z, std::string& name)> biome;
    std::function<ModPlayerLook()> player;
    std::function<int()> dimension;            // 0 the Overworld, 1 the Nether, 2 the End
    std::function<bool(int which)> dimensionLoaded;
    // Many block changes at once: the mesh is built once at the end (a fill, a bang)
    std::function<void()> beginBatch, endBatch;
};

class ModWorld {
public:
    ModWorld(const Level& level, const BlockRegistry& registry, ModWorldHost host);

    // Who hears of what is changed. Unset: nothing is told (a test, or a host layer that has not wired it yet).
    void setEvents(ModWorldEvents events) { events_ = std::move(events); }

    // ---- writes -------------------------------------------------------------------------------------------------------
    // One block, changed the way the game changes one (Level.setBlock with its own flags: the neighbours are told, the client that draws it is
    // told, and the water, the power, the falling blocks and the plants round it hear of it - Falcon's world has one such path, not a choice of
    // flags). The state is a block name ("minecraft:oak_stairs", "[facing=east,half=top]" optional) or a state id from the tables.
    ModWorldResult setBlock(int x, int y, int z, std::string_view state);
    ModWorldResult setBlock(int x, int y, int z, Block state);
    // The game's /fill, box corners in any order. `filter` (replace only, empty for any) is a block name or a state: the blocks it names are
    // the ones written over. A "#tag" filter is not supported yet. A fill tells a placed event for every block it put down (a host layer should
    // count them, not hand each one to a mod: 32768 of them is one wall).
    ModWorldResult fill(int x0, int y0, int z0, int x1, int y1, int z1, std::string_view state, FillMode mode = FillMode::Replace,
                        std::string_view filter = {});
    // A block broken the way the player breaks one: it goes, it sounds, it throws its particles, and it drops what its loot table says.
    ModWorldResult breakBlock(int x, int y, int z);
    // ServerExplosion: the blocks round the point, the fire it leaves (the game's own 1 in 3 of what it blew up), and what stands near.
    // `power` is the game's own number: a TNT is 4, a creeper 3, a charged creeper 6.
    ModWorldResult explode(double x, double y, double z, float power, bool fire = false);
    // A mob of the game's own ("zombie", "minecraft:pig") at a place, as /summon makes one.
    ModWorldResult spawnMob(std::string_view type, double x, double y, double z);
    // An item lying in the world, one stack at most (64).
    ModWorldResult spawnItem(std::string_view item, int count, double x, double y, double z);
    // A sound of the game's own at a place in the world ("block.stone.break", "entity.generic.explode").
    ModWorldResult playSound(std::string_view event, double x, double y, double z, float volume = 1.0f, float pitch = 1.0f);

    // ---- queries ------------------------------------------------------------------------------------------------------
    // False and nothing changed for a cell that is outside the world or in a chunk that is not loaded.
    [[nodiscard]] bool blockAt(int x, int y, int z, ModBlockState& out) const;
    [[nodiscard]] bool lightAt(int x, int y, int z, int& sky, int& block) const;
    [[nodiscard]] bool biomeAt(int x, int y, int z, std::string& name) const;
    [[nodiscard]] bool chunkLoaded(int blockX, int blockZ) const;
    // The y of the highest block of a column that is not air (kMinY - 1 for a column of nothing, or one that is not loaded): the same answer
    // the weather asks for where a bolt comes down.
    [[nodiscard]] int topAt(int x, int z) const;
    // The first block the line meets, looking through air and water, up to `reach` blocks (clamped to kModMaxRaycastReach). Its outline is
    // what is hit: a ray through the empty half of a slab's cell goes on to what is behind. `direction` need not be a unit vector.
    [[nodiscard]] bool raycast(const std::array<double, 3>& origin, const std::array<double, 3>& direction, double reach, ModRayHit& hit) const;
    // What a state takes to break and to get (a question of the block tables only: no world, no player).
    [[nodiscard]] bool blockFacts(Block state, ModBlockFacts& out) const;
    [[nodiscard]] bool blockFacts(std::string_view state, ModBlockFacts& out) const;
    // Where the player stands, where their eyes are and which way they look.
    [[nodiscard]] bool player(ModPlayerLook& out) const;
    // The dimension the player is in, and whether a dimension is the one in memory (the other two are kept as their saved state until the player
    // travels there).
    [[nodiscard]] int dimension() const;
    [[nodiscard]] bool dimensionLoaded(int which) const;

    // The block a name or a state names, false for one the game does not have.
    [[nodiscard]] bool parseBlock(std::string_view state, Block& out) const;
    [[nodiscard]] ModBlockState describeBlock(Block state) const;

    [[nodiscard]] const BlockRegistry& registry() const { return registry_; }

private:
    // A write of one block that has already been checked: through the world, and then told to whoever listens.
    bool writeBlock(int x, int y, int z, Block state);
    [[nodiscard]] ModWorldStatus cellStatus(int x, int y, int z) const;  // may this cell be written at all, and why not

    const Level& level_;
    const BlockRegistry& registry_;
    ModWorldHost host_;
    ModWorldEvents events_;
};

}  // namespace falcon
