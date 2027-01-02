#pragma once

#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_stack.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace falcon {

// VibrationSystem.VIBRATION_FREQUENCY_FOR_EVENT: the frequency of each game event, which a sculk sensor remembers as what it last heard (its comparator
// reads it while the sensor is active) and an amethyst block rings at. Only the events Falcon can raise are named here; the whole table is in 26.3's
// VibrationSystem.lambda$static$0.
namespace vibration {
constexpr int step = 1;
constexpr int swim = 1;
constexpr int projectileLand = 2;
constexpr int bounce = 2;  // Entity.move: a block that bounces the entity (GameEvent.BOUNCE), where it is
constexpr int hitGround = 2;
constexpr int splash = 2;
constexpr int itemInteractFinish = 3;
constexpr int instrumentPlay = 3;  // InstrumentItem.use: a goat horn blown (GameEvent.INSTRUMENT_PLAY)
constexpr int projectileShoot = 3;
constexpr int entityAction = 4;
constexpr int elytraGlide = 4;  // LivingEntity.updateFallFlying: every ten ticks of a glide (VIBRATION_FREQUENCY_FOR_EVENT ELYTRA_GLIDE = 4)
constexpr int entityInteract = 6;
constexpr int entityMount = 6;      // Entity.startRiding: a rider gets on (GameEvent.ENTITY_MOUNT), at the vehicle's position
constexpr int entityDismount = 5;   // Entity.removeVehicle: a rider gets off (GameEvent.ENTITY_DISMOUNT), at the vehicle's position
constexpr int shear = 6;
constexpr int entityDamage = 7;
constexpr int eat = 8;
constexpr int drink = 8;
constexpr int containerClose = 9;
constexpr int blockClose = 9;
constexpr int blockDeactivate = 9;
constexpr int blockDetach = 9;
constexpr int containerOpen = 10;
constexpr int blockOpen = 10;
constexpr int blockActivate = 10;
constexpr int blockAttach = 10;
constexpr int primeFuse = 10;
constexpr int noteBlockPlay = 10;
constexpr int blockChange = 11;
constexpr int blockDestroy = 12;
constexpr int fluidPickup = 12;
constexpr int blockPlace = 13;
constexpr int fluidPlace = 13;
constexpr int entityPlace = 14;
constexpr int lightningStrike = 14;
constexpr int teleport = 14;
constexpr int entityDie = 15;
constexpr int explode = 15;
}  // namespace vibration

// What a piston move does to the entities in its way (PistonMovingBlockEntity.moveCollidedEntities and moveStuckEntities). Each mover is a block that moves one
// block along `unit` from its cell `from` -- the game's moving block, which starts on its cell and goes to the next one over two ticks -- and `block` is the state
// it moves as. A piston head that is moving has a shape that depends on progress (PistonMovingBlockEntity.getCollisionRelatedBlockState), which the host works out.
struct PistonMover {
    enum class Head : std::uint8_t {
        None,        // an ordinary block of the structure
        Extending,   // the head a piston makes as it extends: always the whole head
        Retracting,  // the piston base as it draws back: a head that is short once its progress passes a quarter
    };
    std::array<int, 3> from{};
    Block block = Block::Air;
    Head head = Head::None;
};
struct PistonPush {
    std::array<int, 3> unit{};    // the direction the structure moves in: one of the six unit vectors
    std::array<int, 3> piston{};  // the piston's own cell
    // PistonMovingBlockEntity.fixEntityWithinPistonBase applies: the piston base itself is the moving block that draws back.
    bool retracting = false;
    // In the order the game makes their moving blocks: an extending piston moves the structure and then its head, a retracting one its base (the head) and then
    // the structure it pulls back.
    std::vector<PistonMover> movers;
};

// Redstone, as the game works it out: what gives power (blocks of redstone, levers, buttons, pressure plates, torches, repeaters, observers, a daylight detector,
// a target block, a tripwire hook, a sculk sensor and its calibrated kind, a lightning rod, an open trapped chest, a jukebox), how it travels (dust, solid blocks
// that are powered strongly or weakly) and what takes it (lamps, doors, trapdoors, fence gates, TNT, copper bulbs, and the parts that pass it on). It works
// through the same Host as the other physics: every change goes through setBlock, which tells the neighbours, which comes back here.
//
// Not here: the moving-piston block the game slides a pushed block through over two ticks. This moves a structure in one tick -- the cells the game is left with
// either way -- and the `short` head is only ever a shape PistonMovingBlockEntity.getCollisionRelatedBlockState draws, never a state the game writes. What
// the two ticks do to entities is still done: `pushEntities` gets the moving blocks and runs the game's two half-block steps for them (see PistonPush). A
// custom head with a note_block_sound of its own is not played either: that sound is the skull block entity's, and Falcon keeps no skull data.

