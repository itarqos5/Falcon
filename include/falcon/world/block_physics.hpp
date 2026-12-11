#pragma once

#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/weather.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace falcon {

// A block that is falling (FallingBlockEntity): sand, gravel, concrete powder, an anvil.
struct FallingBlock {
    Block block = Block::Air;
    double x = 0.0, y = 0.0, z = 0.0;  // the middle of the bottom of the box
    double xo = 0.0, yo = 0.0, zo = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    int time = 0;
    double fallDistance = 0.0;
    bool onGround = false;
    bool cancelDrop = false;  // an anvil that broke on landing
    int id = 0;
    [[nodiscard]] Aabb box() const { return {x - 0.49, y, z - 0.49, x + 0.49, y + 0.98, z + 0.49}; }
};

// Primed TNT (PrimedTnt): a block that burns for four seconds and explodes.
struct PrimedTnt {
    double x = 0.0, y = 0.0, z = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    int fuse = 80;
    bool onGround = false;
    int id = 0;
    [[nodiscard]] Aabb box() const { return {x - 0.49, y, z - 0.49, x + 0.49, y + 0.98, z + 0.49}; }
};

// What the physics needs to know about the player: where they are, and whether they can be hurt (survival and adventure).
struct PhysicsPlayer {
    Aabb box;
    double eyeY = 0.0;
    bool hurtable = false;
};

// How many blocks of a mod that tick every game tick are answered in one tick. A machine is a few blocks; a hundred machines, each a few blocks, still fit. More
// than this near the player take turns (a rotating slice), so a field of a thousand of them cannot eat a frame.
inline constexpr int kMaxModBlockTicksPerTick = 256;
// How often the blocks near the player are looked over again, in game ticks, to find the machines that arrived some other way (a save that was loaded, a command).
inline constexpr int kModTickRescanTicks = 200;

// A block of a mod that ticks every game tick (BlockBehaviours: ticksEveryTick): the client answers the mod for each one near the player, and the mod's own callback
// runs here (it may change the world through the client's own setBlock, which comes back through blockPlaced). Null: no mod block ticks.
struct ModBlockTickHost {
    // `blockIndex` is an index into BlockRegistry::blocks(); (x, y, z) is where the block is.
    std::function<void(int blockIndex, int x, int y, int z)> tick;
};

// A living thing an explosion can hurt, as the physics sees it: its number (a mob's id), its box and where its eyes are.
struct PhysicsEntity {
    int id = 0;
    Aabb box;
    double eyeY = 0.0;
};

// The things that happen to blocks by themselves, as the game does them: blocks that fall, fire that burns and spreads (and starts from lava), TNT that burns and
// explodes and sets off the TNT near it. It works on the player's world through the callbacks of Host, so every change tells the neighbours and the renderer.
class BlockPhysics {
public:
    struct Host {
        std::function<bool(int, int, int, Block)> setBlock;                                       // change a block (neighbours are told, the mesh is redone)
        std::function<void(const std::string&, float, float, double, double, double)> sound;     // event, volume, pitch, where
        std::function<std::vector<ItemStack>(Block)> drops;                                       // what a block gives when it is destroyed
        std::function<PhysicsPlayer()> player;
        std::function<void(float)> hurtPlayer;
        std::function<void(int, int, int, int&, int&)> light;                                      // the sky and block light of a cell (crops and grass need some)
        // Whether the weather falls on a block right now (Level.isRainingAt: the world's own answer, see world/weather.hpp): the rain
        // waters farmland and puts fire out. Unset: no weather (a world with none, or a test).
        std::function<bool(int, int, int)> rainsAt;
        // What falls out of the sky on a cell right now, and of which kind (Level.isRainingAt through Biome.getPrecipitationAt): rain,
        // snow, or nothing. The snow piles up and the cauldrons fill from it (precipitationTicks). Unset: nothing falls.
        std::function<weather::Precipitation(int, int, int)> precipitation;
        std::function<void(double, double, double)> pushPlayer;                                   // adds to the player's velocity
        // The living things near an explosion besides the player (the mobs), and what it does to one: hurt it by `damage` and add
        // (pushX, pushY, pushZ) to its velocity (Explosion.hurtEntities). Unset: a bang hurts only the player.
        std::function<std::vector<PhysicsEntity>()> entities;
        std::function<void(int id, float damage, double pushX, double pushY, double pushZ)> hurtEntity;
        std::function<void()> beginBatch, endBatch;                                               // many block changes at once (an explosion)
        // A bang has gone off: where, its power, and how many blocks it destroyed (a mod's kEventExplosion, and whatever else wants to know). Called once,
        // at the end of explode(), after the blocks are down and the sound is played.
        std::function<void(double x, double y, double z, float power, int blocks)> exploded;
    };

