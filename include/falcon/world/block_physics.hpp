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
#include <cstdint>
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
    bool dropItem = true;     // FallingBlockEntity.dropItem: false for a suspicious block (BrushableBlock.tick disableDrop), lost instead of dropped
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
    bool byPlayer = false;  // lit by a player (its igniter): the blast is then explosion.player, and the TNT it starts is too
    [[nodiscard]] Aabb box() const { return {x - 0.49, y, z - 0.49, x + 0.49, y + 0.98, z + 0.49}; }
};

// What the physics needs to know about the player: where they are, and whether they can be hurt (survival and adventure).
struct PhysicsPlayer {
    Aabb box;
    double eyeY = 0.0;
    bool hurtable = false;
    bool flying = false;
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

// A non-destructive explosion: block_interaction "trigger" (or "none"), no entity damage. Wind Burst is the one in 26.4. `immuneBlocks`
// are BlockRegistry::blocks() indices in the effect's immune tag (barrier and bedrock): they stop rays, while every other block lets them
// through without loss (SimpleExplosionDamageCalculator with an immune set).
struct TriggerBlast {
    float radius = 0.0f;
    float knockbackMultiplier = 1.0f;
    bool hasImmuneBlocks = false;
    std::vector<int> immuneBlocks;
    bool triggerBlocks = true;  // false: block_interaction "none", so no block positions are collected
};

// The things that happen to blocks by themselves, as the game does them: blocks that fall, fire that burns and spreads (and starts from lava), TNT that burns and
// explodes and sets off the TNT near it. It works on the player's world through the callbacks of Host, so every change tells the neighbours and the renderer.
class BlockPhysics {
public:
    // What set an explosion off: primed TNT, a block (a bed, a respawn anchor) or a mob (a creeper, a fireball). Each has its own game rule
    // for the drops a blast leaves.
    enum class ExplosionSource : std::uint8_t { Mob, Tnt, PlayerTnt, Block };

