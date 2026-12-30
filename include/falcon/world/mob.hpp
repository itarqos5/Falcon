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
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mount.hpp"
#include "falcon/world/spawn_tables.hpp"
#include "falcon/world/trading.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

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

struct MobDrop {
    const char* item = nullptr;  // null ends the list
    int min = 0, max = 0;
    float chance = 1.0f;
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
    std::array<MobDrop, 4> drops;
};

[[nodiscard]] const MobSpecies* mobSpecies(const std::string& id);
// Mob.canBeLeashed: the creatures a lead goes on: no monster (the game's Enemy) and no villager.
[[nodiscard]] bool mobTakesLead(const MobSpecies& species);
[[nodiscard]] const std::vector<MobSpecies>& allMobSpecies();

// The clothes of a villager (VillagerType): seven sets in the order Mob::variant names them. A villager is given the one its biome picks when
// it spawns (Villager.finalizeSpawn -> VillagerType.byBiome) and keeps it; plains is the default and index 0, which is why it is never saved.
inline constexpr std::array<std::string_view, 7> kVillagerTypes = {"plains", "desert", "jungle", "savanna", "snow", "swamp", "taiga"};
// The index into kVillagerTypes of the biome's clothes ("minecraft:desert", "snowy_taiga", ...): VillagerType.BY_BIOME, plains for anything else.
[[nodiscard]] int villagerTypeOfBiome(std::string_view biome);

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
[[nodiscard]] float mobDamageThroughArmor(float amount, const MobArmor& armor);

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
[[nodiscard]] MobKit rollMobKit(const std::string& type, int difficulty, const std::function<float()>& random);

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
    int food = 0;                                 // the points of the food it holds (Villager's inventory and foodLevel), for having children
};

struct Mob {
    int id = 0;
    int vehicle = 0;       // the mob it rides (a spider or chicken jockey); 0 for none
    bool jockeyed = false;  // carries a rider that says where to go (a chicken under a baby zombie); found again each tick
    bool leashed = false;   // on a lead (Leashable), held by the player or by a fence
    bool tied = false;      // ... a fence, the one at `post` (the game's LeashFenceKnotEntity)
    std::array<int, 3> post{};
    // Where the other end of the lead is, for a mob that is on one.
    [[nodiscard]] std::array<double, 3> leadHolder(const std::array<double, 3>& player) const {
        if (!tied) return player;
        return {post[0] + 0.5, post[1] + 0.375, post[2] + 0.5};
    }
    const MobSpecies* species = nullptr;
    float width = 0.6f, height = 1.8f;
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
    struct Effect {
        std::string id;
        int duration = 0, amplifier = 0;
    };
    std::vector<Effect> effects;  // status effects from a potion (not saved)
    float lastHurt = 0.0f;
    float limbSpeed = 0.0f, limbPos = 0.0f, limbSpeedO = 0.0f, limbPosO = 0.0f;  // The walk animation
    bool persistent = false;  // never despawns (a /summoned mob, a mob that was named)
    bool playerCreated = false;  // a golem the player built (IronGolem.isPlayerCreated): it never turns on them
    std::string customName;       // a name tag's, shown over it when looked at
    std::set<std::string> tags;  // /tag (the game's "Tags")
    std::optional<VillagerTrader> trader;  // a villager's job and offers; nothing for every other species
    // What it wears and holds, rolled at spawn from its species' kit (see rollMobKit) and changed as it takes better things off the ground. The
    // armour counts in hurt() exactly as the player's does, the weapon adds to its blow, and what it has is dropped when it dies.
    std::array<ItemStack, kMobSlotCount> equipment;
    std::array<float, kMobSlotCount> equipmentDropChance{{0.085f, 0.085f, 0.085f, 0.085f, 0.085f}};  // per slot, the game's 8.5 %
    bool canPickUpLoot = false;