    BlockPhysics(const Level& level, std::shared_ptr<const BlockBehaviours> behaviours, ItemEntities& items, Host host, std::uint32_t seed);

    // One game tick: scheduled block ticks, random ticks near the player, the falling blocks and the TNT.
    void tick();

    // Hooks for the world: a block was placed or changed at (x, y, z).
    void blockPlaced(int x, int y, int z);
    // A neighbour of this block changed: returns what the block turns into (itself if nothing). Schedules a fall for a block that may now fall.
    using Reader = std::function<Block(int, int, int)>;
    [[nodiscard]] Block afterNeighborChange(Block block, int x, int y, int z, const Reader& at);

    // Fire. canPlaceFireAt is BaseFireBlock.canBePlacedAt: the cell is empty and a fire could stand there.
    [[nodiscard]] bool canPlaceFireAt(int x, int y, int z) const;
    [[nodiscard]] Block fireStateAt(int x, int y, int z) const;  // BaseFireBlock.getState
    // BoneMealItem: whether the block at (x, y, z) is one bone meal can grow (a crop, nether wart, or a sapling in the light),
    // and the bone meal itself: the crop takes 2 to 5 more stages, nether wart one, a sapling becomes its tree. True when
    // something grew (the caller uses one bone meal up); a dispenser throws the item out when this says no.
    [[nodiscard]] bool canBoneMeal(int x, int y, int z) const;
    bool boneMeal(int x, int y, int z);
    // TntBlock.prime: the block at (x, y, z) is replaced by primed TNT (the caller has already taken the block away).
    void primeTnt(int x, int y, int z, int fuse = 80);
    // An explosion at a point, as ServerExplosion does it. `radius` is the game's power: a TNT is 4, a creeper 3, a charged creeper 6. `fire` is the
    // game's own fire flag (Level.explode): when it is set, a third of the blocks the bang blew up catch fire. Returns how many blocks it destroyed.
    int explode(double x, double y, double z, float radius, bool fire = false);

