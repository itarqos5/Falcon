#pragma once

// The mobs of a singleplayer world: pigs and zombies, endermen and creepers, their bodies (the game's LivingEntity physics), their wits (goals: wander, look, flee, chase, strike, shoot,
// swell, teleport), their coming and going (NaturalSpawner and the despawn rules) and what they leave behind. Falcon's mobs are its own simplification of the game's brains: a mob
// walks a path it finds with A* over the blocks, not the game's PathNavigation, and a goal is a few lines, not a goal selector with priorities; the numbers (health, speed,
// damage, ranges, cooldowns, drops) are the game's.
//
// Nothing here draws: the session reads `mobs()` and gives each one to MobRenderer. Nothing here knows about the session either: what a mob needs from the world it asks of `MobsHost`.

#include "falcon/assets/nbt.hpp"
#include "falcon/world/breeding.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/difficulty.hpp"
#include "falcon/world/dragon.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/model_anim.hpp"
#include "falcon/world/model_anim.hpp"
#include "falcon/world/mount.hpp"
#include "falcon/world/spawn_tables.hpp"
#include "falcon/world/trading.hpp"
#include "falcon/world/villager_gossip.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

class BlockTags;

enum class MobKind : std::uint8_t { Passive, Neutral, Hostile };

// What sets a species apart; the AI reads these.
enum MobTrait : std::uint32_t {
    kMobBurnsInDaylight = 1u << 0,    // zombie, skeleton: sunlight sets them on fire
    kMobCreeper = 1u << 1,            // swells when near the player and blows up
    kMobArcher = 1u << 2,             // shoots arrows from a distance
    kMobTeleports = 1u << 3,          // enderman
    kMobAngryWhenLookedAt = 1u << 4,  // enderman: a look at its head makes it hostile
    kMobFlies = 1u << 5,              // blaze, ghast: no walking, no gravity
    kMobHurtByWater = 1u << 6,        // enderman
    kMobFireImmune = 1u << 7,         // blaze, ghast, zombified piglin
    kMobNeutralInDaylight = 1u << 8,  // spider: only attacks when the light is dim, or once hit
    kMobLeaps = 1u << 9,              // spider: jumps at its target
    kMobClimbs = 1u << 10,            // spider: walls are no obstacle
    kMobFireballs = 1u << 11,         // blaze (small fireballs), ghast (a big one)
    kMobNoFallDamage = 1u << 12,      // chicken
    kMobLaysEggs = 1u << 13,
    kMobAngryWhenHurt = 1u << 14,     // zombified piglin: neutral until hit, then it and the others near it come for the player
    kMobSlowFall = 1u << 15,          // chicken: flaps its wings
    kMobDragon = 1u << 16,            // the Ender Dragon: circles the island, charges and spits fire, is healed by the crystals
    kMobCrystal = 1u << 17,           // an end crystal: does not move, goes off when it is hurt
    kMobFangs = 1u << 18,             // evoker: raises a line of fangs towards its target (Evoker's attack spell)
    kMobCube = 1u << 19,              // slime, magma cube: comes in sizes 1, 2 and 4, hops, splits when it dies
    kMobSwims = 1u << 20,             // swims freely in water, without gravity (squid, fish, dolphin ...)
    kMobWaterBound = 1u << 21,        // runs out of air on land (WaterAnimal.handleAirSupply)
    kMobRooted = 1u << 22,            // shulker: stays on its block
    kMobNoClip = 1u << 23,            // vex: flies through blocks
};

// One node's block path type (26.4.1 PathType in declaration order, the worst type wins in a footprint).
enum class MobPathKind : std::uint8_t {
    Blocked, Open, Walkable, WalkableDoor, DropDown, PowderSnow, OnTopOfPowderSnow, Fence, Lava, Water, WaterBorder, Rail, UnpassableRail,
    FireInNeighbor, Fire, DamagingInNeighbor, Damaging, DoorOpen, DoorWoodClosed, DoorIronClosed, Breach, Leaves, Sticky, AvoidInAir,
    DamageCautious, OnTopOfDropDown, BigMobsCloseToDanger,
    Count,
};
inline constexpr int kMobPathKindCount = static_cast<int>(MobPathKind::Count);

// The path rules a species' 26.4.1 constructors install on its PathNavigation/NodeEvaluator (Mob.setPathfindingMalus, setCanOpenDoors, setCanFloat,
// setCanWalkOverFences, FloatGoal, AmphibiousPathNavigation): its NodeEvaluator flags and its per-PathType malus overrides.
struct MobSpeciesPath {
    bool canFloat = false;                 // NodeEvaluator.canFloat: FloatGoal or setCanFloat in the constructor/createNavigation
    bool canOpenDoors = false;             // NodeEvaluator.canOpenDoors: setCanOpenDoors (Villager, CopperGolem, AbstractPiglin, Vindicator)
    bool canPassDoors = true;              // NodeEvaluator.canPassDoors (only WaterBoundPathNavigation sets false, on its SwimNodeEvaluator)
    bool canWalkOverFences = false;        // Camel: GroundPathNavigation.setCanWalkOverFences(true)
    bool amphibious = false;               // AmphibiousPathNavigation: AmphibiousNodeEvaluator and its temp pos/ground Y/direct move/stable destination rules
    bool frog = false;                     // Frog$FrogPathNavigation / FrogNodeEvaluator: frog_prefer_jump_to, shallow-water preference, WATER_BORDER corners
    bool prefersShallowSwimming = false;   // FrogNodeEvaluator(true)
    bool canStandOnFluid = false;          // Strider: stands on lava
    bool snifferWater = false;             // Sniffer.onPathfindingStart/Done: WATER 0 while on fire or in water, -1 otherwise
    std::array<float, kMobPathKindCount> malus{};
    std::uint32_t malusMask = 0;
    void setMalus(MobPathKind kind, float value) {
        const int i = static_cast<int>(kind);
        malus[static_cast<std::size_t>(i)] = value;
        malusMask |= (1u << i);
    }
    [[nodiscard]] std::optional<float> malusOverride(MobPathKind kind) const {
        const int i = static_cast<int>(kind);
        return (malusMask & (1u << i)) != 0 ? std::optional<float>(malus[static_cast<std::size_t>(i)]) : std::nullopt;
    }
};

struct MobSpecies {
    const char* id;  // "zombie"
    MobKind kind;
    float health;
    float speed;   // the movement speed attribute
    float attack;  // melee damage before the difficulty scales it (0: none)
    float follow;  // how far it notices a player, in blocks
    std::uint32_t traits;
    int xp;
    // PathNavigation.setRequiredPathLength: the floor under getMaxPathLength() = max(FOLLOW_RANGE, requiredPathLength).
    float requiredPathLength = 16.0f;
    MobSpeciesPath path{};
};

[[nodiscard]] const MobSpecies* mobSpecies(const std::string& id);
// Mob.canBeLeashed: the creatures a lead goes on: no monster (the game's Enemy) and no villager.
[[nodiscard]] bool mobTakesLead(const MobSpecies& species);
[[nodiscard]] const std::vector<MobSpecies>& allMobSpecies();

// ---- what a mob wears and holds (the game's entity equipment) ----
// The five places it can be (the game's EquipmentSlot): what the main hand holds, and the four armour slots.
enum MobSlot : std::uint8_t { kMobHand = 0, kMobHead, kMobChest, kMobLegs, kMobFeet, kMobSlotCount };

// The armour a mob's kit adds up to, the way GameSession::armorPoints adds up the player's: the pieces worn in the four armour slots.
struct MobArmor {
    float points = 0.0f;
    float toughness = 0.0f;
};
[[nodiscard]] MobArmor mobArmorOf(const std::array<ItemStack, kMobSlotCount>& items);
// CombatRules.getDamageAfterAbsorb: what a blow of `amount` does through this armour. Armour takes up to four fifths of a hit (more of a small
// one, through the 20 % floor) and no more than twenty points ever count; toughness makes armour tell against a big blow. Without armour the blow
// is unchanged, and it is what the player's own armour does to a player, so a mob and a player take a blow alike.
// `armorBreach` is the weapon's armor_effectiveness add (Breach: -0.15 a level from the first, counted onto the armour fraction before it is cut).
[[nodiscard]] float mobDamageThroughArmor(float amount, const MobArmor& armor, float armorBreach = 0.0f);

// What a mob of a species comes with at spawn, by item name: the four armour slots (nullptr for an empty one), the hand, and whether it may pick
// loot up (Mob.populateDefaultEquipmentSlots overridden per mob, and DifficultyInstance.getSpecialMultiplier: 0.75 on Easy, 1.0 on Normal, 1.5 on
// Hard). `random` is the caller's source, so that the roll can be tried without a world (world/mob.cpp has the game's numbers and the reason for
// each one). A species that carries no kit comes back empty.
struct MobKit {
    std::array<const char*, 4> armor{{nullptr, nullptr, nullptr, nullptr}};  // head, chest, legs, feet
    const char* hand = nullptr;
    float handDropChance = 0.085f;  // Mob's DEFAULT_EQUIPMENT_DROP_CHANCE for most weapons; a zombie's iron sword is the game's 2.0 (always drops)
    bool canPickUpLoot = false;
};
// special is the regional DifficultyInstance.getSpecialMultiplier of the place the mob is spawned at; a negative one takes the world's
// difficulty alone (the plain multiplier, with no time or moon in it).
[[nodiscard]] MobKit rollMobKit(const std::string& type, int difficulty, const std::function<float()>& random, float special = -1.0f);

// Where an item goes on a mob (its own equippable slot: a helmet on the head, a sword in the hand) — kMobSlotCount for an item a mob never wants
// (a block, food, a tool it cannot use). Mob.canHoldItem, which asks the item's Equipable.
[[nodiscard]] MobSlot mobSlotFor(const ItemStack& stack);
// Mob.canReplaceCurrentItem: whether a mob that can pick loot up should swap what it has in `slot` for this item. An empty slot always takes it;
// otherwise a better item wins — armour by the armour and toughness of the piece, the hand by the damage the weapon adds. A kind of item it is
// already holding, or an item it cannot wear, is never swapped.
[[nodiscard]] bool mobWantsItem(const std::array<ItemStack, kMobSlotCount>& items, const ItemStack& stack, MobSlot* slot = nullptr);

// The bucket item a fish is carried in (MobBucketItem: a cod in a cod_bucket), and the other way round — the species a bucket holds, "" for a
// bucket that holds no fish (a water bucket, an axolotl's). The game's own pairs: cod, salmon, pufferfish and tropical_fish. An axolotl's and a
// tadpole's bucket have no species to put back here.
[[nodiscard]] std::string fishBucketItem(const std::string& species);
[[nodiscard]] std::string fishSpeciesOfBucket(const std::string& itemName);
// TropicalFish.saveToBucketTag and its reading back: the components text a bucket of a tropical fish carries ("" for any other fish), and the packed
// variant read from such text (-1 when it has none).
[[nodiscard]] std::string tropicalBucketComponents(int variant);
[[nodiscard]] std::string axolotlBucketComponents(int variant);
[[nodiscard]] int axolotlVariantOfBucket(const std::string& components);  // -1 when the bucket holds none
[[nodiscard]] int tropicalVariantOfBucket(const std::string& components);
// Crackiness.WOLF_ARMOR.byDamage: how worn a wolf's armour shows, 0 whole, 1 low, 2 medium, 3 high cracks (the fraction left under 0.95, 0.69 and 0.32).
[[nodiscard]] int wolfArmorCracks(int damage, int maxDamage);

