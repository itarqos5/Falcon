#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string_view>

namespace falcon {

// What a dispenser or a dropper does with the item it picked out of its nine slots. The game keeps one
// DispenseItemBehavior per item (DispenserBlock.DISPENSER_REGISTRY, filled by DispenserBlock.registerBehavior);
// this is that table cut down to the behaviours this client can actually carry out. An item with no entry here gets
// the game's own fallback, DefaultDispenseItemBehavior, which throws one item out in front as an item entity -- and
// that is also the only thing a dropper ever does (DropperBlock.getDispenseBehavior).
enum class DispenseKind : std::uint8_t {
    Fail,         // the chosen slot was empty: the game's NOOP, the block.dispenser.fail sound and nothing else
    Drop,         // DefaultDispenseItemBehavior: one item as an item entity in front (block.dispenser.dispense)
    Arrow,        // arrow, spectral_arrow, tipped_arrow: a real shot (a projectile that lands and sticks)
    Potion,       // splash_potion, lingering_potion: a thrown bottle that breaks where it lands
    Throw,        // snowball, the eggs, experience_bottle, wind_charge: thrown, and each does what it does where it breaks
    Fireball,     // fire_charge: a small fireball, which burns what it hits and lights the ground
    EmptyBucket,  // water_bucket, lava_bucket: a source of that fluid in front, the empty bucket left in the slot
    FillBucket,   // bucket: the fluid source in front goes into it, the full bucket left in the slot
    BoneMeal,     // bone_meal: the crop in front grows (the game's fallback is to throw it out instead)
    LightFire,    // flint_and_steel: fire in front, and a point of wear on the tool
    PrimeTnt,     // tnt: a primed TNT in the cell in front, whatever block is there
    PlaceBlock,   // a shulker box put down in front (ShulkerBoxDispenseBehavior)
    Boat,         // a boat or raft set on the water in front (BoatDispenseItemBehavior)
    Minecart,     // a minecart set on the rail in front (MinecartDispenseItemBehavior)
    Shear,        // shears: a full beehive gives its comb, or a sheep its wool (ShearsDispenseItemBehavior)
    Bottle,       // glass_bottle: honey out of a full beehive, or water from a source; thrown out otherwise
    WaterBottle,  // a potion: a bottle of water turns the dirt in front to mud; any other is thrown out
    Wax,          // honeycomb: the copper in front is waxed; thrown out otherwise
    ChargeAnchor, // glowstone: a charge into the respawn anchor in front; thrown out otherwise
    SpawnMob,     // a spawn egg or an armour stand: what it holds appears in the cell in front (SpawnEggItemBehavior)
    Rocket,       // firework_rocket: set off along the facing
    Equip,        // armour put on the player or a mob in front (EquipmentDispenseItemBehavior); thrown out with nobody there
    Brush,        // brush: a grown armadillo in front gives up a scute, and the brush wears by sixteen (BrushArmadilloDispenseBehavior)
    CarvedPumpkin, // carved_pumpkin: set down in an empty cell where a snow or iron golem's base stands, and the golem is made (SpawnGolemFromCarvedPumpkinDispenseBehavior)
    WitherSkull,  // wither_skeleton_skull: set down turned to the facing where a wither's base stands, and the wither is made if it completes (SpawnWitherFromWitherSkeletonSkullDispenseBehavior)
    ChestOnAnimal, // chest: strapped on the tamed donkey, mule or llama in front that has none (OptionalDispenseItemBehavior, AbstractChestedHorse); thrown out otherwise
};

// The behaviour an item has in a dispenser, looked up by its name without the namespace ("arrow", "bone_meal" ...), which
// is the game's DispenseItemBehavior registry keyed by item. Drop for anything the game drops and for what this client
// cannot do yet (the fallback is the game's own DefaultDispenseItemBehavior: one item thrown out in front).
[[nodiscard]] DispenseKind dispenseKindOf(std::string_view itemName);

// The face a dispenser's `facing` property names, in the order world/redstone.cpp uses for its six directions
// (0 east +X, 1 west -X, 2 up +Y, 3 down -Y, 4 south +Z, 5 north -Z); -1 for a name that is none of them.
[[nodiscard]] int dispenseFaceOf(std::string_view facingName);

// The block a dispenser that faces `face` works on (Direction relative to its position).
[[nodiscard]] std::array<int, 3> dispenseCell(int face, int x, int y, int z);

// Where the item or the shot leaves the block: the middle of the block, 0.7 of a block along the facing
// (DispenserBlock.getDispensePosition -- enough to be outside it).
[[nodiscard]] std::array<double, 3> dispensePosition(int face, int x, int y, int z);

// DispenserBlock.neighborChanged: what a change in power does to a dispenser. Fire: a signal has just arrived (the block
// takes `triggered` and a tick four ticks out); Clear: the signal went away (the block gives `triggered` up); None: the
// power is as it was. A held signal fires once, which is what keeps a dispenser from firing every tick.
enum class DispenseEdge : std::uint8_t { None, Fire, Clear };
[[nodiscard]] DispenseEdge dispenseEdge(bool powered, bool triggered);

// DispenserBlockEntity.getRandomSlot: one of the non-empty slots, each with the same chance. The game walks the slots
// once and takes a slot when nextInt(how many non-empty slots it has seen) comes up 0, so `nextInt` is given 1, 2, 3 ...
// in turn; -1 when every slot is empty (the firing then fails).
[[nodiscard]] int dispenseRandomSlot(const Container& items, const std::function<int(int)>& nextInt);

// What the cell in front of the block holds, as far as a firing needs to know. The registry is the world's own
// (blockRegistry()); the callbacks answer for one cell (BlockPhysics has canPlaceFireAt and canBoneMeal).
struct DispenseWorld {
    const BlockRegistry& registry;
    std::function<Block(int, int, int)> block;         // the block at a cell (Air past the edge of the world)
    std::function<bool(int, int, int)> canPlaceFire;   // BlockPhysics::canPlaceFireAt
    std::function<bool(int, int, int)> canBoneMeal;    // BlockPhysics::canBoneMeal
    std::function<bool(int, int, int)> canSpawnGolem;  // a snow or iron golem's base stands with its head in that cell (CarvedPumpkinBlock.canSpawnGolem)
    std::function<bool(int, int, int)> canSpawnWither; // WitherSkullBlock.canSpawnMob: a wither's base stands with its head in that cell, not peaceful
    std::function<float()> random;                     // a number in [0, 1), for the six degrees of scatter a shot has
    std::function<bool(int, int, int)> takesChestIn;   // a tamed donkey, mule or llama with no chest has its box in that cell (AbstractChestedHorse)
};

// What one firing does, worked out from the item and what is in front of the block. The caller carries it out: it knows
// the item entities, the shots, the bottles, the blocks and the physics.
struct DispensePlan {
    DispenseKind kind = DispenseKind::Fail;
    ItemStack stack;                     // the one item that leaves the slot, components and all (empty for Fail)
    std::array<int, 3> cell{};           // the cell in front: where a block goes, or what bone meal and fire work on
    std::array<double, 3> position{};    // where a shot or a dropped item starts
    std::array<double, 3> velocity{};    // a shot's speed in blocks a tick (a dropped item's toss is the caller's)
    Block block = Block::Air;            // the block a PlaceBlock puts down
    Item replacement = Item::Air;        // what the slot holds after an item that turns into another (a bucket); Air: the stack loses one
    int wear = 0;                        // what the item in the slot wears when it is used (flint and steel: one point)
};

// DispenseItemBehavior: what `stack` (the stack in the chosen slot) turns into a firing, given what is in front of a
// block at (x, y, z) that faces `face`. With `dropper` the one dropper behaviour is used instead (DropperBlock).
[[nodiscard]] DispensePlan planDispense(const ItemStack& stack, int face, int x, int y, int z, const DispenseWorld& world, bool dropper = false);

// The sound a firing makes: the game's level events 1000 ("block.dispenser.dispense"), 1001 ("block.dispenser.fail")
// and 1002 ("block.dispenser.launch", for a shot).
[[nodiscard]] const char* dispenseSound(DispenseKind kind);

// A few words for the log line of a firing ("shot an arrow", "dropped the item", "primed TNT" ...).
[[nodiscard]] const char* dispenseKindName(DispenseKind kind);

}  // namespace falcon