    struct Host {
        std::function<bool(int, int, int, Block)> setBlock;                                       // change a block (neighbours are told, the mesh is redone)
        // A configured feature (worldgen/feature/<name>.json) placed with its origin at a cell, as Feature.place does for bone meal on a
        // nether fungus: what it writes is written by the session. Unset: nothing grows.
        std::function<bool(const std::string& feature, int x, int y, int z)> placeFeature;
        std::function<void(const std::string&, float, float, double, double, double)> sound;     // event, volume, pitch, where
        std::function<void(int x, int y, int z, int face)> ringBell;                              // a shot rings a bell: it swings, leaning from the side struck
        std::function<bool(ExplosionSource)> explosionDecay;                                     // the *_explosion_drop_decay game rules, for the source of the blast
        std::function<std::vector<ItemStack>(Block, float explosionRadius)> drops;                // what a block gives when it is destroyed (0 radius: no explosion)
        std::function<PhysicsPlayer()> player;
        std::function<void(float, const char*)> hurtPlayer;  // (the damage type's message id)
        // The same for an explosion, with where it went off (a shield may face it) and what set it off; hurtPlayer when this is not set.
        std::function<void(float amount, double fromX, double fromZ, ExplosionSource source)> blastPlayer;
        std::function<void(int, int, int, int&, int&)> light;                                      // the sky and block light of a cell (crops and grass need some)
        // Whether the weather falls on a block right now (Level.isRainingAt: the world's own answer, see world/weather.hpp): the rain
        // waters farmland and puts fire out. Unset: no weather (a world with none, or a test).
        std::function<bool(int, int, int)> rainsAt;
        // What falls out of the sky on a cell right now, and of which kind (Level.isRainingAt through Biome.getPrecipitationAt): rain,
        // snow, or nothing. The snow piles up and the cauldrons fill from it (precipitationTicks). Unset: nothing falls.
        std::function<weather::Precipitation(int, int, int)> precipitation;
        // Whether the biome is cold enough there for water to freeze (Biome.warmEnoughToRain says no). Unset: nothing freezes.
        std::function<bool(int, int, int)> coldAt;
        // EnvironmentAttributes.INCREASED_FIRE_BURNOUT at a block: the biome's gameplay/increased_fire_burnout. Unset: fire burns as usual.
        std::function<bool(int, int, int)> increasedFireBurnout;
        // The last hours before dawn, when turtle eggs crack readily, and the baby turtles that come out of them. Unset: they never hatch.
        std::function<bool()> beforeDawn;
        std::function<bool()> nightTime;  // (the hours closed eyeblossoms open in) unset: they never change
        // EnvironmentAttributes.WATER_EVAPORATES at a cell (the Nether's): ice that melts there is taken away, not turned to water (IceBlock.melt).
        // Unset: the water stays.
        std::function<bool(int, int, int)> waterEvaporates;
        std::function<int()> skyDarken;   // Level.getSkyDarken now: how far the night dims the sky light (0 by day). Unset: 0.
        // An eyeblossom has just turned open (true) or shut (false) at (x, y, z): the mote that goes out of it (EyeblossomBlock.Type.spawnTransformParticle).
        std::function<void(int x, int y, int z, bool open)> eyeblossomTurned;
        // Whether someone has a chest open at a cell (ChestBlockEntity.getEntitiesWithContainerOpen is not empty): a copper chest does not weather then.
        // Unset: no chest counts as open.
        std::function<bool(int, int, int)> chestOpen;
        std::function<void(const char* species, double x, double y, double z)> hatchBaby;
        // A mob set down at a spot as it is made, grown up (age 0) and kept (setPersistenceRequired): the frogspawn's tadpoles. Unset: none come out.
        std::function<void(const char* species, double x, double y, double z)> spawnMob;
        // A level event at a cell (LevelEvent, with no data): the sniffer egg's crack shows its own particles (3009). Unset: nothing shows.
        std::function<void(int event, int x, int y, int z)> levelEvent;
        std::function<void(double, double, double)> pushPlayer;                                   // adds to the player's velocity
        // The living things near an explosion besides the player (the mobs), and what it does to one: hurt it by `damage` and add
        // (pushX, pushY, pushZ) to its velocity (Explosion.hurtEntities). Unset: a bang hurts only the player.
        std::function<std::vector<PhysicsEntity>()> entities;
        std::function<void(int id, float damage, double pushX, double pushY, double pushZ)> hurtEntity;
        // The armor stands of the world (ArmorStand, whose box is its feet up to 1.975 blocks) and what a blast does to one: it breaks it
        // (ArmorStand.hurtServer, IS_EXPLOSION -> brokenByAnything). Only a blast that breaks blocks reaches them. Unset: no stand is hit.
        std::function<std::vector<PhysicsEntity>()> stands;
        std::function<void(int id)> breakStand;
        // A non-damaging blast (triggerExplosion) pushes a mob without hurting it, and asks a block to answer as BlockBehaviour.onExplosionHit.
        std::function<void(int id, double pushX, double pushY, double pushZ)> pushEntity;
        std::function<void(int x, int y, int z)> triggerBlock;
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
    // The player stands with their feet at (px, py, pz), having just fallen `fallen` blocks onto it (0 when walking): farmland is trampled,
    // a big dripleaf begins to tip. True when the block under them became a whole one, so that they have to be stood on top of it.
    bool playerStands(double px, double py, double pz, double fallen);
    // A neighbour of this block changed: returns what the block turns into (itself if nothing). Schedules a fall for a block that may now fall.
    using Reader = std::function<Block(int, int, int)>;
    [[nodiscard]] Block afterNeighborChange(Block block, int x, int y, int z, const Reader& at);