// What a villager works with (world/trading.hpp): the profession one of the blocks within sixteen blocks gave it (Villager's POI claim,
// Villager.assignProfessionWhenSpawned and VillagerProfession), the level its experience buys (Villager.setVillagerXp), the offers of that
// level (Villager.updateTrades), and when it last restocked (Villager.restock: twice a day, 2400 ticks apart at the least).
struct VillagerTrader {
    std::string profession;                       // "" while it has no workstation ("none"); a "nitwit" never trades
    int level = 0;                                // 1 novice .. 5 master, 0 until a workstation is claimed
    int xp = 0;                                   // Villager.VILLAGER_XP
    std::array<int, 3> workstation{-1, -1, -1};   // the block it works at (the game's JOB_SITE memory); -1 for none
    std::vector<MerchantOffer> offers;            // the offers of every level it has reached, in the order it made them
    int restocksToday = 0;
    int lastRestock = 0;                          // game time of the last restock
    int lastRestockDay = -1;                      // the day of it (the counter of the two a day)
    int food = 0;                                 // Villager.foodLevel: what it has eaten and not yet spent on a child
    std::array<ItemStack, 8> inventory{};         // its eight slots: the food, wheat and seeds it has picked up
    std::array<int, 3> farm{0, -1000, 0};         // HarvestFarmland.aboveFarmlandPos, under the world for none (not saved)
    long long farmOk = 0;                         // HarvestFarmland.nextOkStartTime (not saved)
    VillagerGossip gossip;                        // what it thinks of each player (Villager.gossips)
    long long workCheck = 0;                      // WorkAtPoi.lastCheck: the game time of its last look at the job site (not saved)
    int meetPartner = 0;                          // the villager it is talking to at the bell (TradeWithVillager's interaction target; 0: none)
};

// A warden's brain (world/mob_special.cpp: Warden, WardenAi, AngerManagement and the behaviours in ai/behavior/warden): its pose and how long it has
// been in it, the memories that run out (the dig clock, the sniff, sonic boom and vibration cooldowns, the disturbance it goes to investigate), and
// its anger per suspect. The player is suspect 0: Falcon has no other mob that reports who struck it.
struct WardenMind {
    enum class Pose : std::uint8_t { Standing, Emerging, Digging, Roaring, Sniffing };
    struct Suspect {
        int id = 0;     // 0: the player
        int anger = 0;  // 0..150 (AngerManagement.MAX_ANGER)
    };
    Pose pose = Pose::Standing;
    int poseAge = 0, poseLength = 0;  // ticks since the pose began, and how long it lasts (EMERGE 134, DIG 100, ROAR 84, SNIFF 84)
    int digCooldown = 0;              // DIG_COOLDOWN: the calm ticks before it digs back into the ground (1200 from spawn); 0 once it has run out
    bool attacking = false;           // ATTACK_TARGET: the player is the one it fights
    bool roarTarget = false;          // ROAR_TARGET: it roars at its angriest suspect before it attacks
    std::vector<Suspect> suspects;    // AngerManagement's suspects
    int sniffCooldown = 0;            // SNIFF_COOLDOWN
    int vibrationCooldown = 0;        // VIBRATION_COOLDOWN: the ticks it does not hear a vibration after one
    int recentProjectile = 0;         // RECENT_PROJECTILE: the ticks since a projectile the player shot was heard
    int sonicCooldown = 0;            // SONIC_BOOM_COOLDOWN
    int attackCooling = 0;            // ATTACK_COOLING_DOWN: no melee while a sonic boom is charged
    int sonicAge = -1;                // ticks into the sonic boom's charge (-1: none)
    int disturbance = 0;              // DISTURBANCE_LOCATION: the ticks left of it (0: none)
    std::array<int, 3> disturbanceAt{};
};

// A breeze's brain (Breeze and BreezeAi's Shoot): its pose, how long it has been in it, and the memories with a clock (BREEZE_SHOOT_COOLDOWN, and
// BREEZE_SHOOT, the shot it may take now). Not saved.
struct BreezeMind {
    enum class Pose : std::uint8_t { Standing, Inhaling, LongJumping, Sliding, Shooting };
    Pose pose = Pose::Standing;
    int poseAge = 0;       // ticks since the pose began
    int shootMemory = 0;   // BREEZE_SHOOT: the ticks it may shoot for (0: it may not)
    int shootCooldown = 0; // BREEZE_SHOOT_COOLDOWN: 10 ticks after a shot
    int jumpCooldown = 0;  // BREEZE_JUMP_COOLDOWN: 10 ticks after a leap lands (2 when it was hurt)
    std::array<double, 3> jumpTarget{};  // BREEZE_JUMP_TARGET: where the leap it is preparing lands (the top of the block it aims at)
    std::array<double, 3> slideTarget{}; // WALK_TARGET of its slide: the block it slides to (Slide.start)
    int slideLimit = 0;                  // how many ticks the slide may take (MoveToTargetSink: 20 to 40)
    int jumpTrailTicks = 0;              // Breeze.jumpTrailStartedTick: the ticks of this leap that have left a trail (3 bits each, 5 ticks at most)
    int whirlTicks = 0;                  // Breeze.soundTick: the ticks to its next whirl, drawn from 1 to 80 each time it comes round (0: to be drawn)
};

// A sniffer's brain (Sniffer and SnifferAi): its state (Sniffer.State) and how long it has been in it, the digging clock (the seed's tick, the
// cooldown after a dig), and the places it has dug (SNIFFER_EXPLORED_POSITIONS, newest first). Not saved.
struct SnifferMind {
    enum class State : std::uint8_t { Idling, FeelingHappy, Scenting, Sniffing, Searching, Digging, Rising };
    State state = State::Idling;
    int stateAge = 0;         // ticks since the state began
    int stateLength = 0;      // how long a dig lasts (160 to 180 ticks)
    int seedAt = -1;          // DATA_DROP_SEED_AT_TICK: the tick the seed comes up, 120 ticks into a dig (-1: none)
    int cooldown = 0;         // SNIFF_COOLDOWN: the ticks before it may dig again (9600 after a dig that ran its course)
    bool digging = false;     // SNIFFER_DIGGING: it has a place to dig, and the dig is on (or about to be)
    bool happy = false;       // SNIFFER_HAPPY: it has just dug up a seed and feels happy about it (FeelingHappy)
    std::vector<std::array<int, 3>> explored;  // SNIFFER_EXPLORED_POSITIONS: the blocks it has dug (20 kept, newest first)
    bool hasTarget = false;                    // SNIFFER_SNIFFING_TARGET: a place it smelled and walks to (Searching)
    std::array<int, 3> target{};               // that place's standing block
};

struct Mob {
    int id = 0;
    int vehicle = 0;       // the mob it rides (a spider or chicken jockey); 0 for none
    int portalCooldown = 0;      // Entity.portalCooldown: 300 after it went through a portal, kept while it stands in one (saved)
    bool portalArrival = false;  // it came through a portal into this dimension: it is put at the matching portal once the dimension is entered
    bool trapped = false;  // a skeleton horse trap (SkeletonHorse.isTrap): it stands still until a player is within 10 blocks, then springs
    int trapTime = 0;      // ticks it has waited; a trap that is not sprung goes after 18000 (SkeletonHorse.tick)
    bool jockeyed = false;  // carries a rider that says where to go (a chicken under a baby zombie); found again each tick
    bool leashed = false;   // on a lead (Leashable), held by the player or by a fence
    bool tied = false;      // ... a fence, the one at `post` (the game's LeashFenceKnotEntity)
    int leashHolder = 0;    // ... another mob, by its id (WanderingTraderSpawner.tryToSpawnLlamaFor: a llama on its trader); 0 for the player or a fence. Not saved
    int caravanHead = 0;    // the llama this one walks behind in a caravan (Llama.caravanHead), 0 for none; not saved, as the game does not save it
    int caravanTail = 0;    // the llama that walks behind this one (Llama.caravanTail), 0 for none
    float caravanSpeed = 2.1f;  // LlamaFollowCaravanGoal.speedModifier: 2.1, times 1.2 each time the head is far away, up to 3
    int caravanCheck = 0;       // LlamaFollowCaravanGoal.distCheckCounter
    int offerFlowerTick = 0;  // an iron golem's poppy held out while above 0 (IronGolem.offerFlowerTick, OfferFlowerGoal's tick; not saved, as the game does not save it)
    int offerFlowerTo = 0;    // the villager it is held out to (its id), 0 for none
    std::array<int, 3> post{};
    // Where the other end of the lead is, for a mob that is on one.
    [[nodiscard]] std::array<double, 3> leadHolder(const std::array<double, 3>& player) const {
        if (!tied) return player;
        return {post[0] + 0.5, post[1] + 0.375, post[2] + 0.5};
    }
    const MobSpecies* species = nullptr;
    float width = 0.6f, height = 1.8f;
    float babyScale = 0.5f;  // the species' getAgeScale for a baby (set by applyAgeSize): its model and its box are this of the grown size
    bool screaming = false;  // a goat that screams (Goat.isScreamingGoat): it plays the screaming sounds
    float eyeHeight = 0.0f;  // the game's eye height for the species (EntityType.eyeHeight, scaled for a baby); 0: 0.85 of the box's height
    double x = 0.0, y = 0.0, z = 0.0;  // the middle of the feet
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    float yaw = 0.0f, yawo = 0.0f;  // the body, degrees (0 faces south, +z)
    float headYaw = 0.0f;           // the head against the body
    float headPitch = 0.0f;
    float health = 20.0f;
    bool onGround = false, inWater = false, inLava = false, horizontalCollision = false;
    double fallDistance = 0.0;
    int age = 0;
    int hurtTime = 0, invulnerable = 0, deathTime = 0;
    bool wolfWet = false, wolfShaking = false;  // Wolf.isWet and isShaking: in water or rain it is wet, and it shakes the water off on the ground
    float shakeAnim = 0.0f, shakeAnimO = 0.0f;  // Wolf.shakeAnim and shakeAnimO: 0 to 2 over one shake
    bool interested = false;  // Wolf.isInterested: a player with bone or its food is near (BegGoal); the head tilts to them
    int begTicks = 0;         // BegGoal.lookTime: how long the wolf keeps begging, 40 to 80 ticks
    float interestedAngle = 0.0f, interestedAngleO = 0.0f;  // Wolf.interestedAngle: eased towards 1 while interested, which tilts the head (getHeadRollAngle)
    int tendril = 0, tendrilOld = 0, heart = 0, heartOld = 0;  // a warden's tendril and heart animations (Warden.tendrilAnimation, heartAnimation): 10 when set, down to 0
    WardenMind warden;  // a warden's brain (only a warden uses it)
    BreezeMind breeze;  // a breeze's pose and clocks (only a breeze uses it)
    SnifferMind sniffer;  // a sniffer's state and digging clock (only a sniffer uses it)
    int croakTicks = 0;  // a frog's Croak behaviour: the ticks it has croaked (60 at most; its pose is CROAKING meanwhile)
    struct Effect {
        std::string id;
        int duration = 0, amplifier = 0;
    };
    std::vector<Effect> effects;  // status effects from a potion
    float absorption = 0.0f;      // what is left of the absorption effect's extra hearts, which a blow takes first
    float lastHurt = 0.0f;
    int killLooting = 0;  // the looting level of the player's blow that killed it (its drops roll with it)
    bool killedByFireball = false;  // set only while a large fireball's hit lands on it: a player's reflected one is the ghast's tears disc's killer
    bool killedByLightning = false;  // set only while a lightning bolt's hit lands on it: a turtle it kills leaves a bowl
    int giftCountdown = 0;  // GiveGiftToHero's timeUntilNextGift: the ticks a villager waits, with a hero in sight, before its next gift
    bool relaxing = false;  // a tamed cat lying on its owner's bed while the owner sleeps (Cat.CatRelaxOnOwnerGoal)
    float lieDown = 0.0f, lieDownO = 0.0f, lieDownTail = 0.0f, lieDownTailO = 0.0f;  // a cat's lying down, and its tail's (Cat.updateLieDownAmount), this tick and the last
    float relaxOne = 0.0f, relaxOneO = 0.0f;  // a cat's relaxed head (Cat.updateRelaxStateOneAmount), this tick and the last
    // The blow that kills it, as its entity table's conditions see it (BlockLoot::rollMob): who struck (the attacker's type: "player", "skeleton",
    // "frog"), a frog's climate, and the projectile that carried the blow ("arrow", "fireball"). Set by the code that lands the blow, and cleared after it.
    std::string killAttacker;
    std::string killAttackerVariant;
    std::string killDirect;
    float limbSpeed = 0.0f, limbPos = 0.0f, limbSpeedO = 0.0f, limbPosO = 0.0f;  // The walk animation
    bool persistent = false;  // never despawns (a /summoned mob, a mob that was named)
    bool playerCreated = false;  // a golem the player built (IronGolem.isPlayerCreated): it never turns on them
    std::string customName;       // a name tag's, shown over it when looked at
    std::set<std::string> tags;  // /tag (the game's "Tags")
    double waypointRange = 0.0;  // the waypoint_transmit_range attribute: 0 for a mob until /attribute gives it one
    std::optional<std::uint32_t> waypointColor;  // /waypoint modify ... color (0xRRGGBB)
    std::string waypointStyle;                   // /waypoint modify ... style ("" is the default)
    std::optional<VillagerTrader> trader;  // a villager's job and offers; nothing for every other species
    // What it wears and holds, rolled at spawn from its species' kit (see rollMobKit) and changed as it takes better things off the ground. The
    // armour counts in hurt() exactly as the player's does, the weapon adds to its blow, and what it has is dropped when it dies.
    std::array<ItemStack, kMobSlotCount> equipment;
    std::array<float, kMobSlotCount> equipmentDropChance{{0.085f, 0.085f, 0.085f, 0.085f, 0.085f}};  // per slot, the game's 8.5 %
    bool canPickUpLoot = false;