    // goals
    std::vector<std::array<int, 3>> path;
    std::size_t pathIndex = 0;
    std::array<int, 3> pathGoal{0, 0, 0};
    int repathTimer = 0;
    int stuckTimer = 0;                            // ticks the current path has been followed (the goal gives up on it after a hundred)
    int stuckCheckTimer = 0;                       // ticks to the next "has it moved?" check (PathNavigation.doStuckDetection)
    double stuckCheckX = 0.0, stuckCheckZ = 0.0;   // where it stood at the last one
    float moveSpeed = 0.0f;  // the speed modifier of the goal that moves it (0: standing)
    bool wantsJump = false;
    int wanderTimer = 0;
    int panic = 0;
    int target = 0;       // 1: the player (the only thing a mob hunts)
    int angry = 0;        // ticks of anger left (neutral mobs)
    int unseen = 0;       // ticks the target has been out of sight
    int attackCooldown = 0;
    int shootCooldown = 0;
    int burn = 0;         // ticks it will burn
    int idle = 0;         // ticks without a player near (despawning)
    int ambientTimer = 0;
    int fuse = 0;         // creeper: ticks of swelling, 0..30
    int fuseDir = -1;     // +1 swelling, -1 calming
    bool charged = false; // a creeper lightning struck (Creeper's powered flag): twice the blast, and what it kills may leave its head
    bool ignited = false; // lit with flint and steel: it swells and goes off whatever it sees
    Block carried = Block::Air;  // the block an enderman is walking about with
    std::array<int, 3> bed{-1, -1, -1};  // where a villager sleeps tonight (found again each night, not saved)
    int hornsLost = 0;           // a goat that rammed something hard leaves a horn behind, two of them in all
    int teleportTimer = 0;
    int eggTimer = 0;
    float flyAngle = 0.0f;
    double flyTargetX = 0.0, flyTargetY = 0.0, flyTargetZ = 0.0;
    int flyTimer = 0;
    int burst = 0;  // blaze: fireballs left in this volley
    // The Ender Dragon (EnderDragon's phase manager): the phase (0 holding, 1 strafing, 2 landing approach, 3 landing, 4 takeoff, 5 sitting flaming, 6 sitting scanning,
    // 7 sitting attacking, 8 charging, 9 dying), its clock, the damage taken while perched (25 % of its health sends it back up), the crystal that heals it, the tint of the
    // breath attack and its wing beat (flapTime, eased from oFlapTime each frame).
    int dragonPhase = 0;
    int dragonPhaseTicks = 0;
    float sittingDamageReceived = 0.0f;
    int dragonCrystalId = -1;
    int dragonFlameCount = 0;
    double dragonTargetX = 0.0, dragonTargetY = 0.0, dragonTargetZ = 0.0;  // the point a charge or the dying flight is heading for
    double dragonBreathX = 0.0, dragonBreathY = 0.0, dragonBreathZ = 0.0;
    int dragonXp = 12000;  // EnderDragon.tickDeath: 12000 the first kill, 500 after (hasPreviouslyKilledDragon)
    float oFlapTime = 0.0f, flapTime = 0.0f;
    double stepDist = 0.0;  // how far it has walked since its last footstep sound
    int size = 1;           // AbstractCubeMob's size (slime, magma cube)
    int air = 300;          // ticks a water animal lasts out of water
    int variant = 0;        // which of its species' looks (an axolotl's colour, a frog's climate)
    int stateTicks = 0;     // the species' own clock (world/mob_special.cpp)
    int conversion = 0;     // ticks into turning into something else (ConversionTracker); a zombie villager being cured counts down
    float action = 0.0f;    // 0..1, how far into its own pose it is (a shulker's lid): what the renderer animates

    // The animals (world/breeding.hpp). AgeableMob's age counts towards 0: a baby's is negative until it has grown up, and both parents of a baby take
    // 6000 (the five minutes before they can be asked again). Animal's love is 600 ticks, and only a grown animal that is not in a cooldown has it.
    int growingAge = 0;
    int love = 0;
    // TamableAnimal: tamed ones keep near the player, sit down when told to, and wear a collar; a sheep's wool is its dye and whether it was shorn.
    bool tamed = false;
    bool sitting = false;
    int collarColor = kWolfCollarRed;  // a dye index (DyeColor): a wolf's collar starts red
    int woolColor = kSheepWoolWhite;
    bool sheared = false;
    int woolTimer = 0;  // a shorn sheep: ticks left before its wool comes back (on grass)
    // What a baby took from its parents (Animal's attribute inheritance); 0 means "the species' own".
    float baseSpeed = 0.0f;
    float baseHealth = 0.0f;
    MountState mount;  // what a horse, a donkey, a mule or a llama has beyond that (world/mount.hpp)