class Redstone {
public:
    [[nodiscard]] bool hasNeighborSignal(int x, int y, int z) const;
    // What the sky is like over a block: DaylightDetectorBlock.updateSignalStrength reads the sky light there, how many of the fifteen levels the night takes away
    // (Level.getSkyDarken) and the sun's angle in degrees (EnvironmentAttributes.SUN_ANGLE, 0 at noon).
    struct SkyState {
        int light = -1;         // the sky light at the block, 0..15; -1: this dimension has no sky, so its daylight detectors are never updated (their ticker is only built where the dimension has sky light)
        int darken = 0;         // levels the night takes away: 0 by day, 11 at midnight
        double sunAngle = 0.0;  // degrees
    };
    struct Host {
        std::function<bool(int, int, int, Block)> setBlock;
        std::function<void(const std::string&, float, float, double, double, double)> sound;  // event, volume, pitch, where
        std::function<void(int x, int y, int z, int face)> ringBell;  // BellBlock.attemptToRing with no side: the bell swings away from `face` (its FACING)
        std::function<void(const ItemStack&, double, double, double)> drop;                    // an item thrown out at a place
        std::function<void(int, int, int)> primeTnt;                                           // the TNT block there has been taken away: light it
        // A structure block beside a signal change (StructureBlock.neighborChanged): the block's entity decides whether the signal is a rising edge that runs its
        // mode. Called whenever a neighbour's signal is worked out again, with whether a signal reaches the block now. May be null.
        std::function<void(int, int, int, bool)> structureBlockSignal;
        // The entities in the way of a piston move, before any of its blocks are written (the world still stands as it was). May be null.
        std::function<void(const PistonPush&)> pushEntities;
        std::function<bool(const Aabb&, bool)> entityInside;                                   // anything in the box (the second flag: items count too)
        // How many entities stand in the box, the way BasePressurePlateBlock counts them (everything but a spectator; an item counts): a weighted pressure plate's
        // signal is that count against its own weight.
        std::function<int(const Aabb&)> entityCount;
        std::function<void(int, int, int)> dispense;                                          // a dispenser or dropper whose four-tick tick has come: fire it
        std::function<void(int, int, int)> craft;                                             // a crafter whose four-tick tick has come: craft from its grid (CrafterBlock.tick)
        std::function<int(int, int, int)> analogSignal;                                       // a block's own analog output (a container's fullness, a lectern's page), which only a comparator reads; -1: it has none
        // The analog output of an item frame on the cell (x, y, z) that faces `face` (a redstone face: 0 east, 1 west, 4 south, 5 north), which
        // ItemFrame.getAnalogOutput gives as 0 when it is empty and its turn plus one when it holds something; -1: there is no frame there.
        std::function<int(int, int, int, int)> frameSignal;
        std::function<SkyState(int, int, int)> sky;                                           // the sky over a block, which a daylight detector reads (may be null: no detector ever changes)
        // How many things hold the block's inventory open (ChestBlockEntity.getOpenCount): TrappedChestBlock.ownSignal is that count, capped at
        // fifteen, so a trapped chest gives a signal while its window is open -- and a strong one to the block under it. Null: nothing is open.
        std::function<int(int, int, int)> containerOpeners;
        // Many block changes at once: between the two, the world only records the sections it touched and remeshes and relights them once, at the end
        // (a wire that changes sixty times in one propagation used to remesh its section sixty times). Counted, so they may nest. May be null.
        std::function<void()> beginBatch, endBatch;
        // A sculk sensor takes a vibration from (x, y, z) and it travels to the sensor at (tx, ty, tz) in `ticks` (VibrationSystem's VibrationParticleOption,
        // which the game sends out as the vibration is chosen). May be null.
        std::function<void(int x, int y, int z, int tx, int ty, int tz, int ticks)> vibrationSignal;
    };

    Redstone(const Level& level, Host host, std::uint32_t seed, std::shared_ptr<const BlockBehaviours> behaviours = nullptr);