    // goals
    std::vector<std::array<int, 3>> path;
    std::vector<MobPathKind> pathKinds;            // the block path type of every cell (empty: treat as walkable, e.g. a path set by a test)
    std::size_t pathIndex = 0;
    std::array<int, 3> pathGoal{0, 0, 0};          // the adjusted target cell of the current path (vanilla Path.targetPos)
    int repathTimer = 0;
    int stuckTimer = 0;                            // ticks the current path has been followed (kept for callers that age a path)
    int stuckCheckTimer = 0;                       // ticks to the next "has it moved?" check (the old fixed timer is retired)
    double stuckCheckX = 0.0, stuckCheckZ = 0.0;
    // PathNavigation / GroundPathNavigation state (world/mob.cpp): the search cache, the moved-distance and per-node timeout checks, and the doors a villager opened.
    int navTick = 0;                               // PathNavigation.tick
    int navFollowedTick = -1;                      // the tick followThePath last ran (one node advance a tick at most)
    int lastStuckCheck = 0;
    double lastStuckCheckX = 0.0, lastStuckCheckY = 0.0, lastStuckCheckZ = 0.0;
    std::array<int, 3> timeoutCachedNode{0, 0, 0};
    long long timeoutTimer = 0;
    long long lastTimeoutCheck = 0;
    double timeoutLimit = 0.0;
    bool navStuck = false;
    bool hasDelayedRecomputation = false;          // PathNavigation.hasDelayedRecomputation
    long long timeLastRecompute = 0;               // PathNavigation.timeLastRecompute (world gameTime)
    bool hasTargetPos = false;                     // PathNavigation.targetPos != null (only a successful createPath sets it; moveTo(Path) does not)
    int reachRange = 1;                            // PathNavigation.reachRange stored with targetPos by the last successful createPath
    bool canPathToTargetsBelowSurface = false;     // GroundPathNavigation.canPathToTargetsBelowSurface (skips findSurfacePosition when true)
    float maxVisitedNodesMultiplier = 1.0f;        // PathNavigation.maxVisitedNodesMultiplier handed to PathFinder.findPath
    std::vector<std::array<int, 3>> doorsToClose;  // InteractWithDoor's DOORS_TO_CLOSE memory
    std::array<int, 3> lastDoorNode{0, 0, 0};
    bool hasLastDoorNode = false;
    int doorCooldown = 0;
    bool canBreakDoors = false;  // Zombie.canBreakDoors: the BreakDoorGoal is on, and the navigation opens doors for the path through them
    bool breakingDoor = false;   // BreakDoorGoal is running: it is at the door breakDoor, and breakTime is its count of ticks there
    std::array<int, 3> breakDoor{0, 0, 0};
    int breakTime = 0;
    float moveSpeed = 0.0f;  // the speed modifier of the goal that moves it (0: standing)
    float navSpeed = 0.0f;   // PathNavigation.speedModifier: kept when a goal's path search returns null (airborne) or is skipped
    bool wantsJump = false;
    int wanderTimer = 0;
    int panic = 0;
    int target = 0;       // 1: the player (the only thing a mob hunts)
    bool sunFleeing = false;         // FleeSunGoal is running: the skeleton walks to the shaded cell in sunFleeTo
    std::array<double, 3> sunFleeTo{};
    int angry = 0;        // ticks of anger left (neutral mobs)
    int unseen = 0;       // ticks the target has been out of sight
    int attackCooldown = 0;
    // MeleeAttackGoal (world/mob.cpp): whether the goal runs, its target (a mob's id; 0: the player), the ticks to the next path
    // recalculation, the target position it last pathed to (pathedTargetX/Y/Z) and the tick its once-a-second canUse check last passed.
    bool meleeRunning = false;
    int meleeTargetMob = 0;
    int meleePathTimer = 0;
    double meleePathedX = 0.0, meleePathedY = 0.0, meleePathedZ = 0.0;
    int meleeLastCanUse = -20;
    int shootCooldown = 0;  // an archer's interval between shots (RangedBowAttackGoal's attackTime), run down while the bow is not drawn
    int bowDraw = -1;       // the ticks the bow has been drawn for the next shot (-1: not drawing; the arrow leaves at 20)
    // An illusioner's four mirror images (Illusioner.clientSideIllusionOffsets): the offsets they moved from and to, in blocks, and the ticks left of the move.
    std::array<std::array<double, 3>, 4> illusionFrom{}, illusionTo{};
    int illusionTicks = 0;
    int burn = 0;         // ticks it will burn
    int idle = 0;         // ticks without a player near (despawning)
    int ambientTimer = 0;
    int fuse = 0;         // creeper: ticks of swelling, 0..30
    int fuseDir = -1;     // +1 swelling, -1 calming
    bool charged = false; // a creeper lightning struck (Creeper's powered flag): twice the blast, and what it kills may leave its head
    // A mannequin (entity.Mannequin): whose skin it wears (its "profile" tag), how it stands and what is written under its name.
    std::shared_ptr<const NbtTag> profile;
    int stance = 0;  // Pose: 0 standing, 1 crouching, 2 swimming, 3 fall_flying, 4 sleeping
    bool immovable = false, hideDescription = false;
    std::string description;
    // A creaking a heart brought out (Creaking.setTransient): it cannot be harmed, and a blow on it is the heart's to feel.
    bool heartBound = false, heartHurt = false;
    std::array<int, 3> heartPos{};  // the block of the creaking heart that brought it
    int pickupTimer = 0;  // a sheared sulfur cube: the ticks it leaves blocks on the ground alone
    bool ignited = false; // lit with flint and steel: it swells and goes off whatever it sees
    Block carried = Block::Air;  // the block an enderman is walking about with
    std::array<int, 3> bed{-1, -1, -1};  // a villager's home: the bed it has claimed (y -1: none)
    bool resting = false;                // it is the rest activity and the villager is making for that bed or lying on it
    int hornsLost = 0;           // a goat that rammed something hard leaves a horn behind, two of them in all
    int teleportTimer = 0;
    int eggTimer = 0;
    float flyAngle = 0.0f;
    double flyTargetX = 0.0, flyTargetY = 0.0, flyTargetZ = 0.0;
    int flyTimer = 0;
    // A phantom (PhantomCircleAroundAnchorGoal): the block it circles round (Phantom.finalizeSpawn: five above where it spawned), the radius of its
    // circle, the height of its circle, which way it turns, the angle it is at, and whether the circle is running (its goal's start has run).
    std::array<int, 3> phantomAnchor{};
    float circleDistance = 0.0f, circleHeight = 0.0f, circleClockwise = 1.0f, circleAngle = 0.0f;
    bool circling = false;
    // A wither's two side heads (WitherBoss.nextHeadUpdate, idleHeadUpdates and the head's target): the tick each next looks for a shot, the count
    // of looks since it last shot (a blow adds three, and a count past fifteen sends a shot at a random point), and whether it has the player.
    std::array<int, 2> witherHeadNext{}, witherHeadIdle{};
    std::array<bool, 2> witherHeadTarget{};
    // A bee (game_session_bees.cpp): its hive, the flower it is at, how long it has been at it, its load and the crops that load has grown.
    std::optional<std::array<int, 3>> hive, flower;
    int pollinating = 0;
    int cropsGrown = 0;
    bool nectar = false;
    int burst = 0;  // blaze: fireballs left in this volley
    // The Ender Dragon (EnderDragon's phase manager): the phase (0 holding, 1 strafing, 2 landing approach, 3 landing, 4 takeoff, 5 sitting flaming, 6 sitting scanning,
    // 7 sitting attacking, 8 charging, 9 dying), its clock, the damage taken while perched (25 % of its health sends it back up), the crystal that heals it, the tint of the
    // breath attack and its wing beat (flapTime, eased from oFlapTime each frame).
    int dragonPhase = 0;
    float sittingDamageReceived = 0.0f;
    int dragonCrystalId = -1;
    int dragonFlameCount = 0;
    std::shared_ptr<DragonState> dragonState;  // the flight record, the parts and the phase's own state (made on its first tick)
    // EndCrystal: whether its bedrock base is left undrawn (one a player set down), whether nothing can break it (the pillars' crystals while the dragon
    // is being called back) and the cell its beam goes to.
    bool crystalHidesBase = false;
    bool crystalInvulnerable = false;
    bool hasBeamTarget = false;
    std::array<int, 3> beamTarget{};
    int dragonXp = 12000;  // EnderDragon.tickDeath: 12000 the first kill, 500 after (hasPreviouslyKilledDragon)
    float oFlapTime = 0.0f, flapTime = 0.0f;
    // A chicken's wing beat (Chicken.flap, flapSpeed, flapping and their old values): not saved, as the game does not save them.
    float oFlap = 0.0f, flap = 0.0f, oFlapSpeed = 0.0f, flapSpeed = 0.0f, flapping = 1.0f;
    double stepDist = 0.0;  // how far it has walked since its last footstep sound
    int size = 1;           // AbstractCubeMob's size (slime, magma cube)
    int air = 300;          // ticks a water animal lasts out of water
    int variant = 0;        // which of its species' looks (an axolotl's colour, a frog's climate)
    int preyId = -1;        // the mob an axolotl is biting (its AxolotlAi target): told to Axolotl.onStopAttacking when that one dies; -1 for none
    bool needsLook = false;  // fresh from spawn(): its biome's look is still to be rolled (Mobs::tickMob)
    int stateTicks = 0;     // the species' own clock (world/mob_special.cpp)
    bool ageLocked = false; // AgeableMob.isAgeLocked: a golden dandelion holds a baby's age; a tadpole's clock stops while it is set
    // LongJumpToRandomPos and LongJumpMidJump (a goat's leap): the cooldown (-1: not rolled yet), the leap chosen and the ticks it has been prepared
    // for (-1: none chosen), where the mob stood when it chose, and whether it is in the air on one. Not saved.
    int longJumpCooldown = -1;
    int longJumpPrepare = -1;
    std::array<double, 3> longJumpVector{};
    std::array<double, 3> longJumpStart{};
    bool longJumping = false;
    int witchPotion = 0;    // the potion a witch is drinking: 1 water breathing, 2 fire resistance, 3 healing, 4 swiftness (world/mob_special.cpp witch)
    // The illusioner's spells (SpellcasterIllager): the spell being prepared (0 none, 1 mirror, 2 blindness) and the ticks it has left to cast, the ticks
    // until each spell may come again (its own goal's nextAttackTickCount), and the target the blindness last went to (-1: the player). Not saved.
    int spellKind = 0, spellWarmup = 0, mirrorNext = 0, blindNext = 0, blindLastTarget = 0;
    int scuteTime = 0;      // an armadillo's ticks to its next scute (Armadillo.scuteTime); 0 until the first is picked
    // An armadillo (Armadillo.ArmadilloState: 0 idle, 1 rolling, 2 scared, 3 unrolling), the ticks in that state (inStateTicks), the danger's ticks left
    // (DANGER_DETECTED_RECENTLY), the sensor's clock to its next scan (ARMADILLO_SCARE_DETECTED, every five ticks), the ticks to its next peek, and
    // whether the danger was around last tick (ArmadilloAi.ArmadilloBallUp.dangerWasAround). Not saved.
    int armadilloState = 0, armadilloInState = 0, armadilloDanger = 0, armadilloScan = 0, armadilloPeek = 0;
    bool armadilloDangerWas = false;
    // A rabbit (Rabbit): the ticks of its landing delay (jumpDelayTicks), its hop's clock and length (jumpTicks, jumpDuration), whether it was on the ground
    // last tick (wasOnGround), the countdown to its idle head tilt (idleAnimationTimeout, -1 until it is first ticked), its carrot clock (moreCarrotTicks),
    // and the crop it makes for to eat (RaidGardenGoal's block, the farmland under a ripe carrot) and the ticks before it looks again. Not saved yet (the
    // game saves MoreCarrotTicks).
    int rabbitJumpDelay = 0, rabbitHopTicks = 0, rabbitHopDuration = 0, rabbitIdleTimeout = -1, moreCarrotTicks = 0, rabbitRaidDelay = 0;
    // A copper golem on its way to a chest (game_session_golems.cpp): where it is going, and whether it has got there and stands.
    std::optional<std::array<int, 3>> errand;
    bool errandThere = false;
    int copperStage = 0;  // CopperGolem.getWeatherState: the weathering stage of its copper (0 copper block, 1 exposed, 2 weathered, 3 oxidized)
    long long copperWeatherTick = -1;  // CopperGolem.nextWeatheringTick: the game tick of its next stage (-1 not set yet, -2 waxed), see world/copper_golem.hpp
    int ghastStill = 0;  // HappyGhast.serverStillTimeout: the ticks an adult happy ghast stays still (a player stands on it: 10 each tick they do)
    bool rabbitWasOnGround = false;
    std::optional<std::array<int, 3>> rabbitCrop;
    // A camel (Camel): whether it is dashing (Camel.isDashing: from a rider's dash until it is on the ground with under 50 ticks of its cooldown left, which is
    // mount.boostTime) and the countdown to its idle fidget (idleAnimationTimeout, 80 to 119 ticks). Not saved.
    bool camelDashing = false;
    int camelIdleTimeout = 0;
    // A nautilus's charge (ChargeAttack): whether it is charging, where the charge began and the unit direction it goes in. Not saved.
    bool nautilusCharging = false;
    std::array<double, 3> nautilusChargeStart{}, nautilusChargeDir{};
    // A schooling fish (AbstractSchoolingFish: cod, salmon, tropical fish): the fish it follows (its id, 0 for none), its school's size with itself
    // counted, the ticks to its next look for a school (FollowFlockLeaderGoal.nextStartTick, -1 until rolled) and whether that goal runs. Not saved.
    int schoolLeader = 0, schoolSize = 1, schoolNextStart = -1, schoolRecalc = 0;
    bool schoolRunning = false;
    int conversion = 0;     // ticks into turning into something else (ConversionTracker); a zombie villager being cured counts down
    int freezeTime = 0;     // Entity.getTicksFrozen: the cold of powder snow, 140 is frozen (then it is hurt every 40 ticks and its body shakes)
    float action = 0.0f;    // 0..1, how far into its own pose it is (a shulker's lid): what the renderer animates
    ModelAnimStarts animStart = noModelAnims();  // the tick each keyed animation of its model started on (world/model_anim.hpp); stopped at first
    // An allay or a parrot beside a jukebox that plays (Allay.setJukeboxPlaying, LivingEntity.setRecordPlayingNearby): the jukebox it dances to.
    bool dancing = false;
    std::array<int, 3> jukebox{};
    // An allay's duplication cooldown (Allay.duplicationCooldown): ticks until it can be duplicated again, 0 when it can. Not saved.
    int allayDuplicateCooldown = 0;
    // AllayAi's memories: the note block it likes (LIKED_NOTEBLOCK_POSITION) and how long that liking lasts (LIKED_NOTEBLOCK_COOLDOWN_TICKS, 600 from
    // each note it hears), and whether the player who gave it an item is its liked player (LIKED_PLAYER). Not saved.
    std::optional<std::array<int, 3>> likedNoteblock;
    int likedNoteblockCooldown = 0;
    bool likedPlayer = false;
    // A panda's two genes (Panda.Gene's ids: 0 normal, 1 lazy, 2 worried, 3 playful, 4 brown, 5 weak, 6 aggressive). The main gene decides what it does
    // and the hidden one only shows when both are the recessive brown or weak. Saved as MainGene and HiddenGene.
    int mainGene = 0, hiddenGene = 0;