    [[nodiscard]] bool dead() const { return health <= 0.0f; }
    [[nodiscard]] bool baby() const { return animalIsBaby(growingAge); }
    // What the renderer draws it at: a slime's model is the smallest size's, a baby's is half.
    [[nodiscard]] float renderScale() const { return size > 1 ? static_cast<float>(size) : animalScale(growingAge); }
    [[nodiscard]] float speedValue() const {
        float speed = baseSpeed > 0.0f ? baseSpeed : species->speed;
        for (const Effect& e : effects) {  // MobEffects.SPEED and SLOWNESS: +20% and -15% a level
            if (e.id == "speed") speed *= 1.0f + 0.2f * static_cast<float>(e.amplifier + 1);
            if (e.id == "slowness") speed *= std::max(0.0f, 1.0f - 0.15f * static_cast<float>(e.amplifier + 1));
        }
        return speed;
    }
    [[nodiscard]] float healthValue() const { return baseHealth > 0.0f ? baseHealth : species->health; }
    [[nodiscard]] Aabb box() const {
        const double h = static_cast<double>(width) / 2.0;
        return {x - h, y, z - h, x + h, y + static_cast<double>(height), z + h};
    }
    [[nodiscard]] double eyeY() const { return y + static_cast<double>(height) * 0.85; }
};

// A shot: an arrow (from a skeleton, from the player's bow, from a dispenser) or a fireball (blaze: small, ghast: large), or the fangs an evoker raises out of the ground.
struct Projectile {
    enum class Kind : std::uint8_t { Arrow, SmallFireball, LargeFireball, Fangs, ShulkerBullet, WitherSkull, WindCharge, Snowball, Potion, Spit, Trident };
    Kind kind = Kind::Arrow;
    int id = 0;
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    int age = 0;
    int stuck = 0;  // arrow: ticks since it hit a block (0: in flight)
    std::vector<int> pierced;  // piercing: the bodies it has gone through, which it does not meet again
    std::array<int, 3> inBlock{};  // arrow: the block it is stuck in
    int warmup = 0;  // fangs: ticks before it rises out of the ground (it bites eight ticks after that, and is gone twelve ticks later)
    float damage = 2.0f;
    // Whose shot it is: a mob's number, 0 for a dispenser's, and projectiles::kPlayerOwner (-1) for the player's own, which is the one
    // that hits mobs rather than the player.
    int ownerId = 0;
    // What the bow that shot it was enchanted with (an arrow the player shot; a mob's carries none of this). Power is already read into
    // `damage` when the arrow leaves; these are what the target feels beyond the damage.
    float knockback = 0.0f;  // punch: the push it adds to what it hits (0.5 a block a level)
    int pierce = 0;          // piercing: how many more bodies it goes through
    bool flame = false;      // flame: what it hits is set alight
    bool crit = false;       // a full draw: the damage gains a random half again (AbstractArrow's own crit roll)
    bool spectral = false;   // drawn with the spectral arrow's own texture
    std::vector<MobEffectSpec> effects;  // what a tipped or spectral arrow gives the body it hits
    ItemStack pickup;                    // what the player gets back by walking into it once it is stuck (empty: nothing)
};