    // One game tick: the delayed parts (torches, repeaters, buttons, lamps ...) and the pressure plates.
    void tick();
    // A block was put at (x, y, z) or changed: whatever redstone is near is looked at again, at once.
    // `previous` is the block that stood there before, when the caller knows it: a lamp that only lit up or a door that only opened cannot change the
    // power any dust reads, so the wire networks already worked out in this pass are then left as they are.
    void blockChanged(int x, int y, int z, const Block* previous = nullptr);
    // A right click on the block: a lever, button, door, trapdoor or fence gate does its thing. True if it did. `playerFacing` is the
    // horizontal way the player faces ("south", "west", "north", "east"), when a player made the click: a fence gate opened by one that
    // faces it turns to face away (FenceGateBlock.useWithoutItem). Empty: the gate keeps its facing.
    bool use(int x, int y, int z, std::string_view playerFacing = {});
    // ButtonBlock.entityInside: an arrow in a wooden button presses it (canButtonBeActivatedByArrows: stone and metal ones are not).
    void arrowPress(int x, int y, int z);
    // LecternBlock.signalPageChange: a page turn powers the lectern (POWERED) for two ticks, and the block under it hears that. Called by the game
    // when the page actually changes.
    void lecternPageChanged(int x, int y, int z);
    // BlockBehaviour.onExplosionHit with an explosion whose block interaction is TRIGGER (canTriggerBlocks): a button is pressed, a
    // lever pulled, a bell rung, an unpowered wooden/copper door or trapdoor and any unpowered fence gate toggled, a lit candle
    // snuffed, nearby bees of a hive angered. Campfires, iron doors/trapdoors and everything else are left alone. True when the block
    // answered.
    bool windCharge(int x, int y, int z);
    // TargetBlock.onProjectileHit: a projectile struck the block at a point of the given face (a face of the six directions), an arrow or something else: the
    // block gives out 1 at the rim to 15 in the centre of that face, for 20 ticks (an arrow) or 8, unless its own tick is already running.
    // Returns the signal the target now gives (1..15), or 0 when the block is not a target that the hit reached.
    int projectileHit(int x, int y, int z, double hitX, double hitY, double hitZ, int face, bool arrow);
    // A vibration (VibrationSystem): something happened at (x, y, z) that a sculk sensor can hear -- a block put down or broken, a step, an item
    // used, a projectile. `frequency` is its game event's frequency (the `vibration` table above): a sensor's redstone output is NOT the frequency
    // but how near the event was, while the frequency is what its comparator reads back.
    void vibrate(int x, int y, int z, int frequency);
    // Whether vibrate() would give this vibration to a sculk sensor, without giving it: the sensors of the same radius, phase and occlusion tests.
    // A sneaking step is refused by the sensors that would have taken it (VibrationSystem.isValidVibration, AVOID_VIBRATION).
    [[nodiscard]] bool vibrationListened(int x, int y, int z, int frequency) const;
    // TripWireBlock.playerWillDestroy: a player broke the block at (x, y, z) holding `shears` in the main hand -- a piece of string cut that way is
    // left disarmed, and the line through it no longer counts as attached (which drops the signal its hooks were giving). Call it before the block goes.
    void playerWillDestroy(int x, int y, int z, bool shears);
    // LightningRodBlock.onLightningStrike: a bolt struck the rod, which gives fifteen for the next eight ticks.
    void lightningStrike(int x, int y, int z);
    // ServerLevel.findLightningRod: the rod nearest (x, z) within 128 blocks that `open` says stands under the sky, so that a bolt goes to it.
    [[nodiscard]] std::optional<std::array<int, 3>> lightningRodNear(int x, int z, const std::function<bool(int, int, int)>& open) const;
    // The strength of the signal a block gives a neighbour (for the debug screen and the tests): the best of its six neighbours.
    [[nodiscard]] int bestNeighborSignal(int x, int y, int z) const;
    [[nodiscard]] int pending() const { return static_cast<int>(due_.size()); }
    // ShelfBlock's side chain (SideChainPartBlock.getAllBlocksConnectedTo): the powered shelves joined to the one at (x, y, z), from the left
    // end to the right, that one included; empty when that block is not a powered shelf.
    [[nodiscard]] std::vector<std::array<int, 3>> shelfChain(int x, int y, int z) const;

private:
    enum Kind : std::uint8_t { kNone, kWire, kTorch, kWallTorch, kLever, kStoneButton, kWoodButton, kStonePlate, kWoodPlate, kLightPlate, kHeavyPlate, kLamp, kRedstoneBlock, kRepeater, kComparator, kObserver, kPiston, kDoor, kIronDoor, kTrapdoor, kIronTrapdoor, kGate, kTnt, kDetectorRail, kDispenser, kCrafter, kLectern, kRail, kPlainRail, kNoteBlock, kDaylight, kTarget, kTripwireHook, kTripwire, kSculkSensor, kCalibratedSculkSensor, kCopperBulb, kJukebox, kLightningRod, kTrappedChest, kHopper, kBell, kDripleaf, kShelf, kStructureBlock };