    // A turtle (Turtle): its home beach (turtleHome, where it spawned, saved), whether it carries an egg (turtleHasEgg, saved), the laying clock
    // (layEggCounter: 0 when it is not laying, else the ticks it has dug), whether it is going home and the place it swims to (travelPos).
    // turtleEgg and turtleWater are the two MoveToBlockGoals (the sand it lays on, the water it goes to): the spot, the ticks to the next search, the tries.
    struct TurtleMove {
        std::optional<std::array<int, 3>> spot;
        int wait = 0;
        int tries = 0;
        bool stuck = false;  // (going home: no way on was found)
    };
    std::array<int, 3> turtleHome{};
    bool turtleHasEgg = false;
    int layEggCounter = 0;
    bool goingHome = false;
    std::optional<std::array<int, 3>> travelPos;
    TurtleMove turtleEgg, turtleWater, turtleHomeMove;  // (turtleHomeMove: the going-home goal's tries and stuck flag)
    // Zombie.ZombieAttackTurtleEggGoal (a RemoveBlockGoal, a MoveToBlockGoal underneath): the egg it walks to (spot), the ticks to its next search,
    // the running state, the tries on the way, the ticks it may stay, and the ticks since it reached the egg (the stomp, and the break after 60).
    struct EggStomp {
        std::optional<std::array<int, 3>> spot;
        int nextStart = 0;
        bool running = false;
        int tryTicks = 0;
        int maxStay = 0;
        bool reached = false;
        int sinceReached = 0;
    };
    EggStomp eggStomp;

    // The animals (world/breeding.hpp). AgeableMob's age counts towards 0: a baby's is negative until it has grown up, and both parents of a baby take
    // 6000 (the five minutes before they can be asked again). Animal's love is 600 ticks, and only a grown animal that is not in a cooldown has it.
    int growingAge = 0;
    int love = 0;
    bool sneezing = false;  // Panda's FLAG_SNEEZE: a sneeze is on
    int sneezeCounter = 0;  // Panda.getSneezeCounter: the ticks into it (past 20 it is over)
    int breedPartner = 0;    // BreedGoal.partner (entity id, 0: none)
    int breedLoveTime = 0;   // BreedGoal.loveTime (goal ticks spent walking to the partner)
    bool loveFromPlayer = false;  // the love a player's food gave (Animal.setInLove(player), its loveCause): a fox bred from it trusts that player
    bool trustsPlayer = false;    // a fox that trusts the player who fed its parent (Fox.trusts, the Trusted list): it does not run from that player
    int defendFoe = 0;            // Fox.DefendTrustedTargetGoal: the creature it goes for for the player it trusts (entity id, 0: none)
    int defendStamp = 0;          // the blow on the trusted player it last answered (the goal's timestamp; see Mobs::playerHurtStamp)
    bool foxCrouching = false;    // Fox.isCrouching: it creeps up on a chicken or rabbit it has come within six blocks of
    float foxCrouch = 0.0f;       // Fox.crouchAmount, 0..5: a fifth more a tick while crouching; fully crouched at 5 lets it pounce
    int foxPounce = 0;            // ticks since a pounce began (FoxPounceGoal): 0 when it is not pouncing
    bool foxSleeping = false;     // Fox.isSleeping (FLAG 32): it lies down by day under cover, curled up (Fox.SleepGoal)
    int foxSleepCountdown = 0;    // SleepGoal's countdown: ticks of waiting before it may lie down again (reducedTickDelay(140), a random start)
    // A panda's states (Panda; not saved, as the game does not save them): lying on its back (pandaOnBack) and the tick it may lie down again
    // (pandaBackCooldown), its roll (pandaRolling, the ticks into it, the speed it rolls at), its eating clock (pandaEat: 0 when it is not eating) and
    // the tick it may sit down again (pandaSitCooldown).
    bool pandaOnBack = false, pandaRolling = false;
    int pandaBackCooldown = 0, pandaRollCount = 0, pandaEat = 0, pandaSitCooldown = 0;
    double pandaRollX = 0.0, pandaRollZ = 0.0;
    std::optional<std::array<int, 3>> berryBush;  // the ripe sweet berry bush a fox is walking to (FoxEatBerriesGoal's target); its stateTicks count the wait there
    int moistness = 2400;          // Dolphin.getMoistnessLevel
    bool gotFish = false;          // Dolphin.gotFish: it was given a fish and swims to the treasure it was sent to (DolphinSwimToTreasureGoal)
    std::array<int, 3> treasure{}; // the shipwreck or ocean ruin nearest the dolphin when the fish went in (its x and z; y unused)
    // TamableAnimal: tamed ones keep near the player, sit down when told to, and wear a collar; a sheep's wool is its dye and whether it was shorn.
    bool tamed = false;
    bool sitting = false;
    int collarColor = kWolfCollarRed;  // a dye index (DyeColor): a wolf's collar starts red
    int woolColor = kSheepWoolWhite;
    bool sheared = false;
int eatGoalTick = 0;  // EatBlockGoal.eatAnimationTick: a sheep's graze on the server (20 ticks; it eats with 2 left). Not saved, as the game does not save it
int eatAnimTick = 0;  // Sheep.eatAnimationTick: the head dip, 40 when a graze starts (entity event 10), run down each tick
    // What a baby took from its parents (Animal's attribute inheritance); 0 means "the species' own".
    float baseSpeed = 0.0f;
    float baseHealth = 0.0f;
    // Zombie.SPAWN_REINFORCEMENTS_CHANCE: the chance a blow on it on Hard calls a zombie to its side (a leader has more).
    float reinforcementChance = 0.0f;
    MountState mount;  // what a horse, a donkey, a mule or a llama has beyond that (world/mount.hpp)
    // PatrollingMonster.patrolLeader (it bears the ominous banner) and Raider: the wave it came in (0: none) and the village it makes for.
    bool captain = false;
    int raidWave = 0;
    std::optional<std::array<int, 3>> raidHome;
    // WanderingTrader.wanderTarget: the bell or the player the spawner sent it to, and whether WanderToPositionGoal is running towards it.
    std::optional<std::array<int, 3>> wanderTarget;
    bool wanderRunning = false;
    // ShoulderRidingEntity.rideCooldownCounter: a parrot may settle on a shoulder only after its hundredth tick; onShoulder: it has just done so and leaves the world.
    int rideCooldown = 0;
    bool onShoulder = false;