    void updateScaffolding(int x, int y, int z);      // (scaffolding.cpp)
    void lightningCleansCopper(int x, int y, int z);  // (block_ageing.cpp)
    // Block.onProjectileHit for bells, TNT, campfires, candles and chorus flowers; `face` is the side struck (world/redstone.hpp: kFaceName),
    // `hitY` the height of the hit (projectile_hits.cpp).
    void projectileHit(int x, int y, int z, int face, double hitY, bool burning);
    // Fire. canPlaceFireAt is BaseFireBlock.canBePlacedAt: the cell is empty and a fire could stand there.
    [[nodiscard]] bool canPlaceFireAt(int x, int y, int z) const;
    [[nodiscard]] Block fireStateAt(int x, int y, int z) const;  // BaseFireBlock.getState
    // BoneMealItem: whether the block at (x, y, z) is one bone meal can grow (a crop, nether wart, or a sapling in the light),
    // and the bone meal itself: the crop takes 2 to 5 more stages, nether wart one, a sapling becomes its tree. True when
    // something grew (the caller uses one bone meal up); a dispenser throws the item out when this says no.
    [[nodiscard]] bool canBoneMeal(int x, int y, int z) const;
    bool boneMeal(int x, int y, int z);
    // TntBlock.prime: the block at (x, y, z) is replaced by primed TNT (the caller has already taken the block away).
    void primeTnt(int x, int y, int z, int fuse = 80, bool byPlayer = false);
    // An explosion at a point, as ServerExplosion does it. `radius` is the game's power: a TNT is 4, a creeper 3, a charged creeper 6. `fire` is the
    // game's own fire flag (Level.explode): when it is set, a third of the blocks the bang blew up catch fire. Returns how many blocks it destroyed.
    int explode(double x, double y, double z, float radius, bool fire = false, bool breakBlocks = true);  // (false: Level.ExplosionInteraction.NONE)
    // The same for a block that blows up (a bed in the Nether, a respawn anchor): the game's BLOCK explosion, which decays its drops by
    // block_explosion_drop_decay and not by the mob rule.
    int explodeByBlock(double x, double y, double z, float radius, bool fire = false);
    // ServerExplosion with SimpleExplosionDamageCalculator(true, false, knockback, immuneBlocks): collects the block positions the rays
    // reach, hurts nothing, throws nearby bodies (a flying player is not thrown), and calls triggerBlock for every collected position
    // when blast.triggerBlocks is set. Returns the number of collected positions (what ServerExplosion.explode returns).
    int triggerExplosion(double x, double y, double z, const TriggerBlast& blast);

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
    void spawnTnt(double x, double y, double z, int fuse = 80, bool byPlayer = false);  // primed TNT anywhere (the /summon command)
    // Removes the entities the test selects (the /kill command); how many.
    int killTnt(const std::function<bool(const PrimedTnt&)>& which);
    int killFalling(const std::function<bool(const FallingBlock&)>& which);
    // Game rules that change how it behaves: tnt_explodes (off: TNT cannot be lit), fire_spread_radius_around_player (0: no fire spread; blocks beyond it are not ticked).
    void setTntExplodes(bool on) { tntExplodes_ = on; }
    void setFireSpreadRadius(int blocks) { fireSpreadRadius_ = blocks; }
    [[nodiscard]] bool tntExplodes() const { return tntExplodes_; }
    [[nodiscard]] long long gameTime() const { return time_; }
    void setBedrockBurns(bool burns) { bedrockBurns_ = burns; }  // (the End)
    void setDifficulty(int difficulty) { difficulty_ = std::clamp(difficulty, 0, 3); }
    // The game rule randomTickSpeed (3): how many blocks of each section get a random tick every game tick.
    void setRandomTickSpeed(int speed) { randomTickSpeed_ = std::max(0, speed); }
    void setSpreadVines(bool spread) { spreadVines_ = spread; }  // (the game rule spread_vines)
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
    // Stems, vines, bamboo, kelp and mushrooms (plant_ticks.cpp). False when the block is none of them.
    bool plantRandomTick(int x, int y, int z, Block b);
    // Copper, ice, coral, amethyst and dripstone (block_ageing.cpp). False when the block is none of them.
    bool ageingRandomTick(int x, int y, int z, Block b);
    bool weatherCopper(int x, int y, int z, Block b);
    void growAmethyst(int x, int y, int z);
    void growChorus(int x, int y, int z, Block b);
    // ChorusPlantBlock / ChorusFlowerBlock updateShape: the branch with its sides set to what they meet, or air when nothing holds it up.
    [[nodiscard]] Block chorusShape(Block b, int x, int y, int z, const Reader& at) const;
    void dripstoneRandomTick(int x, int y, int z, Block b);
    void placeDripstone(int x, int y, int z, bool down);
    void meltIce(int x, int y, int z);
    void frostedIceTick(int x, int y, int z, Block b);
    // The blocks that answer a change around them a moment later (coral out of water, a sponge by it): block_ageing.cpp.
    void scheduleSpecial(int x, int y, int z, Block b, const Reader& at);
    void specialTick(int x, int y, int z, Block b);
    void updateBubbleColumn(int x, int y, int z);  // (bubble_column.cpp)
    void soak(int x, int y, int z);
    [[nodiscard]] bool wetAround(int x, int y, int z, Block b, const Reader& at) const;
    void vineRandomTick(int x, int y, int z, Block b);
    void growBambooShoot(int x, int y, int z);
    void growBamboo(int x, int y, int z, Block b, int height);
    bool growClimber(int x, int y, int z, Block b);
    // Bone meal on the blocks that are neither crops nor saplings (block_growth.cpp).
    [[nodiscard]] bool canBoneMealOther(int x, int y, int z) const;
    bool boneMealOther(int x, int y, int z);
    bool placeDouble(int x, int y, int z, const char* name);
    // BonemealableBlock.hasSpreadableNeighbourPos / findSpreadableNeighbourPos: a horizontal neighbour that is empty and has a full block under it.
    [[nodiscard]] bool hasSpreadBeside(int x, int y, int z) const;
    bool spreadBeside(int x, int y, int z, const char* name);
    // MossyCarpetBlock: the wall sides a carpet has at a cell (getUpdatedState), and the topper a base carpet grows above it
    // (createTopperWithSideChance), which is true when one can stand there and is put in out.
    [[nodiscard]] Block carpetSides(Block state, int x, int y, int z, bool flag) const;
    [[nodiscard]] bool carpetTopper(int x, int y, int z, Block& out) const;
    // MultifaceSpreader (the lichen's default config): the cell and face a spread from `face` toward `dir` reaches, in the order
    // SAME_POSITION, SAME_PLANE, WRAP_AROUND, as {x, y, z, face} (false when none of them can take it); the walk bone meal makes over
    // the faces of the lichen (spreadFromRandomFaceTowardRandomDirection).
    [[nodiscard]] bool lichenTarget(int x, int y, int z, int face, int dir, std::array<int, 4>& out) const;
    [[nodiscard]] bool lichenCanSpread(int x, int y, int z) const;
    bool lichenSpread(int x, int y, int z);
    void boneMealGrass(int x, int y, int z);
    void boneMealMoss(int x, int y, int z);
    void growHugeMushroom(int x, int y, int z);
    [[nodiscard]] std::string nyliumBeside(int x, int y, int z) const;
    void dropSelf(int x, int y, int z, const std::string& name);
    void growPitcher(int x, int y, int z, int age);
    void growTorchflower(int x, int y, int z);
    bool growDripleaf(int x, int y, int z);
    void growAzaleaTree(int x, int y, int z);
    void advancePropagule(int x, int y, int z);
    bool otherRandomTick(int x, int y, int z, Block b);  // (false when the block is none of block_growth.cpp's)
    [[nodiscard]] int brightness(int x, int y, int z) const;  // the brighter of the sky's and a lamp's light on a cell
    [[nodiscard]] float cropGrowthSpeed(int x, int y, int z, int blockIndex) const;
    bool spreadVines_ = true;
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
    bool tntBlast_ = false;    // the explosion going off is primed TNT's own
    bool blockBlast_ = false;  // ... or a block's (explodeByBlock)
    bool tntByPlayer_ = false;  // ... and that TNT was lit by a player
    [[nodiscard]] ExplosionSource sourceOfBlast() const {
        if (tntBlast_) return tntByPlayer_ ? ExplosionSource::PlayerTnt : ExplosionSource::Tnt;
        return blockBlast_ ? ExplosionSource::Block : ExplosionSource::Mob;
    }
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
    int difficulty_ = 2;  // 0 peaceful to 3 hard
    bool bedrockBurns_ = false;
    int fireSpreadRadius_ = 128;
    ModBlockTickHost modTicker_;
    std::set<std::array<int, 3>> modTickPositions_;  // where a mod block that ticks every game tick stands
    std::size_t modTickCursor_ = 0;                  // where the last tick's slice began (the rest get their turn next)
    long long nextModRescan_ = 0;
};

}  // namespace falcon