    // The blocks a piston moves, in the order they are written (PistonStructureResolver): `move` is the structure in the order it is
    // written, `destroy` the blocks the move breaks on its way (a torch, a rail, water in front of the head).
    struct PushStructure {
        std::vector<std::array<int, 3>> move;
        std::vector<std::array<int, 3>> destroy;
    };

    [[nodiscard]] Block block(int x, int y, int z) const { return level_.block(x, y, z); }
    [[nodiscard]] Kind kindOf(Block b) const { return kinds_[registry_.state(b).block]; }
    [[nodiscard]] bool isTrue(Block b, const char* property) const { return registry_.get(b, property) == "true"; }
    [[nodiscard]] int faceOf(Block b, const char* property = "facing") const;
    [[nodiscard]] bool conductor(Block b) const;
    [[nodiscard]] int emitted(Block b, int x, int y, int z, int dir, bool direct) const;
    [[nodiscard]] int signalAt(int x, int y, int z, int dir) const;
    [[nodiscard]] int directSignalTo(int x, int y, int z) const;
    // PoweredRailBlock.findPoweredRailSignal: a signal reaching a rail of the same kind within eight along the line.
    [[nodiscard]] bool railSignal(int x, int y, int z, int way) const;
    [[nodiscard]] int wireTargetStrength(int x, int y, int z) const;
    [[nodiscard]] int connectingSide(int x, int y, int z, int dir, bool canConnectUp) const;  // 0 none, 1 side, 2 up
    [[nodiscard]] bool connectsTo(Block b, int dir) const;
    [[nodiscard]] Block wireState(int x, int y, int z, Block current) const;
    [[nodiscard]] int repeaterInput(int x, int y, int z, Block b) const;
    [[nodiscard]] bool sturdy(Block b) const;
    [[nodiscard]] int attachedFace(Block b) const;  // the face of the block a lever or button stands on, as a direction from it to the block
    // PistonBaseBlock.getNeighborSignal: the power that moves a piston. `facing` is the side the piston pushes out of, which it never reads.
    [[nodiscard]] bool pistonSignal(int x, int y, int z, int facing) const;
    // PistonBaseBlock.isPushable: whether a piston may move the block of the given height at all, where `allowDestroy` lets it break a POPPED block and `direction`
    // is the way the structure is going (a glazed terracotta may only be pushed the way it faces).
    [[nodiscard]] bool pistonPushable(Block b, int y, int pushDir, bool allowDestroy, int direction) const;
    [[nodiscard]] bool stickyBlock(Block b) const;                         // PistonStructureResolver.isSticky: slime and honey
    [[nodiscard]] bool sticksTogether(Block a, Block b) const;             // PistonStructureResolver.canStickToEachOther
    // PistonStructureResolver: the blocks a piston moves, and the ones it breaks on the way. `plan.move` comes back in the game's own order: the far end of every
    // run first, each run ending with the cell nearest the piston.
    bool resolvePush(int x, int y, int z, int facing, bool extending, PushStructure& out) const;
    bool addBlockLine(PushStructure& out, std::array<int, 3> pos, std::array<int, 3> dir, int pushDir, std::array<int, 3> pistonPos, bool extending) const;
    bool addBranchingBlocks(PushStructure& out, std::array<int, 3> pos, int pushDir, std::array<int, 3> pistonPos, bool extending) const;
    void reorderAtCollision(PushStructure& out, std::size_t at, std::size_t from) const;
    // NoteBlock.setInstrument: what the block above or below a note block makes it sound like ("" for none).
    [[nodiscard]] std::string noteInstrument(int x, int y, int z) const;
    // ComparatorBlock: the rear input (a block's signal, or a block entity's own analog value) and the strongest side input.
    [[nodiscard]] int comparatorRear(int x, int y, int z, Block b) const;
    [[nodiscard]] int analogAt(int x, int y, int z) const;  // the analog output of the block there, or -1 when it has none
    [[nodiscard]] int comparatorSides(int x, int y, int z, Block b) const;
    [[nodiscard]] int comparatorOutput(int x, int y, int z, Block b) const;  // what the comparator would hold as its output now
    [[nodiscard]] int storedComparator(int x, int y, int z) const;           // what it is holding now (ComparatorBlockEntity)
    // DiodeBlock.isLocked: a repeater beside another diode that points into it, that diode powered, holds its output where it is.
    [[nodiscard]] bool repeaterLocked(int x, int y, int z, Block b) const;
    // TripWireBlock.updateShape and shouldConnectTo: a piece of string runs to the piece beside it and to a hook that points back at it.
    [[nodiscard]] Block tripwireState(int x, int y, int z, Block current) const;
    // TripWireBlock.checkPressed: the string is powered while a living thing (or an item) lies in its shape.
    void tripwireCheck(int x, int y, int z);
    // TripWireBlock.updateSource: the string changed, so the hooks at its two ends (south and west of it) work their line out again.
    void tripwireSource(int x, int y, int z, Block source);
    // TripWireHookBlock.calculateState: the whole line from a hook -- the far hook, the strings between them, whether the line is attached and
    // what it is giving out. `wireSource` is the distance of the string that asked (the game re-reads its state from `source` that tick), or -1.
    void hookState(int hx, int hy, int hz, int wireSource, Block source);
    // TripWireHookBlock.emitState: the four clicks a line makes as it is attached, powered, unpowered and let go.
    void hookSound(int x, int y, int z, bool attached, bool powered, bool wasAttached, bool wasPowered);
    // The hooks and the sculk sensors this world has looked at: the first so that a line whose far end changes is worked out again (there is no
    // removal notification here), the second because a vibration looks for a sensor near the event that raised it.
    std::set<std::array<int, 3>> hooks_;
    std::set<std::array<int, 3>> sensors_;
    std::set<std::array<int, 3>> rods_;  // the lightning rods seen
    // SculkSensorBlock.activate and its own tick: what a sensor has in flight (when the vibration lands, how strong it is, of what frequency),
    // and the frequency of the last one that reached it -- SculkSensorBlockEntity's lastVibrationFrequency, which its comparator reads.
    struct Vibration {
        long long arrives = 0;
        int power = 0;
        int frequency = 0;
    };
    std::map<std::array<int, 3>, Vibration> sensorFlight_;
    std::map<std::array<int, 3>, int> sensorFrequency_;
    std::set<std::array<int, 3>> tripwires_;  // the strings seen, checked every tick for something in them (as the plates are)
    void sensorActivate(int x, int y, int z, int power, int frequency);
    // The blocks in BlockTags.OCCLUDES_VIBRATION_SIGNALS: wool, and nothing else. A vibration that has one of these on the line between where it
    // happened and the sensor never reaches it (VibrationSystem.Listener.isOccluded).
    [[nodiscard]] bool occludesVibration(Block b) const;
    // That test, read from the bytecode: two block centres, and six rays from the first one (each nudged a ten-thousandth of a block one way, because
    // a line drawn between two centres can run exactly along the edge of a cell) to the second, each walked cell by cell -- a wool block anywhere on
    // any of the six is enough. BlockGetter.traverseBlocks is the walk.
    [[nodiscard]] bool vibrationOccluded(int fx, int fy, int fz, int tx, int ty, int tz) const;
    // SculkSensorBlock.tryResonateVibration: an amethyst block beside the sensor rings at the vibration's own frequency, and its ring is a vibration
    // of that frequency from where the amethyst is, so another sensor can hear it.
    void resonate(int x, int y, int z, int frequency);
    [[nodiscard]] int sensorRadius(Block b) const { return kindOf(b) == kCalibratedSculkSensor ? 16 : 8; }        // (VibrationUser.getListenerRadius)
    [[nodiscard]] int sensorActiveTicks(Block b) const { return kindOf(b) == kCalibratedSculkSensor ? 10 : 30; }  // (SculkSensorBlock.getActiveTicks)