    [[nodiscard]] bool dead() const { return health <= 0.0f; }
    [[nodiscard]] bool baby() const { return animalIsBaby(growingAge); }
    void setCanPathToTargetsBelowSurface(bool value) { canPathToTargetsBelowSurface = value; }
    void setMaxVisitedNodesMultiplier(float value) { maxVisitedNodesMultiplier = value; }
    void resetMaxVisitedNodesMultiplier() { maxVisitedNodesMultiplier = 1.0f; }
    // What the renderer draws it at: a slime's model is the smallest size's, a baby's is half.
    [[nodiscard]] float renderScale() const { return size > 1 ? static_cast<float>(size) : baby() ? babyScale : 1.0f; }
    // A status effect on it, as a level (amplifier + 1); 0 without it.
    [[nodiscard]] int effectLevel(std::string_view id) const {
        for (const Effect& e : effects) {
            if (e.id == id) return e.amplifier + 1;
        }
        return 0;
    }
    [[nodiscard]] float speedValue() const {
        float speed = baseSpeed > 0.0f ? baseSpeed : species->speed;
        for (const Effect& e : effects) {  // MobEffects.SPEED and SLOWNESS: +20% and -15% a level
            if (e.id == "speed") speed *= 1.0f + 0.2f * static_cast<float>(e.amplifier + 1);
            if (e.id == "slowness") speed *= std::max(0.0f, 1.0f - 0.15f * static_cast<float>(e.amplifier + 1));
        }
        return speed;
    }
    [[nodiscard]] float baseMaxHealth() const { return baseHealth > 0.0f ? baseHealth : species->health; }
    // MobEffects.HEALTH_BOOST: two more hearts a level.
    [[nodiscard]] float healthValue() const { return baseMaxHealth() + 4.0f * static_cast<float>(effectLevel("health_boost")); }
    // After effects were taken off it: absorption goes with its effect, and a health boost's extra hearts with theirs.
    void settleEffects(bool wasBoosted) {
        if (effectLevel("absorption") == 0) absorption = 0.0f;
        if (wasBoosted) health = std::min(health, healthValue());
    }
    [[nodiscard]] Aabb box() const {
        const double h = static_cast<double>(width) / 2.0;
        return {x - h, y, z - h, x + h, y + static_cast<double>(height), z + h};
    }
    [[nodiscard]] double eyeY() const { return y + (eyeHeight > 0.0f ? static_cast<double>(eyeHeight) : static_cast<double>(height) * 0.85); }
};

// A shot: an arrow (from a skeleton, from the player's bow, from a dispenser) or a fireball (blaze: small, ghast: large), or the fangs an evoker raises out of the ground.
struct Projectile {
    enum class Kind : std::uint8_t { Arrow, SmallFireball, LargeFireball, Fangs, ShulkerBullet, WitherSkull, WindCharge, Snowball, Potion, Spit, Trident, DragonFireball };
    Kind kind = Kind::Arrow;
    int id = 0;
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    int age = 0;
    int stuck = 0;  // arrow: ticks since it hit a block (0: in flight)
    std::vector<int> pierced;  // piercing: the bodies it has gone through, which it does not meet again
    std::vector<std::string> killed;  // the player's arrow: the species it has killed, in order (killed_by_arrow's victims)
    std::array<int, 3> inBlock{};  // arrow: the block it is stuck in
    std::array<double, 3> flight{};  // arrow: the way it was going when it stuck, which is how it stands there
    int warmup = 0;  // fangs: ticks before it rises out of the ground (it bites eight ticks after that, and is gone twelve ticks later)
    float damage = 2.0f;
    // Whose shot it is: a mob's number, 0 for a dispenser's, and projectiles::kPlayerOwner (-1) for the player's own, which is the one
    // that hits mobs rather than the player.
    int ownerId = 0;
    bool fromCrossbow = false;  // the player's arrow came from a crossbow (killed_by_arrow's fired_from_weapon)
    double shotX = 0.0, shotZ = 0.0;  // where a player's shot was let go (the origin a bullseye is measured from)
    // What the bow that shot it was enchanted with (an arrow the player shot; a mob's carries none of this). Power is already read into
    // `damage` when the arrow leaves; these are what the target feels beyond the damage.
    float knockback = 0.0f;  // punch: the level, which AbstractArrow.doKnockback pushes by (times 0.6 and the resistance)
    int pierce = 0;          // piercing: how many more bodies it goes through
    bool flame = false;      // flame: what it hits is set alight
    bool crit = false;       // a full draw: the damage gains a random half again (AbstractArrow's own crit roll)
    bool spectral = false;   // drawn with the spectral arrow's own texture
    std::vector<MobEffectSpec> effects;  // what a tipped or spectral arrow gives the body it hits
    ItemStack pickup;                    // what the player gets back by walking into it once it is stuck (empty: nothing)
    int portalCooldown = 0;              // Entity.portalCooldown: 300 after it went through a portal, kept while it stands in one (not saved: a shot is the moment's)
    bool portalArrival = false;          // it came through a portal into this dimension: it is put at the matching portal once the dimension is entered
    // A shulker's bullet (ShulkerBullet): the block-grid step it is flying (all zero for none), the ticks left on that step, the velocity it steers
    // to (targetDeltaX/Y/Z), and whether its first way has been picked (the constructor's selectNextMoveDirection, done on its first tick).
    std::array<int, 3> shulkerStep{};
    int shulkerSteps = 0;
    std::array<double, 3> shulkerDelta{};
    bool shulkerAimed = false;
};

// What the world gives and takes: the session sets it up once.
// A mob that died, for who wants to hear of it (Mobs::takeDeaths).
struct MobDeath {
    int id;
    const char* species;
    double x, y, z;
};

struct MobsHost {
    // Asked before a mob is hurt: false and it is not. The amount may be changed.
    std::function<bool(int id, const char* species, float& amount)> hurting;
    std::function<void(const std::string& event, double x, double y, double z, float volume, float pitch, bool hostile)> sound;
    std::function<void(float amount, double fromX, double fromZ, float knockback)> hurtPlayer;
    std::function<void(double x, double y, double z, float power)> explode;
    // A sulfur cube looking for a block on the ground to take in, and whether it comes after what is held out.
    std::function<void(Mob& cube)> swallow;
    std::function<bool(const Mob& cube, Item held)> wantsHeld;
    // A non-destructive blast at a point (WindChargedMobEffect's death burst): it pushes what is near and breaks no block.
    std::function<void(double x, double y, double z, float radius)> windBurst;
    // The player's shield is up towards a blow from (fromX, fromZ): asked before hurtPlayer, so what the blow would have left on them (poison,
    // wither, hunger, fire) is left off too, as the game applies those only to a hit that got through.
    std::function<bool(double fromX, double fromZ)> shieldBlocks;
    std::function<void(ItemStack stack, double x, double y, double z)> dropItem;
    // A death's loot: the entity table at `path` (entities/<species>, shearing/sheep, charged_creeper/root) rolled against the dying mob and its blow
    // (BlockLoot::rollMob). Unset: nothing is rolled.
    std::function<std::vector<ItemStack>(const std::string& path, const MobLoot& mob)> rollTable;
    // The experience a death or a birth pays, dropped at (x, y, z) as orbs the player has to walk into (ExperienceOrb.award), not paid
    // straight into the bar.
    std::function<void(int points, double x, double y, double z)> addExperience;
    // A particle a creature puts out (Level.addParticle): hearts, smoke, the puff of a death.
    std::function<void(const char* name, double x, double y, double z, double vx, double vy, double vz)> particle;
    // The bits of a block breaking out at (x, y, z) (levelEvent 2001, as a turtle digging its nest makes them from the sand under it).
    std::function<void(Block broken, int x, int y, int z)> blockBreak;
    // A BLOCK particle (ParticleTypes.BLOCK with a BlockParticleOption): one bit of the block's picture at (x, y, z) with the speed given
    // (TerrainParticle.Provider). Air and the blocks that throw no bits (a barrier, fire, a moving piston) are left out by the session.
    std::function<void(Block state, double x, double y, double z, double vx, double vy, double vz)> blockParticle;
    // An enderman's teleport (levelEvent 2018): 128 portal bits drawn across its box from the block it left (from) to the block it stands in now (to),
    // which is `width` wide and `height` tall (LevelEventHandler case 2018).
    std::function<void(int fromX, int fromY, int fromZ, int toX, int toY, int toZ, double width, double height)> enderTeleportBits;
    // A mob a player killed at (x, y, z), with the experience it pays (the game's ENTITY_DIE with a living source): the nearest sculk catalyst
    // in reach blooms and takes the experience as charge (SculkCatalystBlockEntity.CatalystListener).
    std::function<void(double x, double y, double z, int experience)> entityDied;
    std::function<void(int ticks)> burnPlayer;
    std::function<void(double x, double y, double z)> barter;  // a piglin pays for its gold: one roll of the game's bartering table
    std::function<void(double x, double y, double z)> catGift;  // a tamed cat that lay on its owner's bed: one roll of gameplay/cat_morning_gift
    // A baby is born of two animals (BreedGoal.breed): the species of the child, and the ids of its parents.
    std::function<void(const std::string& child, int parentA, int parentB)> bred;
    std::function<void(const std::string& table, double x, double y, double z)> heroGift;  // a villager's hero gift: one roll of that table
    std::function<void(const std::vector<MobEffectSpec>& effects)> arrowEffects;  // a tipped or spectral arrow met the player
    // A status effect a creature gives the player (a shulker's levitation, a dolphin's grace).
    std::function<void(const char* effect, int ticks, int amplifier)> effectPlayer;
    // DragonFireball.onHit: a dragon's fireball went off at that place (no blast): a breath cloud goes there.
    std::function<void(double x, double y, double z)> dragonBreath;
    // The perched dragon's flames (DragonSittingFlamingPhase): the breath cloud goes up at (x, y, z), and out again when the phase ends.
    std::function<void(bool on, double x, double y, double z)> dragonFlame;
    // A shove that is no blow (the dragon's wings, Entity.push), added to the player's motion.
    std::function<void(double vx, double vy, double vz)> pushPlayer;
    std::function<void(int x, int y, int z)> lightFire;  // a fire where one can stand, at that cell (a small fireball that hit a block)
    std::function<int(int x, int z)> surfaceY;                                  // the highest block of a column that is not air
    // What a structure's template holds that is not a mob (an armour stand), as its chunk is first played.
    std::function<void(const PendingMob&)> structureEntity;
    std::function<void(int x, int y, int z, int& sky, int& block)> light;      // the light stored at a cell (the sky light as it is by day)
    // A block put down by a mob itself (a shorn sheep eats the grass it stands on); false when the world refused it.
    std::function<bool(int x, int y, int z, Block)> setBlock;
    std::function<void(int x, int y, int z)> harvestCrop;  // a farmer breaks a ripe crop, which drops as from any break
    std::function<bool(int x, int y, int z, const std::string& item)> compost;  // one item into the composter; false when none is used
    // BehaviorUtils.throwItem: a stack tossed from a villager's eyes toward another.
    std::function<void(ItemStack stack, double x, double y, double z, double toX, double toY, double toZ)> throwItem;
    // A shot of the world's own (an arrow, a fireball) came to a block: the block, the face it struck (the six directions, see
    // world/redstone.hpp), where it struck it, and whether it was an arrow. What a target block answers a hit with (TargetBlock.onProjectileHit).
    std::function<void(int x, int y, int z, int face, double hitX, double hitY, double hitZ, bool arrow, bool burning, const Projectile& shot)> projectileHitBlock;
    // A mob the player's arrow killed: its species, whether the arrow came from a crossbow, every species that arrow has killed so far (KilledByArrowTrigger),
    // and how far it was from the player horizontally (the distance of sniper_duel).
    std::function<void(const std::string& species, bool crossbow, const std::vector<std::string>& victims, double distance)> arrowKill;
    // A mob the player's fireball killed: its species, the fireball's entity type ("fireball", "small_fireball") and the distance from the player.
    std::function<void(const std::string& species, const std::string& direct, double distance)> playerProjectileKill;
    // An arrow that came to rest in a block (any shooter): the block, for a wooden button there (ButtonBlock.entityInside).
    std::function<void(int x, int y, int z)> arrowInBlock;
    // The player's arrow hurt a mob for this much, and whether it was a spectral arrow (PlayerHurtEntityTrigger).
    std::function<void(double damage, bool spectral)> playerArrowHurt;
    // The player's shield stopped a projectile that would have hurt the player (the trigger entity_hurt_player with a projectile).
    std::function<void()> projectileBlockedByShield;
    // A mob's arrow hit the player and stuck in them (AbstractArrow.onHitEntity: the player's arrow count goes up, which draws it in the body).
    std::function<void()> arrowStuckInPlayer;
    // A zombie villager finished its cure (ZombieVillager.finishConversion: CURED_ZOMBIE_VILLAGER for the player who started it).
    std::function<void()> villagerCured;
    // An allay sets an item on a note block it likes, and its liked player is near: the trigger allay_drop_item_on_block (the block is a note block).
    std::function<void(const std::string& item)> allayDropOnBlock;
    // An allay gives its item to its player: the stack, and where it lands (the item remembers the allay as its thrower).
    std::function<void(ItemStack stack, double x, double y, double z)> allayThrow;
    // A mob picked up an item the player threw (ServerPlayer.onItemPickup's entity side): its species and the item's name.
    std::function<void(const std::string& species, const std::string& item)> thrownTaken;
    // A skeleton horse trap springs: a bolt where it stands that only flashes and sounds (LightningBolt.setVisualOnly).
    std::function<void(double x, double y, double z)> trapBolt;
};