// What the world gives and takes: the session sets it up once.
struct MobsHost {
    std::function<void(const std::string& event, double x, double y, double z, float volume, float pitch, bool hostile)> sound;
    std::function<void(float amount, double fromX, double fromZ, float knockback)> hurtPlayer;
    std::function<void(double x, double y, double z, float power)> explode;
    // The player's shield is up towards a blow from (fromX, fromZ): asked before hurtPlayer, so what the blow would have left on them (poison,
    // wither, hunger, fire) is left off too, as the game applies those only to a hit that got through.
    std::function<bool(double fromX, double fromZ)> shieldBlocks;
    std::function<void(ItemStack stack, double x, double y, double z)> dropItem;
    // The experience a death or a birth pays, dropped at (x, y, z) as orbs the player has to walk into (ExperienceOrb.award), not paid
    // straight into the bar.
    std::function<void(int points, double x, double y, double z)> addExperience;
    // A particle a creature puts out (Level.addParticle): hearts, smoke, the puff of a death.
    std::function<void(const char* name, double x, double y, double z, double vx, double vy, double vz)> particle;
    std::function<void(int ticks)> burnPlayer;
    std::function<void(double x, double y, double z)> barter;  // a piglin pays for its gold: one roll of the game's bartering table
    std::function<void(const std::vector<MobEffectSpec>& effects)> arrowEffects;  // a tipped or spectral arrow met the player
    // A status effect a creature gives the player (a shulker's levitation, a dolphin's grace).
    std::function<void(const char* effect, int ticks, int amplifier)> effectPlayer;
    std::function<void(int x, int y, int z)> lightFire;  // a fire where one can stand, at that cell (a small fireball that hit a block)
    std::function<int(int x, int z)> surfaceY;                                  // the highest block of a column that is not air
    std::function<void(int x, int y, int z, int& sky, int& block)> light;      // the light stored at a cell (the sky light as it is by day)
    // A block put down by a mob itself (a shorn sheep eats the grass it stands on); false when the world refused it.
    std::function<bool(int x, int y, int z, Block)> setBlock;
    // A shot of the world's own (an arrow, a fireball) came to a block: the block, the face it struck (the six directions, see
    // world/redstone.hpp), where it struck it, and whether it was an arrow. What a target block answers a hit with (TargetBlock.onProjectileHit).
    std::function<void(int x, int y, int z, int face, double hitX, double hitY, double hitZ, bool arrow, bool burning)> projectileHitBlock;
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
    std::array<Item, 2> playerHolds{Item::Air, Item::Air};  // what is in the player's two hands: an animal comes after its food
    int difficulty = 2;              // 0 peaceful .. 3 hard
    long long dayTime = 0;
    long long gameTime = 0;          // the ticks the world has run (when a villager restocked)
    float darkSteps = 0.0f;          // how many levels of sky light the night takes away
    int dimension = 0;               // 0 overworld, 1 the Nether, 2 the End
    bool spawnMobs = true, spawnMonsters = true, mobGriefing = true, daylightBurns = true;
    int renderDistance = 12;
    int simulationDistance = 0;      // chunks the entities tick in (0: renderDistance); beyond it they stand still, as Entity.tickInChunk does in the game
    std::array<double, 3> dragonPerch{0.5, 68.0, 0.5};  // where the dragon comes down to perch (the heightmap position of the exit podium's middle)
    const TradeData* trades = nullptr;  // the game's villager offers; null: villagers keep whatever profession they were saved with and make none
    const EnchantmentRegistry* enchantments = nullptr;  // for the offers that come enchanted (may be null: those offers are not made)
    const AnimalFoods* foods = nullptr;  // what each species eats (world/breeding.hpp); null: nothing is food and no animal breeds
    std::function<bool(int chunkX, int chunkZ)> isChunkVisible;
    std::function<bool(int chunkX, int chunkZ)> isChunkRendered;
    const SpawnTables* spawns = nullptr;  // the biomes' spawn lists; null: a short list of the common ones
    std::function<bool(int x, int y, int z, std::string& name)> biomeAt;  // Level.getBiome
    std::function<bool(int x, int y, int z)> rainsAt;  // Level.isRainingAt
};

class Mobs {
public:
    explicit Mobs(MobsHost host, std::uint64_t seed = 0);

    // Puts a mob in the world; null for a type that is not in the table.
    Mob* spawn(const std::string& type, double x, double y, double z, bool persistent = false);
    // One game tick for every mob and shot, then the coming and going of mobs.
    void tick(const MobTick& in);