    // The dust network that the wire at (x, y, z) belongs to, worked out in one go instead of one wire at a time: every wire gets
    // max(what the blocks round it give, the strongest dust it reads - 1), the fixed point the one-wire-at-a-time evaluation only creeps towards (a line
    // that loses its source used to lose one level per round, each round touching every wire: quadratic in the length of the line, with a remesh and
    // forty-odd queued blocks for each change). Every wire whose block changes is written once. False: not done (the wire has no floor, or the network is
    // far too large), and the caller works the single wire out the old way.
    bool solveWireNetwork(int x, int y, int z);
    // The wires near a change are not "worked out" any more (see wireSettled_).
    void invalidateWires(int x, int y, int z);
    // Blocks that only take power and give none: a change in one of them (and nothing else) leaves every wire's input as it was.
    [[nodiscard]] static bool passiveKind(Kind k);

    void evaluate(int x, int y, int z);
    void schedule(int x, int y, int z, int delay);
    void runScheduled(int x, int y, int z);
    void process();
    void enqueue(int x, int y, int z);
    void enqueueAround(int x, int y, int z);  // the blocks that read the one at (x, y, z): it, its neighbours, and theirs
    void setOpen(int x, int y, int z, Block b, bool open, bool powered, bool sound);
    void press(int x, int y, int z, Block b, bool on);
    void plateCheck(int x, int y, int z);
    void weightedPlateCheck(int x, int y, int z);
    // DaylightDetectorBlock.updateSignalStrength, every twenty ticks (its block entity's own ticker) and when it is toggled.
    void daylightCheck(int x, int y, int z);
    // A shelf put down, moved or taken away (see blockChanged): its facing is the one it had when it went.
    struct ShelfChange {
        std::array<int, 3> at;
        int facing;  // the facing of the shelf that went (removed), or -1 for one that was put down
        bool removed;
    };
    // ShelfBlock.onPlace and ShelfBlock.affectNeighborsAfterRemoval, run on a change of shelf (see shelfChanged).
    void shelfChanged(const ShelfChange& change);
    void shelfOnPlace(int x, int y, int z);
    void shelfLetGo(int x, int y, int z, int facing);
    void shelfSetSide(int x, int y, int z, std::string_view side);
    [[nodiscard]] bool shelfJoins(int x, int y, int z, int facing) const;
    [[nodiscard]] int maxWeight(Block b) const { return kindOf(b) == kLightPlate ? 15 : kindOf(b) == kHeavyPlate ? 150 : 0; }
    void snd(const std::string& event, float volume, float pitch, int x, int y, int z) const {
        if (host_.sound) host_.sound(event, volume, pitch, x + 0.5, y + 0.5, z + 0.5);
    }