// What a tick knows about the world and the player.
struct MobTick {
    const Level* level = nullptr;
    std::array<double, 3> player{};  // the player's feet
    double playerEyeY = 0.0;
    float playerYaw = 0.0f, playerPitch = 0.0f;
    float playerWidth = 0.6f, playerHeight = 1.8f;
    bool playerTargetable = false;   // alive, in survival or adventure
    bool playerWearsGold = false;    // any piece of gold armour: a piglin lets them be
    bool playerWearsGazeDisguise = false;  // a carved pumpkin on the head (the gaze_disguise_equipment tag): an active creaking does not freeze for them
    double playerVisibility = 1.0;   // Player.getVisibilityPercent's invisible part (0.7 times the armour's cover when invisible): the range a mob notices them at
    bool playerSleeping = false;     // the player is lying in a bed
    // A parrot may settle on the player's shoulder: not a spectator, flying, in water or powder snow, on the ground (LandOnOwnersShoulderGoal and
    // Player.setEntityOnShoulder). playerLeavesShoulders: the parrots on them are put down this tick (Player.handleShoulderEntities: a fall past half a
    // block, water, flight, sleep or powder snow).
    bool playerShoulderOk = false;
    bool playerLeavesShoulders = false;
    bool playerSneaking = false;     // the player is sneaking (Entity.isDiscrete): a sleeping fox does not wake for a sneaking player
    bool playerSprinting = false;    // the player is sprinting (Armadillo.isScaredBy: a sprinting player scares it)
    // What a witch looks at before it picks its splash potion (Witch.performRangedAttack): the player's health, the slowness, poison and weakness
    // effects they have, and their motion per tick (the witch aims where they will be, target.getDeltaMovement).
    float playerHealth = 20.0f;
    bool playerSlowed = false, playerPoisoned = false, playerWeakened = false;
    double playerVx = 0.0, playerVz = 0.0;
    // The ticks the player's darkness effect has left (-1: none): a warden's darkness only goes on a player with none, or with 199 or fewer left
    // (MobEffectUtil.addEffectToPlayersAround).
    int playerDarknessLeft = -1;
    bool thundering = false;         // Level.isThundering: a fox that is asleep wakes, and one that is awake seeks cover
    bool playerHasHero = false;        // the hero of the village effect (GiveGiftToHero's target; the villagers' prices)
    bool playerWokeLongSleep = false;  // the player got up this tick after a full night's sleep (Player.isSleepingLongEnough)
    std::array<double, 3> playerBed{};  // the top of the bed the player lies in
    std::array<Item, 2> playerHolds{Item::Air, Item::Air};  // what is in the player's two hands: an animal comes after its food
    Item boneItem = Item::Air;  // the bone, which a wolf begs for (BegGoal: Items.BONE); Air when the items are not loaded
    int difficulty = 2;              // 0 peaceful .. 3 hard
    long long dayTime = 0;
    long long gameTime = 0;          // the ticks the world has run (when a villager restocked)
    const InhabitedTimes* inhabited = nullptr;  // how long each chunk of this dimension has been lived in (the regional difficulty: world/difficulty.hpp)
    float darkSteps = 0.0f;          // how many levels of sky light the night takes away
    int dimension = 0;               // 0 overworld, 1 the Nether, 2 the End
    bool spawnMobs = true, spawnMonsters = true, mobGriefing = true, daylightBurns = true;
    int maxEntityCramming = 24;      // the max_entity_cramming rule: how many others press on a mob before it takes damage (0: never)
    bool universalAnger = false;     // the universal_anger rule: a blow from a player angers every neutral mob of its kind near it
    bool spawnPhantoms = true;       // the spawn_phantoms rule (PhantomSpawner)
    bool playerAlive = true;         // the player is not dead (a dead player is off the server's list, so no phantoms for them)
    bool playerSpectating = false;   // a spectator is skipped by PhantomSpawner
    int playerTimeSinceRest = 0;     // the custom/time_since_rest statistic: ticks since the player last slept
    bool spawnWanderingTraders = true;  // the spawn_wandering_traders rule (WanderingTraderSpawner)
    bool spawnPatrols = true;        // the spawn_patrols rule (PatrolSpawner)
    int renderDistance = 12;
    int simulationDistance = 0;      // chunks the entities tick in (0: renderDistance); beyond it they stand still, as Entity.tickInChunk does in the game
    std::array<double, 3> dragonPerch{0.5, 68.0, 0.5};  // where the dragon comes down to perch (the heightmap position of the exit podium's middle)
    const TradeData* trades = nullptr;  // the game's villager offers; null: villagers keep whatever profession they were saved with and make none
    const EnchantmentRegistry* enchantments = nullptr;  // for the offers that come enchanted (may be null: those offers are not made)
    const AnimalFoods* foods = nullptr;  // what each species eats (world/breeding.hpp); null: nothing is food and no animal breeds
    const BlockTags* tags = nullptr;     // dragon_immune and dragon_transparent; null: the dragon breaks nothing
    std::function<bool(int chunkX, int chunkZ)> isChunkVisible;
    std::function<bool(int chunkX, int chunkZ)> isChunkRendered;
    const SpawnTables* spawns = nullptr;  // the biomes' spawn lists; null: a short list of the common ones
    std::function<bool(int x, int y, int z, std::string& name)> biomeAt;  // Level.getBiome
    std::function<bool(int x, int y, int z)> rainsAt;  // Level.isRainingAt
    // The swamp hut nearest to the point (Structures::swampHutNear): {start X, start Z, box minX, minZ, maxX, maxZ, cat X, cat Z}. False with no hut near.
    std::function<bool(int x, int z, std::array<int, 8>& out)> swampHut;
    std::function<bool(int x, int y, int z, std::string_view tag)> biomeInTag;  // the biome at the cell is a member of the biome tag (BiomeTags): a tag the game's files name
    // The structures whose pieces hold the cell, by name without namespace (Structures::structuresAt): a structure's own monster spawns
    // (its spawn_overrides) are read from the structure's file, and they replace the biome's list where the mob would spawn.
    std::function<std::vector<std::string>(int x, int y, int z)> structuresAt;
    std::string dataRoot;  // the folder that holds data/ (the structure files are read from data/minecraft/worldgen/structure)
    // The jukeboxes that hold a record now (the ones that play): the allays and parrots near them dance (Mobs::hearJukeboxes).
    std::vector<std::array<int, 3>> playingJukeboxes;
};

struct DragonTick;

// What a mob's death (or a /loot kill of it) rolls its tables against: the mob's own state, and the blow when it is the player's (`byPlayer`) and the
// mob that rides it (`vehicle`, null for none). See BlockLoot::rollMob.
[[nodiscard]] MobLoot mobLootOf(const Mob& m, bool byPlayer, const Mob* vehicle);

class Mobs {
public:
    explicit Mobs(MobsHost host, std::uint64_t seed = 0);
    [[nodiscard]] const MobsHost& host() const { return host_; }
    [[nodiscard]] std::vector<MobDeath> takeDeaths() { return std::exchange(deaths_, {}); }

    // Puts a mob in the world; null for a type that is not in the table.
    Mob* spawn(const std::string& type, double x, double y, double z, bool persistent = false);
    // A warden summoned by a sculk shrieker (Warden.finalizeSpawn with TRIGGERED): it comes up out of the ground.
    void summonWarden(Mob& m);
    // A sound in the world (a step, a block broken or placed, an explosion, a projectile landing): the wardens within sixteen blocks of it hear it
    // (VibrationSystem). byPlayer: the player made it (it must be targetable, playerTargetable); byProjectile: a projectile the player shot made it.
    void hearVibration(double x, double y, double z, bool byPlayer, bool playerTargetable, bool byProjectile);
    // PiglinAi.angerNearbyPiglins: the idle piglins near a player who opens a chest, barrel or shulker box, and that can see the player, hunt it.
    void angerPiglins(const Level& level, double px, double py, double pz, double eyeY, bool playerTargetable);
    // ServerLevel.tickThunder's trap: a skeleton horse set down where a natural bolt lands. Returns its id (0 if none).
    int spawnTrapHorse(double x, double y, double z);
    // One game tick for every mob and shot, then the coming and going of mobs.
    void tick(const MobTick& in);
    // A body that is hurt with the infested effect brings silverfish out (InfestedMobEffect.onMobHurt); the spawns are queued for the next tick.
    void bodyHurt(double x, double y, double z, const std::vector<std::string>& effects);
    // A killed body with the oozing effect leaves slimes behind (OozingMobEffect.onMobRemoved); the slimes are queued for the next tick.
    void bodyDied(double x, double y, double z, double height, const std::vector<std::string>& effects, bool mobGriefing);
    // ServerLevel.sendBlockUpdated: when a block's collision shape changed, a mob whose active path runs near that
    // block re-plans towards its target (PathNavigation.shouldRecomputePath + recomputePath).
    void blockUpdated(int x, int y, int z, Block before, Block after);