    [[nodiscard]] std::vector<Mob>& mobs() { return mobs_; }
    [[nodiscard]] const std::vector<Mob>& mobs() const { return mobs_; }
    [[nodiscard]] std::vector<Projectile>& projectiles() { return shots_; }
    [[nodiscard]] const std::vector<Projectile>& projectiles() const { return shots_; }
    // The nearest live mob whose box the line meets within `maxDistance`; its id, or -1.
    [[nodiscard]] int pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    // The player hits a mob (or an explosion or a fall does): damage after armor, the knockback's strength, and where it came from. True when it counted.
    // `bypassArmor` is what the game's damage type tags say (`#minecraft:bypasses_armor`: fire, lava, falling, the void): those blows go through
    // a kit untouched, as they go through the player's armour.
    bool hurt(int id, float amount, double fromX, double fromZ, float knockback, bool byPlayer, bool bypassArmor = false);
    // LivingEntity.knockback on its own: a push of this strength away from the direction (towardX, towardZ) (the blow of a sprinting player pushes a second time, along where they look).
    void push(int id, float strength, double towardX, double towardZ);
    [[nodiscard]] Mob* find(int id);
    [[nodiscard]] int ownerFoe() const { return ownerFoe_; }
    // LivingEntity.addEffect, for what a potion gives: instant health and damage happen at once (the other way round for the undead).
    void addEffect(int id, const std::string& effect, int duration, int amplifier, float scale = 1.0f);
    [[nodiscard]] int count(MobKind kind) const;
    // /kill and /gamemode peaceful: removes the mobs the test selects, returning how many.
    int remove(const std::function<bool(const Mob&)>& which);
    void clear();
    // A shot from outside a mob: the player's arrow (ownerId projectiles::kPlayerOwner, which is what makes it hit mobs), or a
    // dispenser's. What its weapon was enchanted with is filled into the shot's own fields afterwards (punch, piercing, flame, crit).
    void shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId, int warmup = 0);    // The loot a mob with canPickUpLoot takes off the ground (Mob.aiStep's item scan): an item the mob's own slot would take and that is better
    // than what it holds goes on, and the item entity gives it up. The items are the session's; this reads and shrinks them.
    void pickUpItems(std::vector<ItemEntity>& items);

    // ---- the animals (world/breeding.hpp) ----
    // What feeding an animal did (Animal.mobInteract's two branches): it fell in love, its baby grew a little, or it took nothing (a parent in its
    // cooldown, one already in love, a grown animal of a species that does not breed).
    enum class Fed : std::uint8_t { Nothing, InLove, Grown };
    // AgeableMob.setAge from outside: a negative age makes a baby (its box halves with it), 6000 the cooldown after a baby.
    void setAge(int id, int growingAge);
    // Animal.mobInteract with a food. The caller uses one item up when this is not Nothing.
    Fed feed(int id);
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
    // Sheep.shear: how many wool items it gives up (0 when it has none, or is a lamb), and it is left shorn.
    int shear(int id);
    // Sheep.setColor: a dye on a sheep. False when it already is that colour.
    bool dye(int id, int color);

    // ---- villagers' children (world/villager_breeding.cpp) ----
    // Food off the ground, into the villager's store; false when this is not something it takes.
    bool villagerTakesFood(Mob& m, ItemStack& stack);
    void tickVillagerLove(Mob& m, const MobTick& in);
    [[nodiscard]] bool villagerHasSpareBed(const Mob& m, const MobTick& in) const;

    // Saving: the mobs as they are and the chunks that already had their animals.
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& tag);

    // A mob that is made in the middle of a tick (a slime's halves, a summoned vex): the list may not grow under its own loop, so it goes in after.
    void queueSpawn(const std::string& type, double x, double y, double z, int size = 1) { pending_.push_back({type, x, y, z, size}); }
    // AbstractCubeMob.setSize: the health, speed and box that go with a size, and the health filled up.
    void setCubeSize(Mob& m, int size) const;
    // Mob.convertTo: the same body as another species (a drowned zombie, a cured villager): it keeps its place, what it wears, its name and its age.
    void convert(Mob& m, const char* into);