    const Level& level_;
    const BlockRegistry& registry_;
    std::shared_ptr<const BlockBehaviours> behaviours_;  // may be null: only the game's blocks answer
    Host host_;
    std::mt19937 rng_;
    std::vector<Kind> kinds_;
    std::vector<ShelfChange> shelfChanges_;  // shelves put down, moved or taken away since the last pass, in the order they changed
    int wireIndex_ = -1;
    long long time_ = 0;
    mutable bool wiresGivePower_ = true;  // (off while a wire works out its own strength, so that dust does not read dust through the signal it gives)
    bool processing_ = false;
    std::multimap<long long, std::array<int, 3>> due_;
    std::set<std::array<int, 3>> scheduled_;
    std::vector<std::array<int, 3>> queue_;
    std::set<std::array<int, 3>> queued_;
    // (how many blocks may wait to be looked at at once: far more than any build, so that a loop cannot starve the frame)
    static constexpr std::size_t kMaxQueued = 1u << 16;
    // The wires whose network was solved in the pass that is running (solveWireNetwork): they are not looked at again until a block near them
    // changes. Empty outside process(), so nothing stale can survive a pass.
    std::set<std::array<int, 3>> wireSettled_;
    bool applyingWire_ = false;               // a solved wire is being written: the change it makes to itself does not unsettle the network it belongs to
    std::array<int, 3> applyingAt_ = {0, 0, 0};
    std::set<std::array<int, 3>> plates_;  // pressure plates seen, checked every tick
    std::set<std::array<int, 3>> detectors_;  // daylight detectors seen, checked twenty ticks at a time
    // ComparatorBlockEntity.getOutputSignal: what a comparator is emitting now, which only changes on its own two-tick tick --
    // the block's state has no power property, so this stands in for the block entity the game keeps there.
    std::map<std::array<int, 3>, int> comparatorOut_;
    // RedstoneTorchBlock's own lists: the ticks a torch has toggled at recently (eight in sixty ticks burns it out), and
    // the torches that are dark until the 160-tick tick that lights them again.
    std::map<std::array<int, 3>, std::deque<long long>> torchToggles_;
    std::set<std::array<int, 3>> burned_;
};

}  // namespace falcon