    [[nodiscard]] std::vector<Mob>& mobs() { return mobs_; }
    [[nodiscard]] const std::vector<Mob>& mobs() const { return mobs_; }
    // The parrots on the player's shoulders, left then right: the variant of each, -1 where there is none (the body's ParrotOnShoulderLayer draws them).
    [[nodiscard]] std::array<int, 2> shoulderParrots() const { return {shoulders_[0].variant, shoulders_[1].variant}; }
    // Player.removeEntitiesOnShoulder: once the parrots have sat for more than twenty ticks, a blow (or leaving the ground, see shoulderTick) puts them
    // down beside the player at its head's height, tame, as the game's respawn does.
    void hurtShoulders(std::int64_t gameTime, double x, double y, double z);
    [[nodiscard]] std::vector<Projectile>& projectiles() { return shots_; }
    [[nodiscard]] const std::vector<Projectile>& projectiles() const { return shots_; }
    // The nearest live mob whose box the line meets within `maxDistance`; its id, or -1.
    [[nodiscard]] int pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    // The player hits a mob (or an explosion or a fall does): damage after armor, the knockback's strength, and where it came from. True when it counted.
    // `bypassArmor` is what the game's damage type tags say (`#minecraft:bypasses_armor`: fire, lava, falling, the void): those blows go through
    // a kit untouched, as they go through the player's armour.
    // `bypassEffects` is the game's #minecraft:bypasses_effects or bypasses_resistance (the void, a /kill): a Resistance effect does not take any of it.
    bool hurt(int id, float amount, double fromX, double fromZ, float knockback, bool byPlayer, bool bypassArmor = false, int looting = 0, float armorBreach = 0.0f,
              bool bypassEffects = false);
    // What the last hurt() took off by a Resistance effect (LivingEntity.getDamageAfterMagicAbsorb's damageResisted), for the blower's statistic.
    [[nodiscard]] float lastHurtResisted() const { return lastHurtResisted_; }
    // A blast's damage: the one kind besides the player's blows that the dragon takes, and one that does not set an end crystal off again.
    void hurtByExplosion(int id, float amount, int dragonPart = kDragonBody);
    // Starts a dragon phase (EnderDragonPhaseManager.setPhase).
    void setDragonPhase(Mob& m, int phase);
    // NeutralMob.playerDied (forgive_dead_players): the neutral mobs angry at the player who just died stop being angry and forget them.
    void forgiveDeadPlayers();
    // LivingEntity.knockback on its own: a push of this strength away from the direction (towardX, towardZ) (the blow of a sprinting player pushes a second time, along where they look).
    void push(int id, float strength, double towardX, double towardZ);
    [[nodiscard]] Mob* find(int id);
    [[nodiscard]] int ownerFoe() const { return ownerFoe_; }
    // LivingEntity.getLastHurtByMob of the player and its timestamp: the creature that last struck them, and how many blows creatures have struck
    // them (it counts up; a fox that trusts the player answers each blow once).
    [[nodiscard]] int playerHurtBy() const { return playerHurtBy_; }
    [[nodiscard]] int playerHurtStamp() const { return playerHurtStamp_; }
    void notePlayerHurt(int id) {
        playerHurtBy_ = id;
        ++playerHurtStamp_;
    }
    // LivingEntity.addEffect, for what a potion gives: instant health and damage happen at once (the other way round for the undead).
    void addEffect(int id, const std::string& effect, int duration, int amplifier, float scale = 1.0f);
    [[nodiscard]] int count(MobKind kind) const;
    // /kill and /gamemode peaceful: removes the mobs the test selects, returning how many.
    int remove(const std::function<bool(const Mob&)>& which);
    void clear();
    // A shot from outside a mob: the player's arrow (ownerId projectiles::kPlayerOwner, which is what makes it hit mobs), or a
    // dispenser's. What its weapon was enchanted with is filled into the shot's own fields afterwards (punch, piercing, flame, crit).
    void shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId, int warmup = 0);
    // The shot the player's crosshair meets first among the fireballs and wind charges (the tag redirectable_projectile), or -1. Its box is a rough
    // stand-in for the game's hitbox.
    [[nodiscard]] int pickRedirectable(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    // Player.deflectProjectile's AIM_DEFLECT: the shot goes where the player looks, at unit speed, and from then on it is the player's own, so what it
    // hits it hurts as the player's blow.
    void deflectByPlayer(int shotId, const std::array<double, 3>& look);    // The loot a mob with canPickUpLoot takes off the ground (Mob.aiStep's item scan): an item the mob's own slot would take and that is better
    // than what it holds goes on, and the item entity gives it up. The items are the session's; this reads and shrinks them.
    void pickUpItems(std::vector<ItemEntity>& items);

    // ---- the animals (world/breeding.hpp) ----
    // What feeding an animal did (Animal.mobInteract's two branches): it fell in love, its baby grew a little, or it took nothing (a parent in its
    // cooldown, one already in love, a grown animal of a species that does not breed).
    enum class Fed : std::uint8_t { Nothing, InLove, Grown };
    // AgeableMob.setAge from outside: a negative age makes a baby (its box halves with it), 6000 the cooldown after a baby.
    void setAge(int id, int growingAge);
    // What a world saved by Minecraft keeps of a creature, over what it was made with (its name, health, age, coat, trades, kit).
    void applySavedEntity(Mob& mob, const NbtTag& saved);
    void makeStructureMob(const PendingMob& pending);  // one of a structure's own (Chunk::pendingMobs)
    // Animal.mobInteract with a food. The caller uses one item up when this is not Nothing.
    Fed feed(int id);
    // Allay.mobInteract with an amethyst shard (the duplicates_allays tag): a dancing allay that is off cooldown is copied beside itself, and both wait
    // 6000 ticks. True when the copy was made; the caller then uses the shard up.
    bool duplicateAllay(int id);
    // A note block played at this block: an allay within sixteen blocks hears it and likes that block (AllayAi.hearNoteblock), as it does not like another.
    void noteBlockPlayed(int x, int y, int z);
    // AbstractHorse.fedFood: what a horse, a donkey, a mule or a llama gets from this item. False when it takes nothing and the item is not used.
    bool feedMount(int id, std::string_view item);
    // RunAroundLikeCrazyGoal: an untamed animal with the player on it. Now and then it either gives in (the likelier the higher its temper) or
    // throws them, a little better disposed. True while it is still carrying them untamed.
    bool buckRider(Mob& m);
    // TamableAnimal.tame, with the species' own chance (the caller has already used up the bone, the cod or the seeds). True when it worked.
    bool tame(int id);
    void emitAround(const Mob& m, const char* name, int count);
    // TamableAnimal.setOrderedToSit: a tamed animal sits down where it is, or gets up and comes along.
    void setSitting(int id, bool sitting);
    // Sheep.shear: what the shearing table gives (shearing/sheep: one to three of its colour's wool), rolled before the sheep is left shorn. Nothing
    // for a lamb, or one that is shorn already. Needs MobsHost::rollTable.
    std::vector<ItemStack> shear(int id);
    // Sheep.setColor: a dye on a sheep. False when it already is that colour.
    bool dye(int id, int color);

    // ---- villagers' children (world/villager_breeding.cpp) ----
    // Food off the ground, into the villager's store; false when this is not something it takes.
    bool villagerTakesFood(Mob& m, ItemStack& stack);
    void tickVillagerLove(Mob& m);
    [[nodiscard]] bool villagerHasSpareBed(const Mob& m, const MobTick& in) const;
    // A villager's chores (world/villager_breeding.cpp). The farm: true while there is a place in `to` to walk to or stand at.
    bool villagerFarm(Mob& m, const MobTick& in, std::array<double, 3>& to);
    void villagerWorkComposter(Mob& m, const MobTick& in);  // WorkAtComposter: bread from wheat, spare seeds into the composter
    void villagerShare(Mob& m, const Mob& partner);         // TradeWithVillager: spare food and wheat are thrown to the other
    static void villagerDigest(Mob& m);                     // Villager.eatAndDigestFood, for a child

    // Saving: the mobs as they are and the chunks that already had their animals.
    [[nodiscard]] NbtTag toNbt() const;
    // One mob as the save holds it (an entry of toNbt's list), also used to move it to another dimension.
    [[nodiscard]] NbtTag mobTag(const Mob& m) const;
    void fromNbt(const NbtTag& tag);

    // A mob that is made in the middle of a tick (a slime's halves, a summoned vex): the list may not grow under its own loop, so it goes in after.
    void queueSpawn(const std::string& type, double x, double y, double z, int size = 1) { pending_.push_back({type, x, y, z, size}); }
    // AbstractCubeMob.setSize: the health, speed and box that go with a size, and the health filled up.
    void setCubeSize(Mob& m, int size) const;
    // Mob.convertTo: the same body as another species (a drowned zombie, a cured villager): it keeps its place, what it wears, its name and its age.
    void convert(Mob& m, const char* into);
    // Pig.thunderHit and Villager.thunderHit (off Peaceful): the mob converts in place and is kept (setPersistenceRequired), and a zombified
    // piglin gets its kit rolled (populateDefaultEquipmentSlots). It takes no blow and no fire: the conversion is all the bolt does to it.
    void lightningConvert(Mob& m, const char* into);

private:
    friend struct MobBrain;
    friend struct DragonTick;
    [[nodiscard]] DragonState& dragonState(Mob& m);
    void tickDragon(Mob& m, const MobTick& in);
    void dragonCrystalDestroyed(int crystalId, double x, double z, bool byPlayer);
    [[nodiscard]] bool sightLine(const Level& level, double x0, double y0, double z0, double x1, double y1, double z1) const;
    bool explosionDamage_ = false;  // the blow in hand comes from a blast
    struct PendingSpawn {
        std::string type;
        double x = 0.0, y = 0.0, z = 0.0;
        int size = 1;
    };
    [[nodiscard]] float random() { return uniform_(rng_); }
    [[nodiscard]] int randomInt(int bound) { return bound <= 0 ? 0 : static_cast<int>(random() * static_cast<float>(bound)) % bound; }

    void tickMob(Mob& m, const MobTick& in);
    void seatRiders();  // every rider is put on its mount after both have moved
    // SkeletonTrapGoal.tick: the trap springs (bolt, the horse tamed, a skeleton on it, three more horses with skeletons). Run after the loop over the mobs.
    void springTrap(int horseId);
    int spawnTrapSkeleton(double x, double y, double z, int mountId);  // SkeletonTrapGoal.createSkeleton: a bow and an iron helmet, riding mountId
    void tickLead(Mob& m, const MobTick& in);  // what the lead does to the one on it, and when it snaps
    // Where the other end of the lead of `m` is: its holder's eyes when another mob holds it (leashHolder), else the player's hand or the fence.
    [[nodiscard]] std::array<double, 3> leadEnd(const Mob& m, const MobTick& in) const;
    // The kit a species comes with, put on a mob that has just been spawned (Mob.finalizeSpawn, which rolls it once, at spawn).
    void rollEquipment(Mob& m);
    // DifficultyInstance of the place (x, z) at the last tick (ServerLevel.getCurrentDifficultyAt): the world's difficulty scaled by the time the
    // world has run, the time the chunk has been lived in and the moon (world/difficulty.hpp).
    [[nodiscard]] DifficultyInstance difficultyAt(double x, double z) const;
    // Zombie.handleAttributes' reinforcement and leader roll (at spawn, and when a zombie drowns into a drowned one), by the place's difficulty.
    void rollZombieAttributes(Mob& m);
    // A test aid: FALCON_TEST_MOB_PACK puts a row of real mobs in front of the player (world/mob.cpp says how they are placed).
    void openTestPack(const MobTick& in);
    // The jukeboxes that started or stopped playing since the last tick: an allay within ten blocks dances to a new one (and keeps on until it stops
    // or goes ten blocks off), a parrot within three blocks does, and each stops dancing when its jukebox stops.
    void hearJukeboxes(const MobTick& in);
    // The job of a villager (Villager.customServerAiStep and the brain's "acquire job" behaviour): claim a free workstation within sixteen blocks
    // when it has none, give the job up when the block is gone, restock twice a day.
    void tickVillager(Mob& m, const MobTick& in);
    // Villager.updateTrades: the offers of one level of its profession, added to the ones it already makes. False when there is no data for it.
    bool addTrades(Mob& m, int level, const MobTick& in);
    // Whether another live villager already works at this block (one job site, one villager).
    [[nodiscard]] bool workstationClaimed(int selfId, const std::array<int, 3>& pos) const;
    void tickShots(const MobTick& in);
    [[nodiscard]] bool shotArrived(const Projectile& p, const MobTick& in);
    void naturalSpawning(const MobTick& in);
    void phantomSpawning(const MobTick& in);  // PhantomSpawner.tick: the night's phantoms for a player who has not slept in three days
    void wanderingTraderSpawning(const MobTick& in);  // WanderingTraderSpawner.tick: a trader and two llamas every so often, chance rising until one comes
    void patrolSpawning(const MobTick& in);
    // VillageSiege.tick: at midnight one night in ten is a siege, and zombies come round a village the player is in, twenty of them two ticks apart.
    void villageSiegeSpawning(const MobTick& in);
    bool setUpSiege(const MobTick& in);  // VillageSiege.tryToSetupSiege: false while no player stands in a village
    // VillageSiege.findRandomSpawnPos: a spot within eight blocks of (cx, cy, cz) where a zombie may stand; false when ten tries find none.
    bool siegeSpot(const MobTick& in, int cx, int cy, int cz, std::array<int, 3>& out);
    // A villager within `sections` sections of the block (ServerLevel.isCloseToVillage, with Falcon's villagers standing for a village).
    [[nodiscard]] bool villagerNear(int x, int y, int z, int sections) const;
public:
    void makeCaptain(Mob& m);  // Raid.setLeader: the ominous banner on its head, which it always drops
private:           // PatrolSpawner.tick: a pack of pillagers in the daytime, out of the player's sight
    void populateChunks(const MobTick& in);
    // ShoulderRidingEntity / Player.handleShoulderEntities (mob_spawn.cpp): a parrot that can settle on the player's shoulder does so (left, then right), the
    // ambient sounds of the parrots there, and the dismount when the player falls, swims, flies, sleeps or stands in powder snow.
    void shoulderTick(const MobTick& in);
    bool landOnShoulder(Mob& m, const MobTick& in);
    void despawn(const MobTick& in);
    // The chunks in the 17x17 round the player that are loaded and drawn: what the mob caps are counted against.
    [[nodiscard]] int spawnableChunks(const MobTick& in) const;
    void die(Mob& m);
    int spawnGroup(const std::string& id, int count, int x, int y, int z, const MobTick& in, SpawnCategory category);
    // PotentialCalculator.getPotentialEnergyChange before the charge is taken in: the sum, over the mobs that cost something where they stand,
    // of each one's charge over its distance from this block.
    [[nodiscard]] double spawnPotential(const MobTick& in, int x, int y, int z);
    std::vector<std::pair<std::array<int, 3>, double>> spawnCharges_;  // gathered once a tick, when first asked for
    bool spawnChargesReady_ = false;
    // Zombie.hurtServer's reinforcement: a zombie hit on Hard may call one of its kind in from 7 to 40 blocks off (mob_spawn.cpp).
    void callReinforcement(int id, bool playerTarget);
    [[nodiscard]] const std::vector<SpawnChoice>* spawnList(const MobTick& in, SpawnCategory category, int x, int y, int z) const;
    // Animal.getBreedingPartner's end: the two go into the five-minute cooldown and a baby is queued, which `finishBirths` makes once every mob has
    // thought this tick (a mob list that grows under its own loop is nothing to walk).
    void breed(Mob& a, Mob& b);
    void finishBirths(const AnimalFoods* foods);  // (foods: the dye recipes a sheep's lamb mixes its wool by)
    // AgeableMob's box: a baby's is half of what the species' renderer says.
    void applyAgeSize(Mob& m) const;

    MobsHost host_;
    std::vector<Mob> mobs_;
    bool universalAnger_ = false;  // the universal_anger rule as the last tick read it (hurt() has no MobTick of its own)
    float lastHurtResisted_ = 0.0f;  // see lastHurtResisted()
    int phantomNextTick_ = 0;      // PhantomSpawner.nextTick: ticks until the next try (one try every 1200 to 2400 ticks)
    int traderTickDelay_ = 1200;   // WanderingTraderSpawner.tickDelay: counts down to the next look at the spawn delay
    int traderSpawnDelay_ = 24000; // WanderingTraderData.spawnDelay (not saved with the world: a fresh load starts it again)
    int traderSpawnChance_ = 25;   // WanderingTraderData.spawnChance, a per cent (not saved either)
    // The two shoulders (Player.shoulderEntityLeft/Right): the variant of the parrot on each (-1: none) and the tick they were settled (one stamp for both).
    struct ShoulderSlot {
        int variant = -1;
    };
    std::array<ShoulderSlot, 2> shoulders_{};
    std::int64_t shoulderSince_ = 0;
    // The swamp huts (by their start) whose black cat was made (SwampHutPiece.spawnedCat): kept for this session only, as the game keeps it in the piece.
    std::vector<std::array<int, 2>> witchHutCats_;
    int patrolNextTick_ = 0;       // PatrolSpawner.nextTick: ticks until the next try (one every 12000 to 13199 ticks)
    // VillageSiege's state (not saved with the world, as the game does not save it): a siege is on tonight, it is set up, the zombies still to come,
    // the ticks to the next one, and the middle of the ring its spots are drawn round.
    bool siegeOn_ = false;
    bool siegeSetUp_ = false;
    int siegeZombies_ = 0;
    int siegeNextSpawn_ = 0;
    std::array<int, 3> siegeAt_{};
    std::vector<Projectile> shots_;
    std::vector<std::array<int, 2>> births_;  // the ids of the pairs whose baby is still to be made this tick
    std::vector<PendingSpawn> pending_;
    std::set<std::pair<int, int>> populated_;  // chunks whose animals have been placed
    std::int64_t worldSeed_ = 0;  // the world's seed: the slime chunks are drawn from it (set by the constructor)
    std::mt19937_64 rng_;
    // The kit a spawned mob is rolled with, on a source of its own: a mob's equipment must not shift the numbers its walking, its aims or its fuse are
    // drawn from (a world saved before mobs wore anything still moves its zombies the same way).
    std::mt19937_64 equipRng_;
    std::uniform_real_distribution<float> equipUniform_{0.0f, 1.0f};
    // The enchantments a mob's gear gets when it is spawned (Mob.populateDefaultEquipmentEnchantments), drawn on a source of their own.
    std::mt19937 enchantRng_;
    std::uniform_real_distribution<float> enchantUnit_{0.0f, 1.0f};
    const EnchantmentRegistry* enchantments_ = nullptr;  // from the last tick (null until one has run: no gear is enchanted before that)
    std::mt19937 tradeRng_;  // the offers a villager draws (world/trading.hpp wants a 32-bit source)
    std::uniform_real_distribution<float> uniform_{0.0f, 1.0f};
    int nextId_ = 1;
    int kitDifficulty_ = 2;  // the difficulty a mob spawned between ticks is equipped at (the world's, once one has ticked; Normal until then)
    long long overworldTime_ = 0;                // the overworld clock, the dimension and its inhabited times at the last tick: what difficultyAt reads
    int dimension_ = 0;
    const InhabitedTimes* inhabited_ = nullptr;  // (the session owns the map and keeps it for as long as the world is open)
    long long tickCount_ = 0;
    std::set<std::array<int, 3>> jukeboxesPlaying_;  // the jukeboxes that played at the last tick (hearJukeboxes finds the ones that changed)
    bool playerSurvives_ = true;       // in survival or adventure at the last tick (a creative player's blow drops no cushion)
    std::vector<MobDeath> deaths_;
    double playerSpeed_ = 0.0;         // how far they walked in the last tick (what shoves a sulfur cube)
    std::array<double, 2> playerAt_{};  // where the player stood at the last tick (a blow from there is one struck by hand)
    int ownerFoe_ = 0;  // the creature the player last struck: tamed wolves go for it (OwnerHurtTargetGoal)
    int playerHurtBy_ = 0;     // the creature that last struck the player (see playerHurtBy)
    int playerHurtStamp_ = 0;  // the blows creatures have struck the player with (see playerHurtStamp)
    bool chargedBlast_ = false;  // a charged creeper's explosion is running: the next creature it kills leaves its head
    bool mobGriefing_ = true;  // the game rule of the last tick (a weaving body's cobwebs need it)
    std::vector<std::function<void()>> queued_;  // the spawns and blocks an effect queued (bodyHurt, bodyDied), run at the start of the next tick
    const Level* level_ = nullptr;      // the level of the last tick (ServerLevel of the navigating mobs, for block updates between ticks)
    long long gameTime_ = 0;            // Level.getGameTime of the last tick
};