    // Another dimension: what was falling, burning or waiting to tick is of the one that was left.
    void reset() {
        falling_.clear();
        tnt_.clear();
        due_.clear();
        queued_.clear();
        modTickPositions_.clear();
        modTickCursor_ = 0;
        nextModRescan_ = 0;
    }
    [[nodiscard]] const std::vector<FallingBlock>& fallingBlocks() const { return falling_; }
    [[nodiscard]] const std::vector<PrimedTnt>& primedTnt() const { return tnt_; }
    [[nodiscard]] bool isGravityBlock(Block b) const { return behaviours_->isFallable(blockRegistry().state(b).block); }
    void spawnFalling(Block block, double x, double y, double z);  // (also for the /summon command)
    void spawnTnt(double x, double y, double z, int fuse = 80);    // primed TNT anywhere (the /summon command)
    // Removes the entities the test selects (the /kill command); how many.
    int killTnt(const std::function<bool(const PrimedTnt&)>& which);
    int killFalling(const std::function<bool(const FallingBlock&)>& which);
    // Game rules that change how it behaves: tnt_explodes (off: TNT cannot be lit), fire_spread_radius_around_player (0: no fire spread; blocks beyond it are not ticked).
    void setTntExplodes(bool on) { tntExplodes_ = on; }
    void setFireSpreadRadius(int blocks) { fireSpreadRadius_ = blocks; }
    [[nodiscard]] bool tntExplodes() const { return tntExplodes_; }
    [[nodiscard]] long long gameTime() const { return time_; }
    // The game rule randomTickSpeed (3): how many blocks of each section get a random tick every game tick.
    void setRandomTickSpeed(int speed) { randomTickSpeed_ = std::max(0, speed); }
    [[nodiscard]] int randomTickSpeed() const { return randomTickSpeed_; }
    // The game rule max_snow_accumulation_height (1): how many eighths of a block of snow the sky may pile up on a column. 0 lets none
    // fall, and the tallest it can be asked for is a whole block (weather::kMaxSnowLayers).
    void setMaxSnowAccumulationHeight(int layers) { maxSnowAccumulation_ = std::clamp(layers, 0, weather::kMaxSnowLayers); }
    [[nodiscard]] int maxSnowAccumulationHeight() const { return maxSnowAccumulation_; }
    // The blocks of a mod that tick every game tick answer here (a machine): at most kMaxModBlockTicksPerTick of them a tick, those near the player.
    void setModBlockTickHost(ModBlockTickHost host) { modTicker_ = std::move(host); }
    // How many of them are known right now (a test aid: a placed machine is one).
    [[nodiscard]] std::size_t modBlocksTicking() const { return modTickPositions_.size(); }

private:
    void schedule(int x, int y, int z, int delay);
    void runScheduled(int x, int y, int z);
    void tryFall(int x, int y, int z);
    void tickFalling(FallingBlock& e);
    void landFalling(FallingBlock& e);
    void tickTnt(PrimedTnt& e);
    void fireTick(int x, int y, int z);
    void checkBurnOut(int x, int y, int z, int chance, int age);
    void lavaRandomTick(int x, int y, int z);
    void growthRandomTick(int x, int y, int z, Block b);  // grass, leaves, crops, cane, farmland, saplings (random_ticks.cpp)
    // What a random tick does to a block a mod registered, by the one kind of growable thing it declared (random_ticks.cpp).
    void modGrowthRandomTick(int x, int y, int z, Block b, const ModBlockBehaviour& mod);
    // LeavesBlock.randomTick: no log within six blocks (through the leaves) and it rots away, giving what `drops` says (random_ticks.cpp).
    void decayLeaves(int x, int y, int z, Block b);
    // SaplingBlock.growTree: the tree of that species, four to six logs and their leaves, if there is room (random_ticks.cpp).
    void growSaplingTree(int x, int y, int z, Block b);
    void growTree(int x, int y, int z, const std::string& species);
    void randomTicks();
    // The precipitation that reaches the ground (snow piling up and melting, cauldrons filling): a few columns near the player each tick.
    void precipitationTicks();
    void columnPrecipitation(int x, int z);
    // The blocks of a mod that tick every game tick: the ones the place hook saw, and a look over the chunks near the player now and then for the rest.
    void modBlockTicks();
    void rescanModTickBlocks();
    [[nodiscard]] bool isEveryTickBlock(Block b) const;
    [[nodiscard]] bool isFree(Block b) const;
    [[nodiscard]] bool canBurn(Block b) const;
    [[nodiscard]] bool fireCanSurvive(Block fire, int x, int y, int z, const Reader& at) const;
    [[nodiscard]] bool validFireLocation(int x, int y, int z, const Reader& at) const;
    [[nodiscard]] int igniteOddsAround(int x, int y, int z) const;
    [[nodiscard]] Block fireWithAge(int x, int y, int z, int age, const Reader& at) const;
    [[nodiscard]] bool touchesWater(int x, int y, int z, const Reader& at) const;
    [[nodiscard]] float seenPercent(double cx, double cy, double cz, const Aabb& box) const;
    [[nodiscard]] int nextInt(int bound) { return bound <= 1 ? 0 : static_cast<int>(rng_() % static_cast<std::uint32_t>(bound)); }
    [[nodiscard]] float nextFloat() { return static_cast<float>(rng_() >> 8) * (1.0f / 16777216.0f); }
    [[nodiscard]] Block block(int x, int y, int z) const { return level_.block(x, y, z); }

    const Level& level_;
    const BlockRegistry& registry_;
    std::shared_ptr<const BlockBehaviours> behaviours_;
    ItemEntities& items_;
    Host host_;
    std::mt19937 rng_;
    long long time_ = 0;
    std::multimap<long long, std::array<int, 3>> due_;
    std::set<std::array<int, 3>> queued_;
    std::vector<FallingBlock> falling_;
    std::vector<PrimedTnt> tnt_;
    int nextId_ = 1;
    int fireBlock_ = -1, soulFireBlock_ = -1;
    int randomTickSpeed_ = 3;
    int maxSnowAccumulation_ = 1;  // the game rule max_snow_accumulation_height
    bool tntExplodes_ = true;
    int fireSpreadRadius_ = 128;
    ModBlockTickHost modTicker_;
    std::set<std::array<int, 3>> modTickPositions_;  // where a mod block that ticks every game tick stands
    std::size_t modTickCursor_ = 0;                  // where the last tick's slice began (the rest get their turn next)
    long long nextModRescan_ = 0;
};

}  // namespace falcon