private:
    friend struct MobBrain;
    struct PendingSpawn {
        std::string type;
        double x = 0.0, y = 0.0, z = 0.0;
        int size = 1;
    };
    [[nodiscard]] float random() { return uniform_(rng_); }
    [[nodiscard]] int randomInt(int bound) { return bound <= 0 ? 0 : static_cast<int>(random() * static_cast<float>(bound)) % bound; }

    void tickMob(Mob& m, const MobTick& in);
    void seatRiders();  // every rider is put on its mount after both have moved
    void tickLead(Mob& m, const MobTick& in);  // what the lead does to the one on it, and when it snaps
    // The kit a species comes with, put on a mob that has just been spawned (Mob.finalizeSpawn, which rolls it once, at spawn).
    void rollEquipment(Mob& m);
    // A test aid: FALCON_TEST_MOB_PACK puts a row of real mobs in front of the player (world/mob.cpp says how they are placed).
    void openTestPack(const MobTick& in);
    // The job of a villager (Villager.customServerAiStep and the brain's "acquire job" behaviour): claim a free workstation within sixteen blocks
    // when it has none, give the job up when the block is gone, restock twice a day.
    void tickVillager(Mob& m, const MobTick& in);
    // Villager.updateTrades: the offers of one level of its profession, added to the ones it already makes. False when there is no data for it.
    bool addTrades(Mob& m, int level, const MobTick& in);
    // Whether another live villager already works at this block (one job site, one villager).
    [[nodiscard]] bool workstationClaimed(int selfId, const std::array<int, 3>& pos) const;
    void tickShots(const MobTick& in);
    void naturalSpawning(const MobTick& in);
    void populateChunks(const MobTick& in);
    void despawn(const MobTick& in);
    // The chunks in the 17x17 round the player that are loaded and drawn: what the mob caps are counted against.
    [[nodiscard]] int spawnableChunks(const MobTick& in) const;
    void die(Mob& m);
    int spawnGroup(const std::string& id, int count, int x, int y, int z, const MobTick& in, SpawnCategory category);
    [[nodiscard]] const std::vector<SpawnChoice>* spawnList(const MobTick& in, SpawnCategory category, int x, int y, int z) const;
    // Animal.getBreedingPartner's end: the two go into the five-minute cooldown and a baby is queued, which `finishBirths` makes once every mob has
    // thought this tick (a mob list that grows under its own loop is nothing to walk).
    void breed(Mob& a, Mob& b);
    void finishBirths(const MobTick& in);
    // AgeableMob's box: a baby's is half of what the species' renderer says.
    void applyAgeSize(Mob& m) const;

    MobsHost host_;
    std::vector<Mob> mobs_;
    std::vector<Projectile> shots_;
    std::vector<std::array<int, 2>> births_;  // the ids of the pairs whose baby is still to be made this tick
    std::vector<PendingSpawn> pending_;
    std::set<std::pair<int, int>> populated_;  // chunks whose animals have been placed
    std::mt19937_64 rng_;
    // The kit a spawned mob is rolled with, on a source of its own: a mob's equipment must not shift the numbers its walking, its aims or its fuse are
    // drawn from (a world saved before mobs wore anything still moves its zombies the same way).
    std::mt19937_64 equipRng_;
    std::uniform_real_distribution<float> equipUniform_{0.0f, 1.0f};
    std::mt19937 tradeRng_;  // the offers a villager draws (world/trading.hpp wants a 32-bit source)
    std::uniform_real_distribution<float> uniform_{0.0f, 1.0f};
    int nextId_ = 1;
    int pathBudget_ = 0;  // paths that may still be found this tick
    int kitDifficulty_ = 2;  // the difficulty a mob spawned between ticks is equipped at (the world's, once one has ticked; Normal until then)
    long long tickCount_ = 0;
    std::array<double, 2> playerAt_{};  // where the player stood at the last tick (a blow from there is one struck by hand)
    int ownerFoe_ = 0;  // the creature the player last struck: tamed wolves go for it (OwnerHurtTargetGoal)
    bool chargedBlast_ = false;  // a charged creeper's explosion is running: the next creature it kills leaves its head
};

// A path over the blocks (Falcon's own A*, not the game's PathNavigation): the cells a mob of this size can stand on from its feet to near `goal`, the nearest it could get if the goal is
// out of reach. Empty when it is already there or nothing is walkable. `maxNodes` bounds the search. Diagonal steps need both cells beside them open (no walking through a corner);
// water and the blocks beside lava and fire cost extra, as PathFinder's malus table does, so a mob swims or skirts a hazard only when there is no other way.
[[nodiscard]] std::vector<std::array<int, 3>> findMobPath(const Level& level, const std::array<int, 3>& from, const std::array<int, 3>& goal, float width, float height, int maxNodes,
                                                          bool canSwim, int maxFall = 4);
// How many nodes one search may expand for this species: the game bounds it by the mob's follow range (PathNavigation.maxVisitedNodes).
[[nodiscard]] int mobPathBudget(const MobSpecies& species);
// Whether a cell stops a walking mob (a full block) and whether it hurts one (lava, fire, a cactus ...).
[[nodiscard]] bool mobBlocks(Block b);
[[nodiscard]] bool mobHazard(Block b);

}  // namespace falcon