// The walking rules of WalkNodeEvaluator / GroundPathNavigation, beside the mob's body size: a villager opens wooden doors and floats through water, a zombie opens none, and every
// ground mob can pass through open doors. `maxDistance` is PathNavigation.getMaxPathLength = max(FOLLOW_RANGE, requiredPathLength), the search's maxPathLength
// (0: no range limit beyond `maxNodes`); `maxUpStep` is the mob's step height.
struct MobPathOptions {
    bool canFloat = false;
    bool canOpenDoors = false;
    bool canPassDoors = true;
    bool canWalkOverFences = false;
    bool avoidsDamageFire = false;  // AbstractVillager: DANGER_FIRE costs 16 instead of 8, DAMAGE_FIRE is impassable
    bool amphibious = false;        // AmphibiousNodeEvaluator: WATER 0, WALKABLE 6, WATER_BORDER 4, vertical water neighbours
    bool prefersShallowSwimming = false;  // AmphibiousNodeEvaluator: water below seaLevel - 10 costs one more
    bool frog = false;              // Frog$FrogNodeEvaluator: a cell over frog_prefer_jump_to is OPEN
    bool canStandOnFluid = false;   // Mob.canStandOnFluid: the start is the top of the fluid column the mob stands in
    int seaLevel = 63;
    int reachRange = 1;
    float maxDistance = 0.0f;
    float maxVisitedNodesMultiplier = 1.0f;
    float maxUpStep = 0.6f;
    std::array<float, kMobPathKindCount> malus{};  // Mob.setPathfindingMalus overrides, indexed by MobPathKind
    std::uint32_t malusMask = 0;
    void setMalus(MobPathKind kind, float value) {
        const int i = static_cast<int>(kind);
        malus[static_cast<std::size_t>(i)] = value;
        malusMask |= (1u << i);
    }
    [[nodiscard]] std::optional<float> malusOverride(MobPathKind kind) const {
        const int i = static_cast<int>(kind);
        return (malusMask & (1u << i)) != 0 ? std::optional<float>(malus[static_cast<std::size_t>(i)]) : std::nullopt;
    }
};

// The MobPathOptions a species' 26.4.1 navigation carries: NodeEvaluator flags and PathType malus overrides, plus the Sniffer's
// onPathfindingStart/onPathfindingDone WATER toggle (`onFireOrInWater`: isOnFire() || isInWater() when a search begins).
[[nodiscard]] MobPathOptions mobSpeciesPathOptions(const MobSpecies& species, bool onFireOrInWater = false);

// The killer bunny's species: a hostile copy of the rabbit (same id), and the call that gives a rabbit of variant 7 that species and its name.
[[nodiscard]] const MobSpecies* killerRabbitSpecies();
void applyKillerRabbit(Mob& m);

struct MobPathResult {
    std::vector<std::array<int, 3>> cells;  // Path nodes from the start cell to the target's best node (PathFinder.reconstructPath keeps the start node)
    std::vector<MobPathKind> kinds;         // the block path type of each cell, same order
    std::array<int, 3> target{0, 0, 0};     // Path.getTarget: the requested/adjusted goal cell (reused to skip identical searches)
};
// A path over the blocks (PathFinder + WalkNodeEvaluator rules): the cells a mob of this size can stand on from its start cell to within `reachRange` (Manhattan distance) of `goal`,
// or the node nearest the goal when it is out of reach. Empty when the start is invalid or nothing is walkable. `maxNodes` bounds the search. The footprint is floor(width + 1) cells
// across and floor(height + 1) high; closed wooden doors are passable only with `canOpenDoors`, closed iron doors never, fence gates and fences follow their open state, leaves and
// hazards are avoided, water and standing next to hazards carry the game's malus, and diagonal steps follow WalkNodeEvaluator.isDiagonalValid.
[[nodiscard]] MobPathResult findMobPathDetailed(const Level& level, const std::array<int, 3>& from, const std::array<int, 3>& goal, float width, float height, int maxNodes,
                                                 bool canSwim, int maxFall = 3, const MobPathOptions& options = {});
[[nodiscard]] std::vector<std::array<int, 3>> findMobPath(const Level& level, const std::array<int, 3>& from, const std::array<int, 3>& goal, float width, float height, int maxNodes,
                                                          bool canSwim, int maxFall = 3, const MobPathOptions& options = {});
// WalkNodeEvaluator.getStart: the cell a mob of this body at (x, y, z) starts from: the water column's top cell for a floating mob in water, floor(y + 0.5) on the ground, or the
// first pathfindable cell below one in the air; when that cell cannot start a path the bounding box's four corners are tried (canStartAt).
[[nodiscard]] std::array<int, 3> mobPathStart(const Level& level, double x, double y, double z, float width, float height, bool onGround, bool inWater,
                                              const MobPathOptions& options = {});
// The same search from a mob's real feet: the start cell comes from mobPathStart, the rail check from the mob's block position, collision sweeps from its real bounding box.
// `goal` is the already adjusted target (mobPathAdjustGoal).
[[nodiscard]] MobPathResult findMobPathFrom(const Level& level, double x, double y, double z, bool onGround, bool inWater, float width, float height,
                                            const std::array<int, 3>& goal, int maxNodes, const MobPathOptions& options = {}, int maxFall = 3);
// GroundPathNavigation.createPath(BlockPos, accuracy): an air target moves to the cell above the first non-air block under it (or the first non-air cell above the
// build floor), a solid target to the first non-solid cell above it. Nullopt when the goal's chunk is not loaded.
[[nodiscard]] std::optional<std::array<int, 3>> mobPathAdjustGoal(const Level& level, const std::array<int, 3>& goal);
// DoorBlock.type().canOpenByHand: whether a mob with door opening can open this door block.
[[nodiscard]] bool mobDoorOpensByHand(std::string_view blockName);
// How many nodes one search may expand for this species: the game bounds it by the mob's follow range (PathNavigation.maxVisitedNodes).
[[nodiscard]] int mobPathBudget(const MobSpecies& species);
// Whether a cell stops a walking mob (a full block) and whether it hurts one (lava, fire, a cactus ...).
[[nodiscard]] bool mobBlocks(Block b);
[[nodiscard]] bool mobHazard(Block b);

}  // namespace falcon
