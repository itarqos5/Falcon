#include "falcon/world/block_tags.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/sulfur_cube.hpp"
#include "falcon/world/copper_golem.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/powder_snow.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/world/world_save.hpp"

#include "mob_brain.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string_view>

namespace falcon {
namespace {

constexpr const char* kMannequinPoses[5] = {"standing", "crouching", "swimming", "fall_flying", "sleeping"};
constexpr double kPi = 3.14159265358979323846;
constexpr float kDegrees = 57.29577951308232f;

int fl(double v) { return static_cast<int>(std::floor(v)); }

// Knockback resistance (KNOCKBACK_RESISTANCE): the ravager shrugs off three quarters of a blow's knockback, the zoglin a little over half.
float meleeKnockbackResistance(std::string_view species) {
    if (species == "ravager") return 0.75f;
    if (species == "zoglin" || species == "hoglin") return 0.6f;
    if (species == "iron_golem" || species == "warden") return 1.0f;
    if (species == "nautilus" || species == "zombie_nautilus") return 0.3f;  // AbstractNautilus.createAttributes: KNOCKBACK_RESISTANCE 0.3
    return 0.0f;
}

// LivingEntity.getAmbientSoundInterval: the ticks between one ambient sound and the next. Mob keeps 80; Animal
// (and every mob under it) says 120, so the animals sound less often than the monsters.
int ambientSoundInterval(std::string_view species, bool ridden = false) {
    if (species == "happy_ghast" && ridden) return 720;  // HappyGhast.getAmbientSoundInterval: six times the animal's 120 while it is a vehicle (a player rides it)
    static constexpr std::string_view kAnimal[] = {"pig", "cow", "sheep", "chicken", "mooshroom", "wolf", "cat", "goat", "fox", "polar_bear", "panda", "hoglin",
                                                   "rabbit", "axolotl", "frog", "armadillo", "sniffer", "parrot", "bee", "strider", "happy_ghast"};
    for (const std::string_view s : kAnimal) {
        if (s == species) return 120;
    }
    static constexpr std::string_view kGolem[] = {"iron_golem", "snow_golem", "copper_golem", "shulker"};  // AbstractGolem: 120
    for (const std::string_view s : kGolem) {
        if (s == species) return 120;
    }
    static constexpr std::string_view kWater[] = {"squid", "glow_squid", "dolphin", "tadpole", "cod", "salmon", "pufferfish", "tropical_fish"};  // WaterAnimal / AgeableWaterCreature: 120
    for (const std::string_view s : kWater) {
        if (s == species) return 120;
    }
    static constexpr std::string_view kHorse[] = {"horse", "donkey", "mule", "skeleton_horse", "zombie_horse", "llama", "trader_llama", "camel", "camel_husk"};  // AbstractHorse: 400
    for (const std::string_view s : kHorse) {
        if (s == species) return 400;
    }
    static constexpr std::string_view kGuardian[] = {"guardian", "elder_guardian"};  // Guardian: 160
    for (const std::string_view s : kGuardian) {
        if (s == species) return 160;
    }
    if (species == "turtle") return 200;  // Turtle.getAmbientSoundInterval
    if (species == "ocelot") return 900;  // Ocelot.getAmbientSoundInterval
    return 80;
}

// LivingEntity.getSoundVolume: the volume of a mob's hurt, death and ambient sounds (1.0 unless the class says otherwise).
float soundVolume(std::string_view species, int size, bool baby = false) {
    if (species == "slime" || species == "magma_cube" || species == "sulfur_cube") return 0.4f * static_cast<float>(size);  // AbstractCubeMob.getSoundVolume: 0.4 times the size (a sulfur cube too)
    if (species == "bat") return 0.1f;  // Bat.getSoundVolume
    if (species == "cow") return 0.4f;  // AbstractCow.getSoundVolume
    if (species == "mooshroom") return 0.4f;  // AbstractCow.getSoundVolume
    if (species == "wolf") return 0.4f;  // Wolf.getSoundVolume
    if (species == "squid") return 0.4f;  // Squid.getSoundVolume
    if (species == "glow_squid") return 0.4f;  // Squid.getSoundVolume
    if (species == "allay") return 0.4f;  // Allay.getSoundVolume
    if (species == "bee") return 0.4f;  // Bee.getSoundVolume
    if (species == "horse") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "donkey") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "mule") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "llama") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "trader_llama") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "skeleton_horse") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "zombie_horse") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "camel") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "camel_husk") return 0.8f;  // AbstractHorse.getSoundVolume
    if (species == "warden") return 4.0f;  // Warden.getSoundVolume
    if (species == "ghast") return 5.0f;  // Ghast.getSoundVolume
    if (species == "ender_dragon") return 5.0f;  // EnderDragon.getSoundVolume
    if (species == "happy_ghast") return baby ? 1.0f : 4.0f;  // HappyGhast.getSoundVolume
    return 1.0f;
}

/// LivingEntity.getVoicePitch: (nextFloat - nextFloat) * 0.2 plus 1.0, or plus 1.5 for a baby. `jitter` is that difference.
float voicePitch(std::string_view species, bool baby, float jitter) {
    if (baby && species == "zombie_villager") return 2.0f + jitter * 0.2f;  // ZombieVillager.getVoicePitch: a baby's base is 2.0
    if (species == "bat") return (1.0f + jitter * 0.2f) * 0.95f;  // Bat.getVoicePitch: AmbientCreature's pitch times 0.95
    return (baby ? 1.5f : 1.0f) + jitter * 0.2f;
}

/// EntityType.eyeHeight for the species whose eyes are not at 0.85 of their box (0: the default). Baby scaling is applied by applyAgeSize.
float mobEyeHeight(std::string_view species) {
    if (species == "cow") return 1.3f;
    if (species == "sheep") return 1.235f;
    if (species == "chicken") return 0.644f;
    if (species == "copper_golem") return 0.8125f;
    if (species == "zombie") return 1.74f;
    if (species == "giant") return 10.44f;
    if (species == "husk") return 1.74f;
    if (species == "skeleton") return 1.74f;
    if (species == "stray") return 1.74f;
    if (species == "bogged") return 1.74f;
    if (species == "parched") return 1.74f;
    if (species == "wither_skeleton") return 2.1f;
    if (species == "spider") return 0.65f;
    if (species == "cave_spider") return 0.45f;
    if (species == "snow_golem") return 1.7f;
    if (species == "piglin") return 1.79f;
    if (species == "piglin_brute") return 1.79f;
    if (species == "drowned") return 1.74f;
    if (species == "zombie_villager") return 1.74f;
    if (species == "villager") return 1.62f;
    if (species == "wandering_trader") return 1.62f;
    if (species == "witch") return 1.62f;
    if (species == "mooshroom") return 1.3f;
    if (species == "wolf") return 0.68f;
    if (species == "horse") return 1.52f;
    if (species == "donkey") return 1.425f;
    if (species == "mule") return 1.52f;
    if (species == "fox") return 0.4f;
    if (species == "cat") return 0.35f;
    if (species == "llama") return 1.7765f;
    if (species == "trader_llama") return 1.7765f;
    if (species == "rabbit") return 0.59f;
    if (species == "bat") return 0.45f;
    if (species == "silverfish") return 0.13f;
    if (species == "endermite") return 0.13f;
    if (species == "squid") return 0.4f;
    if (species == "glow_squid") return 0.4f;
    if (species == "dolphin") return 0.3f;
    if (species == "axolotl") return 0.2751f;
    if (species == "guardian") return 0.425f;
    if (species == "elder_guardian") return 0.99875f;
    if (species == "shulker") return 0.5f;
    if (species == "vex") return 0.51875f;
    if (species == "skeleton_horse") return 1.52f;
    if (species == "zombie_horse") return 1.52f;
    if (species == "camel") return 2.275f;
    if (species == "camel_husk") return 2.275f;
    if (species == "armadillo") return 0.26f;
    if (species == "sniffer") return 1.05f;
    if (species == "allay") return 0.36f;
    if (species == "breeze") return 1.3452f;
    if (species == "tadpole") return 0.195f;
    if (species == "parrot") return 0.54f;
    if (species == "bee") return 0.3f;
    if (species == "phantom") return 0.175f;
    if (species == "enderman") return 2.55f;
    if (species == "zombified_piglin") return 1.79f;
    if (species == "ghast") return 2.6f;
    if (species == "cod") return 0.195f;
    if (species == "salmon") return 0.26f;
    if (species == "pufferfish") return 0.455f;
    if (species == "tropical_fish") return 0.26f;
    // (more species here)
    return 0.0f;
}

/// The sound event a mob plays for its ambient, hurt or death sound: entity.<species>.<event>, with the variant the game picks by
// state. A screaming goat has its own events; a guardian on land has the _land ones (Guardian.getAmbientSound, getHurtSound, getDeathSound).
std::string mobSoundEvent(const Mob& m, std::string_view event) {
    const std::string_view id = m.species->id;
    std::string name = "entity." + std::string(id) + ".";
    if (id == "mannequin") name = "entity.player.";  // (Avatar)
    if (id == "nautilus" || id == "zombie_nautilus") {  // Nautilus / ZombieNautilus.get*Sound: a calf has its own, and out of the water they sound different
        if (id == "nautilus" && m.baby()) name = "entity.baby_nautilus.";
        return name + std::string(event) + (m.inWater ? "" : "_on_land");
    }
    if (id == "happy_ghast" && m.baby()) name = "entity.ghastling.";  // HappyGhast.getAmbientSound / getHurtSound / getDeathSound: a baby is a ghastling
    if (id == "goat" && m.screaming) name += "screaming.";
    name += std::string(event);
    if ((id == "guardian" || id == "elder_guardian") && !m.inWater) name += "_land";
    if (std::string_view(m.species->id) == "drowned" && m.inWater) name += "_water";
    if (id == "dolphin" && event == "ambient" && m.inWater) name += "_water";
    if (id == "skeleton_horse" && event == "ambient" && m.inWater) name += "_water";
    if (id == "axolotl" && event == "ambient") return "entity.axolotl." + std::string(m.inWater ? "idle_water" : "idle_air");
    if (id == "turtle" && event == "ambient" && !m.inWater && m.onGround) name += "_land";
    if (id == "turtle" && m.baby() && event != "ambient") name += "_baby";
    if (id == "horse" && m.baby()) name += "_baby";
    if (id == "polar_bear" && event == "ambient" && m.baby()) name += "_baby";
    return name;
}

// The mobs Falcon knows. Health, speed, damage and follow range are the game's; what a death leaves is its entity table (entities/<id>, rolled by Mobs::die).
std::vector<MobSpecies> buildSpeciesTable() {
    std::vector<MobSpecies> table = {
        {"pig", MobKind::Passive, 10.0f, 0.25f, 0.0f, 16.0f, 0, 1},
        {"cow", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1},
        {"sheep", MobKind::Passive, 8.0f, 0.23f, 0.0f, 16.0f, 0, 1},
        {"chicken", MobKind::Passive, 4.0f, 0.25f, 0.0f, 16.0f, kMobNoFallDamage | kMobLaysEggs | kMobSlowFall, 1},
        {"copper_golem", MobKind::Passive, 12.0f, 0.2f, 0.0f, 16.0f, 0, 0, 48.0f},
        {"zombie", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5},
        {"giant", MobKind::Hostile, 100.0f, 0.5f, 50.0f, 16.0f, 0, 5},
        {"husk", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, 0, 5},
        {"skeleton", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5},
        {"stray", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5},
        {"bogged", MobKind::Hostile, 16.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5},
        {"parched", MobKind::Hostile, 16.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5},
        {"wither_skeleton", MobKind::Hostile, 20.0f, 0.25f, 4.0f, 16.0f, kMobFireImmune, 5},
        {"creeper", MobKind::Hostile, 20.0f, 0.25f, 0.0f, 16.0f, kMobCreeper, 5},
        {"spider", MobKind::Hostile, 16.0f, 0.3f, 2.0f, 16.0f, kMobNeutralInDaylight | kMobLeaps | kMobClimbs, 5},
        {"cave_spider", MobKind::Hostile, 12.0f, 0.3f, 2.0f, 16.0f, kMobLeaps | kMobClimbs, 5},
        {"iron_golem", MobKind::Neutral, 100.0f, 0.25f, 7.0f, 16.0f, kMobAngryWhenHurt, 0},
        {"snow_golem", MobKind::Passive, 4.0f, 0.2f, 0.0f, 16.0f, kMobNoFallDamage | kMobHurtByWater, 0},
        {"piglin", MobKind::Neutral, 16.0f, 0.35f, 5.0f, 16.0f, kMobAngryWhenHurt, 5},
        {"piglin_brute", MobKind::Hostile, 50.0f, 0.35f, 7.0f, 12.0f, 0, 20},
        {"drowned", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, 0, 5},
        {"zombie_villager", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5},
        {"villager", MobKind::Passive, 20.0f, 0.5f, 0.0f, 16.0f, 0, 0, 48.0f},
        {"wandering_trader", MobKind::Passive, 20.0f, 0.7f, 0.0f, 16.0f, 0, 0},  // (WanderingTrader leaves Attributes.MOVEMENT_SPEED at its default 0.7)
        {"pillager", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 32.0f, kMobArcher, 5},
        {"vindicator", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 12.0f, 0, 5},
        {"evoker", MobKind::Hostile, 24.0f, 0.5f, 5.0f, 12.0f, kMobFangs, 10},
        {"illusioner", MobKind::Hostile, 32.0f, 0.5f, 5.0f, 18.0f, kMobArcher, 5},
        {"witch", MobKind::Hostile, 26.0f, 0.25f, 0.0f, 16.0f, 0, 5},
        {"mooshroom", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1},
        {"wolf", MobKind::Neutral, 8.0f, 0.3f, 4.0f, 16.0f, kMobAngryWhenHurt, 1},
        {"horse", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1},
        {"donkey", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1},
        {"mule", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1},
        {"goat", MobKind::Neutral, 10.0f, 0.2f, 2.0f, 16.0f, kMobAngryWhenHurt, 1},
        {"fox", MobKind::Passive, 10.0f, 0.3f, 0.0f, 32.0f, kMobNoFallDamage, 1, 32.0f},
        {"ocelot", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1},
        {"cat", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1},
        {"llama", MobKind::Neutral, 30.0f, 0.2f, 2.0f, 16.0f, kMobAngryWhenHurt, 1},
        {"trader_llama", MobKind::Neutral, 30.0f, 0.175f, 2.0f, 16.0f, kMobAngryWhenHurt, 1},
        {"polar_bear", MobKind::Neutral, 30.0f, 0.25f, 6.0f, 20.0f, kMobAngryWhenHurt, 1},
        {"panda", MobKind::Passive, 20.0f, 0.15f, 0.0f, 16.0f, 0, 1},
        {"hoglin", MobKind::Hostile, 40.0f, 0.3f, 6.0f, 16.0f, 0, 5},
        {"rabbit", MobKind::Passive, 3.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1},
        {"bat", MobKind::Passive, 6.0f, 0.1f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 0},
        {"silverfish", MobKind::Hostile, 8.0f, 0.25f, 1.0f, 16.0f, 0, 5},
        {"endermite", MobKind::Hostile, 8.0f, 0.25f, 2.0f, 16.0f, 0, 3},
        {"slime", MobKind::Hostile, 16.0f, 0.2f, 0.0f, 16.0f, kMobCube, 1},
        // SulfurCube: never does harm; its size 2 has four hearts and its babies (size 1) two.
        // Cushion: a seat on top of a block; any blow takes it up.
        {"cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, 0, 0},
        // Mannequin: a figure in a player's shape with no mind of its own, only ever summoned.
        {"mannequin", MobKind::Passive, 20.0f, 0.0f, 0.0f, 16.0f, 0, 0},
        {"sulfur_cube", MobKind::Passive, 8.0f, 0.4f, 0.0f, 8.0f, kMobCube, 1},
        {"magma_cube", MobKind::Hostile, 16.0f, 0.2f, 0.0f, 16.0f, kMobCube | kMobFireImmune | kMobNoFallDamage, 1},
        {"squid", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, kMobSwims | kMobWaterBound, 1},
        {"glow_squid", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, kMobSwims | kMobWaterBound, 1},
        // AbstractNautilus.createAttributes; the shell is the loot table's 5 % on the player's kill.
        {"nautilus", MobKind::Passive, 15.0f, 1.0f, 3.0f, 16.0f, kMobSwims | kMobWaterBound | kMobAngryWhenHurt, 1},
        {"zombie_nautilus", MobKind::Passive, 15.0f, 1.1f, 3.0f, 16.0f, kMobSwims | kMobAngryWhenHurt, 5},
        {"dolphin", MobKind::Neutral, 10.0f, 1.2f, 3.0f, 16.0f, kMobSwims | kMobWaterBound | kMobAngryWhenHurt, 1},
        {"axolotl", MobKind::Passive, 14.0f, 1.0f, 2.0f, 16.0f, kMobSwims, 1},
        {"frog", MobKind::Passive, 10.0f, 1.0f, 0.0f, 16.0f, kMobSwims | kMobNoFallDamage, 1},
        {"guardian", MobKind::Hostile, 30.0f, 0.5f, 6.0f, 16.0f, kMobSwims, 10},
        {"elder_guardian", MobKind::Hostile, 80.0f, 0.3f, 8.0f, 16.0f, kMobSwims, 10},
        {"shulker", MobKind::Hostile, 30.0f, 0.0f, 4.0f, 16.0f, kMobRooted | kMobFireImmune, 5},
        {"vex", MobKind::Hostile, 14.0f, 0.3f, 4.0f, 16.0f, kMobFlies | kMobNoClip | kMobNoFallDamage | kMobFireImmune, 3},
        {"wither", MobKind::Hostile, 300.0f, 0.6f, 8.0f, 40.0f, kMobFlies | kMobFireImmune | kMobNoFallDamage, 50},
        {"skeleton_horse", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1},
        {"zombie_horse", MobKind::Passive, 25.0f, 0.2f, 0.0f, 16.0f, 0, 1},
        {"ravager", MobKind::Hostile, 100.0f, 0.3f, 12.0f, 32.0f, 0, 20},
        {"zoglin", MobKind::Hostile, 40.0f, 0.3f, 6.0f, 16.0f, kMobFireImmune, 5},
        {"camel", MobKind::Passive, 32.0f, 0.09f, 0.0f, 16.0f, 0, 1},
        {"camel_husk", MobKind::Passive, 32.0f, 0.09f, 0.0f, 16.0f, 0, 1},
        {"armadillo", MobKind::Passive, 12.0f, 0.14f, 0.0f, 16.0f, 0, 1},
        {"sniffer", MobKind::Passive, 14.0f, 0.1f, 0.0f, 16.0f, 0, 1},
        {"allay", MobKind::Passive, 20.0f, 0.1f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 0, 48.0f},
        {"breeze", MobKind::Hostile, 30.0f, 0.63f, 3.0f, 24.0f, kMobNoFallDamage, 10},
        {"creaking", MobKind::Hostile, 1.0f, 0.4f, 3.0f, 32.0f, 0, 0},
        {"tadpole", MobKind::Passive, 6.0f, 1.0f, 0.0f, 16.0f, kMobSwims | kMobWaterBound, 1},
        {"turtle", MobKind::Passive, 30.0f, 0.25f, 0.0f, 16.0f, 0, 1},
        {"parrot", MobKind::Passive, 6.0f, 0.2f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1},
        {"bee", MobKind::Neutral, 10.0f, 0.3f, 2.0f, 16.0f, kMobFlies | kMobNoFallDamage | kMobAngryWhenHurt, 1, 48.0f},
        {"strider", MobKind::Passive, 20.0f, 0.175f, 0.0f, 16.0f, kMobFireImmune | kMobHurtByWater, 1},
        {"phantom", MobKind::Hostile, 20.0f, 0.3f, 2.0f, 35.0f, kMobFlies | kMobNoFallDamage | kMobBurnsInDaylight, 5},
        {"warden", MobKind::Hostile, 500.0f, 0.3f, 30.0f, 24.0f, kMobFireImmune, 5},
        {"enderman", MobKind::Neutral, 40.0f, 0.3f, 7.0f, 64.0f, kMobTeleports | kMobAngryWhenLookedAt | kMobHurtByWater, 5},
        {"zombified_piglin", MobKind::Neutral, 20.0f, 0.23f, 5.0f, 35.0f, kMobAngryWhenHurt | kMobFireImmune, 5},
        {"blaze", MobKind::Hostile, 20.0f, 0.23f, 6.0f, 48.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage | kMobHurtByWater, 10},
        {"ender_dragon", MobKind::Hostile, 200.0f, 0.4f, 10.0f, 150.0f, kMobFlies | kMobFireImmune | kMobNoFallDamage | kMobDragon, 0},  // (its experience and their timing are EnderDragon.tickDeath's: EnderDragon has no loot table)
        {"end_crystal", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCrystal | kMobFireImmune | kMobNoFallDamage, 0},
        {"ghast", MobKind::Hostile, 10.0f, 0.1f, 0.0f, 100.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage, 5},
        {"happy_ghast", MobKind::Passive, 20.0f, 0.05f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1},
        // The four fish a bucket carries (MobBucketItem). They are fish: no attack, no brain worth the name, and what a catch gives.
        {"cod", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, kMobSwims | kMobWaterBound, 1},
        {"salmon", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, kMobSwims | kMobWaterBound, 1},
        {"pufferfish", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, kMobSwims | kMobWaterBound, 1},
        {"tropical_fish", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, kMobSwims | kMobWaterBound, 1},
    };

    // 26.4.1 species path profiles, taken from the client's constructors, class hierarchy and createNavigation:
    // Animal (FIRE_IN_NEIGHBOR 16, FIRE -1) is inherited by every Animal subclass; FloatGoal and createNavigation install
    // NodeEvaluator flags; Mob.setPathfindingMalus overrides sit on top of the default PathType table.
    auto set = [&table](const char* id, auto&& fn) {
        for (MobSpecies& s : table) {
            if (std::string_view(s.id) == id) {
                fn(s);
                return;
            }
        }
    };
    const auto animalFire = [](MobSpecies& s) {
        s.path.setMalus(MobPathKind::FireInNeighbor, 16.0f);
        s.path.setMalus(MobPathKind::Fire, -1.0f);
    };
    const auto floatGoal = [](MobSpecies& s) { s.path.canFloat = true; };
    const auto malus = [](MobPathKind k, float v) { return [k, v](MobSpecies& s) { s.path.setMalus(k, v); }; };

    // Animal constructor: every Animal subclass carries the two fire malus overrides.
    for (const char* id : {"pig", "cow", "sheep", "chicken", "mooshroom", "wolf", "horse", "donkey", "mule", "goat", "fox", "ocelot", "cat",
                           "llama", "polar_bear", "panda", "hoglin", "rabbit", "axolotl", "frog", "sniffer", "skeleton_horse", "zombie_horse",
                           "camel", "armadillo", "parrot", "turtle", "bee", "strider"}) {
        set(id, animalFire);
    }
    // FloatGoal(FloatGoal sets navigation.canFloat) / explicit setCanFloat in the constructor or createNavigation.
    for (const char* id : {"pig", "cow", "sheep", "chicken", "creeper", "spider", "cave_spider", "mooshroom", "wolf", "horse", "donkey", "mule",
                           "goat", "fox", "ocelot", "cat", "llama", "polar_bear", "panda", "rabbit", "wandering_trader", "pillager", "evoker",
                           "illusioner", "witch", "vindicator", "ravager", "enderman", "silverfish", "endermite", "slime", "magma_cube", "sulfur_cube", "vex",
                           "skeleton_horse", "zombie_horse", "camel", "armadillo", "sniffer", "allay", "wither", "creaking", "warden", "parrot",
                           "bee", "villager"}) {
        set(id, floatGoal);
    }
    set("chicken", malus(MobPathKind::Water, 0.0f));
    for (const char* id : {"wolf", "goat"}) {
        set(id, malus(MobPathKind::PowderSnow, -1.0f));
        set(id, malus(MobPathKind::OnTopOfPowderSnow, -1.0f));
    }
    set("fox", malus(MobPathKind::DamagingInNeighbor, 0.0f));
    set("fox", malus(MobPathKind::Damaging, 0.0f));
    set("strider", [&](MobSpecies& s) {
        s.path.canStandOnFluid = true;
        s.path.setMalus(MobPathKind::Water, -1.0f);
        s.path.setMalus(MobPathKind::Lava, 0.0f);
        s.path.setMalus(MobPathKind::FireInNeighbor, 0.0f);
        s.path.setMalus(MobPathKind::Fire, 0.0f);
    });
    set("frog", [&](MobSpecies& s) {
        s.path.amphibious = true;
        s.path.frog = true;
        s.path.prefersShallowSwimming = true;  // Frog$FrogPathNavigation.createPathFinder: new FrogNodeEvaluator(true)
        s.path.setMalus(MobPathKind::Water, 4.0f);
        s.path.setMalus(MobPathKind::DropDown, -1.0f);
    });
    set("sniffer", [&](MobSpecies& s) {
        s.path.snifferWater = true;
        s.path.setMalus(MobPathKind::Water, -1.0f);
        s.path.setMalus(MobPathKind::OnTopOfPowderSnow, -1.0f);
        s.path.setMalus(MobPathKind::DamageCautious, -1.0f);
    });
    set("turtle", [&](MobSpecies& s) {
        s.path.amphibious = true;
        s.path.setMalus(MobPathKind::Water, 0.0f);
        s.path.setMalus(MobPathKind::DoorIronClosed, -1.0f);
        s.path.setMalus(MobPathKind::DoorWoodClosed, -1.0f);
        s.path.setMalus(MobPathKind::DoorOpen, -1.0f);
    });
    set("axolotl", [&](MobSpecies& s) {
        s.path.amphibious = true;
        s.path.setMalus(MobPathKind::Water, 0.0f);
    });
    set("parrot", [&](MobSpecies& s) {
        s.path.setMalus(MobPathKind::FireInNeighbor, -1.0f);
        s.path.setMalus(MobPathKind::Fire, -1.0f);
        s.path.setMalus(MobPathKind::AvoidInAir, -1.0f);
    });
    set("bee", [&](MobSpecies& s) {
        s.path.canOpenDoors = false;  // createNavigation runs before registerGoals: FloatGoal's setCanFloat(true) stands after setCanFloat(false)
        s.path.setMalus(MobPathKind::Water, -1.0f);
        s.path.setMalus(MobPathKind::WaterBorder, 16.0f);
        s.path.setMalus(MobPathKind::AvoidInAir, -1.0f);
        s.path.setMalus(MobPathKind::Fence, -1.0f);
        s.path.setMalus(MobPathKind::Fire, -1.0f);
    });
    set("camel", [](MobSpecies& s) { s.path.canWalkOverFences = true; });
    set("llama", [](MobSpecies& s) { s.requiredPathLength = 40.0f; });  // Llama constructor: setRequiredPathLength(40.0f)

    // Non-Animal species: constructors, createNavigation and pathfinding malus.
    set("copper_golem", [&](MobSpecies& s) {
        s.path.canOpenDoors = true;
        s.path.setMalus(MobPathKind::FireInNeighbor, 16.0f);
        s.path.setMalus(MobPathKind::DamagingInNeighbor, 16.0f);
        s.path.setMalus(MobPathKind::Fire, -1.0f);
    });
    set("villager", [&](MobSpecies& s) {
        s.path.canOpenDoors = true;
        animalFire(s);  // AbstractVillager
    });
    set("wandering_trader", animalFire);  // AbstractVillager
    for (const char* id : {"piglin", "piglin_brute"}) {  // AbstractPiglin.applyOpenDoorsAbility + constructor malus
        set(id, [&](MobSpecies& s) {
            s.path.canOpenDoors = true;
            s.path.setMalus(MobPathKind::FireInNeighbor, 16.0f);
            s.path.setMalus(MobPathKind::Fire, -1.0f);
        });
    }
    set("vindicator", [](MobSpecies& s) { s.path.canOpenDoors = true; });  // finalizeSpawn: setCanOpenDoors(true)
    set("drowned", [&](MobSpecies& s) {
        s.path.amphibious = true;  // AmphibiousPathNavigation
        s.path.setMalus(MobPathKind::Water, 0.0f);
    });
    set("wither_skeleton", malus(MobPathKind::Lava, 8.0f));
    set("zombified_piglin", malus(MobPathKind::Lava, 8.0f));
    set("enderman", malus(MobPathKind::Water, -1.0f));
    set("blaze", [&](MobSpecies& s) {
        s.path.setMalus(MobPathKind::Water, -1.0f);
        s.path.setMalus(MobPathKind::Lava, 8.0f);
        s.path.setMalus(MobPathKind::FireInNeighbor, 0.0f);
        s.path.setMalus(MobPathKind::Fire, 0.0f);
    });
    set("ravager", malus(MobPathKind::Leaves, 0.0f));
    set("breeze", [&](MobSpecies& s) {
        s.path.setMalus(MobPathKind::OnTopOfDropDown, -1.0f);
        s.path.setMalus(MobPathKind::Fire, -1.0f);
    });
    set("creaking", [&](MobSpecies& s) {  // setTransient(pos)
        s.path.setMalus(MobPathKind::Damaging, 8.0f);
        s.path.setMalus(MobPathKind::PowderSnow, 8.0f);
        s.path.setMalus(MobPathKind::Lava, 8.0f);
        s.path.setMalus(MobPathKind::Fire, 0.0f);
        s.path.setMalus(MobPathKind::FireInNeighbor, 0.0f);
    });
    set("warden", [&](MobSpecies& s) {
        s.path.setMalus(MobPathKind::UnpassableRail, 0.0f);
        s.path.setMalus(MobPathKind::Damaging, 8.0f);
        s.path.setMalus(MobPathKind::PowderSnow, 8.0f);
        s.path.setMalus(MobPathKind::Lava, 8.0f);
        s.path.setMalus(MobPathKind::Fire, 0.0f);
        s.path.setMalus(MobPathKind::FireInNeighbor, 0.0f);
    });
    set("allay", [](MobSpecies& s) { s.path.canOpenDoors = false; });  // FlyingPathNavigation (canFloat true from list above)
    set("wither", [](MobSpecies& s) { s.path.canOpenDoors = false; });
    // Water creatures (AgeableWaterCreature / WaterAnimal / Guardian constructors): WATER 0.
    for (const char* id : {"guardian", "elder_guardian", "squid", "glow_squid", "dolphin", "cod", "salmon", "pufferfish", "tropical_fish", "tadpole", "nautilus", "zombie_nautilus"}) {
        set(id, malus(MobPathKind::Water, 0.0f));
    }
    // Rabbit.setVariant(EVIL): the killer bunny is a rabbit that hunts, with the melee of 3 + EVIL_ATTACK_POWER_INCREMENT 5 = 8. It is a copy of the
    // passive rabbit made after every path rule above, under the same id (so each rabbit rule still applies); killerRabbitSpecies() finds it.
    for (std::size_t i = 0; i < table.size(); ++i) {
        if (std::string_view(table[i].id) != "rabbit") continue;
        MobSpecies killer = table[i];
        killer.kind = MobKind::Hostile;
        killer.attack = 8.0f;
        table.push_back(killer);
        break;
    }
    return table;
}

const std::vector<MobSpecies>& makeSpecies() {
    static const std::vector<MobSpecies> table = buildSpeciesTable();
    return table;
}

float scaleForDifficulty(float damage, int difficulty) {  // What a mob's hit does on each difficulty
    if (difficulty <= 0) return 0.0f;
    if (difficulty == 1) return std::min(damage / 2.0f + 1.0f, damage);
    if (difficulty == 3) return damage * 3.0f / 2.0f;
    return damage;
}

float wrapDegrees(float d) {
    d = std::fmod(d, 360.0f);
    if (d >= 180.0f) d -= 360.0f;
    if (d < -180.0f) d += 360.0f;
    return d;
}

float yawTo(double dx, double dz) { return static_cast<float>(std::atan2(-dx, dz)) * kDegrees; }  // 0 faces south (+z), 90 west

bool isDay(long long dayTime) {  // timeline gameplay/monsters_burn: from 23460 round to 12542
    const long long t = ((dayTime % 24000) + 24000) % 24000;
    return t >= 23460 || t < 12542;
}

// Whether a shot at `point` meets the mob; for the dragon one of its parts, which is remembered for the damage it takes there.
bool shotMeets(const Mob& m, const Aabb& point) {
    if (!m.dragonState) return point.intersects(m.box());
    for (std::size_t i = 0; i < m.dragonState->parts.size(); ++i) {
        if (point.intersects(m.dragonState->parts[i].box())) {
            m.dragonState->struckPart = static_cast<int>(i);
            return true;
        }
    }
    return false;
}

bool lineClear(const Level& level, double x0, double y0, double z0, double x1, double y1, double z1) {
    const double dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    const int steps = std::max(1, static_cast<int>(length / 0.4));
    for (int i = 1; i < steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        if (mobBlocks(level.block(fl(x0 + dx * t), fl(y0 + dy * t), fl(z0 + dz * t)))) return false;
    }
    return true;
}

// Entity.move with a step up of 0.6 (maxUpStep): the way it can go, and where it ended.
void moveBody(const Level& level, Mob& m, double dx, double dy, double dz, bool step) {
    const Aabb box = m.box();
    std::array<double, 3> actual = collideAabb(level, box, dx, dy, dz);
    // (Entity.move: a difference under 1.0E-5 is no collision, Mth.equal. A leftover sideways speed of a billionth, which the collision routine rounds away on the ground, was one before,
    // and a mob walking in a straight line hopped over nothing every few steps.)
    const bool hitX = std::abs(dx - actual[0]) > 1.0e-5, hitZ = std::abs(dz - actual[2]) > 1.0e-5;
    const bool groundedAfter = m.onGround || (dy < 0.0 && std::abs(dy - actual[1]) > 1.0e-9);
    if (step && groundedAfter && (hitX || hitZ)) {
        const double up = collideAabb(level, box, 0.0, mountStepHeight(m.species->id), 0.0)[1];
        if (up > 0.0) {
            const auto over = collideAabb(level, box.moved(0.0, up, 0.0), dx, 0.0, dz);
            if (over[0] * over[0] + over[2] * over[2] > actual[0] * actual[0] + actual[2] * actual[2]) {
                const auto down = collideAabb(level, box.moved(over[0], up, over[2]), 0.0, -up, 0.0);
                actual = {over[0], up + down[1], over[2]};
            }
        }
    }
    m.x += actual[0];
    m.y += actual[1];
    m.z += actual[2];
    m.horizontalCollision = hitX || hitZ;
    const bool hitY = std::abs(dy - actual[1]) > 1.0e-9;
    m.onGround = hitY && dy < 0.0;
    if (hitX) m.vx = 0.0;
    if (hitZ) m.vz = 0.0;
    if (hitY) m.vy = 0.0;
    // Falling: the distance adds up in the air and is settled on landing.
    if (m.onGround) {
        // (settled by the caller, which knows the species)
    } else if (actual[1] < 0.0) {
        m.fallDistance -= actual[1];
    }
}

}  // namespace

const MobSpecies* mobSpecies(const std::string& id) {
    for (const MobSpecies& s : makeSpecies()) {
        if (id == s.id) return &s;
    }
    return nullptr;
}
const std::vector<MobSpecies>& allMobSpecies() { return makeSpecies(); }

const MobSpecies* killerRabbitSpecies() {
    const std::vector<MobSpecies>& table = makeSpecies();
    for (std::size_t i = table.size(); i-- > 0;) {  // (the copy is the last rabbit in the table; mobSpecies("rabbit") finds the passive one)
        if (std::string_view(table[i].id) == "rabbit") return &table[i];
    }
    return nullptr;
}

// Rabbit.setVariant(EVIL): the killer bunny (RabbitType 99, variant 7) is hostile and has its name when it has none. Its armour of 8 is counted in hurt().
void applyKillerRabbit(Mob& m) {
    if (std::string_view(m.species->id) != "rabbit" || m.variant != 7) return;
    if (const MobSpecies* killer = killerRabbitSpecies()) m.species = killer;
    if (m.customName.empty()) m.customName = "The Killer Bunny";  // (entity.minecraft.killer_bunny, the name the game gives it)
}

MobPathOptions mobSpeciesPathOptions(const MobSpecies& species, bool onFireOrInWater) {
    MobPathOptions o;
    const MobSpeciesPath& p = species.path;
    o.canFloat = p.canFloat;
    o.canOpenDoors = p.canOpenDoors;
    o.canPassDoors = p.canPassDoors;
    o.canWalkOverFences = p.canWalkOverFences;
    o.amphibious = p.amphibious;
    o.frog = p.frog;
    o.prefersShallowSwimming = p.prefersShallowSwimming;
    o.canStandOnFluid = p.canStandOnFluid;
    o.reachRange = 1;
    o.maxDistance = std::max(species.follow, species.requiredPathLength);  // PathNavigation.getMaxPathLength: max(FOLLOW_RANGE, requiredPathLength)
    o.maxUpStep = 0.6f;
    for (int i = 0; i < kMobPathKindCount; ++i) {
        if ((p.malusMask & (1u << i)) != 0) o.setMalus(static_cast<MobPathKind>(i), p.malus[static_cast<std::size_t>(i)]);
    }
    // Sniffer.onPathfindingStart sets WATER 0 while on fire or in water; onPathfindingDone restores -1.
    if (p.snifferWater) o.setMalus(MobPathKind::Water, onFireOrInWater ? 0.0f : -1.0f);
    return o;
}

// MobBucketItem's own pairs (the item a mob is carried in: the fish, and the two water mobs that are bucketed too) and their way back.
namespace {
constexpr struct {
    const char* species;
    const char* bucket;
} kFishBuckets[6] = {{"cod", "cod_bucket"},         {"salmon", "salmon_bucket"},     {"pufferfish", "pufferfish_bucket"},
                     {"tropical_fish", "tropical_fish_bucket"}, {"axolotl", "axolotl_bucket"}, {"tadpole", "tadpole_bucket"}};
}  // namespace

std::string fishBucketItem(const std::string& species) {
    for (const auto& pair : kFishBuckets) {
        if (species == pair.species) return pair.bucket;
    }
    return std::string();
}

std::string fishSpeciesOfBucket(const std::string& itemName) {
    for (const auto& pair : kFishBuckets) {
        if (itemName == pair.bucket) return pair.species;
    }
    return std::string();
}

// ---------------------------------------------------------------------------------------------------------------
// What a mob wears and holds

namespace {

// Mob.populateDefaultEquipmentSlots, which every mob that comes with a kit overrides. `hand` is what it always carries, or carries with
// `handChance`; `hand2` is the other half of a 50/50 choice (a piglin's golden sword or its crossbow); `armor` is the difficulty-scaled roll the
// zombie, the skeleton and their kin share; `pickUp` is Mob.canPickUpLoot brought with it: 1 always, 0 never, -1 by the difficulty.
struct KitRule {
    const char* type;
    const char* hand = nullptr;
    const char* hand2 = nullptr;
    float handChance = 1.0f;
    float handDrop = 0.085f;  // Mob.setDropChance for the hand; the game's DEFAULT_EQUIPMENT_DROP_CHANCE unless the mob sets its own
    bool armor = false;
    int pickUp = 0;
};

// The six tiers a mob's armour set comes in, [material][head, chest, legs, feet] (Mob.getEquipmentForSlot). The whole set is one material.
constexpr const char* kArmorSets[6][4] = {
    {"leather_helmet", "leather_chestplate", "leather_leggings", "leather_boots"},
    {"copper_helmet", "copper_chestplate", "copper_leggings", "copper_boots"},
    {"golden_helmet", "golden_chestplate", "golden_leggings", "golden_boots"},
    {"chainmail_helmet", "chainmail_chestplate", "chainmail_leggings", "chainmail_boots"},
    {"iron_helmet", "iron_chestplate", "iron_leggings", "iron_boots"},
    {"diamond_helmet", "diamond_chestplate", "diamond_leggings", "diamond_boots"},
};

// The kits of the species Falcon has. The weapons that are rolled (the zombie's family, the piglins, the drowned) are in rollMobKit itself.
const KitRule kKits[] = {
    {"zombie", nullptr, nullptr, 1.0f, 0.085f, true, -1},
    {"husk", nullptr, nullptr, 1.0f, 0.085f, true, -1},
    {"drowned", nullptr, nullptr, 1.0f, 0.085f, false, -1},
    {"zombie_villager", nullptr, nullptr, 1.0f, 0.085f, true, -1},
    {"skeleton", "bow", nullptr, 1.0f, 0.085f, true, -1},  // (an archer carries its bow: it shoots through the archer brain, not this)
    {"stray", "bow", nullptr, 1.0f, 0.085f, true, -1},
    {"bogged", "bow", nullptr, 1.0f, 0.085f, true, -1},
    {"wither_skeleton", "stone_sword", nullptr, 1.0f, 0.085f, false, 0},
    {"piglin", nullptr, nullptr, 1.0f, 0.085f, false, 1},
    {"zombified_piglin", nullptr, nullptr, 1.0f, 0.085f, false, 0},
    {"piglin_brute", "golden_axe", nullptr, 1.0f, 0.085f, false, 1},
    {"pillager", "crossbow", nullptr, 1.0f, 0.085f, false, 0},
    {"illusioner", "bow", nullptr, 1.0f, 0.085f, false, 0},  // (Illusioner.finalizeSpawn: a bow in the main hand, every time)
    {"vindicator", "iron_axe", nullptr, 1.0f, 0.085f, false, 0},
    {"vex", "iron_sword", nullptr, 1.0f, 0.0f, false, 0},
    {"fox", nullptr, nullptr, 1.0f, 1.0f, false, 0},  // Fox.dropAllDeathLoot: what it holds always drops, so its drop chance is 1, not the 8.5 % of a hand
};

const KitRule* kitRuleOf(const std::string& type) {
    for (const KitRule& rule : kKits) {
        if (type == rule.type) return &rule;
    }
    return nullptr;
}

bool mobLogEnabled() {
    static const bool on = std::getenv("FALCON_MOB_LOG") != nullptr;  // (the same aid game_session_player.cpp prints under)
    return on;
}

// FALCON_TEST_MOB_KIT=peaceful|easy|normal|hard: the difficulty a mob spawned is equipped at, whatever the world's says (a test aid: a scripted
// capture cannot wait in a hard world for a roll that comes up as a full set, and a picture of a zombie in leather at Normal says little). -1: none.
int kitDifficultyOverride() {
    static const int value = [] {
        const char* const text = std::getenv("FALCON_TEST_MOB_KIT");
        if (text == nullptr) return -1;
        const std::string_view name(text);
        if (name == "peaceful") return 0;
        if (name == "easy") return 1;
        if (name == "normal") return 2;
        return 3;
    }();
    return value;
}

}  // namespace

MobSlot mobSlotFor(const ItemStack& stack) {
    if (stack.isEmpty()) return kMobSlotCount;
    const ItemType& type = stack.type();
    const EquipSlot wear = type.equipSlot != EquipSlot::None ? type.equipSlot : type.armorSlot;
    switch (wear) {
        case EquipSlot::Head: return kMobHead;
        case EquipSlot::Chest: return kMobChest;
        case EquipSlot::Legs: return kMobLegs;
        case EquipSlot::Feet: return kMobFeet;
        default: break;
    }
    // Anything else it could swing: a sword, an axe, a bow. A mob does not take blocks, food or a tool it has no use for (Mob.canHoldItem), and it
    // has no off hand here.
    if (type.attackDamageBonus > 0.0f || type.isTool) return kMobHand;
    return kMobSlotCount;
}

bool mobWantsItem(const std::array<ItemStack, kMobSlotCount>& items, const ItemStack& stack, MobSlot* slot) {
    const MobSlot where = mobSlotFor(stack);
    if (where == kMobSlotCount) return false;
    const ItemStack& held = items[static_cast<std::size_t>(where)];
    bool better = held.isEmpty();
    if (!better && !isSameItem(held, stack)) {  // (a mob never swaps one of a kind for another of the same kind)
        const ItemType& fresh = stack.type();
        const ItemType& worn = held.type();
        // Mob.canReplaceCurrentItem: a weapon by the damage it adds, an armour piece by what it is worth worn (its armour and its toughness).
        better = where == kMobHand ? fresh.attackDamageBonus > worn.attackDamageBonus : fresh.armor + fresh.armorToughness > worn.armor + worn.armorToughness;
    }
    if (better && slot != nullptr) *slot = where;
    return better;
}

MobKit rollMobKit(const std::string& type, int difficulty, const std::function<float()>& random, float specialArg) {
    MobKit kit;
    const KitRule* rule = kitRuleOf(type);
    if (rule == nullptr || !random) return kit;
    // DifficultyInstance.getSpecialMultiplier of the place: nothing on Peaceful, 0.75 on Easy, 1.0 on Normal, 1.5 on Hard with no time in it, and
    // the time the world and the chunk have run and the moon add to it (difficultyAt). With no place given, the world's difficulty alone.
    const float special = specialArg >= 0.0f ? specialArg : difficulty <= 0 ? 0.0f : difficulty == 1 ? 0.75f : difficulty == 2 ? 1.0f : 1.5f;
    if (rule->pickUp != 0) kit.canPickUpLoot = rule->pickUp > 0 || random() < 0.55f * special;
    const auto roll = [&](int bound) { return std::min(bound - 1, static_cast<int>(random() * static_cast<float>(bound))); };
    if (type == "zombie" || type == "husk" || type == "zombie_villager") {  // Zombie: a sword one time in six, a spear one, a shovel the other four
        if (special > 0.0f && random() < (difficulty >= 3 ? 0.05f : 0.01f)) {
            const int which = roll(6);
            kit.hand = which == 0 ? "iron_sword" : which == 1 ? "iron_spear" : "iron_shovel";
        }
    } else if (type == "drowned") {  // Drowned: one in ten holds something, a trident ten times in sixteen
        if (random() > 0.9f) kit.hand = roll(16) < 10 ? "trident" : "fishing_rod";
    } else if (type == "piglin") {  // Piglin.createSpawnWeapon, and each piece of gold armour on its own one in ten
        kit.hand = random() < 0.5f ? "crossbow" : roll(10) == 0 ? "golden_spear" : "golden_sword";
        for (int piece = 0; piece < 4; ++piece) {
            if (random() < 0.1f) kit.armor[static_cast<std::size_t>(piece)] = kArmorSets[2][piece];
        }
    } else if (type == "zombified_piglin") {
        kit.hand = roll(20) == 0 ? "golden_spear" : "golden_sword";
    } else if (type == "fox") {  // Fox.populateDefaultEquipmentSlots: one time in five it holds one thing in its mouth, from seven, the rarest an emerald
        if (random() < 0.2f) {
            const float f = random();
            kit.hand = f < 0.05f ? "emerald" : f < 0.2f ? "egg" : f < 0.4f ? (random() < 0.5f ? "rabbit_foot" : "rabbit_hide") : f < 0.6f ? "wheat" : f < 0.8f ? "leather" : "feather";
        }
    } else if (rule->hand != nullptr) {
        kit.hand = rule->hand;
    }
    if (kit.hand != nullptr) kit.handDropChance = rule->handDrop;
    if (!rule->armor || special <= 0.0f || random() >= 0.15f * special) return kit;
    // Mob.populateDefaultEquipmentSlots: a tier to start in, three rolls that move the set up a tier each, and then the pieces from the head
    // down, with a chance before each one after the first (a quarter on Easy and Normal, a tenth on Hard) of stopping there.
    int tier = roll(3);
    for (int i = 0; i < 3; ++i) {
        if (random() < 0.1087f) ++tier;
    }
    tier = std::min(tier, 5);
    const float stop = difficulty >= 3 ? 0.1f : 0.25f;
    for (int piece = 0; piece < 4; ++piece) {
        if (piece > 0 && random() < stop) break;
        kit.armor[static_cast<std::size_t>(piece)] = kArmorSets[tier][piece];
    }
    return kit;
}

MobArmor mobArmorOf(const std::array<ItemStack, kMobSlotCount>& items) {
    MobArmor armor;
    for (std::size_t slot = static_cast<std::size_t>(kMobHead); slot <= static_cast<std::size_t>(kMobFeet); ++slot) {
        const ItemStack& stack = items[slot];
        if (stack.isEmpty()) continue;
        armor.points += stack.type().armor;
        armor.toughness += stack.type().armorToughness;
    }
    return armor;
}

// CombatRules.getDamageAfterAbsorb, the same arithmetic GameSession::hurt does with the player's own kit. The weapon's armor_effectiveness
// (Breach, -0.15 a level) adds to the armour fraction and is clamped to 0..1 (modifiedArmorFraction).
float mobDamageThroughArmor(float amount, const MobArmor& armor, float armorBreach) {
    if (amount <= 0.0f || armor.points <= 0.0f) return amount;
    const float f = 2.0f + armor.toughness / 4.0f;
    const float g = std::clamp(armor.points - amount / f, armor.points * 0.2f, 20.0f);
    const float fraction = std::clamp(g / 25.0f + armorBreach, 0.0f, 1.0f);
    return amount * (1.0f - fraction);
}

// ---------------------------------------------------------------------------------------------------------------

namespace {

// The effect ids a body carries: the rules that act when it is hurt or dies (Mobs::bodyHurt, Mobs::bodyDied) read these.
std::vector<std::string> effectIdsOf(const std::vector<Mob::Effect>& effects) {
    std::vector<std::string> ids;
    ids.reserve(effects.size());
    for (const Mob::Effect& e : effects) ids.push_back(e.id);
    return ids;
}

bool hasEffectId(const std::vector<std::string>& effects, std::string_view id) {
    return std::find(effects.begin(), effects.end(), id) != effects.end();
}

bool hasEffectId(const std::vector<Mob::Effect>& effects, std::string_view id) {
    return std::any_of(effects.begin(), effects.end(), [id](const Mob::Effect& e) { return e.id == id; });
}

}  // namespace

// OozingMobEffect.onMobRemoved: a killed body with the effect leaves two slimes of size 2, fewer when the slimes already within two blocks would
// crowd the spot past the cramming limit of 24. They are queued, as the silverfish are.
void Mobs::bodyDied(double x, double y, double z, double height, const std::vector<std::string>& effects, bool mobGriefing) {
    if (hasEffectId(effects, "wind_charged")) {
        queued_.push_back([this, x, y, z, height] {
            // WindChargedMobEffect.onMobRemoved: a Wind Burst at the middle of the body, of a radius of 3 to 5 (3 + 2 x a random float).
            if (host_.windBurst) host_.windBurst(x, y + height * 0.5, z, 3.0f + random() * 2.0f);
        });
    }
    if (mobGriefing && hasEffectId(effects, "weaving")) {
        queued_.push_back([this, x, y, z] {
            // WeavingMobEffect.spawnCobwebsRandomlyAround: two or three cobwebs (randomBetweenInclusive 2 to 3), each on air that rests on a solid
            // block, one of fifteen tries a cell round the body, and never on the cell under another one placed here.
            if (level_ == nullptr) return;
            const BlockRegistry& registry = blockRegistry();
            const auto cobweb = registry.find("cobweb");
            if (!cobweb) return;
            const int want = 2 + randomInt(2);
            const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
            std::vector<std::array<int, 3>> chosen;
            for (int tries = 0; tries < 15 && static_cast<int>(chosen.size()) < want; ++tries) {
                const std::array<int, 3> c{bx + randomInt(3) - 1, by + randomInt(3) - 1, bz + randomInt(3) - 1};
                const std::array<int, 3> below{c[0], c[1] - 1, c[2]};
                if (std::find(chosen.begin(), chosen.end(), below) != chosen.end()) continue;
                if (!registry.isAir(level_->block(c[0], c[1], c[2]))) continue;
                if (!registry.state(level_->block(c[0], c[1] - 1, c[2])).has(kStateOpaqueCube)) continue;
                chosen.push_back(c);
            }
            for (const auto& c : chosen) {
                if (host_.setBlock) host_.setBlock(c[0], c[1], c[2], *cobweb);
                // LevelEventHandler 3018 (ANIMATION_SPAWN_COBWEB): ten poof puffs, each at a random point of the cell and drifting a gaussian 0.02 a tick.
                if (!host_.particle) continue;
                const auto gaussian = [this]() {  // RandomSource.nextGaussian, as a Box-Muller pair of draws
                    const double u = std::max(1.0e-12, static_cast<double>(random())), v = static_cast<double>(random());
                    return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * kPi * v);
                };
                for (int i = 0; i < 10; ++i) {
                    host_.particle("poof", c[0] + random(), c[1] + random(), c[2] + random(), gaussian() * 0.02, gaussian() * 0.02, gaussian() * 0.02);
                }
            }
        });
    }
    if (!hasEffectId(effects, "oozing")) return;
    queued_.push_back([this, x, y, z] {
        int near = 0;
        for (const Mob& s : mobs_) {
            if ((s.species->traits & kMobCube) != 0 && !s.dead() && std::abs(s.x - x) <= 2.0 && std::abs(s.y - y) <= 2.0 && std::abs(s.z - z) <= 2.0) ++near;
        }
        const int count = std::min(2, std::max(0, 24 - near));
        for (int i = 0; i < count; ++i) {
            if (Mob* slime = spawn("slime", x, y + 0.5, z); slime != nullptr) setCubeSize(*slime, 2);
        }
    });
}

// InfestedMobEffect.onMobHurt: a tenth of the blows to a body with the effect bring one or two silverfish out beside it (randomBetweenInclusive 1 to 2),
// at a random angle round the body. Spawning moves the mob list, so the silverfish wait for the next tick.
void Mobs::bodyHurt(double x, double y, double z, const std::vector<std::string>& effects) {
    if (!hasEffectId(effects, "infested") || random() >= 0.1f) return;
    const int count = 1 + randomInt(2);
    queued_.push_back([this, x, y, z, count] {
        for (int i = 0; i < count; ++i) {
            const double angle = static_cast<double>(random()) * 2.0 * 3.141592653589793;
            spawn("silverfish", x + 0.3 * std::cos(angle), y + 0.5, z + 0.3 * std::sin(angle));
        }
    });
}

Mobs::Mobs(MobsHost host, std::uint64_t seed)
    : host_(std::move(host)), rng_(seed ^ 0x6d6f62734d6f6273ull), equipRng_(seed ^ 0x65717569706b6974ull),
      enchantRng_(static_cast<std::mt19937::result_type>(seed ^ 0x656e636861726d21ull)), tradeRng_(static_cast<std::mt19937::result_type>(seed ^ 0x7472616465526e67ull)) {
    worldSeed_ = static_cast<std::int64_t>(seed);
    if (const int override = kitDifficultyOverride(); override >= 0) kitDifficulty_ = override;  // (a test aid: see kitDifficultyOverride)
}

// ServerLevel.getCurrentDifficultyAt for a place: the world's difficulty (kitDifficulty_, which the tick keeps at the world's), the overworld clock and
// the dimension as the last tick saw them, and the inhabited time of the chunk the place is in.
DifficultyInstance Mobs::difficultyAt(double x, double z) const {
    return falcon::difficultyAt(kitDifficulty_, overworldTime_, dimension_, inhabited_, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(z)));
}

// Mob.finalizeSpawn's equipment half: the kit the species comes with, put on a mob that has just been made. The game rolls it once, when a mob is
// spawned (by the world, by /summon or by a spawn egg); so does this, from the difficulty of the world it is spawned into.
void Mobs::rollEquipment(Mob& m) {
    if (m.species == nullptr || m.baby()) return;  // (a baby carries nothing: the game's babies come without equipment)
    const MobKit kit = rollMobKit(m.species->id, kitDifficulty_, [this] { return equipUniform_(equipRng_); }, difficultyAt(m.x, m.z).specialMultiplier());
    m.canPickUpLoot = kit.canPickUpLoot;
    for (std::size_t piece = 0; piece < 4; ++piece) {
        if (kit.armor[piece] == nullptr) continue;
        const auto item = itemRegistry().find(kit.armor[piece]);
        if (!item || *item == Item::Air) continue;
        m.equipment[static_cast<std::size_t>(kMobHead) + piece] = ItemStack(*item, 1);
    }
    if (kit.hand != nullptr) {
        if (const auto item = itemRegistry().find(kit.hand); item && *item != Item::Air) {
            m.equipment[kMobHand] = ItemStack(*item, 1);
            m.equipmentDropChance[kMobHand] = kit.handDropChance;
        }
    }
    // Mob.populateDefaultEquipmentEnchantments: the weapon first (a quarter of the time, times the special multiplier of the place), then each piece
    // of armour, feet up to head (half the time). A pillager's crossbow has a provider of its own in the game, which is not made here.
    if (enchantments_ != nullptr) {
        const float special = difficultyAt(m.x, m.z).specialMultiplier();
        const auto enchantSpawned = [&](ItemStack& stack, float chance) {
            if (stack.isEmpty() || enchantUnit_(enchantRng_) >= chance * special) return;
            for (const AppliedEnchantment& e : rollMobSpawnEnchantments(stack.item, special, *enchantments_, enchantRng_)) applyEnchantment(stack, e.id, e.level);
        };
        enchantSpawned(m.equipment[kMobHand], 0.25f);  // (Mob.enchantSpawnedWeapon: the ordinary roll, for a pillager too)
        // Pillager.enchantSpawnedWeapon: one crossbow in 300 gets piercing from the PILLAGER_SPAWN_CROSSBOW provider, a single level one (no difficulty).
        if (std::string_view(m.species->id) == "pillager" && m.equipment[kMobHand].type().name == "crossbow" && enchantRng_() % 300u == 0u) {
            applyEnchantment(m.equipment[kMobHand], "piercing", 1);
        }
        for (const MobSlot slot : {kMobFeet, kMobLegs, kMobChest, kMobHead}) enchantSpawned(m.equipment[slot], 0.5f);
    }
    if (mobLogEnabled()) {
        const MobArmor armor = mobArmorOf(m.equipment);
        falcon::log::line("mob: %s #%d equipped: hand %s (drop %.3f), armour %s %s %s %s (%d points of armour, %.1f of toughness), %s\n", m.species->id, m.id,
                          m.equipment[kMobHand].isEmpty() ? "-" : m.equipment[kMobHand].type().name.c_str(), static_cast<double>(m.equipmentDropChance[kMobHand]),
                          m.equipment[kMobHead].isEmpty() ? "-" : m.equipment[kMobHead].type().name.c_str(), m.equipment[kMobChest].isEmpty() ? "-" : m.equipment[kMobChest].type().name.c_str(),
                          m.equipment[kMobLegs].isEmpty() ? "-" : m.equipment[kMobLegs].type().name.c_str(), m.equipment[kMobFeet].isEmpty() ? "-" : m.equipment[kMobFeet].type().name.c_str(),
                          static_cast<int>(armor.points), static_cast<double>(armor.toughness), m.canPickUpLoot ? "picks loot up" : "takes nothing off the ground");
    }
}

namespace {

// TropicalFish.packVariant: the variant is one int. Bits 0..15 are the pattern (Pattern.getPackedId: the base's id, SMALL 0 or LARGE 1, and the
// pattern's index << 8), bits 16..23 the base colour and bits 24..31 the pattern colour (both DyeColor ids).
constexpr int packTropical(int pattern, int base, int patternColour) { return pattern | (base << 16) | (patternColour << 24); }

// TropicalFish.Pattern in declaration order: KOB, SUNSTREAK, SNOOPER, DASHER, BRINELY, SPOTTY (small), then FLOPPER, STRIPEY, GLITTER, BLOCKFISH,
// BETTY, CLAYFISH (large).
constexpr int kTropicalPatterns[12] = {0, 256, 512, 768, 1024, 1280, 1, 257, 513, 769, 1025, 1281};

// TropicalFish.COMMON_VARIANTS in order, as pattern, base colour, pattern colour.
constexpr int kTropicalCommon[22] = {
    packTropical(257, 1, 7),   packTropical(1, 7, 7),      packTropical(1, 7, 11),    packTropical(1281, 0, 7),  packTropical(256, 11, 7),
    packTropical(0, 1, 0),     packTropical(1280, 6, 3),   packTropical(769, 10, 4),  packTropical(1281, 0, 14), packTropical(1280, 0, 4),
    packTropical(513, 0, 7),   packTropical(1281, 0, 1),   packTropical(768, 9, 6),    packTropical(1024, 5, 3),  packTropical(1025, 14, 0),
    packTropical(512, 7, 14),  packTropical(769, 14, 0),   packTropical(1, 0, 4),      packTropical(0, 14, 0),    packTropical(256, 7, 0),
    packTropical(768, 9, 4),   packTropical(1, 4, 4),
};

// TropicalFish.finalizeSpawn: nine times in ten one of the common variants; otherwise a random pattern, then a random base colour and a random
// pattern colour, in that order. `below(n)` is a number from 0 to n - 1 and `unit()` a float from 0 to 1, both from the mob's own random source.
int tropicalFishVariant(const std::function<int(int)>& below, const std::function<float()>& unit) {
    if (unit() < 0.9f) return kTropicalCommon[below(22)];
    const int pattern = kTropicalPatterns[below(12)];
    const int base = below(16);
    const int patternColour = below(16);
    return packTropical(pattern, base, patternColour);
}

}  // namespace

namespace {
// TropicalFish.Pattern's serialized names, in the order of kTropicalPatterns.
constexpr const char* kTropicalPatternNames[12] = {"kob", "sunstreak", "snooper", "dasher", "brinely", "spotty", "flopper", "stripey", "glitter", "blockfish", "betty", "clayfish"};
}  // namespace

// Axolotl.saveToBucketTag: a bucket of an axolotl keeps its Variant (the int the game stores under that key) in bucket_entity_data.
std::string axolotlBucketComponents(int variant) { return "minecraft:bucket_entity_data={Variant:" + std::to_string(variant) + "}"; }

int axolotlVariantOfBucket(const std::string& components) {
    const std::string tag = "minecraft:bucket_entity_data={Variant:";
    const std::size_t at = components.find(tag);
    if (at == std::string::npos) return -1;
    int variant = 0;
    std::size_t i = at + tag.size();
    for (; i < components.size() && components[i] >= '0' && components[i] <= '9'; ++i) variant = variant * 10 + (components[i] - '0');
    return i == at + tag.size() ? -1 : variant;
}

// TropicalFish.saveToBucketTag: a bucket of a tropical fish keeps its pattern and both colours as three components. The item keeps the components
// as text ("" for none), written here the same way for every fish; tropicalVariantOfBucket reads them back (-1 when the text has none).
std::string tropicalBucketComponents(int variant) {
    int which = -1;
    for (int i = 0; i < 12; ++i) {
        if (kTropicalPatterns[i] == (variant & 0xFFFF)) which = i;
    }
    if (which < 0) return std::string();
    return std::string("minecraft:tropical_fish_pattern=") + kTropicalPatternNames[which] + ",minecraft:tropical_fish_base_color=" + kAnimalDyes[(variant >> 16) & 0xF].name + ",minecraft:tropical_fish_pattern_color=" + kAnimalDyes[(variant >> 24) & 0xF].name;
}

int tropicalVariantOfBucket(const std::string& components) {
    const auto valueOf = [&components](const char* key) {
        const std::string tag = std::string("minecraft:") + key + "=";
        const std::size_t at = components.find(tag);
        if (at == std::string::npos) return std::string();
        const std::size_t start = at + tag.size();
        const std::size_t end = components.find(',', start);
        return components.substr(start, end == std::string::npos ? std::string::npos : end - start);
    };
    const std::string pattern = valueOf("tropical_fish_pattern"), base = valueOf("tropical_fish_base_color"), colour = valueOf("tropical_fish_pattern_color");
    int packed = -1, baseId = -1, colourId = -1;
    for (int i = 0; i < 12; ++i) {
        if (pattern == kTropicalPatternNames[i]) packed = kTropicalPatterns[i];
    }
    for (int i = 0; i < 16; ++i) {
        if (base == kAnimalDyes[i].name) baseId = i;
        if (colour == kAnimalDyes[i].name) colourId = i;
    }
    if (packed < 0 || baseId < 0 || colourId < 0) return -1;
    return packTropical(packed, baseId, colourId);
}

// Zombie.handleAttributes' reinforcement and leader part, as a zombie is born and as a zombie that drowns is made a drowned one: every zombie draws a
// reinforcement chance under 0.1. Then, with the special multiplier of the place times 0.05, it is a leader: 0.5 to 0.75 more chance, and its health
// multiplied by 2 to 5 (an ADD_MULTIPLIED_TOTAL of 1 to 4 on the base).
void Mobs::rollZombieAttributes(Mob& m) {
    m.reinforcementChance = random() * 0.1f;
    const float special = difficultyAt(m.x, m.z).specialMultiplier();  // (the regional one: the time the place has been lived in counts)
    if (random() < special * 0.05f) {
        m.reinforcementChance += 0.5f + random() * 0.25f;
        m.baseHealth = m.species->health * (2.0f + random() * 3.0f);
        m.health = m.baseHealth;
        m.canBreakDoors = true;  // Zombie.handleAttributes: a leader always can (it is set after the finalizeSpawn roll, which it overrides)
    }
}

Mob* Mobs::spawn(const std::string& type, double x, double y, double z, bool persistent) {
    const MobSpecies* species = mobSpecies(type);
    if (species == nullptr) return nullptr;
    Mob m;
    m.id = nextId_++;
    m.species = species;
    m.needsLook = true;
    float w = 0.6f, h = 1.8f;
    if (MobRenderer::sizeOf(type, w, h)) {
        m.width = w;
        m.height = h;
    }
    m.x = m.xo = x;
    m.y = m.yo = y;
    m.z = m.zo = z;
    m.yaw = m.yawo = random() * 360.0f - 180.0f;
    m.health = species->health;
    // Turtle.finalizeSpawn: the beach it was born on is its home, and it goes back there to lay.
    if (std::string_view(type) == "turtle") m.turtleHome = {fl(x), fl(y), fl(z)};
    // Phantom.finalizeSpawn: the anchor it circles is the block five above where it spawned (blockPosition().above(5))
    if (std::string_view(type) == "phantom") m.phantomAnchor = {fl(x), fl(y) + 5, fl(z)};
    if (std::string_view(type) == "fox") m.foxSleepCountdown = randomInt(70);  // Fox.SleepGoal's constructor: nextInt(reducedTickDelay(140))
    rollMountAttributes(m, [this] { return equipUniform_(equipRng_); });
    m.persistent = persistent || type == "elder_guardian" || type == "shulker" || type == "wither";  // (the ones that never go away)
    if (type == "goat") m.screaming = random() < 0.02f;  // (Goat.finalizeSpawn: one goat in fifty screams)
    m.ambientTimer = 0;  // (LivingEntity.ambientSoundTime has no initialiser: it starts at 0, not at a random time)
    m.eggTimer = 6000 + randomInt(6000);
    m.flyAngle = random() * 6.28318f;
    if (type == "axolotl") m.variant = randomInt(4);  // (the four common colours; the blue one only comes of breeding)
    if (type == "warden") m.warden.digCooldown = 1200;  // Warden.finalizeSpawn: DIG_COOLDOWN, 60 seconds of calm before it digs back into the ground
    if (type == "tropical_fish") m.variant = tropicalFishVariant([this](int bound) { return randomInt(bound); }, [this] { return random(); });
    if (type == "villager") m.trader.emplace();  // (a villager is born with no job: it takes one from a workstation, Villager.assignProfessionWhenSpawned)
    rollEquipment(m);
    // Spider.finalizeSpawn: on Hard, a spider may come with a status effect that lasts for as long as it does. The chance is 0.1 times the special
    // multiplier of the place, and the effect is speed (two in five), strength, regeneration or invisibility (one in five each). (A status effect
    // is not saved with the world. Strength is in the spider's blow; invisibility is on the mob, but the renderer does not draw an invisible mob
    // translucent yet, so it is seen as a plain spider.)
    if (std::string_view(species->id) == "spider" && kitDifficulty_ == 3 && random() < 0.1f * difficultyAt(m.x, m.z).specialMultiplier()) {
        const int selection = randomInt(5);
        const char* effect = selection <= 1 ? "speed" : selection == 2 ? "strength" : selection == 3 ? "regeneration" : "invisibility";
        m.effects.push_back({effect, std::numeric_limits<int>::max() / 2, 0});
    }
    // Zombie.handleAttributes: every zombie draws a reinforcement chance under 0.1. Then, with the difficulty's special multiplier times 0.05, it is a
    // leader: 0.5 to 0.75 more chance, and its health multiplied by 2 to 5 (an ADD_MULTIPLIED_TOTAL of 1 to 4 on the base).
    // Zombie.finalizeSpawn: before handleAttributes, every zombie draws whether it can break doors, with 0.1 times the place's special multiplier.
    if (type == "zombie" || type == "husk" || type == "drowned" || type == "zombie_villager" || type == "zombified_piglin") {
        m.canBreakDoors = random() < 0.1f * difficultyAt(m.x, m.z).specialMultiplier();
        rollZombieAttributes(m);
    }
    if ((species->traits & kMobCube) != 0) {
        if (std::string_view(species->id) == "sulfur_cube") {
            setCubeSize(m, 2);
        } else {
            // AbstractCubeMob.setSpawnSize: one of sizes 1, 2 and 4 in three, and with the regional special multiplier times 0.5 a small one grows a step
            // (the chance is drawn only for a size that can grow): the small sizes are rarer than the big ones on Normal.
            int sizeScale = randomInt(3);
            if (sizeScale < 2 && random() < 0.5f * difficultyAt(m.x, m.z).specialMultiplier()) ++sizeScale;
            setCubeSize(m, 1 << sizeScale);
        }
    }
    mobs_.push_back(std::move(m));
    return &mobs_.back();
}

// ServerLevel.tickThunder: a natural strike that is a trap sets a skeleton horse down where it lands. It is not persistent, so it goes after
// 18000 ticks if nothing springs it (SkeletonHorse.tick).
int Mobs::spawnTrapHorse(double x, double y, double z) {
    Mob* horse = spawn("skeleton_horse", x, y, z);
    if (horse == nullptr) return 0;
    horse->trapped = true;
    return horse->id;
}

// SkeletonTrapGoal.createSkeleton: a persistent skeleton with an iron helmet (if it has none) and a bow (if it has none), riding mountId.
// The game's enchantments on them are not made here.
int Mobs::spawnTrapSkeleton(double x, double y, double z, int mountId) {
    Mob* skeleton = spawn("skeleton", x, y, z, true);
    if (skeleton == nullptr) return 0;
    if (skeleton->equipment[kMobHead].isEmpty()) {
        if (const auto helmet = itemRegistry().find("iron_helmet")) skeleton->equipment[kMobHead] = ItemStack(*helmet, 1);
    }
    if (skeleton->equipment[kMobHand].isEmpty()) {
        if (const auto bow = itemRegistry().find("bow")) skeleton->equipment[kMobHand] = ItemStack(*bow, 1);
    }
    skeleton->vehicle = mountId;
    return skeleton->id;
}

// SkeletonTrapGoal.tick: the horse is tamed, and a skeleton rides it; three more horses with skeleton riders come in, kicked apart a little
// (RandomSource.triangle(0, 1.1485) on each side). The horses are persistent (createHorse), so they are not taken back by the trap's timer.
void Mobs::springTrap(int horseId) {
    Mob* horse = find(horseId);
    if (horse == nullptr || !horse->trapped) return;
    horse->trapped = false;
    horse->tamed = true;
    const double x = horse->x, y = horse->y, z = horse->z;  // (read before a spawn may move the list)
    if (host_.trapBolt) host_.trapBolt(x, y, z);
    spawnTrapSkeleton(x, y, z, horseId);
    for (int i = 0; i < 3; ++i) {
        Mob* other = spawn("skeleton_horse", x, y, z, true);
        if (other == nullptr) continue;
        other->tamed = true;
        other->vx = static_cast<double>((random() - random()) * 1.1485f);
        other->vz = static_cast<double>((random() - random()) * 1.1485f);
        const int otherId = other->id;
        spawnTrapSkeleton(x, y, z, otherId);
    }
}

void Mobs::setCubeSize(Mob& m, int size) const {
    m.size = std::clamp(size, 1, 127);
    if (std::string_view(m.species->id) == "sulfur_cube") {  // SulfurCube.setSize: four points a size, and the small one is a baby
        m.health = m.baseHealth = 4.0f * static_cast<float>(m.size);
        m.baseSpeed = 0.2f + 0.1f * static_cast<float>(m.size);
        m.width = m.height = 0.49f * static_cast<float>(m.size);
        m.growingAge = m.size > 1 ? 0 : kAnimalBabyAge;
        return;
    }
    const float f = static_cast<float>(m.size);
    m.baseHealth = f * f;
    m.health = m.baseHealth;
    if (std::string_view(m.species->id) == "slime") m.baseSpeed = 0.2f + 0.1f * f;
    m.width = m.height = 0.52f * f;
}

void Mobs::convert(Mob& m, const char* into) {
    const MobSpecies* species = mobSpecies(into);
    if (species == nullptr) return;
    m.species = species;
    float w = 0.6f, h = 1.8f;
    MobRenderer::sizeOf(into, w, h);
    m.width = w;
    m.height = h;
    applyAgeSize(m);
    m.baseHealth = m.baseSpeed = 0.0f;
    m.health = species->health;
    // Zombie.handleAttributes again for the drowned one a zombie becomes in the water (ZombieConversion: the leader roll is the place's).
    if (std::string_view(into) == "drowned") rollZombieAttributes(m);
    m.effects.clear();
    m.path.clear();
    m.target = m.angry = m.fuse = m.stateTicks = m.variant = m.love = 0;
    if (std::string_view(into) == "villager") {
        if (!m.trader) m.trader.emplace();
    } else {
        m.trader.reset();
    }
}

void Mobs::lightningConvert(Mob& m, const char* into) {
    convert(m, into);
    m.persistent = true;  // (setPersistenceRequired)
    if (std::string_view(into) == "zombified_piglin") rollEquipment(m);  // (ZombifiedPiglin.populateDefaultEquipmentSlots, from the place's difficulty)
}

Mob* Mobs::find(int id) {
    for (Mob& m : mobs_) {
        if (m.id == id) return &m;
    }
    return nullptr;
}

int Mobs::count(MobKind kind) const {
    int n = 0;
    for (const Mob& m : mobs_) {
        if (m.species->kind == kind && !m.dead()) ++n;
    }
    return n;
}

int Mobs::remove(const std::function<bool(const Mob&)>& which) {
    const std::size_t before = mobs_.size();
    mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), which), mobs_.end());
    return static_cast<int>(before - mobs_.size());
}

void Mobs::clear() {
    mobs_.clear();
    shots_.clear();
}

int Mobs::pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int found = -1;
    double best = maxDistance;
    for (const Mob& m : mobs_) {
        if (m.dead() || m.mount.ridden) continue;  // (the crosshair never rests on what one is sitting on)
        const auto meets = [&](const Aabb& b) {
            const double lo[3] = {b.minX, b.minY, b.minZ}, hi[3] = {b.maxX, b.maxY, b.maxZ};
            double tNear = 0.0, tFar = best;
            bool hit = true;
            for (int axis = 0; axis < 3 && hit; ++axis) {
                const std::size_t a = static_cast<std::size_t>(axis);
                if (std::abs(look[a]) < 1.0e-9) {
                    if (eye[a] < lo[axis] || eye[a] > hi[axis]) hit = false;
                    continue;
                }
                double t0 = (lo[axis] - eye[a]) / look[a], t1 = (hi[axis] - eye[a]) / look[a];
                if (t0 > t1) std::swap(t0, t1);
                tNear = std::max(tNear, t0);
                tFar = std::min(tFar, t1);
                if (tNear > tFar) hit = false;
            }
            if (hit && tNear < best) {
                best = tNear;
                found = m.id;
                return true;
            }
            return false;
        };
        if ((m.species->traits & kMobDragon) != 0 && m.dragonState) {
            for (std::size_t i = 0; i < m.dragonState->parts.size(); ++i) {
                if (meets(m.dragonState->parts[i].box())) m.dragonState->struckPart = static_cast<int>(i);
            }
            continue;
        }
        meets(m.box());
    }
    if (found >= 0 && distance != nullptr) *distance = best;
    return found;
}

// The shots a player can turn back: a fireball or a wind charge (the entity type tag redirectable_projectile).
static bool redirectable(Projectile::Kind kind) {
    return kind == Projectile::Kind::SmallFireball || kind == Projectile::Kind::LargeFireball || kind == Projectile::Kind::WindCharge;
}

int Mobs::pickRedirectable(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int found = -1;
    double best = maxDistance;
    for (const Projectile& p : shots_) {
        if (p.age >= 100000 || !redirectable(p.kind)) continue;  // (100000: gone)
        const double h = p.kind == Projectile::Kind::SmallFireball ? 0.3 : 0.5;
        const double lo[3] = {p.x - h, p.y - h, p.z - h}, hi[3] = {p.x + h, p.y + h, p.z + h};
        double tNear = 0.0, tFar = best;
        bool hit = true;
        for (int axis = 0; axis < 3 && hit; ++axis) {
            const std::size_t a = static_cast<std::size_t>(axis);
            if (std::abs(look[a]) < 1.0e-9) {
                if (eye[a] < lo[axis] || eye[a] > hi[axis]) hit = false;
                continue;
            }
            double t0 = (lo[axis] - eye[a]) / look[a], t1 = (hi[axis] - eye[a]) / look[a];
            if (t0 > t1) std::swap(t0, t1);
            tNear = std::max(tNear, t0);
            tFar = std::min(tFar, t1);
            if (tNear > tFar) hit = false;
        }
        if (hit && tNear < best) {
            best = tNear;
            found = p.id;
        }
    }
    if (found >= 0 && distance != nullptr) *distance = best;
    return found;
}

void Mobs::deflectByPlayer(int shotId, const std::array<double, 3>& look) {
    for (Projectile& p : shots_) {
        if (p.id != shotId || !redirectable(p.kind)) continue;
        // Projectile.deflect with AIM_DEFLECT: the deflector's look direction, at the speed 1.0 the player's attack passes; the player owns it from now.
        p.vx = look[0];
        p.vy = look[1];
        p.vz = look[2];
        p.ownerId = projectiles::kPlayerOwner;
        return;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Hurting and dying

// Half of what it moved at is kept, and it is pushed away from (towardX, towardZ), the direction of what pushes it; up too, when it stands on the ground.
void Mobs::push(int id, float strength, double towardX, double towardZ) {
    Mob* m = find(id);
    if (m == nullptr || strength <= 0.0f) return;
    const double length = std::sqrt(towardX * towardX + towardZ * towardZ);
    if (length <= 1.0e-4) return;
    const double dx = towardX / length, dz = towardZ / length;
    m->vx = m->vx / 2.0 - dx * static_cast<double>(strength);
    m->vz = m->vz / 2.0 - dz * static_cast<double>(strength);
    if (m->onGround) m->vy = std::min(0.4, m->vy / 2.0 + static_cast<double>(strength));
}

bool Mobs::sightLine(const Level& level, double x0, double y0, double z0, double x1, double y1, double z1) const {
    return lineClear(level, x0, y0, z0, x1, y1, z1);
}

int wolfArmorCracks(int damage, int maxDamage) {
    const float left = static_cast<float>(maxDamage - damage) / static_cast<float>(maxDamage);
    return left < 0.32f ? 3 : left < 0.69f ? 2 : left < 0.95f ? 1 : 0;
}

void Mobs::hurtByExplosion(int id, float amount, int dragonPart) {
    if (Mob* m = find(id); m != nullptr && m->dragonState) m->dragonState->struckPart = dragonPart;
    const bool before = explosionDamage_;
    explosionDamage_ = true;
    hurt(id, amount, 0.0, 0.0, 0.0f, false);
    explosionDamage_ = before;
}

bool Mobs::hurt(int id, float amount, double fromX, double fromZ, float knockback, bool byPlayer, bool bypassArmor, int looting, float armorBreach,
                bool bypassEffects) {
    lastHurtResisted_ = 0.0f;
    Mob* m = find(id);
    if (m == nullptr || m->dead() || amount <= 0.0f) return false;
    if (host_.hurting) {
        const bool goes = host_.hurting(id, m->species->id, amount);
        m = find(id);  // (the answer may have added mobs, which moves them)
        if (!goes || m == nullptr || amount <= 0.0f) return false;
    }
    if (std::string_view(m->species->id) == "cushion") {  // Cushion.dropItem: gone at once, its item left behind
        m->health = 0.0f;
        m->deathTime = 100;
        if (host_.sound) host_.sound("entity.cushion.break", m->x, m->y, m->z, 1.0f, 1.0f, false);
        if (host_.blockParticle) {
            // Cushion.showBreakingParticles: ten bits of its dye's wool, from a gaussian spread of a quarter of its box (the speed a gaussian of 0.05).
            if (const auto wool = blockRegistry().find(std::string(kAnimalDyes[static_cast<std::size_t>(std::clamp(m->variant, 0, 15))].name) + "_wool")) {
                const auto gaussian = [this]() {  // RandomSource.nextGaussian, as a Box-Muller pair of draws
                    const double u = std::max(1.0e-12, static_cast<double>(random())), v = static_cast<double>(random());
                    return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * kPi * v);
                };
                for (int i = 0; i < 10; ++i) {
                    host_.blockParticle(*wool, m->x + gaussian() * m->width / 4.0, m->y + 0.6666666666666666 + gaussian() * m->height / 4.0, m->z + gaussian() * m->width / 4.0,
                                        gaussian() * 0.05, gaussian() * 0.05, gaussian() * 0.05);
                }
            }
        }
        if (host_.dropItem && (!byPlayer || playerSurvives_)) {
            if (const auto item = itemRegistry().find(std::string(kAnimalDyes[static_cast<std::size_t>(std::clamp(m->variant, 0, 15))].name) + "_cushion")) {
                host_.dropItem(ItemStack(*item, 1), m->x, m->y + 0.25, m->z);
            }
        }
        return true;
    }
    if (std::string_view(m->species->id) == "warden" && wardenInvulnerable(*m)) return false;  // Warden.isInvulnerableTo: while it digs or emerges
    if (m->heartBound) {  // Creaking.hurtServer: only a blow or a shot shows, and it takes no harm
        if ((!byPlayer && knockback <= 0.0f) || m->invulnerable > 12) return false;
        m->invulnerable = 20;
        m->animStart[kAnimCreakingInvulnerable] = m->age;  // Creaking.hurtServer broadcasts entity event 66: the flinch starts
        m->hurtTime = 10;
        m->heartHurt = m->heartHurt || byPlayer;
        if (knockback > 0.0f && m->action == 0.0f) push(id, knockback, fromX - m->x, fromZ - m->z);
        if (host_.sound) host_.sound("entity.creaking.sway", m->x, m->y + 1.0, m->z, 1.0f, 1.0f, true);
        return true;
    }
    const bool dragon = (m->species->traits & kMobDragon) != 0;
    if (m->crystalInvulnerable) return false;
    if (dragon) {
        // EnderDragon.hurt: a dying dragon takes no more blows; anywhere but the head and neck takes a quarter of the blow (and up to one more); and only a
        // player or a blast (#always_hurts_ender_dragons) does it any harm at all.
        const int part = std::exchange(dragonState(*m).struckPart, kDragonBody);
        if (m->dragonPhase == kDragonDying) return false;
        if (part != kDragonHead && part != kDragonNeck) amount = amount / 4.0f + std::min(amount, 1.0f);
        if (amount < 0.01f || (!byPlayer && !explosionDamage_)) return false;
    }
    // What it wears takes its share first (CombatRules.getDamageAfterAbsorb, in LivingEntity.actuallyHurt before the half second of invulnerability
    // is looked at), so a blow of the same strength does the same to an armoured mob as to an armoured player.
    MobArmor worn = mobArmorOf(m->equipment);
    if (!m->mount.bodyArmor.isEmpty()) {  // (a horse's armour is in the body slot, outside the four a humanoid fills)
        worn.points += m->mount.bodyArmor.type().armor;
        worn.toughness += m->mount.bodyArmor.type().armorToughness;
    }
    // The ARMOR attribute a species has of its own: Zombie.createAttributes gives every zombie (husk, drowned, zombie villager and zombified piglin
    // alike) 2, and MagmaCube.setSize sets it to three a size.
    const std::string_view wornKind = m->species->id;
    if (wornKind == "zombie" || wornKind == "husk" || wornKind == "drowned" || wornKind == "zombie_villager" || wornKind == "zombified_piglin") worn.points += 2.0f;
    if (wornKind == "magma_cube") worn.points += 3.0f * static_cast<float>(m->size);
    if (wornKind == "rabbit" && m->variant == 7) worn.points += 8.0f;  // (Rabbit.setVariant: the killer bunny's ARMOR base is 8)
    if ((m->species->traits & kMobRooted) != 0 && m->action <= 0.0f) worn.points += 20.0f;  // (a closed shulker: Shulker's covered armour modifier)
    if (std::string_view(m->species->id) == "wither") {
        if (m->stateTicks > 0) return false;  // (WitherBoss: nothing hurts it while it forms)
        worn.points += 4.0f;
    }
    // SulfurCube.hurtServer: with a block inside, a blow or a shot does not harm it, it sends it flying (SulfurCube.knockback).
    if (std::string_view(m->species->id) == "sulfur_cube" && m->variant > 0 && (byPlayer || knockback > 0.0f)) {
        const SulfurArchetype& kind = kSulfurArchetypes[static_cast<std::size_t>(std::clamp(m->variant - 1, 0, static_cast<int>(kSulfurArchetypes.size()) - 1))];
        const double away = std::hypot(m->x - fromX, m->z - fromZ);
        const double force = std::sqrt(static_cast<double>(amount)) * (1.0 - static_cast<double>(kind.knockbackResistance));
        if (away > 1.0e-4) {
            const double flat = std::min(128.0, force * static_cast<double>(kind.horizontalPower) * 0.4);
            m->vx += (m->x - fromX) / away * flat;
            m->vz += (m->z - fromZ) / away * flat;
        }
        m->vy += std::min(128.0, force * static_cast<double>(kind.verticalPower) * 1.2);
        m->hurtTime = 10;
        if (host_.sound) host_.sound(std::string("entity.sulfur_cube.") + kind.name + ".hit", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        return true;
    }
    float applied = bypassArmor ? amount : mobDamageThroughArmor(amount, worn, armorBreach);
    if (std::string_view(m->species->id) == "armadillo" && m->armadilloState != 0) applied = std::max(0.0f, (applied - 1.0f) / 2.0f);  // (not idle, so scared: Armadillo.hurtServer)
    // LivingEntity.getDamageAfterMagicAbsorb, after the armour: a Resistance effect keeps (25 - 5 * (amplifier + 1)) / 25 of a blow (none past level 4),
    // unless the blow bypasses effects or resistance. What it takes is counted for the blower's damage_dealt_resisted statistic.
    if (!bypassEffects) {
        for (const Mob::Effect& effect : m->effects) {
            if (effect.id != "resistance") continue;
            const float kept = static_cast<float>(std::max(0, 25 - 5 * (effect.amplifier + 1))) / 25.0f;
            const float after = applied * kept;
            lastHurtResisted_ = applied - after;
            applied = after;
            break;
        }
    }
    if (applied <= 0.0f) return false;
    // Armadillo.actuallyHurt: a blow from a living thing is a danger for 80 ticks (DANGER_DETECTED_RECENTLY), and it rolls up (world/mob_special.cpp).
    if (std::string_view(m->species->id) == "armadillo" && (byPlayer || knockback > 0.0f)) m->armadilloDanger = 80;
    // Axolotl.hurtServer: in the water a blow may make it play dead for 200 ticks: one time in three, when the blow is under what it has in health and
    // either a roll of three is under the blow or it is under half its health. (The blow's raw amount, before the armour, as the game has it.) The
    // attacker is told by the knockback a blow from a mob or a player carries; the world's own harm (drowning, a fall) has none.
    if (std::string_view(m->species->id) == "axolotl" && m->inWater && m->stateTicks == 0 && (byPlayer || knockback > 0.0f) && amount < m->health &&
        randomInt(3) == 0 && (static_cast<float>(randomInt(3)) < amount || m->health / m->healthValue() < 0.5f)) {
        m->stateTicks = 200;
    }
    // Wolf.actuallyHurt: wolf armour in the body slot takes the blow instead of the wolf (canArmorAbsorb; the blows it lets through are the game's
    // bypasses_wolf_armor ones, which is the bypassArmor flag here). The armour takes the blow's damage rounded up (hurtAndBreak), breaks at its max
    // damage, and cracks when its crackiness steps down. Only outside the half second of invulnerability, as the game's hurtServer has it.
    if (std::string_view(m->species->id) == "wolf" && !m->mount.bodyArmor.isEmpty() && m->mount.bodyArmor.type().name == "wolf_armor" && !bypassArmor &&
        m->invulnerable <= 10) {
        ItemStack& armor = m->mount.bodyArmor;
        const int maxDamage = armor.maxDamage();
        const int cracksBefore = wolfArmorCracks(armor.damage, maxDamage);
        armor.damage += static_cast<int>(std::ceil(amount));
        if (armor.damage >= maxDamage) {
            armor = ItemStack();
            if (host_.sound) host_.sound("item.wolf_armor.break", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        } else {
            if (wolfArmorCracks(armor.damage, maxDamage) != cracksBefore && host_.sound) host_.sound("item.wolf_armor.crack", m->x, m->y + 1.0, m->z, 1.0f, 1.0f, false);
            if (host_.sound) host_.sound("item.wolf_armor.damage", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        }
        m->hurtTime = 10;
        return true;
    }
    if (m->invulnerable > 10) {  // In the half second after a hit only a stronger one counts, for the difference
        if (applied <= m->lastHurt) return false;
        const float difference = applied - m->lastHurt;
        m->lastHurt = applied;
        applied = difference;
    } else {
        m->lastHurt = applied;
        m->invulnerable = 20;
        m->hurtTime = 10;
    }
    m->health -= applied;
    // Villager.setLastHurtByMob: a blow from the player is a MINOR_NEGATIVE gossip of 25 that the villager keeps about the player (VILLAGER_HURT).
    if (byPlayer && m->trader) addVillagerGossip(m->trader->gossip, gameTime_, kPlayerGossipTarget, GossipType::MinorNegative, 25);
    // WitherBoss.hurtServer: a blow adds three to each side head's count of looks (idleHeadUpdates), so they shoot sooner
    if (std::string_view(m->species->id) == "wither") {
        for (int& idle : m->witherHeadIdle) idle += 3;
    }
    if (m->health <= 0.0f && !dragon) deaths_.push_back({m->id, m->species->id, m->x, m->y, m->z});  // (the dragon is not dead until it has landed)
    if (std::string_view(m->species->id) == "warden") {  // Warden.hurtServer: a blow from the player angers it, and one from near by makes them its target
        wardenHurt(*m, byPlayer, std::hypot(fromX - m->x, fromZ - m->z) < 5.0, playerSurvives_);
    }
    const std::string_view kind = m->species->id;
    if (byPlayer && !m->tamed && kind != "creeper" && kind != "end_crystal") ownerFoe_ = m->id;
    // Guardian.hurtServer: its spines answer a blow struck by hand (knockback is what tells one from an arrow or the world's own harm).
    if (byPlayer && knockback > 0.0f && (kind == "guardian" || kind == "elder_guardian") && std::abs(fromX - playerAt_[0]) < 0.6 && std::abs(fromZ - playerAt_[1]) < 0.6 && host_.hurtPlayer) {
        host_.hurtPlayer(2.0f, m->x, m->z, 0.0f);
    }
    bodyHurt(m->x, m->y, m->z, effectIdsOf(m->effects));
    knockback *= 1.0f - meleeKnockbackResistance(kind);  // (KNOCKBACK_RESISTANCE)
    if (m->immovable) knockback = 0.0f;
    if (knockback > 0.0f && !(dragon && dragonSits(m->dragonPhase))) push(id, knockback, fromX - m->x, fromZ - m->z);  // (pushed away from where the blow came from; a perched dragon holds its ground)
    const bool hostile = m->species->kind != MobKind::Passive;
    if (host_.sound && !m->dead()) host_.sound(mobSoundEvent(*m, "hurt"), m->x, m->y + 0.5, m->z, soundVolume(m->species->id, m->size, m->baby()), voicePitch(m->species->id, m->baby(), random() - random()), hostile);
    m->ambientTimer = -ambientSoundInterval(m->species->id, m->mount.ridden);  // (LivingEntity.playHurtSound: resetAmbientSoundTime, so the ambient sound waits again after a hurt)
    if (dragon) {
        // EnderDragon.handleKillingBlow: perched, it dies where it is; in the air it is left at one health to fly to the podium and die there. More
        // than a quarter of its health taken in one perch sends it back up.
        const bool sitting = dragonSits(m->dragonPhase);
        if (m->health <= 0.0f) {
            if (sitting) {
                m->health = 0.0f;
                m->deathTime = 0;
                m->vx = m->vy = m->vz = 0.0;
                deaths_.push_back({m->id, m->species->id, m->x, m->y, m->z});
                setDragonPhase(*m, kDragonDying);
                if (byPlayer) { m->lastHurt = -1.0f; m->killLooting = looting; }
            } else {
                m->health = 1.0f;
                setDragonPhase(*m, kDragonDying);
            }
        } else if (sitting) {
            m->sittingDamageReceived += applied;
            if (m->sittingDamageReceived > 0.25f * m->healthValue()) {
                m->sittingDamageReceived = 0.0f;
                setDragonPhase(*m, kDragonTakeoff);
            }
        }
        return true;
    }
    // What the blow makes it do.
    // A panda runs from no blow (its PanicGoal is for the harm the world does, not a hit); an aggressive one (variant 6, the gene as Panda.getVariant
    // reads it) fights back at the player who struck it (Panda.PandaHurtByTargetGoal), and keeps to it (pandaGoals).
    if (std::string_view(m->species->id) == "panda") {
        const int variant = (m->mainGene == 4 || m->mainGene == 5) ? (m->mainGene == m->hiddenGene ? m->mainGene : 0) : m->mainGene;
        if (byPlayer && variant == 6) m->target = 1;
    } else if (m->species->kind == MobKind::Passive) {
        m->panic = 100;
        m->path.clear();
    } else if (!m->tamed && !m->playerCreated && (byPlayer || m->species->kind == MobKind::Hostile)) {
        m->target = 1;
        if ((m->species->traits & (kMobAngryWhenHurt | kMobAngryWhenLookedAt | kMobNeutralInDaylight)) != 0 && byPlayer && !m->playerCreated) m->angry = 400 + randomInt(381);  // NeutralMob.setPersistentAngerTarget: TimeUtil.rangeOfSeconds(20, 39), the same for every neutral (Bee, Wolf, PolarBear, ...)
        // the others near it join in; with universal_anger every neutral mob of its kind does (ResetUniversalAngerTargetGoal), within its follow range
        if (byPlayer && ((m->species->traits & kMobAngryWhenHurt) != 0 || (universalAnger_ && m->species->kind == MobKind::Neutral))) {
            const double reach = universalAnger_ ? static_cast<double>(m->species->follow) : 16.0;
            for (Mob& other : mobs_) {
                if (&other != m && !other.tamed && other.species == m->species && std::abs(other.x - m->x) < reach && std::abs(other.z - m->z) < reach && std::abs(other.y - m->y) < 10.0) {
                    other.angry = 400 + randomInt(381);
                    other.target = 1;
                }
            }
        }
        // HurtByTargetGoal.alertOthers (setAlertOthers on Blaze, Endermite, Silverfish, the illagers, Ravager, Vex, Shulker, Drowned and Zombie):
        // a hostile hit by a player sets every other of its kind within its follow range (ten blocks up and down) on that player, if it has no
        // target yet. Instances of the class: a zombie's kin are every zombie-family mob but a zombified piglin (Zombie.class instances, and the
        // piglin is ignored by name); a husk, drowned or other kind alerts only its own kind.
        if (byPlayer && m->species->kind == MobKind::Hostile && (m->species->traits & kMobAngryWhenHurt) == 0) {
            const std::string_view kind = m->species->id;
            const double reach = static_cast<double>(m->species->follow);
            for (Mob& other : mobs_) {
                if (&other == m || other.dead() || other.target != 0 || other.tamed || other.playerCreated) continue;
                const std::string_view s = other.species->id;
                const bool sameKind = kind == "zombie" ? (s == "zombie" || s == "husk" || s == "drowned" || s == "zombie_villager") : s == kind;
                if (!sameKind || std::abs(other.x - m->x) >= reach || std::abs(other.z - m->z) >= reach || std::abs(other.y - m->y) >= 10.0) continue;
                other.target = 1;
            }
        }
    }
    // Zombie.hurtServer: a blow with a target behind it may call a reinforcement in (after the blow, and it is the last thing here: spawning
    // may move the mob list).
    const int struckId = m->id;
    const bool callsHelp = (byPlayer || m->target != 0) && (m->species->id == std::string_view("zombie") || m->species->id == std::string_view("husk") ||
                                                           m->species->id == std::string_view("drowned") || m->species->id == std::string_view("zombie_villager") ||
                                                           m->species->id == std::string_view("zombified_piglin"));
    if (m->dead()) {
        if (byPlayer) { m->lastHurt = -1.0f; m->killLooting = looting; }  // (marks who did it, for the drops and the experience)
        // Villager.tellWitnessesThatIWasMurdered: the villagers that saw it take a MAJOR_NEGATIVE gossip of 25 about the player (VILLAGER_KILLED).
        // (Falcon has no sight check here: the witnesses are the villagers within sixteen blocks.)
        if (byPlayer && m->trader) {
            const double x = m->x, y = m->y, z = m->z;
            for (Mob& witness : mobs_) {
                if (witness.id == struckId || witness.dead() || !witness.trader) continue;
                const double dx = witness.x - x, dy = witness.y - y, dz = witness.z - z;
                if (dx * dx + dy * dy + dz * dz > 16.0 * 16.0) continue;
                addVillagerGossip(witness.trader->gossip, gameTime_, kPlayerGossipTarget, GossipType::MajorNegative, 25);
            }
        }
        die(*m);
    }
    if (callsHelp) callReinforcement(struckId, byPlayer || m->target != 0);
    return true;
}

// Warden.finalizeSpawn (TRIGGERED): the agitated sound as it comes, and the emerge's sound as the pose begins.
void Mobs::summonWarden(Mob& m) {
    if (host_.sound) host_.sound("entity.warden.agitated", m.x, m.y + 0.5, m.z, 5.0f, 1.0f, true);
    wardenEmerge(m);
    if (host_.sound) host_.sound("entity.warden.emerge", m.x, m.y + 0.5, m.z, 5.0f, 1.0f, true);
}

// PiglinAi.angerNearbyPiglins (onlyIfTheySeeThePlayer): the player's box inflated by sixteen blocks picks the piglins; each one that is idle
// (PiglinAi.isIdle: no target, not admiring a gold ingot) and can see the player gets setAngerTarget: the ANGRY_AT memory for 600 ticks, whatever
// it wears. Only the class Piglin counts here (the piglin brute is an AbstractPiglin of its own, so it is not).
void Mobs::angerPiglins(const Level& level, double px, double py, double pz, double eyeY, bool playerTargetable) {
    if (!playerTargetable) return;
    constexpr double kReach = 16.0;
    const double playerTop = eyeY + 0.2;  // (the player's top, a little over the eyes)
    for (Mob& m : mobs_) {
        if (m.dead() || std::string_view(m.species->id) != "piglin") continue;
        if (m.target != 0 || m.angry != 0 || m.stateTicks != 0) continue;
        const double half = static_cast<double>(m.width) / 2.0;
        if (!(m.x + half > px - kReach && m.x - half < px + kReach && m.z + half > pz - kReach && m.z - half < pz + kReach)) continue;
        if (!(m.y < playerTop + kReach && m.y + static_cast<double>(m.height) > py - kReach)) continue;
        if (!sightLine(level, m.x, m.eyeY(), m.z, px, eyeY, pz)) continue;  // (BehaviorUtils.canSee)
        m.target = 1;
        m.angry = 600;
    }
}

// VibrationSystem: every warden within sixteen blocks of the sound hears it, its ear being its eye (0.85 of its height, Entity.getEyeHeight). The
// player is taken at the height of the warden's feet, as Falcon keeps only their place across.
void Mobs::hearVibration(double x, double y, double z, bool byPlayer, bool playerTargetable, bool byProjectile) {
    for (Mob& m : mobs_) {
        if (m.dead() || std::string_view(m.species->id) != "warden") continue;
        const double dx = x - m.x, dy = y - (m.y + static_cast<double>(m.height) * 0.85), dz = z - m.z;
        if (dx * dx + dy * dy + dz * dz > 256.0) continue;  // (VibrationUser.getListenerRadius: 16)
        std::vector<WardenSound> sounds;
        wardenHears(m, x, y, z, byPlayer, byProjectile, playerTargetable, {playerAt_[0], m.y, playerAt_[1]}, sounds);
        for (const WardenSound& s : sounds) {
            if (host_.sound) host_.sound(s.event, m.x, m.y + 0.5, m.z, s.volume, 1.0f, true);
        }
    }
}

// What a death's loot tables are rolled against (LootContext, as MobLoot): the dying mob's own state and the blow that killed it. A player's blow is
// the attacker "player"; a mob's arrow or a lightning bolt is the blow the projectile code recorded (killAttacker, killDirect, killedByLightning).
MobLoot mobLootOf(const Mob& m, bool byPlayer, const Mob* vehicle) {
    MobLoot loot;
    loot.entity = m.species->id;
    loot.baby = m.baby();
    loot.onFire = m.burn > 0;
    loot.killedByPlayer = byPlayer;
    loot.looting = byPlayer ? m.killLooting : 0;
    if (std::string_view(m.species->id) == "sheep") {  // the dye's name: white, light_gray ... (sheep.json's colour conditions)
        std::string wool = woolItemName(m.woolColor);
        if (wool.size() > 5 && wool.compare(wool.size() - 5, 5, "_wool") == 0) wool.erase(wool.size() - 5);
        loot.sheepColour = wool;
    }
    loot.sheared = m.sheared;
    loot.size = (m.species->traits & kMobCube) != 0 ? m.size : 0;
    loot.captain = m.captain;
    if (std::string_view(m.species->id) == "frog") loot.frogVariant = m.variant == 1 ? "warm" : m.variant == 2 ? "cold" : "temperate";
    if (std::string_view(m.species->id) == "mooshroom") loot.mooshroomVariant = m.variant == 1 ? "brown" : "red";  // (MushroomCow: red is the usual)
    if (std::string_view(m.species->id) == "chicken") loot.chickenVariant = m.variant == 1 ? "warm" : m.variant == 2 ? "cold" : "temperate";
    if (vehicle != nullptr) loot.vehicle = vehicle->species->id;
    loot.attacker = !m.killAttacker.empty() ? m.killAttacker : byPlayer ? "player" : "";
    loot.attackerVariant = m.killAttackerVariant;
    if (m.killedByFireball) loot.directAttacker = "fireball";
    else if (!m.killDirect.empty()) loot.directAttacker = m.killDirect;
    else if (byPlayer) loot.directAttacker = "player";
    if (m.killedByLightning) loot.damageTags.push_back("is_lightning");
    if (!loot.directAttacker.empty() && loot.directAttacker != "player") loot.damageTags.push_back("is_projectile");
    return loot;
}

void Mobs::die(Mob& m) {
    m.health = 0.0f;
    m.deathTime = 0;
    m.path.clear();
    if ((m.species->traits & kMobCrystal) != 0) {  // EndCrystal.hurtServer: it is gone at once, blowing up where it stood unless a blast broke it
        m.deathTime = 100;
        const int id = m.id;
        const double x = m.x, y = m.y, z = m.z;
        const bool byPlayer = m.lastHurt < 0.0f;
        if (!explosionDamage_ && host_.explode) host_.explode(x, y, z, 6.0f);  // (the list of mobs may move under this)
        dragonCrystalDestroyed(id, x, z, byPlayer);
        return;
    }
    if ((m.species->traits & kMobDragon) != 0) {  // the dragon's death is EnderDragon.tickDeath's: no loot, and its experience comes in orbs over the last seconds
        setDragonPhase(m, kDragonDying);
        m.deathTime = 0;
        m.vx = m.vy = m.vz = 0.0;
        return;
    }
    const bool byPlayer = m.lastHurt < 0.0f;
    const bool hostile = m.species->kind != MobKind::Passive;
    if (host_.sound) host_.sound(mobSoundEvent(m, "death"), m.x, m.y + 0.5, m.z, soundVolume(m.species->id, m.size, m.baby()), voicePitch(m.species->id, m.baby(), random() - random()), hostile);
    if (m.mount.saddled && host_.dropItem) {  // (a saddle is the player's own: it is always given back)
        if (const auto saddle = itemRegistry().find("saddle")) host_.dropItem(ItemStack(*saddle, 1), m.x, m.y + 0.3, m.z);
    }
    if (!m.mount.bodyArmor.isEmpty() && host_.dropItem) host_.dropItem(m.mount.bodyArmor, m.x, m.y + 0.3, m.z);
    if (m.mount.chested && host_.dropItem) {  // AbstractChestedHorse.dropEquipment: the chest and everything in it
        if (const auto chest = itemRegistry().find("chest")) host_.dropItem(ItemStack(*chest, 1), m.x, m.y + 0.3, m.z);
        for (const ItemStack& stack : m.mount.chest) {
            if (!stack.isEmpty()) host_.dropItem(stack, m.x, m.y + 0.3, m.z);
        }
    }
    // What the death's tables are rolled against (the same for the charged creeper's head and the mob's own table).
    const MobLoot loot = mobLootOf(m, byPlayer, m.vehicle != 0 ? find(m.vehicle) : nullptr);
    if (chargedBlast_ && host_.rollTable && host_.dropItem) {  // Creeper.killedEntity: the charged_creeper table gives this one's head, once a blast
        const std::vector<ItemStack> heads = host_.rollTable("charged_creeper/root", loot);
        for (const ItemStack& stack : heads) host_.dropItem(stack, m.x, m.y + 0.3, m.z);
        if (!heads.empty()) chargedBlast_ = false;
    }
    // An animal that has not grown up drops no loot and pays no experience; a baby monster pays 12 (Zombie.getBaseExperienceReward, two and a half times).
    if (m.baby() && m.species->kind != MobKind::Hostile && std::string_view(m.species->id) != "piglin" && std::string_view(m.species->id) != "zombified_piglin") return;
    if ((m.species->traits & kMobCube) != 0) {
        // AbstractCubeMob.remove: a big one breaks into two to four of half its size (its loot is its table's: a slime's ball only from the smallest, a magma
        // cube's cream only from the bigger ones, as their size conditions say).
        const bool sulfur = std::string_view(m.species->id) == "sulfur_cube";
        // (SulfurCube.getSplitCount: always two babies, and none from one that was about to explode)
        for (int i = 0, n = m.size <= 1 || (sulfur && m.ignited) ? 0 : sulfur ? 2 : 2 + randomInt(3); i < n; ++i) {
            const double half = static_cast<double>(m.width) * 0.25;
            queueSpawn(m.species->id, m.x + (i % 2 == 0 ? -half : half), m.y + 0.5, m.z + (i / 2 == 0 ? -half : half), m.size / 2);
        }
    }
    if (host_.dropItem) {
        // Enderman.dropCustomDeathLoot: what it was carrying.
        if (m.carried != Block::Air) {
            if (const auto item = itemRegistry().find(blockRegistry().type(m.carried).name)) host_.dropItem(ItemStack(*item, 1), m.x, m.y + 0.3, m.z);
        }
        // What it wore and held (Mob.dropCustomDeathLoot): every slot with something in it is rolled for, the game's DEFAULT_EQUIPMENT_DROP_CHANCE
        // of 8.5 % a piece, and a slot the mob set to 1 or more always drops (a zombie's iron sword is set to 2.0). What is taken up off the ground
        // is set to 2 when it is taken up (Mob.setGuaranteedDrop), so it always drops.
        for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
            if (m.equipment[slot].isEmpty()) continue;
            // Mob.dropCustomDeathLoot: it drops only when a player killed the mob, or when the piece was kept (picked up: chance 2).
            if (!byPlayer && m.equipmentDropChance[slot] <= 1.0f) continue;
            // EnchantmentHelper.processEquipmentDropChance: the killer's looting adds equipment_drops (0.01 a level) to the chance, when it is a player.
            const float chance = m.equipmentDropChance[slot] + (byPlayer ? 0.01f * static_cast<float>(m.killLooting) : 0.0f);
            if (chance < 1.0f && random() >= chance) continue;
            host_.dropItem(m.equipment[slot], m.x, m.y + 0.3, m.z);
            if (mobLogEnabled()) falcon::log::line("mob: %s #%d dropped its %s (chance %.3f)\n", m.species->id, m.id, m.equipment[slot].type().name.c_str(), static_cast<double>(chance));
        }
        // The death's loot: the species' entity table, rolled against the dying mob and its blow (LivingEntity.dropFromLootTable). Each stack
        // is dropped where the mob fell.
        if (host_.rollTable) {
            for (const ItemStack& stack : host_.rollTable("entities/" + std::string(m.species->id), loot)) host_.dropItem(stack, m.x, m.y + 0.3, m.z);
        }
    }
    bodyDied(m.x, m.y, m.z, m.height, effectIdsOf(m.effects), mobGriefing_);
    // The experience a kill pays is dropped where the mob fell, as orbs that have to be walked into (LivingEntity.die and
    // ExperienceOrb.award); it is not added to the bar from here.
    // (Hoglin.ageBoundaryReached: a baby hoglin is worth 3. The 2.5 times below is a baby zombie's, Zombie.getBaseExperienceReward; a baby piglin's
    // Piglin.getBaseExperienceReward is its plain xpReward.)
    const std::string_view kind = m.species->id;
    const bool zombieKind = kind == "zombie" || kind == "husk" || kind == "drowned" || kind == "zombie_villager" || kind == "zombified_piglin";
    int points = kind == "sulfur_cube" ? (m.size > 1 ? 1 + randomInt(2) : 0) : (m.species->traits & kMobCube) != 0 ? m.size : m.species->xp > 1 ? (m.baby() ? (kind == "hoglin" ? 3 : zombieKind ? m.species->xp * 5 / 2 : m.species->xp) : m.species->xp) : m.species->xp == 0 ? 0 : 1 + randomInt(3);  // (0 pays nothing: a bat, an allay, a creaking has no experience in the game)
    // Mob.getBaseExperienceReward: a mob worth more than one adds 1 to 3 for each piece it holds whose drop chance is 1 or less (a piece it
    // picked up is set to 2 and does not count). Piglin and Hoglin return their plain xpReward, so they do not get it.
    if (kind != "sulfur_cube" && (m.species->traits & kMobCube) == 0 && m.species->xp > 1 && kind != "piglin" && kind != "hoglin") {
        for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
            if (!m.equipment[slot].isEmpty() && m.equipmentDropChance[slot] <= 1.0f) points += 1 + randomInt(3);
        }
    }
    if (byPlayer && host_.addExperience) host_.addExperience(points, m.x, m.y + 0.5, m.z);
    if (byPlayer && host_.entityDied) host_.entityDied(m.x, m.y, m.z, points);
}

// ---------------------------------------------------------------------------------------------------------------
// What a mob takes off the ground

// Mob.aiStep's item scan, and Mob.canPickUpLoot: a mob that may pick loot up looks at the items inside its box grown by a block each way and half a
// block up and down, and takes the first one its own slot would take and that is better than what it has (see mobWantsItem). One item entity a tick,
// as the game's own scan does, and it is the one thing of it that goes on — a mob wears one helmet.
void Mobs::pickUpItems(std::vector<ItemEntity>& items) {
    if (items.empty()) return;
    for (Mob& m : mobs_) {
        if (!m.dead() && std::string_view(m.species->id) == "allay" && !m.equipment[kMobHand].isEmpty() && m.shootCooldown <= 0) {
            // AllayAi: it looks for dropped items like the one it holds, and gathers them up to a stack. It looks 32 blocks out
            // (NearestItemSensor.MAX_DISTANCE_TO_WANTED_ITEM, and GoToWantedItem's 32 to walk).
            double best = 32.0 * 32.0;
            const Aabb at = m.box();
            // Allay.ITEM_PICKUP_REACH: one block on every side (Mob.ITEM_PICKUP_REACH is the generic one, a block across and none up and down).
            const Aabb reach{at.minX - 1.0, at.minY - 1.0, at.minZ - 1.0, at.maxX + 1.0, at.maxY + 1.0, at.maxZ + 1.0};
            for (ItemEntity& item : items) {
                // The allay's inventory is the stack in its hand (AllayAi: up to 64 of one item), so a pickup grows that count.
                if (item.stack.isEmpty() || item.pickupDelay > 0 || item.stack.item != m.equipment[kMobHand].item || m.equipment[kMobHand].count >= 64) continue;
                if (item.box().intersects(reach)) {
                    const int take = std::min(item.stack.count, 64 - m.equipment[kMobHand].count);
                    m.equipment[kMobHand].count += take;
                    item.stack.shrink(take);
                    if (item.stack.isEmpty()) item.stack = ItemStack();
                    if (host_.sound) host_.sound("entity.item.pickup", m.x, m.y, m.z, 0.2f, 2.0f, false);
                    continue;
                }
                const double x = item.x - m.x, y = item.y - m.y, z = item.z - m.z;
                if (x * x + y * y + z * z < best) {
                    best = x * x + y * y + z * z;
                    m.flyTargetX = item.x;
                    m.flyTargetY = item.y;
                    m.flyTargetZ = item.z;
                    m.flyTimer = 5;
                }
            }
        }
        // Piglin.wantsToPickUp: a grown one takes a thrown ingot and barters for it.
        if (std::string_view(m.species->id) == "piglin" && !m.dead() && !m.baby() && m.stateTicks == 0 && m.angry == 0) {
            const Aabb at = m.box();
            for (ItemEntity& item : items) {
                if (item.pickupDelay > 0 || item.stack.isEmpty() || item.stack.type().name != "gold_ingot") continue;
                if (!item.box().intersects({at.minX - 1.0, at.minY - 0.5, at.minZ - 1.0, at.maxX + 1.0, at.maxY + 0.5, at.maxZ + 1.0})) continue;
                // Mob.onItemPickup: a thrown item is counted for whoever threw it (thrown_item_picked_up_by_entity, the piglin).
                if (item.thrower == ItemEntity::Thrower::Player && host_.thrownTaken) host_.thrownTaken("piglin", item.stack.type().name);
                item.stack.shrink(1);
                if (item.stack.isEmpty()) item.stack = ItemStack();
                m.stateTicks = 120;
                if (host_.sound) host_.sound("entity.piglin.admiring_item", m.x, m.y, m.z, 1.0f, 1.0f, false);
                break;
            }
        }
        // Panda.pickUpItem (canPickUpAndEat): a panda with nothing in its hand takes the bamboo or the cake within its reach, the whole stack.
        if (std::string_view(m.species->id) == "panda" && !m.dead() && m.equipment[kMobHand].isEmpty()) {
            const Aabb box = m.box();
            const Aabb reach{box.minX - 1.0, box.minY - 0.5, box.minZ - 1.0, box.maxX + 1.0, box.maxY + 0.5, box.maxZ + 1.0};
            for (ItemEntity& item : items) {
                if (item.pickupDelay > 0 || item.stack.isEmpty() || !item.box().intersects(reach)) continue;
                const std::string& name = item.stack.type().name;  // (panda_eats_from_ground: bamboo and cake)
                if (name != "bamboo" && name != "cake") continue;
                m.equipment[kMobHand] = item.stack;
                m.equipmentDropChance[kMobHand] = 2.0f;  // (Panda.pickUpItem: setGuaranteedDrop)
                item.stack = ItemStack();
                if (host_.sound) host_.sound("entity.item.pickup", m.x, m.y, m.z, 0.2f, 2.0f, false);
                break;
            }
        }
        if ((!m.canPickUpLoot && !m.trader) || m.dead()) continue;
        const Aabb box = m.box();
        const Aabb reach{box.minX - 1.0, box.minY - 0.5, box.minZ - 1.0, box.maxX + 1.0, box.maxY + 0.5, box.maxZ + 1.0};
        for (ItemEntity& item : items) {
            if (item.pickupDelay > 0 || item.stack.isEmpty()) continue;
            if (!item.box().intersects(reach)) continue;
            if (m.trader) {
                if (villagerTakesFood(m, item.stack)) break;
                continue;
            }
            MobSlot slot = kMobSlotCount;
            if (!mobWantsItem(m.equipment, item.stack, &slot)) continue;
            if (mobLogEnabled()) {
                const std::string held = m.equipment[static_cast<std::size_t>(slot)].isEmpty()
                                             ? std::string("an empty slot")
                                             : "better than its " + m.equipment[static_cast<std::size_t>(slot)].type().name;
                falcon::log::line("mob: %s #%d took a %s off the ground for slot %d (%s)\n", m.species->id, m.id, item.stack.type().name.c_str(), static_cast<int>(slot), held.c_str());
            }
            // Mob.equipItemIfPossible: what it held is dropped first when max(random - 0.1, 0) is under the slot's drop chance, and what it takes up
            // is then set to drop for sure (Mob.setItemSlotAndDropWhenKilled, setGuaranteedDrop: chance 2.0).
            const std::size_t index = static_cast<std::size_t>(slot);
            if (!m.equipment[index].isEmpty() && std::max(random() - 0.1f, 0.0f) < m.equipmentDropChance[index]) host_.dropItem(m.equipment[index], m.x, m.y, m.z);
            m.equipment[index] = item.stack.copyWithCount(1);
            m.equipmentDropChance[index] = 2.0f;
            item.stack.shrink(1);
            if (item.stack.isEmpty()) item.stack = ItemStack();
            if (host_.sound) host_.sound("entity.item.pickup", m.x, m.y, m.z, 0.2f, 2.0f, false);
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The animals (world/breeding.hpp)

// LivingEntity.getAgeScale: the fraction of the grown size a baby's box is. Most are 0.5; a species that overrides getAgeScale says its own.
float babyAgeScale(std::string_view species) {
    if (species == "armadillo") return 0.6f;  // Armadillo.getAgeScale
    if (species == "camel") return 0.6f;  // Camel.getAgeScale
    if (species == "dolphin") return 0.65f;  // Dolphin.getAgeScale
    if (species == "goat") return 0.55f;  // Goat.getAgeScale
    if (species == "turtle") return 0.3f;  // Turtle.getAgeScale
    return 0.5f;
}

// AgeableMob's box: a baby's is the size its species' getAgeScale gives of the size its renderer gives.
void Mobs::applyAgeSize(Mob& m) const {
    if (m.species == nullptr) return;
    const float scale = animalIsBaby(m.growingAge) ? babyAgeScale(m.species->id) : 1.0f;
    m.eyeHeight = mobEyeHeight(m.species->id) * scale;
    m.babyScale = babyAgeScale(m.species->id);
    float w = 0.0f, h = 0.0f;
    if (!MobRenderer::sizeOf(m.species->id, w, h)) return;
    m.width = w * scale;
    m.height = h * scale;
}

// AgeableMob.setAge from outside: the age the animal is given, and the box that goes with it.
void Mobs::setAge(int id, int growingAge) {
    Mob* m = find(id);
    if (m == nullptr) return;
    m->growingAge = growingAge;
    if (m->growingAge != 0) m->love = 0;
    applyAgeSize(*m);
}

// Allay.duplicateAllay: the copy is made where the allay is and is kept (persistent); both go into DUPLICATION_COOLDOWN_TICKS, and the allay throws
// its hearts (entity event 18) and the amethyst block chimes (Allay.mobInteract, AMETHYST_BLOCK_CHIME).
bool Mobs::duplicateAllay(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || !m->dancing || m->allayDuplicateCooldown > 0) return false;
    if (m->species == nullptr || std::string_view(m->species->id) != "allay") return false;
    const double x = m->x, y = m->y, z = m->z;
    m->allayDuplicateCooldown = 6000;
    Mob* copy = spawn("allay", x, y, z, true);  // (this may move the list: `m` is not used after it)
    if (copy == nullptr) return false;
    copy->allayDuplicateCooldown = 6000;
    if (Mob* self = find(id); self != nullptr) emitAround(*self, "heart", 7);
    if (host_.sound) host_.sound("block.amethyst_block.chime", x, y, z, 2.0f, 1.0f, false);
    return true;
}

// Panda.Gene.getRandom: the gene a panda gets from one of sixteen rolls (lazy, worried, playful, aggressive, brown, weak, or normal).
static int pandaGeneFromRoll(int roll) {
    if (roll == 0) return 1;                           // LAZY
    if (roll == 1) return 2;                           // WORRIED
    if (roll == 2) return 3;                           // PLAYFUL
    if (roll == 4) return 6;                           // AGGRESSIVE
    if (roll == 9 || roll == 10) return 4;             // BROWN
    if (roll >= 11) return 0;                          // NORMAL
    return 5;                                          // WEAK (3, and 5 to 8)
}

// Panda.getVariantFromGenes: a recessive main gene (brown, weak) shows only when the hidden one is the same; otherwise the main gene is the look.
static int pandaVariant(int mainGene, int hiddenGene) {
    if (mainGene == 4 || mainGene == 5) return mainGene == hiddenGene ? mainGene : 0;
    return mainGene;
}

// Panda.setAttributes: a weak panda has ten health and a lazy one walks at 0.07 (the panda's 0.15 otherwise).
static void pandaAttributes(Mob& m) {
    const int variant = pandaVariant(m.mainGene, m.hiddenGene);
    m.variant = variant;  // (Panda.getVariant: the picture the renderer draws, 0 normal to 6 aggressive; a panda's genes are its only look)
    if (variant == 5) {
        m.baseHealth = 10.0f;
        m.health = std::min(m.health, 10.0f);
    }
    if (variant == 1) m.baseSpeed = 0.07f;
}

// Allay.VibrationUser.canReceiveVibration and AllayAi.hearNoteblock: an allay within sixteen blocks hears a note block play when it likes no other
// one. A liked note block is kept for 600 ticks from the last note it heard.
void Mobs::noteBlockPlayed(int x, int y, int z) {
    const double bx = x + 0.5, by = y + 0.5, bz = z + 0.5;
    for (Mob& m : mobs_) {
        if (m.dead() || m.species == nullptr || std::string_view(m.species->id) != "allay") continue;
        const double dx = bx - m.x, dy = by - m.eyeY(), dz = bz - m.z;
        if (dx * dx + dy * dy + dz * dz > 16.0 * 16.0) continue;
        if (!m.likedNoteblock) m.likedNoteblock = std::array<int, 3>{x, y, z};
        else if (*m.likedNoteblock != std::array<int, 3>{x, y, z}) continue;
        m.likedNoteblockCooldown = 600;
    }
}

// Animal.mobInteract with a food: a grown animal that is not already in love and not in its cooldown falls in love (600 ticks of hearts), and a baby
// grows a tenth of the way it had left. Anything else takes the food for nothing, which the caller answers by not using one up.
Mobs::Fed Mobs::feed(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead()) return Fed::Nothing;
    if (m->baby()) {
        m->growingAge += animalGrowthPerFeeding(m->growingAge);
        if (m->growingAge >= 0) {  // (fed all the way up: it is grown now)
            m->growingAge = 0;
            applyAgeSize(*m);
        }
        falcon::log::line("animal: %s #%d grew a little (age %d)\n", m->species->id, m->id, m->growingAge);
        return Fed::Grown;
    }
    if (!animalCanFallInLove(m->growingAge, m->love)) return Fed::Nothing;
    if (m->turtleHasEgg) return Fed::Nothing;  // Turtle.canFallInLove: a turtle carrying an egg is not in love
    m->love = kAnimalLoveTicks;
    m->loveFromPlayer = true;  // (Animal.setInLove(player): the food came from a player, who is the love cause a baby trusts)
    emitAround(*m, "heart", 7);  // (Animal.setInLove: entity event 18)
    falcon::log::line("animal: %s #%d is in love\n", m->species->id, m->id);
    return Fed::InLove;
}

// TamableAnimal.tame, with the chance of the species (Wolf, Cat and Ocelot one in three, Parrot one in ten, the ridden horse family one in three). The
// caller rolls nothing: the attempt has already cost it the bone, the cod or the seeds, as the game does.
// Particles about a creature's body: getRandomX(1), getRandomY() + 0.5 and getRandomZ(1), drifting a little.
void Mobs::emitAround(const Mob& m, const char* name, int count) {
    if (!host_.particle) return;
    for (int i = 0; i < count; ++i) {
        const double w = static_cast<double>(m.width), h = static_cast<double>(m.height);
        const double x = m.x + (randomInt(2001) / 1000.0 - 1.0) * w, y = m.y + randomInt(1001) / 1000.0 * h + 0.5, z = m.z + (randomInt(2001) / 1000.0 - 1.0) * w;
        host_.particle(name, x, y, z, (randomInt(2001) - 1000) * 0.00002, (randomInt(2001) - 1000) * 0.00002, (randomInt(2001) - 1000) * 0.00002);
    }
}

bool Mobs::tame(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || m->tamed) return false;
    const AnimalRule* rule = animalRule(m->species->id);
    if (rule == nullptr || rule->tameOneIn <= 0) return false;
    if (randomInt(rule->tameOneIn) != 0) {  // TamableAnimal.spawnTamingParticles: smoke for a try that failed, hearts for one that did not
        emitAround(*m, "smoke", 7);
        return false;
    }
    emitAround(*m, "heart", 7);
    m->tamed = true;
    m->sitting = false;
    if (std::string_view(m->species->id) == "wolf") m->health = m->baseHealth = 40.0f;  // (Wolf.applyTamingSideEffects)
    m->collarColor = std::string_view(m->species->id) == "wolf" ? kWolfCollarRed : kSheepWoolWhite;  // (a wolf's collar is red, a cat's white)
    falcon::log::line("animal: %s #%d tamed\n", m->species->id, m->id);
    return true;
}

void Mobs::setSitting(int id, bool sitting) {
    Mob* m = find(id);
    if (m == nullptr || !m->tamed) return;
    m->sitting = sitting;
    if (sitting) {
        m->moveSpeed = 0.0f;
        m->path.clear();
        m->target = 0;
    }
    falcon::log::line("animal: %s #%d %s\n", m->species->id, m->id, sitting ? "sits down" : "comes along");
}

// Sheep.shear: the shearing table gives its colour's wool, and it is left shorn until it has eaten some grass.
std::vector<ItemStack> Mobs::shear(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || std::string_view(m->species->id) != "sheep") return {};
    if (m->sheared || m->baby() || !host_.rollTable) return {};
    // The table's own condition is sheared: false, so the sheep is rolled before it is shorn (Sheep.shear: dropFromShearingLootTable, then setSheared).
    std::vector<ItemStack> wool = host_.rollTable("shearing/sheep", mobLootOf(*m, false, nullptr));
    m->sheared = true;
    falcon::log::line("animal: sheep #%d shorn (%zu stacks of wool)\n", m->id, wool.size());
    return wool;
}

bool Mobs::dye(int id, int color) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || color < 0 || color >= static_cast<int>(kAnimalDyes.size())) return false;
    const std::string_view species = m->species->id;
    if (species == "sheep") {
        if (m->woolColor == color) return false;
        m->woolColor = color;
    } else if (m->tamed && (species == "wolf" || species == "cat")) {  // (the collar of a tamed one: TamableAnimal's collar dye)
        if (m->collarColor == color) return false;
        m->collarColor = color;
    } else {
        return false;
    }
    falcon::log::line("animal: %s #%d dyed %s\n", m->species->id, m->id, kAnimalDyes[static_cast<std::size_t>(color)].name);
    return true;
}

// Animal.spawnChildFromBreeding's first half: the two parents are done with their love and go into the five-minute cooldown, and the baby waits for the
// end of this tick (see finishBirths).
void Mobs::breed(Mob& a, Mob& b) {
    a.love = b.love = 0;
    a.growingAge = b.growingAge = kAnimalBreedCooldown;
    // Turtle.TurtleBreedGoal.breed: no baby. The female (either one here) carries an egg back to its beach, the stat is counted, and a blow of
    // experience (1 to 7) drops between them.
    if (std::string_view(a.species->id) == "turtle") {
        a.turtleHasEgg = true;
        if (host_.bred) host_.bred("turtle", a.id, b.id);
        if (host_.addExperience) host_.addExperience(kAnimalBreedXpMin + randomInt(kAnimalBreedXpMax - kAnimalBreedXpMin + 1), a.x, a.y + 0.5, a.z);
        return;
    }
    if (a.trader && b.trader) {  // Villager.eatAndDigestFood: each child costs both twelve points
        a.trader->food -= 12;
        b.trader->food -= 12;
    }
    births_.push_back({a.id, b.id});
}

// And its second half: the baby between them, at half the size, with the mean of their speed and health (Animal's attribute inheritance, drawn a
// twentieth either way), and the player paid the one to seven points a new animal is worth.
void Mobs::finishBirths(const AnimalFoods* foods) {
    for (const PendingSpawn& p : pending_) {
        if (Mob* made = spawn(p.type, p.x, p.y, p.z); made != nullptr && (made->species->traits & kMobCube) != 0) setCubeSize(*made, p.size);
    }
    pending_.clear();
    for (const std::array<int, 2>& birth : births_) {
        const Mob* a = find(birth[0]);
        const Mob* b = find(birth[1]);
        if (a == nullptr || b == nullptr || a->dead() || b->dead()) continue;
        if (a->species != b->species && !mountSpeciesMate(a->species->id, b->species->id)) continue;
        // Everything the baby needs of its parents is read before it is put into the list: that list is what holds them, and it may move.
        const std::string type = a->species != b->species ? std::string("mule") : std::string(a->species->id);  // (a horse and a donkey make a mule)
        const int idA = a->id, idB = b->id;
        const int woolA = a->woolColor, woolB = b->woolColor;
        const float speed = animalInherit(a->speedValue(), b->speedValue(), random());
        const float healthMax = animalInherit(a->healthValue(), b->healthValue(), random());
        const double x = (a->x + b->x) * 0.5, y = a->y, z = (a->z + b->z) * 0.5;
        // FoxBreedGoal.breed: the baby trusts the player that fed either parent (the love cause of each), and the parents' love is used up.
        const bool trusted = a->loveFromPlayer || b->loveFromPlayer;
        Mob* baby = spawn(type, x, y, z);
        if (baby == nullptr) continue;
        baby->growingAge = kAnimalBabyAge;
        baby->trustsPlayer = trusted && type == "fox";
        if (Mob* pa = find(idA); pa != nullptr) pa->loveFromPlayer = false;
        if (Mob* pb = find(idB); pb != nullptr) pb->loveFromPlayer = false;
        if (const Mob* parent = find(random() < 0.5f ? idA : idB); parent != nullptr) {  // (the young take after one of the two)
            baby = find(baby->id);
            baby->variant = parent->variant;
            // Axolotl.getBreedOffspring: one baby in 1200 is the rare blue (variant 4, the only uncommon colour), else the parent's colour.
            if (type == "axolotl" && randomInt(1200) == 0) baby->variant = 4;
            // Sheep.getBreedOffspring: the lamb's wool is DyeColor.getMixedColor of the two parents' dyes, and only when no recipe mixes them is it one
            // of the two at random (the parent picked above).
            const int mixed = foods != nullptr ? foods->mixDyes(woolA, woolB) : -1;
            baby->woolColor = type == "sheep" && mixed >= 0 ? mixed : parent->woolColor;
            baby->needsLook = false;
        }
        baby->baseSpeed = speed;
        baby->baseHealth = healthMax;
        if (type == "panda") {  // Panda.setGeneFromParents: each gene of the young is one of its parents' at random, and a gene of a new kind one time in 32
            const int youngId = baby->id;
            Mob* pa = find(idA);
            Mob* pb = find(idB);
            Mob* young = find(youngId);
            if (pa != nullptr && pb != nullptr && young != nullptr) {
                const auto oneGene = [this](const Mob& p) { return randomInt(2) == 0 ? p.mainGene : p.hiddenGene; };
                const bool firstMain = randomInt(2) == 0;
                young->mainGene = firstMain ? oneGene(*pa) : oneGene(*pb);
                young->hiddenGene = firstMain ? oneGene(*pb) : oneGene(*pa);
                if (randomInt(32) == 0) young->mainGene = pandaGeneFromRoll(randomInt(16));
                if (randomInt(32) == 0) young->hiddenGene = pandaGeneFromRoll(randomInt(16));
                pandaAttributes(*young);
            }
        }
        baby->health = baby->healthValue();
        if (host_.bred) host_.bred(type, idA, idB);
        if (isHorseKind(type)) {  // (find again: spawning may have moved the parents)
            const Mob* first = find(idA);
            const Mob* second = find(idB);
            if (first != nullptr && second != nullptr) inheritMountAttributes(*baby, *first, *second, [this] { return random(); });
        }
        applyAgeSize(*baby);
        // Animal.spawnChildFromBreeding drops the one to seven points a new animal is worth as an ExperienceOrb between its parents.
        if (host_.addExperience && type != "villager") host_.addExperience(kAnimalBreedXpMin + randomInt(kAnimalBreedXpMax - kAnimalBreedXpMin + 1), x, y + 0.5, z);
        falcon::log::line("animal: %s #%d born of #%d and #%d at %.1f %.1f %.1f (speed %.2f, health %.1f)\n", baby->species->id, baby->id, idA, idB, baby->x, baby->y, baby->z,
                          static_cast<double>(baby->speedValue()), static_cast<double>(baby->healthValue()));
    }
    births_.clear();
}

// ---------------------------------------------------------------------------------------------------------------
// The brain

struct MobBrain final : MobActs {
    using MobActs::MobActs;
    float random() override { return mobs.random(); }
    int randomInt(int bound) override { return mobs.randomInt(bound); }
    void hurtPlayer(float amount, float knockback) override {
        mobs.notePlayerHurt(m.id);  // (LivingEntity.hurt: the player's last hurt-by mob, which a trusting fox goes for)
        if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(amount, in.difficulty), m.x, m.z, knockback);
    }
    void hurtPlayerAsIs(float amount, float knockback) override {
        mobs.notePlayerHurt(m.id);
        if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(amount, m.x, m.z, knockback);
    }
    void effectPlayer(const char* effect, int ticks, int amplifier) override {
        if (mobs.host_.effectPlayer) mobs.host_.effectPlayer(effect, ticks, amplifier);
    }
    bool shielded() const override { return mobs.host_.shieldBlocks && mobs.host_.shieldBlocks(m.x, m.z); }
    void particle(const char* name, double x, double y, double z) override {
        if (mobs.host_.particle) mobs.host_.particle(name, x, y, z, 0.0, 0.0, 0.0);
    }
    bool setBlock(int x, int y, int z, Block b) override { return mobs.host_.setBlock && mobs.host_.setBlock(x, y, z, b); }
    void barter() override {
        if (mobs.host_.barter) mobs.host_.barter(m.x, m.y + static_cast<double>(m.height) * 0.7, m.z);
    }
    void catGift() override {
        if (mobs.host_.catGift) mobs.host_.catGift(m.x, m.y + static_cast<double>(m.height) * 0.5, m.z);
    }
    void heroGift(const std::string& table) override {
        if (mobs.host_.heroGift) mobs.host_.heroGift(table, m.x, m.y + static_cast<double>(m.height) * 0.7, m.z);
    }
    void explode(float power) override {
        if (mobs.host_.explode && in.mobGriefing) mobs.host_.explode(m.x, m.y + static_cast<double>(m.height) * 0.5, m.z, power);
    }
    void drop(const char* item, int count) override {
        const auto found = itemRegistry().find(item);
        if (!found || count <= 0) return;
        // An allay's item is thrown to its player, so the item remembers the allay (AllayAi.throwItem: BehaviorUtils.throwItem sets the thrower).
        if (std::string_view(m.species->id) == "allay" && mobs.host_.allayThrow) mobs.host_.allayThrow(ItemStack(*found, count), m.x, m.y + 0.3, m.z);
        else if (mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*found, count), m.x, m.y + 0.3, m.z);
    }
    void depositOnBlock(const char* item, int count, int bx, int by, int bz, bool likedNear) override {
        const auto found = itemRegistry().find(item);
        if (!found || count <= 0) return;
        // AllayAi.throwItem: the items go to the top of the note block, and the player the allay likes is told what went on which block.
        if (mobs.host_.allayThrow) mobs.host_.allayThrow(ItemStack(*found, count), bx + 0.5, by + 1.0, bz + 0.5);
        if (likedNear && mobs.host_.allayDropOnBlock) mobs.host_.allayDropOnBlock(item);
    }
    void sound(const char* event, float volume, float pitch) override {
        if (mobs.host_.sound) mobs.host_.sound(event, m.x, m.y + 0.5, m.z, volume, pitch, m.species->kind != MobKind::Passive);
    }
    [[nodiscard]] const MobSpecies& sp() const { return *m.species; }
    [[nodiscard]] bool has(std::uint32_t trait) const { return (sp().traits & trait) != 0; }

    [[nodiscard]] bool canSeePlayer() const override {
        return lineClear(level, m.x, m.eyeY(), m.z, in.player[0], in.playerEyeY, in.player[2]);
    }

    struct TempPos {
        double x = 0.0, y = 0.0, z = 0.0;
    };

    [[nodiscard]] bool isVillager() const { return std::string_view(sp().id) == "villager"; }
    [[nodiscard]] bool isWanderingTrader() const { return std::string_view(sp().id) == "wandering_trader"; }

    // NodeEvaluator flags and malus map of the species' 26.4.1 navigation: species constructors/createNavigation install them, and the
    // Sniffer's onPathfindingStart/Done toggles WATER 0 while burning or in water (else -1). PathFinder budget uses FOLLOW_RANGE.
    [[nodiscard]] MobPathOptions pathOptions() const {
        MobPathOptions options = mobSpeciesPathOptions(sp(), m.burn > 0 || m.inWater);
        options.maxVisitedNodesMultiplier = m.maxVisitedNodesMultiplier;
        if (m.canBreakDoors) options.canOpenDoors = true;  // Zombie.setCanBreakDoors: the navigation walks through a closed wooden door (the goal breaks it)
        return options;
    }

    // RestrictSunGoal (AbstractSkeleton, priority 2): a skeleton of any kind, with no helmet, in daylight, has its navigation set to avoid the sun
    // (GroundPathNavigation.setAvoidSun), and trimPath cuts each path it is given at the first node that sees the sky, unless the mob is under the
    // sky already. Every path search made for it passes here (PathNavigation.createPath).
    void trimSunPath(MobPathResult& found) const {
        if (found.cells.empty()) return;
        const std::string_view id = sp().id;
        if (!(id == "skeleton" || id == "stray" || id == "bogged" || id == "wither_skeleton" || id == "parched")) return;
        if (in.darkSteps >= 4.0f || !m.equipment[kMobHead].isEmpty() || !mobs.host().surfaceY) return;
        const auto skyAt = [&](int x, int y, int z) { return y > mobs.host().surfaceY(x, z); };  // (Level.canSeeSky: above the column's top block)
        if (skyAt(fl(m.x), fl(m.y + 0.5), fl(m.z))) return;  // (trimPath: a mob that sees the sky keeps its path)
        for (std::size_t i = 0; i < found.cells.size(); ++i) {
            const auto& c = found.cells[i];
            if (!skyAt(c[0], c[1], c[2])) continue;
            found.cells.resize(i);  // (Path.truncateNodes: the nodes before the first one in the sun stay)
            if (found.kinds.size() > i) found.kinds.resize(i);
            return;
        }
    }

    // GroundPathNavigation.createPath(BlockPos, reachRange): an unloaded goal chunk yields null, then findSurfacePosition runs unless
    // canPathToTargetsBelowSurface was set (TransportItemsBetweenContainers). PathNavigation's own y guard is checked by the callers.
    [[nodiscard]] std::optional<std::array<int, 3>> createPathTarget(const std::array<int, 3>& goal) const {
        if (!level.isLoaded(goal[0], goal[2])) return std::nullopt;
        if (m.canPathToTargetsBelowSurface) return goal;
        return mobPathAdjustGoal(level, goal);
    }

    // GroundPathNavigation.getSurfaceY: a floating mob in water starts from the top of the water column it is in (up to sixteen blocks), else floor(y + 0.5).
    [[nodiscard]] int surfaceY() const {
        if (m.inWater && pathOptions().canFloat) {
            int y = fl(m.y);
            const BlockRegistry& reg = blockRegistry();
            int guard = 0;
            while (reg.state(level.block(fl(m.x), y, fl(m.z))).has(kStateWater)) {
                ++y;
                if (++guard > 16) return fl(m.y);
            }
            return y;
        }
        return fl(m.y + 0.5);
    }

    // AmphibiousPathNavigation.getTempMobPos is Entity.getY(0.5): the middle of the body, wherever it is. GroundPathNavigation uses the surface Y.
    [[nodiscard]] TempPos tempPos() const {
        if (sp().path.amphibious) return {m.x, m.y + static_cast<double>(m.height) * 0.5, m.z};
        return {m.x, static_cast<double>(surfaceY()), m.z};
    }

    // GroundPathNavigation.canUpdatePath: on the ground, in a liquid, or riding. AmphibiousPathNavigation overrides it to always true.
    [[nodiscard]] bool canUpdatePath() const {
        if (sp().path.amphibious) return true;
        return m.onGround || m.inWater || m.inLava || m.vehicle != 0;
    }

    void resetStuckTimeout() {
        m.timeoutCachedNode = {0, 0, 0};
        m.timeoutTimer = 0;
        m.timeoutLimit = 0.0;
        m.navStuck = false;
    }

    void resetStuckCheck() {
        const TempPos pos = tempPos();
        m.lastStuckCheck = m.navTick;
        m.lastStuckCheckX = pos.x;
        m.lastStuckCheckY = pos.y;
        m.lastStuckCheckZ = pos.z;
    }

    // PathNavigation.stop: only the path goes; the doors a villager opened stay in its close list.
    void stop() override {
        m.moveSpeed = 0.0f;
        m.path.clear();
        m.pathKinds.clear();
        m.pathIndex = 0;
    }

    // PathNavigation.trimPath: a path node inside a cauldron climbs onto its rim, and so does the node after it if it was not higher already.
    void trimPath() {
        const BlockRegistry& reg = blockRegistry();
        for (std::size_t i = 0; i < m.path.size(); ++i) {
            const auto node = m.path[i];
            const std::string& name = reg.type(level.block(node[0], node[1], node[2])).name;
            if (name != "cauldron" && name != "water_cauldron" && name != "lava_cauldron" && name != "powder_snow_cauldron") continue;
            m.path[i][1] = node[1] + 1;
            if (i + 1 < m.path.size() && node[1] >= m.path[i + 1][1]) {
                m.path[i + 1][1] = node[1] + 1;
            }
        }
    }

    [[nodiscard]] MobPathKind pathKindAt(std::size_t i) const {
        return i < m.pathKinds.size() ? m.pathKinds[i] : MobPathKind::Walkable;
    }

    static bool canCutCorner(MobPathKind k) { return k != MobPathKind::FireInNeighbor && k != MobPathKind::DamagingInNeighbor && k != MobPathKind::WalkableDoor; }

    // A segment against one block's collision box (world space): true when it meets the box at all, endpoints included.
    static bool segmentHitsBox(const double p[3], const double delta[3], const Aabb& box, int bx, int by, int bz) {
        const double lo[3] = {bx + box.minX, by + box.minY, bz + box.minZ};
        const double hi[3] = {bx + box.maxX, by + box.maxY, bz + box.maxZ};
        double t0 = 0.0, t1 = 1.0;
        for (int a = 0; a < 3; ++a) {
            if (std::abs(delta[a]) < 1.0e-12) {
                if (p[a] < lo[a] || p[a] > hi[a]) return false;
                continue;
            }
            double u0 = (lo[a] - p[a]) / delta[a], u1 = (hi[a] - p[a]) / delta[a];
            if (u0 > u1) std::swap(u0, u1);
            t0 = std::max(t0, u0);
            t1 = std::min(t1, u1);
            if (t0 > t1) return false;
        }
        return true;
    }

    // PathNavigation.isClearForMovementBetween with Block.COLLIDER and Fluid.NONE: true when no block collision shape lies on the segment.
    [[nodiscard]] bool clearColliderSegment(const TempPos& from, const TempPos& to) const {
        double delta[3] = {to.x - from.x, to.y - from.y, to.z - from.z};
        const double length = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        if (length < 1.0e-12) return true;
        const double p[3] = {from.x, from.y, from.z};
        const double dir[3] = {delta[0] / length, delta[1] / length, delta[2] / length};
        int cell[3] = {fl(from.x), fl(from.y), fl(from.z)};
        int step[3];
        double tMax[3], tDelta[3];
        for (int a = 0; a < 3; ++a) {
            step[a] = dir[a] > 0.0 ? 1 : dir[a] < 0.0 ? -1 : 0;
            if (step[a] == 0) {
                tMax[a] = std::numeric_limits<double>::infinity();
                tDelta[a] = std::numeric_limits<double>::infinity();
            } else {
                const double boundary = step[a] > 0 ? cell[a] + 1 : cell[a];
                tMax[a] = (boundary - p[a]) / dir[a];
                tDelta[a] = std::abs(1.0 / dir[a]);
            }
        }
        double travelled = 0.0;
        std::vector<Aabb> boxes;
        while (travelled <= length) {
            if (cell[1] >= kMinY && cell[1] < kMaxY) {
                const Block block = level.block(cell[0], cell[1], cell[2]);
                const VoxelShape shape = collisionShapes().shape(block);
                if (!shape.empty()) {
                    boxes.clear();
                    shape.boxes(boxes);
                    for (const Aabb& box : boxes) {
                        if (segmentHitsBox(p, delta, box, cell[0], cell[1], cell[2])) return false;
                    }
                }
            }
            int axis = 0;
            if (tMax[1] < tMax[axis]) axis = 1;
            if (tMax[2] < tMax[axis]) axis = 2;
            if (tMax[axis] == std::numeric_limits<double>::infinity()) break;
            travelled = tMax[axis];
            if (travelled > length) break;
            cell[axis] += step[axis];
            tMax[axis] += tDelta[axis];
        }
        return true;
    }

    // AmphibiousPathNavigation.canMoveDirectly: in a liquid, a collider-clear segment from the mob to the next node's entity position.
    [[nodiscard]] bool canMoveDirectly(const TempPos& start, const TempPos& stop) const {
        if (!sp().path.amphibious) return false;
        if (!m.inWater && !m.inLava) return false;  // (Entity.isInLiquid)
        const TempPos to{stop.x, stop.y + static_cast<double>(m.height) * 0.5, stop.z};
        return clearColliderSegment(start, to);
    }

    // PathNavigation.shouldTargetNextNodeInDirection: the amphibious direct segment wins if clear; otherwise the next-vs-next2 dot rule.
    [[nodiscard]] bool shouldTargetNextNodeInDirection(const TempPos& pos) const {
        if (m.pathIndex + 1 >= m.path.size()) return false;
        const auto& next = m.path[m.pathIndex];
        const auto& next2 = m.path[m.pathIndex + 1];
        const double cx = next[0] + 0.5, cy = static_cast<double>(next[1]), cz = next[2] + 0.5;
        const double ax = cx - pos.x, ay = cy - pos.y, az = cz - pos.z;
        const double d = ax * ax + ay * ay + az * az;
        if (d >= 4.0) return false;  // (closerThan(center, 2.0))
        const int offset = static_cast<int>(m.width + 1.0f);
        const TempPos nextEntity{static_cast<double>(next[0]) + static_cast<double>(offset) * 0.5, cy,
                                 static_cast<double>(next[2]) + static_cast<double>(offset) * 0.5};
        if (canMoveDirectly(pos, nextEntity)) return true;
        const double bx = next2[0] + 0.5 - pos.x, by = static_cast<double>(next2[1]) - pos.y, bz = next2[2] + 0.5 - pos.z;
        const double e = bx * bx + by * by + bz * bz;
        if (!(e < d || d < 0.5)) return false;
        // (Vec3.normalize: a vector shorter than 1.0E-5f (9.999999747378752E-6) becomes ZERO; dot(ZERO, anything) is 0.)
        const double la = std::sqrt(d), lb = std::sqrt(e);
        constexpr double kNormalizeMin = 1.0e-5f;
        const double nax = la < kNormalizeMin ? 0.0 : ax / la, nay = la < kNormalizeMin ? 0.0 : ay / la, naz = la < kNormalizeMin ? 0.0 : az / la;
        const double nbx = lb < kNormalizeMin ? 0.0 : bx / lb, nby = lb < kNormalizeMin ? 0.0 : by / lb, nbz = lb < kNormalizeMin ? 0.0 : bz / lb;
        return nbx * nax + nby * nay + nbz * naz < 0.0;
    }

    // PathNavigation.doStuckDetection: every hundred ticks the mob must have got a quarter of its speed's square times a hundred away from where it was, in three
    // dimensions; and a path that spends three times its expected travel time on the same node is thrown away.
    void doStuckDetection(const TempPos& pos) {
        if (m.navTick - m.lastStuckCheck > 100) {
            const float sp = m.speedValue();
            const float f = sp >= 1.0f ? sp : sp * sp;
            const float g = f * 100.0f * 0.25f;
            const double dx = pos.x - m.lastStuckCheckX, dy = pos.y - m.lastStuckCheckY, dz = pos.z - m.lastStuckCheckZ;
            if (dx * dx + dy * dy + dz * dz < static_cast<double>(g) * static_cast<double>(g)) {
                m.navStuck = true;
                stop();
            } else {
                m.navStuck = false;
            }
            m.lastStuckCheck = m.navTick;
            m.lastStuckCheckX = pos.x;
            m.lastStuckCheckY = pos.y;
            m.lastStuckCheckZ = pos.z;
        }
        if (m.path.empty() || m.pathIndex >= m.path.size()) return;
        const auto& node = m.path[m.pathIndex];
        const long long now = in.gameTime;
        if (m.timeoutCachedNode == node) {
            m.timeoutTimer += now - m.lastTimeoutCheck;
        } else {
            m.timeoutCachedNode = node;
            const double dx = pos.x - (node[0] + 0.5), dy = pos.y - node[1], dz = pos.z - (node[2] + 0.5);
            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float sp = m.speedValue();
            m.timeoutLimit = sp > 0.0f ? dist / static_cast<double>(sp) * 20.0 : 0.0;
        }
        if (m.timeoutLimit > 0.0 && static_cast<double>(m.timeoutTimer) > m.timeoutLimit * 3.0) {
            resetStuckTimeout();
            stop();
        }
        m.lastTimeoutCheck = now;
    }

    [[nodiscard]] double groundY(const TempPos& pos) const {
        if (sp().path.amphibious) return pos.y;  // AmphibiousPathNavigation.getGroundY: the target itself
        const int bx = fl(pos.x), by = fl(pos.y), bz = fl(pos.z);
        const Block below = level.block(bx, by - 1, bz);
        if (blockRegistry().state(below).has(kStateAir)) return pos.y;
        // WalkNodeEvaluator.getFloorLevel(level, pos): the top of the block below's collision shape.
        const VoxelShape shape = collisionShapes().shape(below);
        if (shape.empty()) return static_cast<double>(by - 1);
        return static_cast<double>(by - 1) + shape.bounds().maxY;
    }

    // PathNavigation.followThePath: one node advance at most, then the path's own stuck checks.
    void followThePath(const TempPos& pos) {
        const float waypoint = m.width > 0.75f ? m.width / 2.0f : 0.75f - m.width / 2.0f;
        const auto node = m.path[m.pathIndex];
        const double dx = std::abs(m.x - (node[0] + 0.5)), dy = std::abs(m.y - node[1]), dz = std::abs(m.z - (node[2] + 0.5));
        const bool reached = dx < static_cast<double>(waypoint) && dz < static_cast<double>(waypoint) && dy < 1.0;
        if (reached || (canCutCorner(pathKindAt(m.pathIndex)) && shouldTargetNextNodeInDirection(pos))) {
            ++m.pathIndex;
            resetStuckCheck();
        }
        doStuckDetection(pos);
    }

    // ---- villager doors: InteractWithDoor (brain/behavior/InteractWithDoor.java) ----
    static bool woodenDoorForInteraction(std::string_view name) {
        if (name.size() < 5 || name.compare(name.size() - 5, 5, "_door") != 0) return false;
        return mobDoorOpensByHand(name);  // 26.4.1 mob_interactable_doors: wooden/copper families, never iron or gold
    }

    static std::string doorSound(std::string_view name, bool open) {
        std::string_view family = "wooden";
        if (name.find("iron") != std::string_view::npos) family = "iron";
        else if (name.find("copper") != std::string_view::npos) family = "copper";
        else if (name.rfind("bamboo", 0) == 0) family = "bamboo_wood";
        else if (name.rfind("cherry", 0) == 0) family = "cherry_wood";
        else if (name.rfind("crimson", 0) == 0 || name.rfind("warped", 0) == 0) family = "nether_wood";
        return "block." + std::string(family) + "_door." + (open ? "open" : "close");
    }

    // DoorBlock.setOpen: both halves, open flag set, powered cleared, and the wooden door sound.
    void setDoorOpen(int x, int y, int z, bool open) {
        const BlockRegistry& reg = blockRegistry();
        const Block b = level.block(x, y, z);
        const std::string& name = reg.type(b).name;
        if (!woodenDoorForInteraction(name)) return;
        if ((reg.get(b, "open") == "true") == open) return;
        const auto apply = [&](Block from) { return reg.with(reg.with(from, "open", open ? "true" : "false"), "powered", "false"); };
        setBlock(x, y, z, apply(b));
        const int oy = reg.get(b, "half") == "lower" ? y + 1 : y - 1;
        const Block other = level.block(x, oy, z);
        if (reg.state(other).block == reg.state(b).block) setBlock(x, oy, z, apply(other));
        const std::string snd = doorSound(name, open);
        sound(snd.c_str(), 1.0f, 0.9f + random() * 0.1f);
    }

    [[nodiscard]] bool otherMobComingThroughDoor(const std::array<int, 3>& door) const {
        const double cx = door[0] + 0.5, cy = door[1] + 0.5, cz = door[2] + 0.5;
        for (const Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species) continue;
            const double dx = cx - other.x, dy = cy - other.y, dz = cz - other.z;
            if (dx * dx + dy * dy + dz * dz >= 4.0) continue;
            if (other.path.empty() || other.pathIndex >= other.path.size() || other.pathIndex == 0) continue;
            const auto& prev = other.path[other.pathIndex - 1];
            const auto& next = other.path[other.pathIndex];
            if (prev == door || next == door) return true;
        }
        return false;
    }

    void closeDoorsPassedThrough(const std::array<int, 3>* prev, const std::array<int, 3>* next) {
        const BlockRegistry& reg = blockRegistry();
        for (std::size_t i = 0; i < m.doorsToClose.size();) {
            const auto door = m.doorsToClose[i];
            if ((prev != nullptr && *prev == door) || (next != nullptr && *next == door)) {
                ++i;
                continue;
            }
            const double dx = door[0] + 0.5 - m.x, dy = door[1] + 0.5 - m.y, dz = door[2] + 0.5 - m.z;
            if (dx * dx + dy * dy + dz * dz >= 9.0) {  // (too far away: more than three blocks from its center)
                m.doorsToClose.erase(m.doorsToClose.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            const Block b = level.block(door[0], door[1], door[2]);
            if (!woodenDoorForInteraction(reg.type(b).name) || reg.get(b, "open") != "true" || otherMobComingThroughDoor(door)) {
                m.doorsToClose.erase(m.doorsToClose.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            setDoorOpen(door[0], door[1], door[2], false);
            m.doorsToClose.erase(m.doorsToClose.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

    void rememberDoor(const std::array<int, 3>& door) {
        if (std::find(m.doorsToClose.begin(), m.doorsToClose.end(), door) == m.doorsToClose.end()) m.doorsToClose.push_back(door);
    }

    // InteractWithDoor: on reaching a path node (after the first), a mob whose NodeEvaluator.canOpenDoors is set opens an
    // interactable door (wooden or copper family) at the previous or next node and remembers it; then close the remembered
    // doors it has passed and is no longer using, unless another mob of its kind is walking through it.
    void interactWithDoor() {
        // (a zombie's path goes through a door, but no goal opens one for it: InteractWithDoor is the villagers' behaviour)
        if (!pathOptions().canOpenDoors || m.canBreakDoors) return;
        if (m.path.empty() || m.pathIndex == 0 || m.pathIndex >= m.path.size()) return;
        const auto& prevNode = m.path[m.pathIndex - 1];
        const auto& nextNode = m.path[m.pathIndex];
        if (m.hasLastDoorNode && m.lastDoorNode == nextNode) {
            m.doorCooldown = 20;
        } else if (--m.doorCooldown > 0) {
            return;
        }
        m.lastDoorNode = nextNode;
        m.hasLastDoorNode = true;
        const BlockRegistry& reg = blockRegistry();
        const auto consider = [&](const std::array<int, 3>& node) {
            const Block b = level.block(node[0], node[1], node[2]);
            if (!woodenDoorForInteraction(reg.type(b).name)) return;
            if (reg.get(b, "open") != "true") setDoorOpen(node[0], node[1], node[2], true);
            rememberDoor(node);
        };
        consider(prevNode);
        consider(nextNode);
        closeDoorsPassedThrough(&prevNode, &nextNode);
    }

    [[nodiscard]] bool pathActive() const { return !m.path.empty() && m.pathIndex < m.path.size(); }

    // PathNavigation.shouldRecomputePath(BlockPos): a changed block within the remaining path's node-count radius of the midpoint between
    // the mob and the path's end node asks for the path to be rebuilt (while no recompute is already delayed).
    [[nodiscard]] bool shouldRecomputePath(const std::array<int, 3>& pos) const {
        if (m.hasDelayedRecomputation) return false;
        if (m.path.empty() || m.pathIndex >= m.path.size()) return false;
        const auto& target = m.path.back();
        const double mx = (static_cast<double>(target[0]) + m.x) / 2.0;
        const double my = (static_cast<double>(target[1]) + m.y) / 2.0;
        const double mz = (static_cast<double>(target[2]) + m.z) / 2.0;
        const double dx = (static_cast<double>(pos[0]) + 0.5) - mx;
        const double dy = (static_cast<double>(pos[1]) + 0.5) - my;
        const double dz = (static_cast<double>(pos[2]) + 0.5) - mz;
        const double distance = static_cast<double>(m.path.size() - m.pathIndex);
        return dx * dx + dy * dy + dz * dz < distance * distance;
    }

    // PathNavigation.recomputePath: at most every 21 ticks, rebuild the path towards the retained targetPos/reachRange; otherwise mark the
    // recomputation as delayed for the next tick (tick() retries while the flag is set). Without a targetPos (a path placed by moveTo(Path)
    // never sets one) nothing is rebuilt and the flag is left as it was. The old path is dropped even when the new search fails.
    void recomputePath() {
        const long long now = in.gameTime;
        if (now - m.timeLastRecompute > 20 && canUpdatePath()) {
            if (m.hasTargetPos) {
                m.path.clear();
                m.pathKinds.clear();
                m.pathIndex = 0;
                if (m.y >= static_cast<double>(kMinY)) {
                    MobPathOptions opts = pathOptions();
                    opts.reachRange = m.reachRange;
                    MobPathResult found;
                    if (const auto adjusted = createPathTarget(m.pathGoal)) {
                        found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), opts);
                        trimSunPath(found);
                    }
                    if (!found.cells.empty()) {
                        m.path = std::move(found.cells);
                        m.pathKinds = std::move(found.kinds);
                        m.pathGoal = found.target;
                        resetStuckTimeout();
                    }
                }
                m.timeLastRecompute = now;
                m.hasDelayedRecomputation = false;
            }
        } else {
            m.hasDelayedRecomputation = true;
        }
    }

    // PathNavigation.tick: advance the walked path by one node (or in the air, when the next node lies below), then steer at the next node's center.
    void follow() {
        if (m.navFollowedTick == m.navTick) return;
        m.navFollowedTick = m.navTick;
        if (m.hasDelayedRecomputation) recomputePath();
        if (!pathActive()) return;
        const TempPos pos = tempPos();
        if (canUpdatePath()) {
            interactWithDoor();
            if (!pathActive()) return;
            followThePath(pos);
        } else {
            const auto& node = m.path[m.pathIndex];
            const int offset = static_cast<int>(m.width + 1.0f);
            const TempPos next{static_cast<double>(node[0]) + static_cast<double>(offset) * 0.5, static_cast<double>(node[1]),
                               static_cast<double>(node[2]) + static_cast<double>(offset) * 0.5};
            if (pos.y > next.y && !m.onGround && fl(pos.x) == fl(next.x) && fl(pos.z) == fl(next.z)) {
                ++m.pathIndex;
                resetStuckCheck();
            }
        }
        if (!pathActive()) return;
        const auto& node = m.path[m.pathIndex];
        const int offset = static_cast<int>(m.width + 1.0f);
        const TempPos next{static_cast<double>(node[0]) + static_cast<double>(offset) * 0.5, static_cast<double>(node[1]),
                           static_cast<double>(node[2]) + static_cast<double>(offset) * 0.5};
        m.moveSpeed = m.navSpeed;  // (MoveControl.setWantedPosition gets the stored speedModifier)
        const double ddx = next.x - m.x, ddz = next.z - m.z;
        if (ddx * ddx + ddz * ddz > 1.0e-8) turnBody(yawTo(ddx, ddz), 90.0f);
        (void)groundY(next);  // (the ground height the game feeds its MoveControl; Falcon's walking code only needs the horizontal cell)
        // MoveControl / JumpControl: jump when a wall stops it, or when the next cell is higher and it is nearly there.
        const bool stepUp = node[1] > m.y + 0.5;
        if (m.onGround && (m.horizontalCollision || (stepUp && ddx * ddx + ddz * ddz < 2.25))) m.wantsJump = true;
    }

    // PathNavigation.moveTo(Path, speed): the active path receives the new speed modifier and, only when its nodes changed, a fresh stuck-check origin.
    bool resumePath(float speed, bool pathChanged) {
        if (!pathActive()) return false;
        trimPath();
        if (!pathActive()) return false;
        m.navSpeed = speed;
        if (pathChanged) resetStuckCheck();
        return true;
    }

    // PathNavigation.createPath's new-path branch followed by moveTo(Path, speed): keep every node PathFinder returned, starting at the start cell
    // (index 0). moveTo(Path) compares node coordinates only (Path.sameAs): when the new path walks the same cells as the stored one, the old Path
    // object stays in place (nextNodeIndex, target, node kinds), and if it is already done moveTo returns false without touching the speed.
    bool installPath(MobPathResult&& found, float speed, int reachRange) {
        if (found.cells.empty()) return false;
        const bool pathChanged = found.cells != m.path;
        m.pathGoal = found.target;  // (createPath stores the target it was asked for before moveTo is called)
        m.hasTargetPos = true;
        m.reachRange = reachRange;
        resetStuckTimeout();  // (createPath's resetTimeout runs whenever a path has a target)
        if (pathChanged) {
            m.path = std::move(found.cells);
            m.pathKinds = std::move(found.kinds);
            m.pathIndex = 0;
        } else if (m.pathIndex >= m.path.size()) {
            return false;  // (isDone on the unchanged Path object)
        }
        return resumePath(speed, pathChanged);
    }

    // PathNavigation.moveTo(double,double,double,double) -> createPath(BlockPos, 1): a dry goal is moved above the floor, the active path is reused while
    // its target is the same, and a null path (airborne, unloaded chunk, no route) clears the current one.
    void walkTo(double tx, double ty, double tz, float speed) override {
        if (m.y < static_cast<double>(kMinY)) {  // PathNavigation.createPath: mob below the build floor returns null
            stop();
            return;
        }
        if (!canUpdatePath()) {  // createPath returns null when the navigator cannot update (GroundPathNavigation.canUpdatePath)
            stop();
            return;
        }
        const auto adjusted = createPathTarget({fl(tx), fl(ty), fl(tz)});
        if (!adjusted) {
            stop();
            return;
        }
        if (pathActive() && m.hasTargetPos && m.pathGoal == *adjusted) {
            if (resumePath(speed, false)) follow();
            return;
        }
        MobPathResult found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), pathOptions());
        trimSunPath(found);
        if (found.cells.empty()) {  // moveTo(null, speed) drops the path
            stop();
            return;
        }
        if (!installPath(std::move(found), speed, 1)) return;  // (the new path is empty once trimmed: it is done, nothing to follow)
        follow();
    }

    // PathNavigation.moveTo(Entity, speed) -> createPath(Entity, 1): the target is the entity's block cell below its surface, and a null path (airborne,
    // unloaded chunk, no route) leaves the existing path and speed alone instead of clearing them — the navigation keeps ticking along what it had.
    bool walkToEntity(double tx, double ty, double tz, float speed, int reachRange = 1) override {
        if (m.y < static_cast<double>(kMinY)) {  // PathNavigation.createPath: mob below the build floor returns null
            follow();
            return false;
        }
        if (!canUpdatePath()) {
            follow();
            return false;
        }
        const auto adjusted = createPathTarget({fl(tx), fl(ty), fl(tz)});
        if (!adjusted) {
            follow();
            return false;
        }
        if (pathActive() && m.hasTargetPos && m.pathGoal == *adjusted) {
            const bool ready = resumePath(speed, false);
            follow();
            return ready;
        }
        MobPathOptions options = pathOptions();
        options.reachRange = reachRange;
        MobPathResult found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), options);
        trimSunPath(found);
        if (found.cells.empty()) {  // createPath returned null: PathNavigation.moveTo(Entity) does not touch the old path
            follow();
            return false;
        }
        if (!installPath(std::move(found), speed, reachRange)) {  // moveTo(path, speed) is false when the new path is already done
            follow();
            return false;
        }
        follow();
        return true;
    }

    void turnBody(float target, float maxStep) override {
        const float d = std::clamp(wrapDegrees(target - m.yaw), -maxStep, maxStep);
        m.yaw += d;
    }

    // The head follows what the mob looks at (the player, or straight ahead), at most 75 degrees off the body.
    void lookAt(double tx, double ty, double tz) override {
        const double ddx = tx - m.x, ddz = tz - m.z, ddy = ty - m.eyeY();
        const float wantYaw = std::clamp(wrapDegrees(yawTo(ddx, ddz) - m.yaw), -75.0f, 75.0f);
        const float wantPitch = std::clamp(static_cast<float>(-std::atan2(ddy, std::sqrt(ddx * ddx + ddz * ddz))) * kDegrees, -40.0f, 40.0f);
        m.headYaw += std::clamp(wantYaw - m.headYaw, -30.0f, 30.0f);
        m.headPitch += std::clamp(wantPitch - m.headPitch, -20.0f, 20.0f);
    }
    void lookAhead() override {
        m.headYaw *= 0.8f;
        m.headPitch *= 0.8f;
    }

    // MeleeAttackGoal, from its 26.3 bytecode: canUse checks at most once every 20 ticks (COOLDOWN_BETWEEN_CAN_USE_CHECKS) and asks
    // navigation.createPath(target, 0) — starting when that path exists or the target is already inside the attack box. start() calls
    // navigation.moveTo(path, speed) and zeroes both timers. tick() looks at the target's eyes (30°, 30°), counts the repath timer down
    // and, while the target is in sight (or followingTargetEvenIfNotSeen), recalculates at zero: it skips 5 % of recalculations when the
    // target has not moved a block from the last pathed spot, otherwise sets 4 + rand(7) ticks, +10 past 32 blocks, +5 past 16, +15 when
    // moveTo fails (adjustedTickDelay leaves it unchanged: requiresUpdateEveryTick is true). Then it counts the attack timer down and
    // strikes when that is zero, the target is in the attack box and in sight; the caller resets the timer to 20. canContinueToUse fails
    // when the navigation is done (with followingTargetEvenIfNotSeen false): the goal stops, navigation and all, and the caller drops
    // its target, as stop() sets the mob's target to null for anything but a creative or spectating player.
    bool meleeGoal(double tx, double ty, double tz, double eyeY, double tw, double th, int targetMob, bool visible, bool followEvenIfNotSeen, float speed, bool& attack) override {
        attack = false;
        if (m.meleeRunning && m.meleeTargetMob != targetMob) {  // (another target: the old goal stops first)
            stop();
            m.meleeRunning = false;
        }
        // Mob.isWithinMeleeAttackRange: getAttackBoundingBox() = own bounding box inflated by DEFAULT_ATTACK_REACH = sqrt(2.04F) - 0.6F
        // horizontally (nothing vertically), intersecting the target's box.
        const auto inRange = [&] {
            constexpr double kDefaultAttackReach = 0.8283;  // sqrt(2.04) - 0.6
            const double reach = (static_cast<double>(m.width) + tw) * 0.5 + kDefaultAttackReach;
            return std::abs(tx - m.x) < reach && std::abs(tz - m.z) < reach && ty < m.y + static_cast<double>(m.height) && ty + th > m.y;
        };
        if (!m.meleeRunning) {
            if (m.age - m.meleeLastCanUse < 20) return false;  // canUse's COOLDOWN_BETWEEN_CAN_USE_CHECKS
            m.meleeLastCanUse = m.age;
            bool hasPath = false;
            bool existing = false;
            if (m.y >= static_cast<double>(kMinY) && canUpdatePath()) {  // createPath is null below the floor, when the navigator cannot update, and for an unloaded goal chunk
                const auto adjusted = createPathTarget({fl(tx), fl(ty), fl(tz)});
                if (adjusted) {
                    if (pathActive() && m.hasTargetPos && m.pathGoal == *adjusted) {  // createPath reuses only a live path whose stored targetPos matches
                        hasPath = true;
                        existing = true;
                    } else {
                        MobPathOptions options = pathOptions();
                        options.reachRange = 0;  // (MeleeAttackGoal: navigation.createPath(target, 0))
                        MobPathResult found = findMobPathFrom(level, m.x, m.y, m.z, m.onGround, m.inWater, m.width, m.height, *adjusted, mobPathBudget(sp()), options);
                        trimSunPath(found);
                        if (!found.cells.empty()) hasPath = installPath(std::move(found), speed, 0);
                    }
                }
            }
            if (!hasPath && !inRange()) return false;  // canUse: no path and not within reach
            // start(): navigation.moveTo(path, speed); setAggressive(true); ticksUntilNextPathRecalculation = 0; ticksUntilNextAttack = 0
            if (hasPath && existing) hasPath = resumePath(speed, false);
            if (hasPath) follow();  // (tick(): path timer 0, but the goal's own tick starts on the next tick)
            else stop();                 // (moveTo(null, speed) or a done path: the navigation is left without a live path)
            m.meleeRunning = true;
            m.meleeTargetMob = targetMob;
            m.meleePathTimer = 0;
            m.attackCooldown = 0;
            return true;
        }
        // canContinueToUse: the target is alive (the caller's business); followingTargetEvenIfNotSeen false needs a live navigation.
        if (!followEvenIfNotSeen && !pathActive()) {
            stop();
            m.meleeRunning = false;
            return false;
        }
        lookAt(tx, eyeY, tz);
        m.meleePathTimer = std::max(m.meleePathTimer - 1, 0);
        if ((followEvenIfNotSeen || visible) && m.meleePathTimer <= 0) {
            const double px = tx - m.meleePathedX, py = ty - m.meleePathedY, pz = tz - m.meleePathedZ;
            const bool unchanged = (m.meleePathedX != 0.0 || m.meleePathedY != 0.0 || m.meleePathedZ != 0.0) && px * px + py * py + pz * pz < 1.0 && random() < 0.05f;
            if (!unchanged) {
                m.meleePathedX = tx;
                m.meleePathedY = ty;
                m.meleePathedZ = tz;
                int timer = 4 + randomInt(7);
                const double ox = tx - m.x, oy = ty - m.y, oz = tz - m.z;
                const double targetDistSq = ox * ox + oy * oy + oz * oz;  // (mob.distanceToSqr(target), not the player's)
                if (targetDistSq > 1024.0) timer += 10;
                else if (targetDistSq > 256.0) timer += 5;
                if (!walkToEntity(tx, ty, tz, speed, 0)) timer += 15;  // (MeleeAttackGoal: navigation.moveTo(target, 0, speed))
                m.meleePathTimer = timer;  // (adjustedTickDelay(ticks): requiresUpdateEveryTick() is true, so it stays as it is)
            }
        }
        m.attackCooldown = std::max(m.attackCooldown - 1, 0);
        if (m.attackCooldown <= 0 && inRange() && visible) attack = true;
        follow();  // (PathNavigation.tick runs every tick, goal or no goal; a repeat after walkToEntity above is skipped)
        return true;
    }
    void resetAttackCooldown() override { m.attackCooldown = 20; }
    [[nodiscard]] bool canSeeMob(const Mob& other) const override {
        return lineClear(level, m.x, m.eyeY(), m.z, other.x, other.eyeY(), other.z);
    }

    // ---- the animals (world/breeding.hpp): Animal's love, FollowParentGoal and FollowOwnerGoal ----
    // True when one of them moved the mob, so that the stroll stays out of the way. A tamed one that was told to sit does not move at all, whatever
    // else it would like to do.
    bool animalGoals() {
        if (m.sitting) {
            stop();
            lookAhead();
            return true;
        }
        if (m.trader) {  // (VillagerMakeLove, which runs only for a villager)
            if (m.love <= 0) {
                m.breedPartner = 0;
                m.breedLoveTime = 0;
                return false;
            }
            return seekPartner();
        }
        if (animalRule(sp().id) == nullptr) return false;
        if (m.love <= 0) {  // (BreedGoal.canContinueToUse fails once the love has run out: stop clears partner and loveTime)
            m.breedPartner = 0;
            m.breedLoveTime = 0;
        } else {
            return seekPartner();
        }
        if (tempted()) return true;
        if (m.baby()) return followParent();
        if (m.tamed && !isHorseKind(sp().id)) return followOwner();  // (a tamed horse stays where it was left)
        return false;
    }

    // TemptGoal: food held out within ten blocks is walked after, up to two and a half blocks off. A pig comes for a carrot on a stick too, a strider for
    // its fungus on one. A tamed one minds its owner instead.
    bool tempted() {
        if (m.tamed || m.mount.ridden || in.foods == nullptr || distSq > 100.0) return false;
        bool wanted = false;
        for (const Item held : in.playerHolds) {
            if (held == Item::Air) continue;
            const std::string_view stick = steeringItem(sp().id);
            wanted = wanted || in.foods->isFood(sp().id, held);
            if (!stick.empty()) {
                const auto id = itemRegistry().find(std::string(stick));
                wanted = wanted || (id && *id == held);
            }
        }
        if (!wanted) return false;
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        if (distSq > 6.25) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.2f);
        } else {
            stop();
        }
        return true;
    }

    // HappyGhastAi.initIdleActivity: FollowTemptation(1.25, 3.0, true) over the happy ghast's tempt range (16 blocks, the TEMPT_RANGE attribute). What
    // tempts it is the snowball (happy_ghast_food) and, for an adult, the sixteen harnesses (happy_ghast_tempt_items; a baby takes the snowball only).
    // It walks after the held item at 1.25 and stops three blocks off. False when nothing tempts it, so the passive wander goes on as before.
    bool happyGhastTempted() {
        static const std::vector<Item> items = [] {
            std::vector<Item> found;
            for (const char* name : {"snowball", "white_harness", "orange_harness", "magenta_harness", "light_blue_harness", "yellow_harness", "lime_harness",
                                     "pink_harness", "gray_harness", "light_gray_harness", "cyan_harness", "purple_harness", "blue_harness", "brown_harness",
                                     "green_harness", "red_harness", "black_harness"}) {
                if (const auto id = itemRegistry().find(name)) found.push_back(*id);
            }
            return found;
        }();
        if (m.baby() || m.tamed || m.mount.ridden || m.panic > 0 || distSq > 256.0) return false;
        bool wanted = false;
        for (const Item held : in.playerHolds) {
            for (const Item food : items) wanted = wanted || held == food;
        }
        if (!wanted) return false;
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        if (distSq > 9.0) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.25f);
        } else {
            stop();
        }
        return true;
    }

    // HappyGhast.tick and scanPlayerAboveGhast: a player whose feet are in the box one block round the ghast and up to half its height above its top keeps
    // it still at 10 ticks; otherwise the count runs down once it is past its first three seconds (tickCount above 60). While it is still it does not move.
    bool happyGhastStill() {
        if (m.ghastStill > 0 && m.age > 60) --m.ghastStill;
        const double top = m.y + static_cast<double>(m.height);
        const double halfWidth = static_cast<double>(m.width) / 2.0 + 1.0;
        if (in.playerTargetable && in.player[0] >= m.x - halfWidth && in.player[0] < m.x + halfWidth && in.player[2] >= m.z - halfWidth && in.player[2] < m.z + halfWidth
            && in.player[1] >= top - 1.0e-5 && in.player[1] < top + static_cast<double>(m.height) / 2.0) {
            m.ghastStill = 10;
        }
        if (m.ghastStill <= 0) return false;
        m.vx = m.vy = m.vz = 0.0;
        return true;
    }

    // BabyFollowAdult (HappyGhastAi.initIdleActivity, priorities 2 and 3, at 1.1; ADULT_FOLLOW_RANGE 3 to 16): a baby happy ghast walks after the nearest player
    // it can see at that range (to the eye), and failing that after the nearest adult happy ghast. Its distance is closerThan(17) and not closerThan(3).
    bool happyGhastFollow() {
        if (!m.baby() || m.panic > 0) return false;
        if (in.playerTargetable && canSeePlayer() && distSq >= 9.0 && distSq < 289.0) {
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            walkToEntity(in.player[0], in.playerEyeY, in.player[2], 1.1f);
            return true;
        }
        const Mob* adult = nullptr;
        double best = 289.0;
        for (const Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species || other.baby()) continue;
            const double ddx = other.x - m.x, ddy = other.y - m.y, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddy * ddy + ddz * ddz;
            if (d2 < 9.0 || d2 >= best) continue;
            best = d2;
            adult = &other;
        }
        if (adult == nullptr) return false;
        lookAt(adult->x, adult->y, adult->z);
        walkToEntity(adult->x, adult->y, adult->z, 1.1f);
        return true;
    }

    // BreedGoal.getFreePartner: the nearest of its kind that it can mate with and that is not running in a panic, within eight blocks.
    // PARTNER_TARGETING is non-combat, range 8.0, ignoring line of sight: distanceToSqr <= 64.0, measured from the mob's feet.
    Mob* freePartner() {
        Mob* partner = nullptr;
        const double reach = kAnimalLoveRange * kAnimalLoveRange;
        double best = std::numeric_limits<double>::max();
        for (Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead()) continue;
            if (isHorseKind(sp().id)) {  // Horse.canMate: a horse and a donkey too, and only tamed, unhurt ones
                if (!mountSpeciesMate(sp().id, other.species->id) || !mountCanParent(m) || !mountCanParent(other)) continue;
            } else if (other.species != m.species) {
                continue;
            }
            if (m.turtleHasEgg || other.turtleHasEgg) continue;  // (TurtleBreedGoal.canUse: not while it carries an egg)
            if (!animalCanMate(m.growingAge, m.love, other.growingAge, other.love)) continue;
            if (other.panic > 0) continue;  // (PathfinderMob.isPanicking)
            const double ddx = other.x - m.x, ddy = other.y - m.y, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddy * ddy + ddz * ddz;
            if (d2 > reach || d2 >= best) continue;
            best = d2;
            partner = &other;
        }
        return partner;
    }

    // BreedGoal (Animal, 1.0; VillagerMakeLove walks at its SPEED_MODIFIER of 0.5): while the animal is in love, it claims the nearest free
    // partner, walks to it with entity-target navigation (which leaves the path alone while it is airborne), looks at it, and counts its ticks;
    // at adjustedTickDelay(60) = 30 ticks, within three blocks (distanceToSqr < 9.0), the two breed. canContinueToUse holds while the partner is
    // alive, in love, loveTime < 60 and not panicking; stop() clears partner and loveTime. Starting the goal is the tick it finds a partner, and
    // its first tick comes on the following tick, as GoalSelector.tick starts a goal without ticking it.
    bool seekPartner() {
        const auto continueToUse = [this](const Mob* p) {
            return p != nullptr && !p->dead() && p->love > 0 && m.breedLoveTime < kAnimalBreedLoveTicks && p->panic <= 0;
        };
        Mob* partner = m.breedPartner != 0 ? mobs.find(m.breedPartner) : nullptr;
        if (!continueToUse(partner)) {  // the running goal (if any) stops: partner = null, loveTime = 0
            m.breedPartner = 0;
            m.breedLoveTime = 0;
            if (m.love <= 0) return false;  // (canUse: the animal must be in love)
            partner = freePartner();
            if (partner == nullptr) return false;
            m.breedPartner = partner->id;  // start() — no tick yet
            return true;
        }
        lookAt(partner->x, partner->eyeY(), partner->z);
        walkToEntity(partner->x, partner->y, partner->z, m.trader ? 0.5f : 1.0f);
        if (++m.breedLoveTime >= kAnimalBreedLoveTicks / 2) {
            const double ddx = partner->x - m.x, ddy = partner->y - m.y, ddz = partner->z - m.z;
            if (ddx * ddx + ddy * ddy + ddz * ddz < kAnimalBreedDistance * kAnimalBreedDistance) {
                if (m.trader && partner->trader && !mobs.villagerHasSpareBed(m, in)) {
                    // VillagerMakeLove.tryToGiveBirth: no bed is free for the child, so both get the angry cloud (entity event 13) and there is no
                    // child. Both have eaten for it all the same (eatAndDigestFood), and the love is over.
                    m.trader->food -= 12;
                    partner->trader->food -= 12;
                    mobs.emitAround(m, "angry_villager", 5);
                    mobs.emitAround(*partner, "angry_villager", 5);
                    m.love = partner->love = 0;
                    m.breedPartner = 0;
                    m.breedLoveTime = 0;
                    return false;
                }
                mobs.breed(m, *partner);  // (the baby is made once every mob has thought: see Mobs::finishBirths)
            }
        }
        return true;
    }

    // FollowParentGoal: a baby walks after the nearest grown one of its kind within eight blocks, and stops once it is within three, so that it is not
    // left behind. With no grown one about it wanders like any animal.
    bool followParent() {
        const Mob* parent = nullptr;
        double best = 64.0;
        for (const Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species || other.baby()) continue;
            if (std::abs(other.y - m.y) > 4.0) continue;
            const double ddx = other.x - m.x, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddz * ddz;
            if (d2 < best) {
                best = d2;
                parent = &other;
            }
        }
        if (parent == nullptr) return false;
        if (best < 9.0) return false;  // (near enough: it can look about on its own)
        walkToEntity(parent->x, parent->y, parent->z, 1.0f);  // (FollowParentGoal: navigation.moveTo(parent, speedModifier))
        return true;
    }

    // FollowOwnerGoal: a tamed animal keeps near the player — it comes past ten blocks and is put beside them past twelve — and a wolf or a cat that ran
    // to the player's side turns its head to them as it stands there.
    bool followOwner() {
        if (distSq > kAnimalTeleportOwner * kAnimalTeleportOwner) {
            if (++m.teleportTimer >= 10) {  // (FollowOwnerGoal waits between its tries at the spot beside the player)
                m.teleportTimer = 0;
                teleportNear(in.player[0], in.player[1], in.player[2]);
            }
            return true;
        }
        m.teleportTimer = 0;
        if (distSq > kAnimalFollowOwner * kAnimalFollowOwner) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);  // (FollowOwnerGoal: navigation.moveTo(owner, speedModifier))
            return true;
        }
        if (distSq < 25.0) lookAt(in.player[0], in.playerEyeY, in.player[2]);
        return false;
    }

    // ---- the turtle (Turtle.registerGoals, in the game's priority order) ----
    // MoveToBlockGoal.findNearestBlock: rings of cells round the mob, nearest first, in the game's own order. The block tested is the one under
    // each cell (y - 1 from the feet), over the heights from `verticalStart` to `verticalRange` in the game's order (0, 1, -1 for the laying
    // search; -1 alone for the water search). The first that `accept` takes is the spot.
    template <typename Accept> bool turtleNearest(int range, int verticalStart, int verticalRange, Accept accept, std::array<int, 3>& found) const {
        const int mx = fl(m.x), my = fl(m.y), mz = fl(m.z);
        for (int y = verticalStart; y <= verticalRange; y = y > 0 ? -y : 1 - y) {
            for (int r = 0; r < range; ++r) {
                for (int x = 0; x <= r; x = x > 0 ? -x : 1 - x) {
                    for (int z = x < r && x > -r ? r : 0; z <= r; z = z > 0 ? -z : 1 - z) {
                        const int bx = mx + x, by = my + y - 1, bz = mz + z;
                        if (accept(bx, by, bz)) {
                            found = {bx, by, bz};
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    }
    [[nodiscard]] bool turtleSandAt(int x, int y, int z) const {  // TurtleEggBlock.isSand
        const std::string_view name = blockRegistry().type(level.block(x, y, z)).name;
        return name == "sand" || name == "red_sand";
    }
    [[nodiscard]] bool turtleWaterAt(int x, int y, int z) const { return std::string_view(blockRegistry().type(level.block(x, y, z)).name) == "water"; }
    [[nodiscard]] bool turtleAirAt(int x, int y, int z) const { return blockRegistry().isAir(level.block(x, y, z)); }
    // Turtle.homePos.closerToCenterThan(position, r): within r of the middle of its home block.
    [[nodiscard]] bool turtleHomeWithin(double r) const {
        const double dx = m.turtleHome[0] + 0.5 - m.x, dy = m.turtleHome[1] + 0.5 - m.y, dz = m.turtleHome[2] + 0.5 - m.z;
        return dx * dx + dy * dy + dz * dz < r * r;
    }
    // DefaultRandomPos.getPosTowards: a random place within `h` across and `v` up of the mob that lies in the cone of `angle` either side of the way
    // to (tx, tz). Ten tries; none in the cone gives false.
    bool turtleTowards(double tx, double tz, int h, int v, double angle, std::array<double, 3>& out) {
        double dx = tx - m.x, dz = tz - m.z;
        const double len = std::sqrt(dx * dx + dz * dz);
        if (len < 1.0e-6) return false;
        dx /= len;
        dz /= len;
        for (int i = 0; i < 10; ++i) {
            const double px = static_cast<double>(randomInt(2 * h + 1) - h), pz = static_cast<double>(randomInt(2 * h + 1) - h);
            const double py = static_cast<double>(randomInt(2 * v + 1) - v);
            const double pl = std::sqrt(px * px + pz * pz);
            if (pl < 1.0e-6 || (px * dx + pz * dz) / pl < std::cos(angle)) continue;
            out = {m.x + px, m.y + py, m.z + pz};
            return true;
        }
        return false;
    }
    // The turtle's goals, in the game's priority: its panic (0), its breeding and laying (1), the food held out to it (2), the water (3), going home (4)
    // and swimming about (7). Whatever does not take the tick falls to the passive brain, which looks about and strolls; a turtle in the water, going
    // home or carrying an egg does not stroll (TurtleRandomStrollGoal), so it stands and looks instead.
    bool turtleGoals() {
        // Turtle.aiStep: a laying turtle digs, and every fifth tick the sand under it breaks out (levelEvent 2001, the sand's own bits).
        const int fx = fl(m.x), fy = fl(m.y), fz = fl(m.z);
        if (m.layEggCounter >= 1 && m.layEggCounter % 5 == 0 && turtleSandAt(fx, fy - 1, fz) && mobs.host_.blockBreak) {
            mobs.host_.blockBreak(level.block(fx, fy - 1, fz), fx, fy, fz);
        }
        // TurtlePanicGoal: a fright runs for water within seven blocks, or else to a place five to eight blocks off, at 1.2.
        if (m.panic > 0) {
            --m.panic;
            if (m.pathIndex >= m.path.size()) {
                std::array<int, 3> water{};
                if (turtleNearest(7, 0, 1, [this](int x, int y, int z) { return turtleWaterAt(x, y, z); }, water)) {
                    walkTo(water[0] + 0.5, water[1], water[2] + 0.5, 1.2f);
                } else {
                    const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 5.0 + static_cast<double>(mobs.random()) * 3.0;
                    walkTo(m.x + std::cos(a) * r, m.y, m.z + std::sin(a) * r, 1.2f);
                }
            } else {
                follow();
            }
            lookAhead();
            return true;
        }
        // TurtleBreedGoal: a grown turtle with no egg breeds as the other animals do (Mobs::breed makes the egg).
        if (!m.turtleHasEgg && seekPartner()) return true;
        // TurtleLayEggGoal: carrying an egg within nine blocks of home, it goes to the sand and lays there.
        if (m.turtleHasEgg && turtleHomeWithin(9.0) && turtleLayEgg()) return true;
        if (tempted()) return true;  // TemptGoal: seagrass held out
        if (turtleGoToWater()) return true;
        if (turtleGoHome()) return true;
        if (turtleTravel()) return true;
        if (m.inWater || m.turtleHasEgg || m.goingHome) {  // (no stroll: it stands and looks about)
            lookAhead();
            return true;
        }
        return false;
    }

    // TurtleLayEggGoal: a MoveToBlockGoal to sand with air over it, within sixteen blocks, re-searched after 100 to 200 ticks (reducedTickDelay of
    // 200 + nextInt(200)). Reached (within one block of the air above the sand), it digs for 200 ticks (adjustedTickDelay(200) is not halved
    // here: MoveToBlockGoal updates every tick) and lays one to four eggs there, and is in love for 600 ticks after. Returns true while it runs.
    bool turtleLayEgg() {
        Mob::TurtleMove& g = m.turtleEgg;
        if (g.spot) {
            const std::array<int, 3> s = *g.spot;
            if (!turtleAirAt(s[0], s[1] + 1, s[2]) || !turtleSandAt(s[0], s[1], s[2]) || g.tries > 1200) g.spot.reset();  // (canContinueToUse)
        }
        if (!g.spot) {
            if (g.wait > 0) {
                --g.wait;
                return false;
            }
            g.wait = (200 + mobs.randomInt(200) + 1) / 2;
            std::array<int, 3> found{};
            if (!turtleNearest(16, 0, 1, [this](int x, int y, int z) { return turtleAirAt(x, y + 1, z) && turtleSandAt(x, y, z); }, found)) return false;
            g.spot = found;  // (start: moveMobToBlock, the tries counted from 0)
            g.tries = 0;
            walkTo(found[0] + 0.5, found[1] + 1.0, found[2] + 0.5, 1.0f);
            return true;
        }
        const std::array<int, 3> s = *g.spot;
        // MoveToBlockGoal.tick: the target is the air above the sand; it is re-pathed every forty ticks until reached.
        const double dx = s[0] + 0.5 - m.x, dy = s[1] + 1.5 - m.y, dz = s[2] + 0.5 - m.z;
        if (dx * dx + dy * dy + dz * dz >= 1.0) {
            if (++g.tries % 40 == 0) walkTo(s[0] + 0.5, s[1] + 1.0, s[2] + 0.5, 1.0f);
            return true;
        }
        --g.tries;
        stop();
        if (m.inWater) return true;  // (no digging in the water)
        if (m.layEggCounter < 1) {  // setLayingEgg(true): the clock starts at one
            m.layEggCounter = 1;
            return true;
        }
        if (m.layEggCounter > 200) {  // TurtleLayEggGoal.tick: the eggs are laid on the sand's top, one to four, and the turtle is in love for 600 ticks
            const int eggs = mobs.randomInt(4) + 1;
            if (const auto egg = blockRegistry().find("turtle_egg")) setBlock(s[0], s[1] + 1, s[2], blockRegistry().with(*egg, "eggs", std::to_string(eggs)));
            sound("entity.turtle.lay_egg", 0.3f, 0.9f + random() * 0.2f);
            m.turtleHasEgg = false;
            m.layEggCounter = 0;
            m.love = 600;
            g.spot.reset();
            return true;
        }
        ++m.layEggCounter;
        return true;
    }

    // TurtleGoToWaterGoal: a baby that is not in the water, or a grown turtle that is not going home, has no egg and is not in the water, walks to the
    // water: a MoveToBlockGoal for water two blocks under its feet, within twenty-four blocks, re-pathed every 160 ticks and given up after 1200.
    // A baby walks at 2.0.
    bool turtleGoToWater() {
        Mob::TurtleMove& g = m.turtleWater;
        if (m.inWater) {  // (canContinueToUse: no longer needed once it is in the water)
            g.spot.reset();
            return false;
        }
        const float speed = m.baby() ? 2.0f : 1.0f;
        if (g.spot) {
            const std::array<int, 3> s = *g.spot;
            if (!turtleWaterAt(s[0], s[1], s[2]) || g.tries > 1200) g.spot.reset();
        }
        if (!g.spot) {
            if (!m.baby() && (m.goingHome || m.turtleHasEgg)) return false;  // (canUse: a grown turtle only when it may)
            if (g.wait > 0) {
                --g.wait;
                return false;
            }
            g.wait = (200 + mobs.randomInt(200) + 1) / 2;
            std::array<int, 3> found{};
            if (!turtleNearest(24, -1, 1, [this](int x, int y, int z) { return turtleWaterAt(x, y, z); }, found)) return false;
            g.spot = found;
            g.tries = 0;
            walkTo(found[0] + 0.5, found[1] + 1.0, found[2] + 0.5, speed);
            return true;
        }
        const std::array<int, 3> s = *g.spot;
        const double dx = s[0] + 0.5 - m.x, dy = s[1] + 1.5 - m.y, dz = s[2] + 0.5 - m.z;
        if (dx * dx + dy * dy + dz * dz >= 1.0) {
            if (++g.tries % 160 == 0) walkTo(s[0] + 0.5, s[1] + 1.0, s[2] + 0.5, speed);
            return true;
        }
        --g.tries;
        stop();
        return true;
    }

    // TurtleGoHomeGoal: a turtle with an egg goes home at once; a grown one that has strayed sixty-four blocks from home goes about one tick in
    // 350 (reducedTickDelay(700)). It stops within seven blocks of home, when it cannot find a way on, or after 300 ticks within sixteen of home
    // without getting there (adjustedTickDelay(600)). On its way it walks to a random place towards home, from its own cone (getPosTowards).
    bool turtleGoHome() {
        Mob::TurtleMove& g = m.turtleHomeMove;
        if (m.baby()) {
            m.goingHome = false;
            return false;
        }
        if (!m.goingHome) {
            if (!m.turtleHasEgg && (mobs.randomInt(350) != 0 || turtleHomeWithin(64.0))) return false;
            m.goingHome = true;  // start(): stuck cleared, the tries counted from 0
            g.stuck = false;
            g.tries = 0;
        }
        if (turtleHomeWithin(7.0) || g.stuck || g.tries > 300) {  // canContinueToUse
            m.goingHome = false;
            return false;
        }
        const double hx = m.turtleHome[0] + 0.5, hy = m.turtleHome[1] + 0.5, hz = m.turtleHome[2] + 0.5;
        const bool closeToHome = turtleHomeWithin(16.0);
        if (closeToHome) ++g.tries;
        if (m.pathIndex < m.path.size()) return true;  // (navigation not done: it keeps on)
        std::array<double, 3> next{};
        bool found = turtleTowards(hx, hz, 16, 3, kPi / 10.0, next) || turtleTowards(hx, hz, 8, 7, kPi / 2.0, next);
        if (found && !closeToHome && !turtleWaterAt(fl(next[0]), fl(next[1]), fl(next[2]))) found = turtleTowards(hx, hz, 16, 5, kPi / 2.0, next);
        if (!found) {
            g.stuck = true;
            return true;
        }
        walkTo(next[0], next[1], next[2], 1.0f);
        return true;
    }

    // TurtleTravelGoal: a turtle in the water that is not going home and has no egg picks a place up to 512 blocks off (four blocks up or down, and
    // level with the sea, 63, when that is not so) and swims towards it a step at a time. It stops when the way is gone, and when it leaves the water.
    bool turtleTravel() {
        if (!m.inWater || m.goingHome || m.turtleHasEgg) {
            m.travelPos.reset();
            return false;
        }
        if (!m.travelPos) {
            const int xt = mobs.randomInt(1025) - 512;
            int yt = mobs.randomInt(9) - 4;
            const int zt = mobs.randomInt(1025) - 512;
            if (yt + fl(m.y) > 63 - 1) yt = 0;  // (TurtleTravelGoal.start: the sea level less one)
            m.travelPos = std::array<int, 3>{fl(m.x) + xt, fl(m.y) + yt, fl(m.z) + zt};
        }
        if (m.pathIndex < m.path.size()) return true;
        const std::array<int, 3> t = *m.travelPos;
        std::array<double, 3> next{};
        bool found = turtleTowards(t[0] + 0.5, t[2] + 0.5, 16, 3, kPi / 10.0, next) || turtleTowards(t[0] + 0.5, t[2] + 0.5, 8, 7, kPi / 2.0, next);
        if (found && !level.isLoaded(fl(next[0]), fl(next[2]))) found = false;  // (hasChunksAt: the chunks the swim would reach)
        if (!found) {
            m.travelPos.reset();
            return true;
        }
        walkTo(next[0], next[1], next[2], 1.0f);
        return true;
    }

    // ---- passive ----
    // The speed modifier of a passive creature's random stroll and of its panic. The animals' RandomStrollGoal walks at 1.0 and their PanicGoal at 1.4, but the two villagers
    // do not use those goals: a villager's brain hands every package 0.5 (VillagerGoalPackages), so it strolls at 0.5 (VillageBoundRandomStroll.create(f)) and runs from
    // danger at 0.75 (the panic package's f * 1.5); a wandering trader strolls at 0.35 (WaterAvoidingRandomStrollGoal(this, 0.35)) and runs at 0.5 (PanicGoal(this, 0.5)
    // and its AvoidEntityGoals at 0.5). With the square of the movement speed attribute (Mob.setSpeed makes the forward input the speed too) the villager's rounds are
    // 2.7 blocks a second and its panic 6.1, while the trader's are 2.6 and 5.3.
    float strollSpeed() const {
        const std::string_view id = sp().id;
        return id == "villager" ? 0.5f : id == "wandering_trader" ? 0.35f : 1.0f;
    }
    float panicSpeed() const {
        const std::string_view id = sp().id;
        return id == "villager" ? 0.75f : id == "wandering_trader" ? 0.5f : 1.4f;
    }
    void passive() {
        if (m.sitting) {  // (a tamed animal that was told to sit stays where it is)
            stop();
            lookAhead();
            return;
        }
        if (m.panic > 0) {
            --m.panic;
            if (m.pathIndex >= m.path.size()) {  // away: a point five to seven blocks off in a random direction
                const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 5.0 + static_cast<double>(mobs.random()) * 3.0;
                walkTo(m.x + std::cos(a) * r, m.y, m.z + std::sin(a) * r, panicSpeed());
            } else {
                follow();
            }
            lookAhead();
            return;
        }
        // WanderingTrader.WanderToPositionGoal (priority 2: under the trader's fights and trades, over its stroll): while its wander target is more than two
        // blocks off (the target's centre against the trader's feet, isTooFarAway) it walks there at 0.35, ten blocks at a time when the target is beyond
        // ten. Getting within two blocks stops the goal, and stop() clears the target.
        bool wants = false;
        if (std::string_view(sp().id) == "wandering_trader") {
            if (m.wanderTarget) {
                const double wx = (*m.wanderTarget)[0], wy = (*m.wanderTarget)[1], wz = (*m.wanderTarget)[2];
                const double cx = wx + 0.5 - m.x, cy = wy + 0.5 - m.y, cz = wz + 0.5 - m.z;
                wants = cx * cx + cy * cy + cz * cz >= 4.0;
                if (wants && m.pathIndex >= m.path.size()) {
                    if (cx * cx + cy * cy + cz * cz >= 100.0) {
                        const double dx = wx - m.x, dy = wy - m.y, dz = wz - m.z;
                        const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
                        walkTo(m.x + dx / d * 10.0, m.y + dy / d * 10.0, m.z + dz / d * 10.0, 0.35f);
                    } else {
                        walkTo(wx, wy, wz, 0.35f);
                    }
                }
            }
            if (m.wanderRunning && !wants) {  // (Goal.stop: setWanderTarget(null) and the navigation stops)
                m.wanderTarget.reset();
                stop();
            }
            m.wanderRunning = wants;
        }
        if (animalGoals()) return;
        if (m.pathIndex < m.path.size()) {
            follow();
        } else if (!wants && mobs.randomInt(120) == 0) {  // (a running WanderToPositionGoal holds the MOVE flag: the stroll waits)
            // RandomStrollGoal / VillageBoundRandomStroll: now and then one random place within ten blocks, walked at the species' stroll speed.
            const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
            if (level.isLoaded(tx, tz)) walkTo(tx, m.y, tz, strollSpeed());
        }
        if (distSq < 36.0 && in.playerTargetable && mobs.randomInt(50) < 3) m.flyTimer = 40;  // LookAtPlayerGoal: it looks for two seconds
        if (m.flyTimer > 0) {
            --m.flyTimer;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else {
            lookAhead();
        }
        // Chicken.aiStep: a chick, and a chicken carrying a zombie (isChickenJockey), does not count down its egg time at all.
        if (has(kMobLaysEggs) && !m.baby() && !m.jockeyed && --m.eggTimer <= 0) {
            m.eggTimer = 6000 + mobs.randomInt(6000);
            if (mobs.host_.sound) mobs.host_.sound("entity.chicken.egg", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
            // gameplay/chicken_lay: the egg's colour is the chicken's variant (temperate egg, warm brown_egg, cold blue_egg).
            if (mobs.host_.dropItem && mobs.host_.rollTable) {
                for (const ItemStack& stack : mobs.host_.rollTable("gameplay/chicken_lay", mobLootOf(m, false, nullptr))) mobs.host_.dropItem(stack, m.x, m.y + 0.1, m.z);
            }
        }
    }

    // EnderMan.isBeingStaredBy (isLookingAtMe with the 0.025 cone and a line of sight): the player's view is on its head.
    bool beingStared() {
        const double ddx = m.x - in.player[0], ddy = m.eyeY() - in.playerEyeY, ddz = m.z - in.player[2];
        const double length = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
        if (length < 1.0e-6) return false;
        const double yawRad = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees), pitchRad = static_cast<double>(in.playerPitch) / static_cast<double>(kDegrees);
        const double lx = -std::sin(yawRad) * std::cos(pitchRad), ly = -std::sin(pitchRad), lz = std::cos(yawRad) * std::cos(pitchRad);
        const double dot = (lx * ddx + ly * ddy + lz * ddz) / length;
        return dot > 1.0 - 0.025 / length && canSeePlayer();
    }

    // ---- who it hunts ----
    bool wantsPlayer() {
        if (!in.playerTargetable || in.difficulty == 0) return false;
        // TargetingConditions.test (testInvisible): the range is the follow range times the player's visibility, and at least two blocks.
        const double reach = std::max(static_cast<double>(sp().follow) * in.playerVisibility, 2.0);
        if (distSq > reach * reach) return false;
        if (m.angry > 0) return true;
        // PiglinAi.isWearingSafeArmor: a grown piglin goes for a player with no gold on them.
        if (std::string_view(sp().id) == "piglin") return !in.playerWearsGold && !m.baby() && distSq < 256.0 && (m.target != 0 || canSeePlayer());
        if (has(kMobAngryWhenLookedAt)) {
            if (!beingStared()) return false;
            if (mobs.host_.sound) mobs.host_.sound("entity.enderman.stare", m.x, m.eyeY(), m.z, 2.5f, 1.0f, true);
            m.angry = 600;
            return true;
        }
        // PolarBear's PolarBearAttackPlayersGoal: a grown one with a cub beside it goes for a player who comes within eight blocks.
        if (std::string_view(sp().id) == "polar_bear" && !m.baby() && distSq < 64.0 &&
            std::any_of(mobs.mobs_.begin(), mobs.mobs_.end(), [&](const Mob& o) { return o.species == m.species && o.baby() && std::abs(o.x - m.x) < 8.0 && std::abs(o.z - m.z) < 8.0; })) {
            return true;
        }
        if (has(kMobAngryWhenHurt)) return false;
        if (has(kMobNeutralInDaylight)) {  // a spider only hunts where it is dim (or once it was hit)
            int sky = 0, block = 0;
            if (mobs.host_.light) mobs.host_.light(fl(m.x), fl(m.y + 0.5), fl(m.z), sky, block);
            const float brightness = static_cast<float>(std::max(block, static_cast<int>(std::max(0.0f, static_cast<float>(sky) - in.darkSteps)))) / 15.0f;
            if (brightness > 0.5f && mobs.randomInt(100) != 0) return false;
        }
        return m.target != 0 || canSeePlayer();
    }

    // Llama's RangedAttackGoal: it closes to where it can see, spits after two seconds and lets the matter drop (Llama.didSpit).
    void spitter(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 20.0 || !sees) walkToEntity(in.player[0], in.player[1], in.player[2], 1.25f);
        else stop();
        if (m.shootCooldown <= 0) m.shootCooldown = 40;
        if (--m.shootCooldown > 0 || dist > 20.0 || !sees) return;
        // Llama.spit: at a third of the player's height, a fifth of the distance higher, 1.5 a tick with a scatter of 10.
        // LlamaSpit's constructor: it starts half a block and a half of its width (plus one) out to the side of the body it is spat from, at the eye less
        // 0.1: (x - (width + 1) / 2 sin(yBodyRot), eyeY - 0.1, z + (width + 1) / 2 cos(yBodyRot)). The aim is still taken from the llama itself.
        const double sy = m.eyeY() - 0.1;
        const double side = (static_cast<double>(m.width) + 1.0) * 0.5, body = static_cast<double>(m.yaw) * kPi / 180.0;
        const double startX = m.x - side * std::sin(body), startZ = m.z + side * std::cos(body);
        const double aimX = in.player[0] - m.x, aimZ = in.player[2] - m.z;
        const double aimY = in.player[1] + static_cast<double>(in.playerHeight) / 3.0 - sy + std::sqrt(aimX * aimX + aimZ * aimZ) * 0.2;
        const double length = std::max(1.0e-6, std::sqrt(aimX * aimX + aimY * aimY + aimZ * aimZ));
        const auto spread = [this] { return (static_cast<double>(mobs.random()) - static_cast<double>(mobs.random())) * 0.0172275 * 10.0; };
        mobs.shoot(Projectile::Kind::Spit, startX, sy, startZ, (aimX / length + spread()) * 1.5, (aimY / length + spread()) * 1.5, (aimZ / length + spread()) * 1.5, 1.0f, m.id);
        sound("entity.llama.spit", 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f);
        m.angry = 0;
        m.target = 0;
    }

    // DrownedTridentAttackGoal: a drowned holding a trident keeps within ten blocks and throws it every two seconds, and never strikes with it.
    void thrower(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 10.0 || !sees) walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);
        else {
            stop();
            turnBody(yawTo(dx, dz), 30.0f);
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (!sees || dist > 10.0 || m.shootCooldown > 0) return;
        m.shootCooldown = 40;
        // Drowned.performRangedAttack: aimed as a skeleton's arrow is, 1.6 a tick, with a scatter of 14 less four a difficulty.
        const double sy = m.eyeY() - 0.1;
        const double aimX = in.player[0] - m.x, aimZ = in.player[2] - m.z;
        const double aimY = in.player[1] + static_cast<double>(in.playerHeight) / 3.0 - sy + std::sqrt(aimX * aimX + aimZ * aimZ) * 0.2;
        const double length = std::max(1.0e-6, std::sqrt(aimX * aimX + aimY * aimY + aimZ * aimZ));
        const double scatter = 0.0172275 * static_cast<double>(14 - in.difficulty * 4);
        const auto spread = [this, scatter] { return (static_cast<double>(mobs.random()) - static_cast<double>(mobs.random())) * scatter; };
        mobs.shoot(Projectile::Kind::Trident, m.x, sy, m.z, (aimX / length + spread()) * 1.6, (aimY / length + spread()) * 1.6, (aimZ / length + spread()) * 1.6, 8.0f, m.id);
        sound("entity.drowned.shoot", 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f));
    }

    // ---- llama caravans ----
    // Llama.getCaravanHead: the llama this one walks behind, or null when that llama is gone.
    Mob* caravanHeadOf(const Mob& llama) { return llama.caravanHead != 0 ? mobs.find(llama.caravanHead) : nullptr; }

    // LlamaFollowCaravanGoal.firstIsLeashed: a lead somewhere up the chain, eight links at most.
    bool firstIsLeashed(const Mob& current, int counter) {
        if (counter > 8) return false;
        Mob* head = caravanHeadOf(current);
        if (head == nullptr) return false;
        return head->leashed ? true : firstIsLeashed(*head, counter + 1);
    }

    // Llama.leaveCaravan: the head forgets its tail, and this llama forgets its head.
    void leaveCaravan() {
        if (Mob* head = caravanHeadOf(m); head != nullptr) head->caravanTail = 0;
        m.caravanHead = 0;
    }

    // LlamaFollowCaravanGoal.canContinueToUse, for a llama already in a caravan: the head is alive and a lead is up the chain. Past 26 blocks the
    // pace rises by a fifth each time (to 3 at most); after that the goal gives up once its check counter has run out.
    bool caravanContinues() {
        Mob* head = caravanHeadOf(m);
        if (head == nullptr || head->dead() || !firstIsLeashed(m, 0)) return false;
        const double hx = head->x - m.x, hy = head->y - m.y, hz = head->z - m.z;
        if (hx * hx + hy * hy + hz * hz > 676.0) {
            if (m.caravanSpeed <= 3.0f) {
                m.caravanSpeed *= 1.2f;
                m.caravanCheck = 20;  // (Goal.reducedTickDelay(40))
                return true;
            }
            if (m.caravanCheck == 0) return false;
        }
        if (m.caravanCheck > 0) --m.caravanCheck;
        return true;
    }

    // LlamaFollowCaravanGoal.tick: walk to a point two blocks short of the head along the line to it (nothing when a fence holds this llama).
    void caravanStep() {
        Mob* head = caravanHeadOf(m);
        if (head == nullptr || m.tied) return;
        const double hx = head->x - m.x, hy = head->y - m.y, hz = head->z - m.z;
        const double distance = std::sqrt(hx * hx + hy * hy + hz * hz);
        double dx2 = 0.0, dy2 = 0.0, dz2 = 0.0;
        if (distance >= 1.0e-4) {  // (Vec3.normalize gives zero for a vector this short)
            const double scale = std::max(distance - 2.0, 0.0) / distance;
            dx2 = hx * scale;
            dy2 = hy * scale;
            dz2 = hz * scale;
        }
        walkTo(m.x + dx2, m.y + dy2, m.z + dz2, m.caravanSpeed);
    }

    // LlamaFollowCaravanGoal (Llama.registerGoals, priority 2: under the llama's own fight, over its wandering). A llama on no lead joins the
    // nearest llama that walks in a caravan with no tail yet, or else the nearest one on a lead, when it is two blocks or more away.
    bool llamaCaravan() {
        if (m.caravanHead != 0) {
            if (!caravanContinues()) {
                leaveCaravan();
                m.caravanSpeed = 2.1f;
                return false;
            }
            caravanStep();
            return true;
        }
        if (m.leashed) return false;
        // (the game's box is the llama's, inflated by nine across and four up; the llamas' own widths are counted in)
        const auto inBox = [this](const Mob& other) {
            return std::abs(other.x - m.x) <= 9.45 && std::abs(other.z - m.z) <= 9.45 && std::abs(other.y - m.y) <= 5.9;
        };
        const auto isLlama = [](const Mob& other) { const std::string_view s = other.species->id; return s == "llama" || s == "trader_llama"; };
        Mob* closest = nullptr;
        double closestDistSq = std::numeric_limits<double>::max();
        const auto consider = [&](bool onLead) {
            for (Mob& other : mobs.mobs()) {
                if (other.id == m.id || other.dead() || !isLlama(other) || !inBox(other)) continue;
                if (onLead ? !other.leashed : !(other.caravanHead != 0 && other.caravanTail == 0)) continue;
                if (onLead && other.caravanTail != 0) continue;
                const double ox = other.x - m.x, oy = other.y - m.y, oz = other.z - m.z;
                const double d = ox * ox + oy * oy + oz * oz;
                if (!(d > closestDistSq)) {
                    closestDistSq = d;
                    closest = &other;
                }
            }
        };
        consider(false);
        if (closest == nullptr) consider(true);
        if (closest == nullptr || closestDistSq < 4.0) return false;
        if (!closest->leashed && !firstIsLeashed(*closest, 1)) return false;
        m.caravanHead = closest->id;
        closest->caravanTail = m.id;
        caravanStep();
        return true;
    }

    // ---- hostile and neutral ----
    void hostile() {
        const bool wants = wantsPlayer();
        if (wants) {
            m.target = 1;
            m.unseen = 0;
        } else if (m.target != 0) {
            if (distSq > static_cast<double>(sp().follow) * static_cast<double>(sp().follow) * 1.2 || !in.playerTargetable || ++m.unseen > 60) m.target = 0;
        }
        if (m.angry > 0) --m.angry;
        if (m.target == 0) {
            if (has(kMobCreeper)) m.fuseDir = -1;
            if (m.meleeRunning) {  // (MeleeAttackGoal.stop: the goal is no longer running, so its navigation stops)
                stop();
                m.meleeRunning = false;
            }
            if (std::string_view(sp().id) == "llama" || std::string_view(sp().id) == "trader_llama") {
                if (llamaCaravan()) return;  // (Llama.registerGoals: LlamaFollowCaravanGoal comes before the wandering)
            }
            if (animalGoals()) return;  // (a wolf or a llama in love, a tamed one that sits: it does not wander)
            wander();
            return;
        }
        const double dist = std::sqrt(distSq);
        const auto face = [&] { lookAt(in.player[0], in.playerEyeY, in.player[2]); };
        if (has(kMobCreeper)) { face(); return creeper(dist); }
        if (std::string_view(sp().id) == "illusioner") {  // (SpellcasterIllager: a prepared spell stops it where it stands, before its bow)
            face();
            if (illusioner(dist)) return;
        }
        if (has(kMobArcher)) { face(); return archer(dist); }
        if (has(kMobFireballs)) { face(); return; }  // (the flying brains steer themselves)
        if (has(kMobFangs)) { face(); caster(dist); }
        if (std::string_view(sp().id) == "llama") { face(); return spitter(dist); }
        if (std::string_view(sp().id) == "drowned" && !m.equipment[kMobHand].isEmpty() && m.equipment[kMobHand].type().name == "trident") { face(); return thrower(dist); }
        // Melee: MeleeAttackGoal (ZombieAttackGoal and the rest), followingTargetEvenIfNotSeen false. What it holds adds to the blow: the
        // weapon's own attack damage, as the game's ATTACK_DAMAGE attribute adds the item's modifier to the mob's base. When the goal is not
        // running the lower-priority goals would have the tick (RandomStrollGoal and the look goals), so it wanders instead.
        bool attack = false;
        const bool melee = meleeGoal(in.player[0], in.player[1], in.player[2], in.playerEyeY, static_cast<double>(in.playerWidth), static_cast<double>(in.playerHeight), 0,
                                     canSeePlayer(), false, 1.0f, attack);
        if (!melee) {
            if (has(kMobLeaps) && m.onGround && dist > 2.0 && dist < 4.0 && std::abs(dy) < 1.5 && mobs.randomInt(10) == 0) {  // LeapAtTargetGoal
                m.vx += dx / dist * 0.4 + m.vx * 0.2;
                m.vz += dz / dist * 0.4 + m.vz * 0.2;
                m.vy = 0.4;
            }
            if (has(kMobTeleports)) enderman(dist);
            wander();
            return;
        }
        if (attack) {
            resetAttackCooldown();
            const ItemStack& held = m.equipment[kMobHand];
            // Mob.doHurtTarget: EnchantmentHelper.modifyDamage on the weapon against the target (a player, who is no smite or arthropod
            // kind: only the sharpness-like damage of the data counts), added to the weapon's own attack damage.
            const float weapon = held.isEmpty() ? 0.0f
                                                : held.type().attackDamageBonus +
                                                      (mobs.enchantments_ != nullptr && !held.enchantments.empty() ? enchantmentAttackBonus(held, "player", *mobs.enchantments_) : 0.0f);
            // (HoglinBase.throwTarget: a hoglin's blow throws far harder than a fist.)
            const float shove = std::string_view(sp().id) == "hoglin" ? 1.2f : 0.4f;
            const bool blocked = shielded();  // (asked first: the blow may break the shield)
            // AbstractCubeMob.dealDamage: a slime or magma cube of size one is tiny and does no harm (isTiny); a bigger one hits for its size (Slime.setSize
            // sets ATTACK_DAMAGE to it), and a magma cube two more (MagmaCube.getAttackDamage).
            const bool cube = std::string_view(sp().id) == "slime" || std::string_view(sp().id) == "magma_cube";
            const float cubeBlow = static_cast<float>(m.size) + (std::string_view(sp().id) == "magma_cube" ? 2.0f : 0.0f);
            // Hoglin.ageBoundaryReached: a baby's ATTACK_DAMAGE is 0.5 (an adult's is 6).
            const float blow = cube ? cubeBlow : (std::string_view(sp().id) == "hoglin" && m.baby()) ? 0.5f : sp().attack;
            // MobEffects.STRENGTH on a mob: its attack damage gets 3 for each level (effectAttackDamageBonus, as a player's does). A spider that
            // came with the effect from Hard's roll (Spider.finalizeSpawn) hits harder for as long as it lives.
            float strength = 0.0f;
            for (const Mob::Effect& e : m.effects) {
                if (e.id == "strength") strength += 3.0f * static_cast<float>(e.amplifier + 1);
            }
            if (mobs.host_.hurtPlayer && (!cube || m.size > 1)) mobs.host_.hurtPlayer(scaleForDifficulty((std::string_view(sp().id) == "iron_golem" ? 7.5f + mobs.random() * 14.0f : blow) + weapon + strength, in.difficulty), m.x, m.z, shove);
            // EnchantmentHelper.doPostAttackEffects: a weapon with fire aspect sets the player it hit alight (4 seconds a level, the data's ignite).
            if (mobs.host_.burnPlayer && !blocked && mobs.enchantments_ != nullptr && !held.enchantments.empty()) {
                const float igniteSeconds = enchantmentIgniteSeconds(held, *mobs.enchantments_);
                if (igniteSeconds > 0.0f) mobs.host_.burnPlayer(static_cast<int>(igniteSeconds * 20.0f));
            }
            // Warden.doHurtTarget broadcasts entity event 4, which starts the attack animation (handleEntityEvent: the roar stops)
            if (std::string_view(sp().id) == "warden") m.animStart[kAnimWardenAttack] = m.age;
            // doHurtTarget's extras: CaveSpider's poison (7 s on Normal, 15 s on Hard), Husk's hunger, WitherSkeleton's wither, and the flames a
            // burning zombie passes on (Zombie.doHurtTarget).
            const std::string_view who = sp().id;
            // Husk.doHurtTarget and Zombie.doHurtTarget take the regional effective difficulty of the place the mob stands in, not the world's.
            const float regional = mobs.difficultyAt(m.x, m.z).effectiveDifficulty();
            if (!blocked) {
                if (who == "cave_spider" && in.difficulty >= 2) effectPlayer("poison", in.difficulty >= 3 ? 300 : 140, 0);
                if (who == "husk" && held.isEmpty()) effectPlayer("hunger", 140 * static_cast<int>(regional), 0);
                if (who == "wither_skeleton") effectPlayer("wither", 200, 0);
                if (who == "zombie" && held.isEmpty() && m.burn > 0 && mobs.random() < regional * 0.3f && mobs.host_.burnPlayer) mobs.host_.burnPlayer(40 * static_cast<int>(regional));
            }
        }
        if (has(kMobLeaps) && m.onGround && dist > 2.0 && dist < 4.0 && std::abs(dy) < 1.5 && mobs.randomInt(10) == 0) {  // LeapAtTargetGoal
            m.vx += dx / dist * 0.4 + m.vx * 0.2;
            m.vz += dz / dist * 0.4 + m.vz * 0.2;
            m.vy = 0.4;
        }
        if (has(kMobTeleports)) enderman(dist);
    }

    void wander() override {
        // PathfindToRaidGoal: a raider with no one to fight makes for the village, some way at a time.
        if (m.raidHome && m.pathIndex >= m.path.size() && mobs.randomInt(20) == 0) {
            const double rx = (*m.raidHome)[0] + 0.5 - m.x, rz = (*m.raidHome)[2] + 0.5 - m.z;
            if (const double far = std::sqrt(rx * rx + rz * rz); far > 12.0) {
                const double step = std::min(far, 16.0) / far;
                const int tx = fl(m.x + rx * step), tz = fl(m.z + rz * step);
                if (level.isLoaded(tx, tz)) walkTo(tx, m.y, tz, 1.0f);
            }
        }
        if (m.pathIndex < m.path.size()) {
            follow();
        } else if (!m.raidHome && mobs.randomInt(120) == 0) {  // (RandomStrollGoal, at 0.8)
            const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
            if (level.isLoaded(tx, tz)) walkTo(tx, m.y, tz, 0.8f);
        }
        // LookAtPlayerGoal: a hostile one that is not hunting still turns its head to a player within eight blocks for two seconds.
        if (distSq < 64.0 && in.playerTargetable && mobs.randomInt(50) < 3) m.flyTimer = 40;
        if (m.flyTimer > 0) {
            --m.flyTimer;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else {
            lookAhead();
        }
    }

    void creeper(double dist) {
        // Swell.Goal: within three blocks (or already swelling and within seven, in sight) it swells, otherwise it calms.
        const bool swell = dist < 3.0 || (m.fuse > 0 && dist < 7.0 && canSeePlayer());
        const int before = m.fuseDir;
        m.fuseDir = swell ? 1 : -1;
        if (swell) {
            stop();  // (Swell.Goal holds MOVE: the navigation is stopped while it swells)
            if (before < 0 && mobs.host_.sound) mobs.host_.sound("entity.creeper.primed", m.x, m.y, m.z, 1.0f, 0.5f, true);
        } else {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);
        }
    }

    // Illusioner's spells (SpellcasterIllager.SpellcasterUseSpellGoal): a spell is prepared for 20 ticks, standing still, then cast. The mirror
    // (IllusionerMirrorSpellGoal) makes it invisible for 1200 ticks, 340 ticks after the last one, and only while it is not. The blindness
    // (IllusionerBlindnessSpellGoal) blinds its target for 400 ticks, 180 ticks after the last one, on Hard only (the regional effective
    // difficulty above 2), and not again on the target it blinded last. Returns true while a spell is being prepared.
    bool illusioner(double dist) {
        if (m.mirrorNext > 0) --m.mirrorNext;
        if (m.blindNext > 0) --m.blindNext;
        if (m.spellWarmup > 0) {
            stop();
            if (--m.spellWarmup == 0) {
                if (m.spellKind == 1) {
                    m.effects.push_back({"invisibility", 1200, 0});
                    sound("entity.illusioner.cast_spell", 1.0f, 1.0f);
                } else if (m.spellKind == 2) {
                    effectPlayer("blindness", 400, 0);
                    sound("entity.illusioner.cast_spell", 1.0f, 1.0f);
                }
                m.spellKind = 0;
            }
            return true;
        }
        if (dist > 18.0) return false;  // (FOLLOW_RANGE: the target is out of its reach)
        const bool regionalHard = mobs.difficultyAt(m.x, m.z).effectiveDifficulty() > 2.0f;
        if (m.mirrorNext <= 0 && !hasEffectId(m.effects, "invisibility")) {
            m.spellKind = 1;
            m.spellWarmup = 20;
            m.mirrorNext = 340;
            sound("entity.illusioner.prepare_mirror", 1.0f, 1.0f);
            stop();
            return true;
        }
        if (m.blindNext <= 0 && regionalHard && m.blindLastTarget != -1) {
            m.spellKind = 2;
            m.spellWarmup = 20;
            m.blindNext = 180;
            m.blindLastTarget = -1;
            sound("entity.illusioner.prepare_blindness", 1.0f, 1.0f);
            stop();
            return true;
        }
        return false;
    }

    void archer(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 14.0 || !sees) {
            walkToEntity(in.player[0], in.player[1], in.player[2], 1.0f);
        } else {
            stop();
            turnBody(yawTo(dx, dz), 30.0f);
            if (dist < 5.0 && m.onGround) {  // too close: back off
                m.moveSpeed = 0.6f;
                m.yaw = yawTo(-dx, -dz);
            }
        }
        // A pillager has a crossbow, not a bow, and keeps its own timing: an arrow a second.
        if (std::string_view(sp().id) == "pillager") {
            if (m.shootCooldown > 0) --m.shootCooldown;
            if (sees && dist < 15.0 && m.shootCooldown <= 0) {
                m.shootCooldown = 20;
                loose();
            }
            return;
        }
        // RangedBowAttackGoal.tick: the bow is drawn while the target is in sight and the interval has run out, and the arrow leaves once the draw has taken
        // twenty ticks (BowItem.getPowerForTime(20) is full power). The interval runs down only while the bow is not drawn.
        if (m.bowDraw >= 0) {
            if (sees && ++m.bowDraw >= 20) {
                m.bowDraw = -1;
                m.shootCooldown = bowInterval();
                loose();
            }
        } else if (m.shootCooldown > 0) {
            --m.shootCooldown;
        } else if (sees && dist < 15.0) {
            m.bowDraw = 0;  // (LivingEntity.startUsingItem)
        }
    }

    // RangedBowAttackGoal's attackIntervalMin, as each archer sets it: AbstractSkeleton 40 (20 on hard), Bogged and Parched 70 (50 on hard), and an
    // Illusioner 20 on every difficulty.
    [[nodiscard]] int bowInterval() const {
        const bool hard = in.difficulty == 3;
        const std::string_view id = sp().id;
        if (id == "illusioner") return 20;
        if (id == "bogged" || id == "parched") return hard ? 50 : 70;
        return hard ? 20 : 40;
    }

    // The arrow of an archer's shot (AbstractSkeleton.performRangedAttack: 1.6 blocks a tick, the game's inaccuracy for the difficulty, aimed a fifth of the
    // horizontal distance high).
    void loose() {
        const double ax = in.player[0] - m.x, az = in.player[2] - m.z;
        const double ay = (in.playerEyeY - 0.2) - (m.eyeY() - 0.1);
        const double horizontal = std::sqrt(ax * ax + az * az);
        const double inaccuracy = static_cast<double>(14 - in.difficulty * 4);
        const double dirY = ay + horizontal * 0.2;
        const double len = std::sqrt(ax * ax + dirY * dirY + az * az);
        const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15; };
        const double speed = 1.6;
        mobs.shoot(Projectile::Kind::Arrow, m.x, m.eyeY() - 0.1, m.z, (ax / len + gauss() * 0.0075 * inaccuracy) * speed, (dirY / len + gauss() * 0.0075 * inaccuracy) * speed,
                   (az / len + gauss() * 0.0075 * inaccuracy) * speed, 2.0f, m.id);
        // The bow's enchantments on the arrow (AbstractSkeleton.getArrow, the arrow's post-enchant modifiers): power adds to its damage, punch is
        // its knockback, flame sets what it hits alight (the same data the player's arrows read).
        if (mobs.enchantments_ != nullptr && !m.equipment[kMobHand].enchantments.empty()) {
            const ItemStack& bow = m.equipment[kMobHand];
            Projectile& arrow = mobs.shots_.back();
            arrow.damage += enchantmentAttackBonus(bow, std::string_view(), *mobs.enchantments_);
            arrow.knockback = enchantmentEffectValue(bow, "minecraft:knockback", *mobs.enchantments_);
            arrow.flame = enchantmentLevel(bow, "minecraft:flame") > 0;
        }
        // Stray.getArrow, Bogged.getArrow and Parched.getArrow: tipped with slowness (30 s), poison (5 s) or weakness (30 s).
        if (std::string_view(sp().id) == "stray") mobs.shots_.back().effects.push_back({"slowness", 600, 0, true, 1.0f});
        if (std::string_view(sp().id) == "bogged") mobs.shots_.back().effects.push_back({"poison", 100, 0, true, 1.0f});
        if (std::string_view(sp().id) == "parched") mobs.shots_.back().effects.push_back({"weakness", 600, 0, true, 1.0f});
        if (mobs.host_.sound) mobs.host_.sound("entity.skeleton.shoot", m.x, m.eyeY(), m.z, 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f), true);
    }

    // Evoker's attack spell (Evoker.EvokerAttackSpellGoal and Evoker.createSpellEntity): a line of sixteen fangs raised out of the ground from its
    // feet towards its target, 1.25 blocks apart, each one a tick later than the last, and each biting for six when it has come up. The spell takes
    // a moment and leaves it open, so it only casts with the player three blocks off or more, and it still swings at anything that comes closer.
    void caster(double dist) {
        // EvokerSummonSpellGoal: three vexes, when there are not already a swarm of them.
        if (m.stateTicks > 0) {
            --m.stateTicks;
        } else if (dist < 16.0 && canSeePlayer() && std::count_if(mobs.mobs_.begin(), mobs.mobs_.end(), [](const Mob& o) { return std::string_view(o.species->id) == "vex"; }) < 4) {
            m.stateTicks = 340;
            m.shootCooldown = 100;
            for (int i = 0; i < 3; ++i) mobs.queueSpawn("vex", m.x - 2.0 + mobs.randomInt(5), m.y + 1.0, m.z - 2.0 + mobs.randomInt(5));
            sound("entity.evoker.prepare_summon", 1.0f, 1.0f);
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (m.shootCooldown > 0 || dist < 3.0 || dist > 16.0 || !canSeePlayer()) return;
        m.shootCooldown = 100;  // (three seconds between spells; SpellcasterIllager's own timer)
        const double angle = std::atan2(dz, dx);
        const double ca = std::cos(angle), sa = std::sin(angle);
        for (int i = 0; i < 16; ++i) {
            const double reach = 1.25 * static_cast<double>(i + 1);
            const double fx = m.x + ca * reach, fz = m.z + sa * reach;
            const double along = dist > 1.0e-3 ? std::clamp(reach / dist, 0.0, 1.0) : 0.0;
            double fy = m.y + (in.player[1] - m.y) * along;
            // It comes up out of the ground, so it is put on the floor of its own column (a fang that floats would bite nothing).
            const int bx = fl(fx), bz = fl(fz);
            if (level.isLoaded(bx, bz)) {
                int by = fl(fy);
                for (int step = 0; step < 4 && by > kMinY && !mobBlocks(level.block(bx, by - 1, bz)); ++step) --by;
                fy = static_cast<double>(by);
            }
            mobs.shoot(Projectile::Kind::Fangs, fx, fy, fz, 0.0, 0.0, 0.0, 6.0f, m.id, i + 1);
        }
        if (mobs.host_.sound) mobs.host_.sound("entity.evoker.cast_spell", m.x, m.y, m.z, 1.0f, 1.0f, true);
    }

    void enderman(double dist) {
        // EndermanLookForPlayerGoal.tick, with the player as its target: one who stares at it (isBeingStaredBy) from under four blocks makes it
        // teleport, at once and every tick; otherwise, once it is over 16 blocks off, every 30 ticks it is teleported towards the player (teleportTime).
        if (beingStared()) {
            if (dist < 4.0) teleportRandom();
            m.teleportTimer = 0;
        } else if (dist > 16.0 && ++m.teleportTimer >= 30) {
            m.teleportTimer = 0;
            teleportNear(in.player[0], in.player[1], in.player[2]);
        }
    }

    bool teleportTo(double x, double y, double z) {
        // EnderMan.teleport: down to the ground, in a place with room and no water.
        int by = fl(y);
        const int bx = fl(x), bz = fl(z);
        if (!level.isLoaded(bx, bz)) return false;
        while (by > kMinY && !mobBlocks(level.block(bx, by - 1, bz))) --by;
        const BlockRegistry& registry = blockRegistry();
        for (int i = 0; i < 3; ++i) {
            if (mobBlocks(level.block(bx, by + i, bz)) || registry.state(level.block(bx, by + i, bz)).has(kStateLiquid)) return false;
        }
        if (registry.state(level.block(bx, by - 1, bz)).has(kStateLiquid)) return false;
        const double ox = m.x, oy = m.y, oz = m.z;
        m.x = bx + 0.5;
        m.y = by;
        m.z = bz + 0.5;
        m.path.clear();
        m.vx = m.vz = 0.0;
        m.vy = 0.0;
        // EnderMan.teleport: levelEvent 2018 from the block it left to the block it stands in now, drawn over its box (0.6 wide, 2.9 tall).
        if (std::string_view(sp().id) == "enderman" && mobs.host_.enderTeleportBits) {
            mobs.host_.enderTeleportBits(fl(ox), fl(oy), fl(oz), fl(m.x), fl(m.y), fl(m.z), 0.6, 2.9);
        }
        if (mobs.host_.sound) {
            mobs.host_.sound("entity.enderman.teleport", ox, oy, oz, 1.0f, 1.0f, true);
            mobs.host_.sound("entity.enderman.teleport", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
        return true;
    }
    bool teleportRandom() override {
        for (int tries = 0; tries < 6; ++tries) {
            if (teleportTo(m.x + (static_cast<double>(mobs.random()) - 0.5) * 64.0, m.y + static_cast<double>(mobs.randomInt(64)) - 32.0, m.z + (static_cast<double>(mobs.random()) - 0.5) * 64.0)) return true;
        }
        return false;
    }
    bool teleportNear(double px, double py, double pz) {
        for (int tries = 0; tries < 6; ++tries) {
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 3.0 + static_cast<double>(mobs.random()) * 3.0;
            if (teleportTo(px + std::cos(a) * r, py + 1.0, pz + std::sin(a) * r)) return true;
        }
        return false;
    }

    // ---- the ones that fly ----
    void flyer() {
        const bool ghast = std::string(sp().id) == "ghast";
        const bool hunting = m.target != 0 || (in.playerTargetable && in.difficulty > 0 && distSq < static_cast<double>(sp().follow) * static_cast<double>(sp().follow) && canSeePlayer());
        if (hunting && in.playerTargetable && in.difficulty > 0) m.target = 1;
        else m.target = 0;
        // Where it drifts: a point round the player (or round itself), changed now and then (a blaze hovers about three blocks above the player's head height).
        if (--m.flyTimer <= 0 || (m.flyTargetX - m.x) * (m.flyTargetX - m.x) + (m.flyTargetZ - m.z) * (m.flyTargetZ - m.z) < 4.0) {
            m.flyTimer = 60 + mobs.randomInt(60);
            const double cx = m.target != 0 ? in.player[0] : m.x, cy = m.target != 0 ? in.player[1] : m.y, cz = m.target != 0 ? in.player[2] : m.z;
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = ghast ? 12.0 + static_cast<double>(mobs.random()) * 8.0 : 4.0 + static_cast<double>(mobs.random()) * 4.0;
            m.flyTargetX = cx + std::cos(a) * r;
            m.flyTargetZ = cz + std::sin(a) * r;
            m.flyTargetY = cy + (ghast ? 6.0 + static_cast<double>(mobs.random()) * 6.0 : 1.0 + static_cast<double>(mobs.random()) * 3.0);
        }
        double tx = m.flyTargetX - m.x, ty = m.flyTargetY - m.y, tz = m.flyTargetZ - m.z;
        const double length = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
        const double accel = ghast ? 0.05 : 0.04;
        m.vx += tx / length * accel;
        m.vy += ty / length * accel * 0.7;
        m.vz += tz / length * accel;
        const double speed = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz * m.vz);
        const double limit = ghast ? 0.25 : 0.2;
        if (speed > limit) {
            m.vx *= limit / speed;
            m.vy *= limit / speed;
            m.vz *= limit / speed;
        }
        if (m.target != 0) {
            turnBody(yawTo(dx, dz), 20.0f);
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else if (speed > 0.02) {
            turnBody(yawTo(m.vx, m.vz), 10.0f);
        }
        if (m.target == 0 || !canSeePlayer()) {
            m.shootCooldown = std::max(m.shootCooldown, ghast ? -40 : 0);
            return;
        }
        const double dist = std::sqrt(distSq);
        if (ghast) {  // a long look, then a fireball: it charges for a second, shoots, and rests two
            if (dist > 64.0) return;
            ++m.shootCooldown;
            if (m.shootCooldown == 10 && mobs.host_.sound) mobs.host_.sound("entity.ghast.warn", m.x, m.y, m.z, 10.0f, 1.0f, true);
            if (m.shootCooldown >= 20) {
                m.shootCooldown = -40;
                // Ghast.GhastShootFireballGoal: the fireball starts four blocks in front of the ghast, half a block above its middle, and flies
                // at the middle of the player (getY(0.5)). A ghast turns its yaw to the player but never pitches, so its view is level.
                const double viewX = -std::sin(static_cast<double>(m.yaw) / kDegrees), viewZ = std::cos(static_cast<double>(m.yaw) / kDegrees);
                const double sx = m.x + viewX * 4.0, sy = m.y + static_cast<double>(m.height) / 2.0 + 0.5, sz = m.z + viewZ * 4.0;
                const double vx = in.player[0] - sx, vy = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - sy, vz = in.player[2] - sz;
                const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                mobs.shoot(Projectile::Kind::LargeFireball, sx, sy, sz, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 6.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.ghast.shoot", m.x, m.y, m.z, 10.0f, 1.0f, true);
            }
        } else {  // blaze: a charge of three seconds, then three small fireballs six ticks apart, then a rest (Blaze.BlazeAttackGoal: attackTime 60, 6, 100)
            if (dist > static_cast<double>(sp().follow)) return;  // (the blaze's FOLLOW_RANGE, 48)
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.burst == 0 && m.attackCooldown <= 0) {
                m.burst = 3;
                m.shootCooldown = 60;  // the charge: the first fireball is thrown 60 ticks after it starts (attackStep 1 to 2)
            }
            if (m.burst > 0 && --m.shootCooldown <= 0) {
                m.shootCooldown = 6;
                if (--m.burst == 0) m.attackCooldown = 6 + 100;  // the last one's six ticks, then the rest of 100 (attackStep 4 to 0)
                // Blaze.BlazeAttackGoal: the shot is thrown wide, the more the further off its target is (RandomSource.triangle).
                const double spread = 2.297 * std::sqrt(dist) * 0.5;
                const auto triangle = [&](double mean) { return mean + spread * static_cast<double>(mobs.random() - mobs.random()); };
                const double vx = triangle(in.player[0] - m.x), vy = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - (m.y + static_cast<double>(m.height) / 2.0), vz = triangle(in.player[2] - m.z);
                const double l = std::max(1.0e-6, std::sqrt(vx * vx + vy * vy + vz * vz));
                mobs.shoot(Projectile::Kind::SmallFireball, m.x, m.y + static_cast<double>(m.height) / 2.0 + 0.5, m.z, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 5.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.blaze.shoot", m.x, m.y, m.z, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------
void Mobs::addEffect(int id, const std::string& effect, int duration, int amplifier, float scale) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || m->species == nullptr) return;
    const std::string_view name = m->species->id;
    const bool undead = name.find("zombie") != std::string_view::npos || name.find("skeleton") != std::string_view::npos || name.find("zombified") != std::string_view::npos ||
                        name == "husk" || name == "drowned" || name == "stray" || name == "bogged" || name == "parched" || name == "phantom" || name == "wither" || name == "zoglin";
    if (name == "parched" && effect == "weakness") return;  // Parched.canBeAffected: a parched is immune to weakness, which its own arrows carry
    if (effect == "instant_health" || effect == "instant_damage") {  // HealOrHarmMobEffect
        const bool heals = (effect == "instant_health") != undead;
        if (heals) {
            m->health = std::min(m->healthValue(), m->health + static_cast<float>(4 << amplifier) * scale);
        } else {
            hurt(id, static_cast<float>(6 << amplifier) * scale, m->x, m->z, 0.0f, true, true);
        }
        return;
    }
    if (duration <= 0 || (undead && (effect == "poison" || effect == "regeneration"))) return;
    for (Mob::Effect& e : m->effects) {
        if (e.id != effect) continue;
        if (amplifier > e.amplifier || (amplifier == e.amplifier && duration > e.duration)) e = {effect, duration, amplifier};
        return;
    }
    m->effects.push_back({effect, duration, amplifier});
}

// One tick of one mob

namespace {

// VillagerType.byBiome: 1 desert, 2 jungle, 3 plains, 4 savanna, 5 snow, 6 swamp, 7 taiga.
int villagerTypeOf(std::string_view biome) {
    if (const auto colon = biome.find(':'); colon != std::string_view::npos) biome.remove_prefix(colon + 1);
    const auto any = [biome](std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), biome) != names.end(); };
    if (any({"badlands", "desert", "eroded_badlands", "wooded_badlands"})) return 1;
    if (any({"bamboo_jungle", "jungle", "sparse_jungle"})) return 2;
    if (any({"savanna_plateau", "savanna", "windswept_savanna"})) return 4;
    if (any({"deep_frozen_ocean", "frozen_ocean", "frozen_river", "ice_spikes", "snowy_beach", "snowy_taiga", "snowy_plains", "grove", "snowy_slopes", "frozen_peaks", "jagged_peaks", "ice_caves"})) return 5;
    if (any({"swamp", "mangrove_swamp"})) return 6;
    if (any({"old_growth_spruce_taiga", "old_growth_pine_taiga", "windswept_gravelly_hills", "windswept_hills", "taiga", "windswept_forest"})) return 7;
    return 3;
}

// The look a fresh animal gets from where it stands: the number kept in Mob::variant (0: the species' usual picture), and a sheep's colour.
void rollLook(Mob& m, std::string_view biome, bool fullMoon, const std::function<int(int)>& below) {
    if (const auto colon = biome.find(':'); colon != std::string_view::npos) biome.remove_prefix(colon + 1);
    const std::string_view species = m.species->id;
    const auto any = [biome](std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), biome) != names.end(); };
    const bool snowy = any({"snowy_plains", "ice_spikes", "frozen_ocean", "snowy_taiga", "frozen_river", "snowy_beach", "frozen_peaks", "jagged_peaks", "snowy_slopes", "grove", "ice_caves"});
    // BiomeTags.SPAWNS_COLD_VARIANT_FARM_ANIMALS / SPAWNS_WARM_VARIANT_FARM_ANIMALS
    const bool cold = snowy || any({"deep_dark", "the_end", "end_highlands", "end_midlands", "small_end_islands", "end_barrens", "cold_ocean", "deep_cold_ocean", "old_growth_pine_taiga",
                                    "old_growth_spruce_taiga", "taiga", "windswept_forest", "windswept_gravelly_hills", "windswept_hills", "stony_peaks", "dappled_forest", "deep_frozen_ocean"});
    const bool warm = any({"desert", "warm_ocean", "bamboo_jungle", "jungle", "sparse_jungle", "savanna", "savanna_plateau", "windswept_savanna", "nether_wastes", "soul_sand_valley",
                           "crimson_forest", "warped_forest", "basalt_deltas", "badlands", "eroded_badlands", "wooded_badlands", "mangrove_swamp", "deep_lukewarm_ocean", "lukewarm_ocean"});
    if (species == "pig" || species == "cow" || species == "chicken") {
        m.variant = warm ? 2 : cold ? 3 : 1;
    } else if (species == "sheep") {  // SheepColorSpawnRules (DyeColor's numbers: white 0, pink 6, gray 7, light gray 8, brown 12, black 15)
        const int roll = below(100);
        const std::array<int, 5> colors = warm ? std::array<int, 5>{7, 8, 0, 15, 12} : cold ? std::array<int, 5>{8, 7, 0, 12, 15} : std::array<int, 5>{15, 7, 8, 12, 0};
        m.woolColor = roll < 5 ? colors[0] : roll < 10 ? colors[1] : roll < 15 ? colors[2] : roll < 18 ? colors[3] : colors[4];
        if (roll >= 18 && below(500) == 0) m.woolColor = 6;
    } else if (species == "rabbit") {  // Rabbit.getRandomRabbitVariant (the renderer's list, from 1)
        const int roll = below(100);
        m.variant = snowy ? (roll < 80 ? 2 : 3) : biome == "desert" ? 4 : roll < 50 ? 1 : roll < 90 ? 5 : 6;
    } else if (species == "cat") {  // Cat.finalizeSpawn: VariantUtils.selectVariantToSpawn over the cat_variant files. Ten coats always; all_black (11) joins them
        // only on a full moon (all_black's moon_brightness 0.9 and up: DimensionType.MOON_BRIGHTNESS_PER_PHASE, 1.0 at the full moon). Its swamp hut
        // priority is the witch's hut's own cat (mob_spawn.cpp).
        m.variant = 1 + below(fullMoon ? 11 : 10);
    } else if (species == "panda") {  // Panda.finalizeSpawn: the main gene, then the hidden one, each from sixteen rolls; then its attributes
        m.mainGene = pandaGeneFromRoll(below(16));
        m.hiddenGene = pandaGeneFromRoll(below(16));
        pandaAttributes(m);
        m.health = std::min(m.health, m.healthValue());
    } else if (species == "parrot") {
        m.variant = 1 + below(5);
    } else if (species == "fox") {
        m.variant = snowy ? 1 : 0;
    } else if (species == "wolf") {  // the wolf_variant files' spawn conditions
        m.variant = biome == "snowy_taiga" ? 1 : biome == "old_growth_pine_taiga" ? 2 : biome == "old_growth_spruce_taiga" ? 3 : any({"bamboo_jungle", "jungle", "sparse_jungle"}) ? 4
                    : any({"savanna", "savanna_plateau", "windswept_savanna"}) ? 5 : any({"badlands", "eroded_badlands", "wooded_badlands"}) ? 6 : biome == "forest" ? 7 : biome == "grove" ? 8 : 0;
    }
}

// The footstep of a mob on the ground, as each class's playStepSound plays it. Most are the species' own step at 0.15 of the block's volume (LivingEntity
// does not change that); these are the ones that differ: a camel or a camel husk on sand (or concrete powder) has step_sand, a turtle shambles, an iron
// golem steps at full volume, a warden at ten, and a strider steps with step_lava in lava, at full volume too.
struct FootStep {
    std::string event;
    float volume;
};
FootStep footStep(const Mob& m, bool onSand, bool inLava) {
    const std::string_view id = m.species->id;
    if (id == "camel") return {onSand ? "entity.camel.step_sand" : "entity.camel.step", 1.0f};  // Camel.playStepSound
    if (id == "camel_husk") return {onSand ? "entity.camel_husk.step_sand" : "entity.camel_husk.step", 0.4f};  // CamelHusk.playStepSound
    if (id == "turtle") return {m.baby() ? "entity.turtle.shamble_baby" : "entity.turtle.shamble", 0.15f};  // Turtle.playStepSound
    if (id == "iron_golem") return {"entity.iron_golem.step", 1.0f};  // IronGolem.playStepSound
    if (id == "warden") return {"entity.warden.step", 10.0f};  // Warden.playStepSound
    if (id == "strider") return {inLava ? "entity.strider.step_lava" : "entity.strider.step", 1.0f};  // Strider.playStepSound
    if (id == "horse" && m.baby()) return {"entity.baby_horse.step", 0.15f};  // AbstractHorse.playStepSound: HORSE_STEP_BABY
    return {"entity." + std::string(id) + ".step", 0.15f};
}

}  // namespace

void Mobs::tickMob(Mob& m, const MobTick& in) {
    const Level& level = *in.level;
    m.xo = m.x;
    m.yo = m.y;
    m.zo = m.z;
    m.yawo = m.yaw;
    ++m.age;
    ++m.navTick;  // (PathNavigation.tick: once for every mob, whatever its goals ask of it)
    if (m.needsLook && in.biomeAt) {
        std::string biome;
        if (in.biomeAt(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)), static_cast<int>(std::floor(m.z)), biome)) {
            rollLook(m, biome, daycycle::moonPhase(in.dayTime) == 0, [this](int bound) { return randomInt(bound); });
            // Frog.finalizeSpawn: VariantUtils.selectVariantToSpawn over the frog variant files, by the spawns_warm_variant_frogs and spawns_cold_variant_frogs biome
            // tags (temperate otherwise). Every new frog takes it here, a spawn or a tadpole that grew up (Tadpole.ageUp runs the same finalizeSpawn).
            if (std::string_view(m.species->id) == "frog" && in.biomeInTag) {
                const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
                m.variant = in.biomeInTag(bx, by, bz, "minecraft:spawns_warm_variant_frogs") ? 1 : in.biomeInTag(bx, by, bz, "minecraft:spawns_cold_variant_frogs") ? 2 : 0;
            }
            m.needsLook = false;
        }
    }
    // VillagerType.byBiome, once, where the villager first stands: its clothes stay the same wherever it walks. 0 is "not looked yet".
    if (m.variant == 0 && in.biomeAt && (std::string_view(m.species->id) == "villager" || std::string_view(m.species->id) == "zombie_villager")) {
        std::string biome;
        if (in.biomeAt(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)), static_cast<int>(std::floor(m.z)), biome)) m.variant = villagerTypeOf(biome);
    }
    if (m.hurtTime > 0) --m.hurtTime;
    // Illusioner.aiStep (client side, while invisible): the four mirror images move three ticks at a time. They move when the illusioner is hit (hurtTime 1) or
    // every 1200 ticks, each to a new place within six blocks up to four blocks out, and fold back onto it at the red's end (hurtTime 9, hurtDuration - 1).
    if (std::string_view(m.species->id) == "illusioner" && hasEffectId(m.effects, "invisibility")) {
        if (m.illusionTicks > 0) --m.illusionTicks;
        if (m.hurtTime == 1 || m.age % 1200 == 0) {
            m.illusionTicks = 3;
            for (std::size_t i = 0; i < 4; ++i) {
                m.illusionFrom[i] = m.illusionTo[i];
                m.illusionTo[i] = {(-6.0 + randomInt(13)) * 0.5, static_cast<double>(std::max(0, randomInt(6) - 4)), (-6.0 + randomInt(13)) * 0.5};
            }
        } else if (m.hurtTime == 9) {
            m.illusionTicks = 3;
            for (std::size_t i = 0; i < 4; ++i) {
                m.illusionFrom[i] = m.illusionTo[i];
                m.illusionTo[i] = {0.0, 0.0, 0.0};
            }
        }
    }
    // Warden.tick (client side): the heart beats every heartbeat delay, 40 ticks calm and 10 at the angriest (getHeartBeatDelay), and both
    // animations run down from 10. The anger is the warden's own (its suspects' anger, as getActiveAnger gives it).
    if (std::string_view(m.species->id) == "warden") {
        const float anger = static_cast<float>(wardenActiveAnger(m));
        const int delay = 40 - static_cast<int>(std::floor(std::clamp(anger / 80.0f, 0.0f, 1.0f) * 30.0f));
        if (m.age % delay == 0) m.heart = 10;
        m.tendrilOld = m.tendril;
        if (m.tendril > 0) --m.tendril;
        m.heartOld = m.heart;
        if (m.heart > 0) --m.heart;
    }
    if (m.invulnerable > 0) --m.invulnerable;
    if (!m.effects.empty() && !m.dead()) {
        for (std::size_t i = 0; i < m.effects.size(); ++i) {
            const Mob::Effect e = m.effects[i];
            const int shift = std::min(e.amplifier, 4);
            if (e.id == "regeneration" && m.age % std::max(1, 50 >> shift) == 0) m.health = std::min(m.healthValue(), m.health + 1.0f);
            if (e.id == "poison" && m.age % std::max(1, 25 >> shift) == 0 && m.health > 1.0f) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
            if (e.id == "wither" && m.age % std::max(1, 40 >> shift) == 0) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
        for (Mob::Effect& e : m.effects) --e.duration;
        std::erase_if(m.effects, [](const Mob::Effect& e) { return e.duration <= 0; });
    }
    const MobSpecies& sp = *m.species;
    const bool flies = (sp.traits & kMobFlies) != 0;
    if ((sp.traits & kMobCrystal) != 0) {  // (an end crystal hangs where it is until something hurts it)
        // EndCrystal.tick: in the End it keeps a fire burning where it stands.
        if (in.dimension == 2 && host_.lightFire && in.level->block(fl(m.x), fl(m.y), fl(m.z)) == Block::Air) host_.lightFire(fl(m.x), fl(m.y), fl(m.z));
        return;
    }

    // ---- AgeableMob's age, and Animal's love ----
    // The age counts towards 0: a baby's up to being grown (twenty minutes), a parent's down through the five minutes it takes to be ready again. At 0
    // it has grown up, and its box is the species' again.
    const bool monster = sp.kind == MobKind::Hostile || std::string_view(sp.id) == "piglin" || std::string_view(sp.id) == "zombified_piglin";  // (a baby monster never grows up)
    if (m.growingAge != 0 && !(monster && m.growingAge < 0)) {
        const bool young = m.growingAge < 0;
        m.growingAge += young ? 1 : -1;
        if (m.growingAge == 0) applyAgeSize(m);
        // Turtle.ageBoundaryReached: growing up sheds a scute.
        if (m.growingAge == 0 && young && std::string_view(sp.id) == "turtle" && host_.dropItem && host_.rollTable) {  // gameplay/turtle_grow: a gift
            for (const ItemStack& stack : host_.rollTable("gameplay/turtle_grow", mobLootOf(m, false, nullptr))) host_.dropItem(stack, m.x, m.y + 0.1, m.z);
        }
    }
    if (m.growingAge != 0) m.love = 0;  // (Animal.aiStep: hearts are only for a grown animal that is not in a cooldown)
    if (m.love > 0 && --m.love % 10 == 0) emitAround(m, "heart", 1);  // (Animal.aiStep)

    if (std::string_view(sp.id) == "chicken") {  // Chicken.aiStep: the wings beat, faster in the air than on the ground, and a chicken falling slows its fall
        m.oFlap = m.flap;
        m.oFlapSpeed = m.flapSpeed;
        m.flapSpeed = std::clamp(m.flapSpeed + (m.onGround ? -1.0f : 4.0f) * 0.3f, 0.0f, 1.0f);
        if (!m.onGround && m.flapping < 1.0f) m.flapping = 1.0f;
        m.flapping *= 0.9f;
        if (!m.onGround && m.vy < 0.0) m.vy *= 0.6;
        m.flap += m.flapping * 2.0f;
    }
    if ((sp.traits & kMobDragon) != 0) {  // EnderDragon.tick: the wing beat (flapTime) is eased from oFlapTime each frame; a perched dragon beats slowly
        m.oFlapTime = m.flapTime;
        if (!m.dead()) {
            if (dragonSits(m.dragonPhase)) {
                m.flapTime += 0.1f;
            } else {
                const double horizontal = std::sqrt(m.vx * m.vx + m.vz * m.vz);
                float beat = 0.2f / (static_cast<float>(horizontal) * 10.0f + 1.0f);
                beat *= static_cast<float>(std::pow(2.0, m.vy));
                m.flapTime += dragonState(m).inWall ? beat * 0.5f : beat;
            }
        }
    }
    if (m.dead()) {  // the fall to its side: it lies there for a second, then it is gone
        if ((sp.traits & kMobDragon) != 0) {  // EnderDragon.tickDeath: 200 ticks rising, the death sound at the first, its experience in orbs over the last fifty
            ++m.deathTime;
            if (m.deathTime == 1 && host_.sound) host_.sound("entity.ender_dragon.death", m.x, m.y + 0.5, m.z, 5.0f, 1.0f, true);
            if (host_.addExperience) {
                if (m.deathTime > 150 && m.deathTime % 5 == 0) host_.addExperience(static_cast<int>(std::floor(static_cast<float>(m.dragonXp) * 0.08f)), m.x, m.y + 0.5, m.z);
                if (m.deathTime >= 200) host_.addExperience(static_cast<int>(std::floor(static_cast<float>(m.dragonXp) * 0.2f)), m.x, m.y + 0.5, m.z);
            }
            m.vx = m.vy = m.vz = 0.0;
            m.y += 0.1;
        } else {
            ++m.deathTime;
            if (m.deathTime == 20) emitAround(m, "poof", 20);  // (LivingEntity.makePoofParticles, as the body goes)
        }
        m.moveSpeed = 0.0f;
    } else {
        MobBrain brain(*this, m, in);
        m.moveSpeed = 0.0f;
        m.wantsJump = false;
        breakDoorGoal(brain);
        if (m.mount.ridden && !m.tamed && isHorseKind(sp.id) && buckRider(m)) m.panic = std::max(m.panic, 2);  // (it runs about to be rid of them)
        if (m.mount.ridden && m.mount.steered) steerMount(m);  // (the rider has the reins: it wants nothing of its own)
        else if (const std::array<double, 3> end = leadEnd(m, in); m.leashed && (end[0] - m.x) * (end[0] - m.x) + (end[2] - m.z) * (end[2] - m.z) > 4.0)
            brain.walkTo(end[0], end[1], end[2], 1.0f);  // (PathfinderMob: it follows the lead)
        else if (std::string_view(sp.id) == "mannequin") {}
        else if (std::string_view(sp.id) == "cushion") {  // (it goes when what it is on goes, or into a fire)
            const Block under = level.block(fl(m.x), fl(m.y - 0.05), fl(m.z));
            if (m.age % 10 == 0 && (blockRegistry().isAir(under) || m.burn > 0 || m.inLava)) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
        else if (std::string_view(sp.id) == "turtle" && brain.turtleGoals()) brain.follow();  // (PathNavigation.tick runs every tick, whichever goal set the path)
        else if (tickGoals(brain)) {}
        else if (tickSpecialBrain(brain)) {}
        else if (m.jockeyed && in.playerTargetable && in.difficulty > 0 && brain.distSq < 35.0 * 35.0) brain.walkTo(in.player[0], in.player[1], in.player[2], 1.0f);  // (its rider's wish)
        else if (std::string_view(sp.id) == "happy_ghast" && brain.happyGhastStill() && !m.baby()) {}
        else if (std::string_view(sp.id) == "happy_ghast" && (brain.happyGhastTempted() || brain.happyGhastFollow())) {}
        else if (std::string_view(sp.id) == "copper_golem") {  // (CopperGolem.customServerAiStep: its weathering, then the idle walk; the item transport is not made yet)
            copperGolemWeather(m, in.gameTime, [this](int bound) { return randomInt(bound); });
            if (!m.errand || m.panic > 0) {
                brain.passive();
            } else if (m.errandThere) {
                brain.stop();
            } else {
                if (m.pathIndex >= m.path.size() && m.age % 10 == 0) brain.walkTo((*m.errand)[0] + 0.5, (*m.errand)[1], (*m.errand)[2] + 0.5, 1.0f);
                brain.follow();
                brain.lookAhead();
            }
        }
        else if (sp.kind == MobKind::Passive || m.mount.ridden) brain.passive();
        else if ((sp.traits & kMobDragon) != 0) tickDragon(m, in);
        else if (flies) brain.flyer();
        else brain.hostile();
        // Creeper: the fuse swells or calms; at 30 (a second and a half) it goes off. Creeper.explodeCreeper: power 3, and Explosion's hurt for the player and the mobs alike
        // ((impact² + impact) / 2 * 7 * power + 1 at the middle of the blast, nothing past six blocks); only the blocks themselves are held back by mobGriefing.
        if ((sp.traits & kMobCreeper) != 0) {
            if (m.ignited) m.fuseDir = 1;
            m.fuse = std::clamp(m.fuse + m.fuseDir, 0, 30);
            if (m.fuse >= 30) {
                const float kPower = m.charged ? 6.0f : 3.0f;
                const double kReach = static_cast<double>(kPower) * 2.0;
                const double ex = m.x, ey = m.y + static_cast<double>(m.height) / 2.0, ez = m.z;
                m.health = 0.0f;
                m.deathTime = 100;  // (gone at once)
                chargedBlast_ = m.charged;
                if (host_.explode && in.mobGriefing) host_.explode(ex, ey, ez, kPower);
                chargedBlast_ = false;
                const auto blast = [&](double cx, double cy, double cz) {
                    const double bx = cx - ex, by = cy - ey, bz = cz - ez;
                    const double dist = std::sqrt(bx * bx + by * by + bz * bz);
                    if (dist >= kReach) return 0.0f;
                    const double impact = 1.0 - dist / kReach;
                    return static_cast<float>((impact * impact + impact) / 2.0 * 7.0 * static_cast<double>(kPower) + 1.0);
                };
                if (in.playerTargetable && host_.hurtPlayer) {
                    const float amount = blast(in.player[0], in.player[1] + static_cast<double>(in.playerHeight) / 2.0, in.player[2]);
                    if (amount > 0.0f) host_.hurtPlayer(amount, ex, ez, 0.4f);
                }
                // The other mobs near it are hurt by the explosion itself (BlockPhysics::explode, Explosion.hurtEntities, which asks the client for the
                // living things around): doing it here as well would hit each of them twice.
                return;
            }
        }
    }

    // ---- the world's effects ----
    const BlockRegistry& registry = blockRegistry();
    const Block atFeet = level.block(fl(m.x), fl(m.y + 0.1), fl(m.z));
    const Block atBody = level.block(fl(m.x), fl(m.y + static_cast<double>(m.height) * 0.5), fl(m.z));
    m.inWater = registry.state(atFeet).has(kStateWater);
    m.inLava = registry.state(atFeet).has(kStateLava) || registry.state(atBody).has(kStateLava);
    // Entity.isInWaterOrRain: rain puts a fire out, keeps the sun off the undead and hurts what water hurts.
    const bool rained = in.rainsAt && in.rainsAt(fl(m.x), fl(m.y + static_cast<double>(m.height)), fl(m.z));
    // Wolf.aiStep and Wolf.tick: a wolf in water or rain is wet, and once it stands on the ground off any path it shakes the water off (entity event
    // 8). The shake grows by 0.05 a tick to 2, when the wolf is dry again; from 0.4 on, splash particles fly off its body.
    if (std::string_view(m.species->id) == "wolf") {
        if (m.dead()) {  // Wolf.die: dry, and not shaking
            m.wolfWet = m.wolfShaking = false;
            m.shakeAnim = m.shakeAnimO = 0.0f;
        } else {
            // Wolf.tick: the interest eases towards 1 while it begs and back to 0 after, at 0.4 of the gap each tick.
            m.interestedAngleO = m.interestedAngle;
            m.interestedAngle += ((m.interested ? 1.0f : 0.0f) - m.interestedAngle) * 0.4f;
            const bool pathing = m.pathIndex < m.path.size();
            if (m.wolfWet && !m.wolfShaking && !pathing && m.onGround) {  // Wolf.aiStep: it starts to shake
                m.wolfShaking = true;
                m.shakeAnim = m.shakeAnimO = 0.0f;
            }
            if (m.inWater || rained) {  // Entity.isInWaterOrRain: wet, and the water stops a shake (entity event 56)
                m.wolfWet = true;
                m.wolfShaking = false;
                m.shakeAnim = m.shakeAnimO = 0.0f;
            } else if (m.wolfShaking) {
                if (m.shakeAnim == 0.0f && host_.sound) host_.sound("entity.wolf.shake", m.x, m.y, m.z, 0.4f, (random() - random()) * 0.2f + 1.0f, false);
                m.shakeAnimO = m.shakeAnim;
                m.shakeAnim += 0.05f;
                if (m.shakeAnimO >= 2.0f) {
                    m.wolfWet = false;
                    m.wolfShaking = false;
                    m.shakeAnimO = 0.0f;
                    m.shakeAnim = 0.0f;
                }
                if (m.shakeAnim > 0.4f && host_.particle) {
                    const int count = static_cast<int>(std::sin((m.shakeAnim - 0.4f) * 3.14159265f) * 7.0f);
                    const double width = static_cast<double>(m.width);
                    for (int i = 0; i < count; ++i) {
                        const double xo = (random() * 2.0 - 1.0) * width * 0.5, zo = (random() * 2.0 - 1.0) * width * 0.5;
                        host_.particle("splash", m.x + xo, m.y + 0.8, m.z + zo, m.vx, m.vy, m.vz);
                    }
                }
            }
        }
    }

    if (!m.dead()) {
        // Sheep.aiStep on the client: the head dip runs down from 40 ticks. A shorn sheep's wool grows back only by eating (Sheep.ate, in mob_goals.cpp).
        if (m.eatAnimTick > 0) --m.eatAnimTick;
        // LivingEntity.baseTick's freezing and PowderSnowBlock.entityInside: a body in powder snow builds the cold a tick up to 140 (frozen), and one out
        // of it, or one that cannot freeze, thaws two a tick. Frozen, it takes a point of freeze damage every 40 ticks (tickCount % 40, bypassing armour).
        // The kinds of #minecraft:freeze_immune_entity_types never freeze (Skeleton.canFreeze is false too), and a mob in leather does not (the
        // #minecraft:freeze_immune_wearables tag).
        {
            const std::string_view id = m.species->id;
            bool leatherWorn = false;
            for (const MobSlot slot : {kMobHead, kMobChest, kMobLegs, kMobFeet}) {
                leatherWorn = leatherWorn || (!m.equipment[slot].isEmpty() && m.equipment[slot].type().name.starts_with("leather_"));
            }
            const bool immune = id == "skeleton" || id == "stray" || id == "polar_bear" || id == "snow_golem" || id == "wither";
            const bool inSnow = std::string_view(registry.type(atBody).name) == "powder_snow";
            m.freezeTime = powdersnow::freezeStep(m.freezeTime, inSnow, !immune && !leatherWorn);
            if (powdersnow::freezeHurts(m.freezeTime, m.age)) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
        // Zombie.tick, Skeleton.tick, AbstractPiglin and Hoglin.customServerAiStep: the places that turn one creature into another. A zombie held under
        // water drowns into one (600 ticks and 300 more), a husk loses its sand first, a skeleton in powder snow freezes into a stray, and what lives
        // in the Nether rots outside it.
        {
            const std::string_view id = m.species->id;
            const char* into = nullptr;
            const char* sound = nullptr;
            int need = 0;
            if ((id == "zombie" || id == "husk") && registry.state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateWater)) {
                into = id == "husk" ? "zombie" : "drowned";
                sound = id == "husk" ? "entity.husk.converted_to_zombie" : "entity.zombie.converted_to_drowned";
                need = 900;
            } else if (id == "skeleton" && std::string_view(registry.type(atBody).name) == "powder_snow") {
                into = "stray";
                sound = "entity.skeleton.converted_to_stray";
                need = 440;
            } else if (in.dimension != 1 && (id == "piglin" || id == "piglin_brute" || id == "hoglin")) {
                into = id == "hoglin" ? "zoglin" : "zombified_piglin";
                sound = id == "hoglin" ? "entity.hoglin.converted_to_zombified" : "entity.piglin.converted_to_zombified";
                need = 300;
            }
            if (id == "zombie_villager") {  // ZombieVillager.tick: the cure that was begun runs out, and it is a villager again
                if (m.conversion > 0 && --m.conversion == 0) {
                    if (host_.sound) host_.sound("entity.zombie_villager.converted", m.x, m.y + 0.5, m.z, 2.0f, 1.0f, false);
                    convert(m, "villager");
                    // ZombieVillager.finishConversion: the villager is grateful to the player who began the cure (ZOMBIE_VILLAGER_CURED): a MAJOR_POSITIVE
                    // gossip of 20 and a MINOR_POSITIVE of 25 about the player. Its discount follows from them when a trade opens.
                    if (m.trader) {
                        addVillagerGossip(m.trader->gossip, in.gameTime, kPlayerGossipTarget, GossipType::MajorPositive, 20);
                        addVillagerGossip(m.trader->gossip, in.gameTime, kPlayerGossipTarget, GossipType::MinorPositive, 25);
                    }
                    if (host_.villagerCured) host_.villagerCured();
                }
            } else if (into == nullptr) {
                m.conversion = 0;
            } else if (++m.conversion >= need) {
                m.conversion = 0;
                if (host_.sound) host_.sound(sound, m.x, m.y + 0.5, m.z, 2.0f, 1.0f, true);
                convert(m, into);
            }
        }
        // (Every blow the world itself deals goes through the armour: `#minecraft:bypasses_armor` holds in_fire, on_fire, lava, fall and the void, and
        // an enderman's water is the game's magic, which armour does not stop either. Only what a player, a mob or an explosion does is absorbed.)
        const bool fireImmune = (sp.traits & kMobFireImmune) != 0;
        if (m.inLava && !fireImmune) {
            if (m.age % 10 == 0) hurt(m.id, 4.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            m.burn = 300;
        }
        // What the blocks it stands in and on do to it (BaseFireBlock and CampfireBlock.entityInside, MagmaBlock.stepOn, CactusBlock's contact).
        // Each at most once in half a second, as the blows' own grace time has it.
        {
            const double half = static_cast<double>(m.width) / 2.0;
            float fire = 0.0f;
            bool cactus = false;
            for (int y = fl(m.y + 0.001); y <= fl(m.y + static_cast<double>(m.height) - 0.001); ++y) {
                for (int x = fl(m.x - half - 0.07); x <= fl(m.x + half + 0.07); ++x) {
                    for (int z = fl(m.z - half - 0.07); z <= fl(m.z + half + 0.07); ++z) {
                        const std::string_view name = registry.type(level.block(x, y, z)).name;
                        if (name == "cactus") cactus = true;  // (its sides stand a sixteenth in, so touching is enough)
                        const bool inside = x + 1 > m.x - half && x < m.x + half && z + 1 > m.z - half && z < m.z + half;
                        if (inside && (name == "fire" || name == "soul_fire")) {
                            fire = std::max(fire, name == "fire" ? 1.0f : 2.0f);
                            if (!fireImmune) m.burn = std::max(m.burn, 160);
                        }
                    }
                }
            }
            const Block under = level.block(fl(m.x), fl(m.y - 0.05), fl(m.z));
            const std::string_view floor = registry.type(under).name;
            if (m.onGround && floor == "magma_block") fire = std::max(fire, 1.0f);
            if ((floor == "campfire" || floor == "soul_campfire") && registry.get(under, "lit") == "true") fire = std::max(fire, floor == "campfire" ? 1.0f : 2.0f);
            if (m.age % 10 == 0) {
                if (fire > 0.0f && !fireImmune) hurt(m.id, fire, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
                else if (cactus) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false);
            }
        }
        if (m.burn > 0) {
            --m.burn;
            if (m.inWater || rained) m.burn = 0;
            if (m.burn % 20 == 0 && !fireImmune) {
                m.invulnerable = 0;
                hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            }
        }
        if ((sp.traits & kMobBurnsInDaylight) != 0 && in.daylightBurns && isDay(in.dayTime) && !m.inWater && !rained && host_.light) {
            int sky = 0, block = 0;
            host_.light(fl(m.x), fl(m.y + static_cast<double>(m.height) - 0.1), fl(m.z), sky, block);
            // Mob.burnUndead: a helmet takes the sun instead, and wears out under it.
            ItemStack& helmet = m.equipment[kMobHead];
            if (sky >= 15 && helmet.isEmpty()) {
                m.burn = std::max(m.burn, 160);  // (sunlight on its head: Zombie.isSunBurnTick)
            } else if (sky >= 15 && helmet.isDamageable() && random() < 0.5f) {
                // Zombie.burnUndead: hurtAndBreak(nextInt(2)) on the helmet, so unbreaking (its remove_binomial roll) may save the point.
                const bool saved = enchantments_ != nullptr && !helmet.enchantments.empty() && durabilityIgnoreChance(helmet, *enchantments_) > random();
                if (!saved && ++helmet.damage >= helmet.maxDamage()) helmet = ItemStack();
            }
        }
        if ((sp.traits & kMobHurtByWater) != 0 && (m.inWater || rained) && m.age % 10 == 0) {
            hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            if ((sp.traits & kMobTeleports) != 0) {
                MobBrain brain(*this, m, in);
                (void)brain.teleportRandom();
            }
        }
        if (std::string_view(m.species->id) == "dolphin") {  // Dolphin.tick: wet skin lasts two minutes out of water and rain, then it dries out
            if (m.inWater || rained) m.moistness = 2400;
            else if (--m.moistness <= 0) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
        } else if ((sp.traits & kMobWaterBound) != 0) {
            if (m.inWater) {
                m.air = 300;
            } else if (--m.air <= -20) {
                m.air = 0;
                hurt(m.id, 2.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            }
        }
        // LivingEntity.baseTick: a head inside a solid block suffocates, a point every half second (Entity.isInWall).
        if ((sp.traits & (kMobNoClip | kMobDragon | kMobRooted)) == 0 && m.age % 10 == 0 && registry.state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateOpaqueCube)) {
            hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
        }
        // LivingEntity.baseTick's air: what breathes drowns after fifteen seconds with its head under. The undead, the golems and what lives in the
        // water do not.
        if ((sp.traits & (kMobWaterBound | kMobSwims)) == 0) {
            const std::string_view id = m.species->id;
            const bool breathless = id.find("zombi") != std::string_view::npos || id.find("skeleton") != std::string_view::npos || id.find("golem") != std::string_view::npos ||
                                    id == "cushion" || id == "husk" || id == "drowned" || id == "stray" || id == "bogged" || id == "phantom" || id == "wither" || id == "zoglin" || id == "warden" || id == "turtle" || id == "parched";  // (the undead tag's skeletons include parched)
            if (breathless || !registry.state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateWater)) {
                m.air = 300;
            } else if (--m.air <= -20) {
                m.air = 0;
                hurt(m.id, 2.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            }
        }
        if (m.y < static_cast<double>(kMinY) - 64.0) {
            m.invulnerable = 0;
            hurt(m.id, 4.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
        }
        // Ambient sounds: LivingEntity ambient timer (one in a thousand a tick, once the counter is up).
        if (randomInt(1000) < m.ambientTimer++) {
            m.ambientTimer = -ambientSoundInterval(sp.id, m.mount.ridden);
            std::string ambient = mobSoundEvent(m, "ambient");
            if (std::string_view(sp.id) == "warden") ambient = wardenAmbient(m);  // Warden.getAmbientSound: by its anger, and silent while it roars or digs
            // Creaking.getAmbientSound: silent while it is active (it hunts a player)
            if (std::string_view(sp.id) == "creaking" && m.target != 0) ambient = "";
            // Breeze.playAmbientSound: only with no target or in the air, and then its ground or air idle (getAmbientSound)
            if (std::string_view(sp.id) == "breeze") ambient = m.target == 0 || !m.onGround ? (m.onGround ? "entity.breeze.idle_ground" : "entity.breeze.idle_air") : "";
            // Parrot.getAmbient: off peaceful, one ambient in a thousand is a copy of some creature's sound (a happy ghast's copy is silent).
            if (std::string_view(sp.id) == "parrot" && in.difficulty != 0 && randomInt(1000) == 0) ambient = parrotMimicSound(randomInt(parrotMimicCount()));
            if (host_.sound && !ambient.empty()) host_.sound(ambient, m.x, m.y + 0.5, m.z, soundVolume(sp.id, m.size, m.baby()), voicePitch(sp.id, m.baby(), random() - random()), sp.kind != MobKind::Passive);
        }
    }

    // ---- motion ----
    if ((sp.traits & kMobDragon) != 0) {  // (tickDragon has moved it: it flies through the blocks it meets)
    } else if ((sp.traits & kMobRooted) != 0 || m.immovable) {
        m.vx = m.vy = m.vz = 0.0;
    } else if (std::string_view(sp.id) == "sulfur_cube" && m.variant > 0 && !m.dead()) {  // a ball: it bounces, slides and floats as its block makes it
        const SulfurArchetype& kind = kSulfurArchetypes[static_cast<std::size_t>(std::clamp(m.variant - 1, 0, static_cast<int>(kSulfurArchetypes.size()) - 1))];
        // SulfurCube.playerPush
        const double dx = m.x - in.player[0], dz = m.z - in.player[2], flat = std::hypot(dx, dz);
        const bool touching = flat < 1.3 && in.player[1] <= m.y + static_cast<double>(m.height) && in.player[1] + static_cast<double>(in.playerHeight) > m.y;
        if (touching && flat > 1.0e-4) {
            const double give = std::max(0.0, 1.0 - static_cast<double>(kind.knockbackResistance));
            const double push = std::clamp(playerSpeed_ * 2.0 * 0.3, 0.0, 0.5);
            m.vx += dx / flat * give * push;
            m.vz += dz / flat * give * push;
            if (m.onGround) m.vy += give * 0.3 * push;
        }
        if (touching && kind.contactDamage > 0.0f && in.playerTargetable && m.age % 10 == 0 && host_.hurtPlayer) host_.hurtPlayer(kind.contactDamage, m.x, m.z, 0.0f);
        const bool grounded = m.onGround;
        const double bx = m.vx, by = m.vy, bz = m.vz;
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        const double bounce = std::min(1.0, static_cast<double>(kind.bounciness));
        if (bx != 0.0 && m.vx == 0.0) m.vx = -bx * bounce;
        if (bz != 0.0 && m.vz == 0.0) m.vz = -bz * bounce;
        if (!grounded && m.onGround && by < -0.15) m.vy = -by * bounce;
        // LivingEntity.computeModifiedFriction
        const auto modified = [](double friction, float modifier) { return std::clamp(1.0 - (1.0 - friction) * static_cast<double>(modifier), 0.0, 1.0); };
        const double ground = m.onGround ? modified(static_cast<double>(blockRegistry().state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction), kind.friction) : 1.0;
        m.vy = (m.vy - (m.inWater && kind.buoyant ? -0.02 : 0.08)) * modified(m.inWater ? 0.8 : 0.98, m.inWater ? 1.0f : kind.airDrag);
        m.vx *= ground * modified(m.inWater ? 0.8 : 0.91, m.inWater ? 1.0f : kind.airDrag);
        m.vz *= ground * modified(m.inWater ? 0.8 : 0.91, m.inWater ? 1.0f : kind.airDrag);
        m.fallDistance = 0.0;
    } else if ((sp.traits & kMobSwims) != 0 && m.inWater) {  // (the brain sets the velocity: the water only slows it)
        if (m.mount.ridden && m.mount.steered && !m.dead()) {  // AbstractNautilus.getRiddenInput: it goes where the rider looks, and a quarter as fast backwards
            constexpr double kRadians = 3.14159265358979323846 / 180.0;
            const double yaw = static_cast<double>(m.mount.riderYaw) * kRadians, pitch = static_cast<double>(m.mount.riderPitch) * kRadians;
            const double ahead = m.mount.ahead > 0.0f ? 1.0 : m.mount.ahead < 0.0f ? -0.5 : 0.0;
            const double aside = static_cast<double>(m.mount.sideways), speed = 0.0325 * static_cast<double>(sp.speed);
            const double sy = std::sin(yaw), cy = std::cos(yaw);
            m.vx += (-sy * std::cos(pitch) * ahead + cy * aside) * speed;
            m.vz += (cy * std::cos(pitch) * ahead + sy * aside) * speed;
            m.vy += -std::sin(pitch) * ahead * speed;
            if (m.mount.boostTime > 0) --m.mount.boostTime;  // (the dash's cooldown of forty ticks)
            if (m.mount.jumpPending > 0.0f && m.mount.boostTime == 0) {  // executeRidersJump: a dash along the look
                const double dash = 1.2 * static_cast<double>(m.mount.jumpPending) * static_cast<double>(sp.speed);
                m.vx += -sy * std::cos(pitch) * dash;
                m.vz += cy * std::cos(pitch) * dash;
                m.vy += -std::sin(pitch) * dash;
                m.mount.boostTime = 40;
                if (host_.sound) host_.sound(std::string("entity.") + sp.id + ".dash", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
            m.mount.jumpPending = 0.0f;
        }
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        m.vx *= 0.9;
        m.vy = m.dead() ? m.vy * 0.9 - 0.01 : m.vy * 0.9;
        m.vz *= 0.9;
        m.fallDistance = 0.0;
    } else if ((sp.traits & kMobNoClip) != 0 && !m.dead()) {
        m.x += m.vx;
        m.y += m.vy;
        m.z += m.vz;
        m.vx *= 0.91;
        m.vy *= 0.91;
        m.vz *= 0.91;
    } else if (flies) {
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        m.vx *= 0.91;
        m.vy *= 0.91;
        m.vz *= 0.91;
        if (m.dead()) m.vy -= 0.04;
    } else {
        const double yawRad = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        const double fx = -std::sin(yawRad), fz = std::cos(yawRad);
        // Baby axolotl (Axolotl.tickBabyAnimations): one of its seven animations plays at a time, chosen by whether it plays dead, moves, is in water and is on
        // the ground; the others stop. (The adult's are blends in its model, not these.)
        if (std::string_view(sp.id) == "axolotl" && m.baby()) {
            const bool moving = m.moveSpeed > 0.0f || m.vx * m.vx + m.vz * m.vz > 1.0e-6;
            const ModelAnim chosen = m.stateTicks > 0 ? kAnimAxolotlPlayDead
                                   : moving ? (m.inWater && !m.onGround ? kAnimAxolotlSwim : !m.inWater && m.onGround ? kAnimAxolotlWalk : kAnimAxolotlWalkUnderwater)
                                            : (m.inWater && !m.onGround ? kAnimAxolotlIdleUnderwater : m.inWater && m.onGround ? kAnimAxolotlIdleFloorUnderwater : kAnimAxolotlIdleFloor);
            for (const ModelAnim slot : {kAnimAxolotlSwim, kAnimAxolotlWalk, kAnimAxolotlWalkUnderwater, kAnimAxolotlIdleUnderwater, kAnimAxolotlIdleFloorUnderwater, kAnimAxolotlIdleFloor, kAnimAxolotlPlayDead}) {
                if (slot != chosen) m.animStart[slot] = kAnimNotStarted;
                else if (m.animStart[slot] == kAnimNotStarted) m.animStart[slot] = m.age;  // (startIfStopped)
            }
        }
        // Rabbit (Rabbit.customServerAiStep, aiStep, RabbitMoveControl, RabbitJumpControl): it gets about by hopping. Each landing sets a delay (ten ticks,
        // three when it flees); a hop starts on the ground when that is over and it wants to move, with the jump power of Rabbit.getJumpPower (0.3, 0.2 at a
        // walk, 0.5 up a step or into a wall), and it stands still between hops. A hop lasts fifteen ticks. In water the swim below stays.
        // Rabbit.customServerAiStep: the carrot clock (40 after a raid) runs down by a random 0..2 a tick, in water too.
        if (std::string_view(sp.id) == "rabbit" && m.moreCarrotTicks > 0) m.moreCarrotTicks = std::max(0, m.moreCarrotTicks - randomInt(3));
        if (std::string_view(sp.id) == "rabbit" && !m.inWater) {
            const bool up = m.wantsJump;  // (the step up or the wall the walk met: the jump the generic code would give at once)
            m.wantsJump = false;
            if (m.rabbitJumpDelay > 0) --m.rabbitJumpDelay;
            if (m.onGround && !m.rabbitWasOnGround) m.rabbitJumpDelay = m.panic > 0 ? 3 : 10;  // Rabbit.checkLandingDelay (3 at the flee's speed)
            bool hopped = false;
            if (m.onGround && m.rabbitJumpDelay == 0 && m.rabbitHopDuration == 0 && (m.moveSpeed > 0.0f || up)) {
                const float power = up || m.horizontalCollision ? 0.5f : m.moveSpeed <= 0.6f ? 0.2f : 0.3f;  // Rabbit.getJumpPower
                m.vy = static_cast<double>(power) * static_cast<double>(registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor);
                hopped = true;
                m.rabbitHopTicks = 0;  // Rabbit.startJumping: jumpDuration 15, jumpTicks 0
                m.rabbitHopDuration = 15;
                if (host_.sound) host_.sound("entity.rabbit.jump", m.x, m.y, m.z, 1.0f, ((random() - random()) * 0.2f + 1.0f) * 0.8f, false);
                // Rabbit.jumpFromGround: a hop from rest is pushed forward a little, by moveRelative(0.1, (0, 1.5, 1)), or (0, 0.5, 1) for a baby
                if (m.moveSpeed > 0.0f && m.vx * m.vx + m.vz * m.vz < 0.01) {
                    const double lift = m.baby() ? 0.5 : 1.5, len = std::sqrt(lift * lift + 1.0);
                    m.vy += 0.1 * lift / len;
                    m.vx += fx * 0.1 / len;
                    m.vz += fz * 0.1 / len;
                }
            }
            if (m.onGround && !hopped) m.moveSpeed = 0.0f;  // RabbitMoveControl.tick: on the ground and not jumping, its speed is nothing
            // Rabbit.aiStep: the hop's clock; Rabbit.setupAnimationStates: the head tilt when the idle countdown (180 to 219 ticks) runs out, and the hop's pose
            if (m.rabbitHopTicks != m.rabbitHopDuration) {
                ++m.rabbitHopTicks;
            } else if (m.rabbitHopDuration != 0) {
                m.rabbitHopTicks = 0;
                m.rabbitHopDuration = 0;
            }
            if (m.rabbitIdleTimeout < 0) m.rabbitIdleTimeout = 180 + randomInt(40);
            if (m.rabbitIdleTimeout <= 0 && !m.leashed) {
                m.rabbitIdleTimeout = 180 + randomInt(40);
                m.animStart[kAnimRabbitIdle] = m.age;
            } else if (m.rabbitHopTicks > 0) {
                if (m.animStart[kAnimRabbitHop] == kAnimNotStarted) m.animStart[kAnimRabbitHop] = m.age;
                m.animStart[kAnimRabbitIdle] = kAnimNotStarted;
            } else {
                --m.rabbitIdleTimeout;
                m.animStart[kAnimRabbitHop] = kAnimNotStarted;
            }
            m.rabbitWasOnGround = m.onGround;
        }
        // FloatGoal: an animal in water with its eyes under it paddles up, so it rises to the surface and bobs there instead of walking about the sea floor
        // (the paddling is the jump the game's goal asks for, and the water's own drag and -0.02 below turn it into the bobbing).
        const bool eyesUnderWater =
            m.inWater && registry.state(level.block(fl(m.x), fl(m.y + static_cast<double>(m.height) * 0.85), fl(m.z))).has(kStateWater);
        if (m.inWater && (m.wantsJump || eyesUnderWater)) {
            m.vy += 0.04;  // FloatGoal / JumpControl: it paddles up
        } else if (m.wantsJump && m.onGround) {
            m.vy = 0.42 * static_cast<double>(registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor);
        }
        if ((sp.traits & kMobClimbs) != 0 && m.horizontalCollision && m.target != 0) m.vy = std::max(m.vy, 0.2);  // a spider climbs a wall
        // (and Strider.setSuffocating: a strider out of the lava shivers along at two thirds of its pace)
        const bool cold = std::string_view(sp.id) == "strider" && !m.inLava && !striderStands(level, m);
        const float speed = m.speedValue() * m.moveSpeed * (monster && m.baby() ? 1.5f : 1.0f) * (cold ? 0.66f : 1.0f);  // (Zombie's baby speed modifier: half as fast again)
        // What a walking mob pushes itself with: Mob.setSpeed makes its forward input its speed too, and the input is 0.98 of that, so it speeds up by its speed times itself (a player's
        // input is 1, so a player speeds up by the speed alone): a zombie (0.23) walks at about 2.3 blocks a second, a panicking pig at about 4.
        const double input = static_cast<double>(speed) * 0.98;
        // Which way the push goes: straight ahead, or (LivingEntity.travelRidden) as the rider's keys say, sideways and back as well.
        const bool reins = m.mount.ridden && m.mount.steered && !m.dead();
        // Camel.refuseToMove (CamelAi's sitting): a camel that sits, or is getting up, does not walk, dash or jump for its rider.
        const bool refuses = (std::string_view(sp.id) == "camel" || std::string_view(sp.id) == "camel_husk") && (m.stateTicks > 0 || m.animStart[kAnimCamelStandUp] != kAnimNotStarted);
        const double ahead = reins ? (refuses ? 0.0 : static_cast<double>(m.mount.ahead)) : input, aside = reins && !refuses ? static_cast<double>(m.mount.sideways) : 0.0;
        const double px = fx * ahead + fz * aside, pz = fz * ahead - fx * aside;
        if (std::string_view(sp.id) == "camel" || std::string_view(sp.id) == "camel_husk") {
            // Camel.executeRidersJump: a dash along the rider's look at 22.2 blocks a second times the jump's scale and the camel's speed, with a lift of
            // 1.4285 times the scale and the jump power (0.42); then 55 ticks of cooldown (mount.boostTime), and no jump until it is done. Camel.tick ends the
            // dash on the ground with under 50 ticks left, and plays the dash-ready sound when the cooldown is over.
            if (m.mount.boostTime > 0 && --m.mount.boostTime == 0 && host_.sound) host_.sound("entity.camel.dash_ready", m.x, m.y, m.z, 1.0f, 1.0f, false);
            if (reins && !refuses && m.mount.jumpPending > 0.0f && m.onGround && m.mount.boostTime == 0) {
                const double scale = static_cast<double>(m.mount.jumpPending);
                const float jumpFactor = registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor;
                const double push = 22.2222 * scale * static_cast<double>(sp.speed);
                m.vx += fx * push;
                m.vz += fz * push;
                m.vy += 1.4285 * scale * 0.42 * static_cast<double>(jumpFactor);
                m.mount.boostTime = 55;
                m.camelDashing = true;
                if (host_.sound) host_.sound("entity.camel.dash", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
            m.mount.jumpPending = 0.0f;  // (a camel's jump is its dash: the horse's jump below does not apply)
            if (m.camelDashing && m.mount.boostTime < 50 && (m.onGround || m.inWater)) m.camelDashing = false;
            // Camel.setupAnimationStates: the dash plays while it dashes; the fidget starts each time its idle countdown (80 to 119 ticks) runs out
            if (m.camelDashing) {
                if (m.animStart[kAnimCamelDash] == kAnimNotStarted) m.animStart[kAnimCamelDash] = m.age;
            } else {
                m.animStart[kAnimCamelDash] = kAnimNotStarted;
            }
            if (m.camelIdleTimeout <= 0) {
                m.camelIdleTimeout = 80 + randomInt(40);
                m.animStart[kAnimCamelIdle] = m.age;
            } else {
                --m.camelIdleTimeout;
            }
        }
        if (reins && m.mount.jumpPending > 0.0f && m.onGround) {  // AbstractHorse.executeRidersJump
            const double scale = static_cast<double>(m.mount.jumpPending);
            const float jumpFactor = registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor;
            m.vy = static_cast<double>(m.mount.jumpStrength) * scale * static_cast<double>(jumpFactor);
            if (ahead > 0.0) {  // (and a push forward)
                m.vx += fx * 0.4 * scale;
                m.vz += fz * 0.4 * scale;
            }
            m.mount.jumpPending = 0.0f;
            if (host_.sound) host_.sound("entity.horse.jump", m.x, m.y, m.z, 0.4f, 1.0f, false);
        }
        if (m.inWater) {
            if (m.moveSpeed > 0.0f) { m.vx += px * 0.02; m.vz += pz * 0.02; }
            if (m.moveSpeed > 0.0f && m.horizontalCollision) m.vy += 0.04;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            m.vx *= 0.8;
            m.vz *= 0.8;
            m.vy = m.vy * 0.8 - 0.02;
            m.fallDistance = 0.0;
        } else if (m.inLava && !striderStands(level, m)) {
            if (m.moveSpeed > 0.0f) { m.vx += px * 0.02; m.vz += pz * 0.02; }
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            m.vx *= 0.5;
            m.vz *= 0.5;
            m.vy = m.vy * 0.5 - 0.02;
            m.fallDistance = 0.0;
        } else {
            const float blockFriction = m.onGround ? registry.state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction : 1.0f;
            const double friction = static_cast<double>(blockFriction) * 0.91;
            // On slippery ground (more than 0.6) the speed is cut by the cube of the BLOCK's friction (not of the block's times 0.91); in the air 0.02.
            const double groundSpeed = blockFriction > 0.6f ? static_cast<double>(speed) * (0.21600002 / (static_cast<double>(blockFriction) * blockFriction * blockFriction)) : static_cast<double>(speed);
            const double accel = m.onGround ? groundSpeed : reins ? static_cast<double>(speed) * 0.1 : 0.02;  // (a ridden one's flying speed is a tenth of its speed)
            m.vx += px * accel;
            m.vz += pz * accel;
            const bool wasGround = m.onGround;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            if (m.onGround && !wasGround) {  // landed: the fall is paid for
                // AbstractCubeMob.tick: a slime, a magma cube or a sulfur cube that lands puts its goo out in a ring round its foot: size * 16 bits, where size is
                // twice the width, scattered over a radius of half of it. (The goo's particle is ITEM_SLIME, FLAME or SULFUR_CUBE_GOO.)
                if ((m.species->traits & kMobCube) != 0 && host_.particle) {
                    const float size = m.width * 2.0f;
                    const double radius = static_cast<double>(size) / 2.0;
                    const std::string_view cube = m.species->id;
                    const char* goo = cube == "sulfur_cube" ? "sulfur_cube_goo" : cube == "magma_cube" ? "flame" : "item_slime";
                    for (int i = 0; static_cast<float>(i) < size * 16.0f; ++i) {
                        const float dir = random() * 6.2831855f;
                        const float d = random() * 0.5f + 0.5f;
                        const double xd = static_cast<double>(std::sin(dir) * static_cast<float>(radius) * d);
                        const double zd = static_cast<double>(std::cos(dir) * static_cast<float>(radius) * d);
                        host_.particle(goo, m.x + xd, m.y, m.z + zd, 0.0, 0.0, 0.0);
                    }
                }
                if ((m.species->traits & kMobCube) != 0 && host_.sound) {
                    // AbstractCubeMob.tick: then the squish of the landing, at getSquishSound's event (the tiny one's own; a sulfur cube with a block inside
                    // bounces, SulfurCube.getSquishSound), getSoundVolume and the pitch ((random - random) * 0.2 + 1) / 0.8.
                    const std::string_view cube = sp.id;
                    std::string squish;
                    if (cube == "sulfur_cube") squish = m.size <= 1 ? "entity.small_sulfur_cube.squish" : m.carried != Block::Air ? "entity.sulfur_cube.bounce" : "entity.sulfur_cube.squish";
                    else if (cube == "magma_cube") squish = m.size <= 1 ? "entity.magma_cube.squish_small" : "entity.magma_cube.squish";
                    else squish = m.size <= 1 ? "entity.slime.squish_small" : "entity.slime.squish";
                    const float pitch = ((random() - random()) * 0.2f + 1.0f) / 0.8f;
                    host_.sound(squish, m.x, m.y + 0.5, m.z, soundVolume(sp.id, m.size, m.baby()), pitch, sp.kind != MobKind::Passive);
                }
                const double fall = m.fallDistance;
                if (m.mount.ridden) m.mount.landedFall = static_cast<float>(fall);
                // FarmlandBlock.fallOn: a living thing that lands from more than half a block may trample the farmland under it (a chance of the fall
                // less a half), when mob griefing is on and its box is over 0.512 in width squared times height; it turns to dirt (turnToBaseBlock).
                if (fall > 0.5 && in.mobGriefing && m.width * m.width * m.height > 0.512f && host_.setBlock) {
                    const int fx = fl(m.x), fy = fl(m.y - 0.500001), fz = fl(m.z);
                    if (random() < fall - 0.5 && registry.type(level.block(fx, fy, fz)).name == "farmland") {
                        if (const auto dirt = registry.find("dirt")) host_.setBlock(fx, fy, fz, *dirt);
                    }
                }
                const bool horse = isHorseKind(sp.id);  // (safe_fall_distance 6 and fall_damage_multiplier 0.5)
                const double safe = horse ? 6.0 : 3.0;
                if (fall > safe && (sp.traits & kMobNoFallDamage) == 0 && !m.dead()) {
                    m.invulnerable = 0;
                    const double damage = horse ? std::floor((fall + 1.0e-6 - safe) * 0.5) : std::ceil(fall - safe);
                    if (damage > 0.0) hurt(m.id, static_cast<float>(damage), m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
                }
            }
            if (m.onGround) m.fallDistance = 0.0;
            m.vy = (m.vy - 0.08) * 0.98;
            if ((sp.traits & kMobSlowFall) != 0 && m.vy < -0.1) m.vy = -0.1;  // a chicken flaps
            m.vx *= friction;
            m.vz *= friction;
        }
        striderFloat(level, m);
        // (A path the mob cannot walk — a wall it did not know about — is given up in follow(), as PathNavigation.doStuckDetection does.)
    }

    // ---- looks ----
    // The body turns to face where it is going; the head's turn pulls the body round when it is beyond 75 degrees (kept by lookAt).
    const double travelled = std::sqrt((m.x - m.xo) * (m.x - m.xo) + (m.z - m.zo) * (m.z - m.zo));
    m.limbSpeedO = m.limbSpeed;
    m.limbPosO = m.limbPos;
    m.limbSpeed += (std::min(static_cast<float>(travelled) * 4.0f, 1.0f) - m.limbSpeed) * 0.4f;
    m.limbPos += m.limbSpeed;
    // Footsteps: every 1.7 blocks or so (Entity.walkDist and nextStep).
    if (!m.dead() && m.onGround && !m.inWater && travelled > 0.0) {
        m.stepDist += travelled;
        if (m.stepDist > 1.7) {
            m.stepDist = 0.0;
            if (host_.sound) {
                // The block the mob stands on (Entity.playStepSound's onPos) and the one at its feet: camel sand, and a strider in lava.
                const BlockRegistry& reg = blockRegistry();
                const Block below = in.level != nullptr ? in.level->block(fl(m.x), fl(m.y - 0.2), fl(m.z)) : Block::Air;
                const Block feet = in.level != nullptr ? in.level->block(fl(m.x), fl(m.y), fl(m.z)) : Block::Air;
                const bool onSand = in.tags != nullptr && in.tags->contains("#minecraft:camel_sand_step_sound_blocks", static_cast<std::size_t>(reg.state(below).block));
                const bool inLava = reg.type(feet).name == "lava";
                const FootStep step = footStep(m, onSand, inLava);
                host_.sound(step.event, m.x, m.y, m.z, step.volume, 1.0f, sp.kind != MobKind::Passive);
            }
        }
    }

    if (m.trader) tickVillager(m, in);
}

// ---------------------------------------------------------------------------------------------------------------
// The villagers' jobs

// Whether another live villager already works at this block (the POI claim: one job site, one villager).
bool Mobs::workstationClaimed(int selfId, const std::array<int, 3>& pos) const {
    for (const Mob& other : mobs_) {
        if (other.id == selfId || other.dead() || !other.trader) continue;
        if (other.trader->workstation == pos) return true;
    }
    return false;
}

// Villager.updateTrades: the offers of one level of its profession, drawn from the game's trade sets, added to the ones it already makes.
bool Mobs::addTrades(Mob& m, int level, const MobTick& in) {
    if (in.trades == nullptr || !m.trader || m.trader->profession.empty()) return false;
    std::vector<MerchantOffer> offers = in.trades->rollOffers(m.trader->profession, level, tradeRng_, in.enchantments);
    if (offers.empty()) return false;
    m.trader->offers.insert(m.trader->offers.end(), std::make_move_iterator(offers.begin()), std::make_move_iterator(offers.end()));
    return true;
}

// The job of a villager, once a second: a free workstation within sixteen blocks gives it a profession and the two offers of a novice
// (Villager.assignProfessionWhenSpawned and the "acquire_job" behaviour, PoiManager's sixteen-block search); a workstation that is gone takes
// the job and its offers away. (A used-up offer comes back at the job site: see villagerWork in mob_goals.cpp.)
void Mobs::tickVillager(Mob& m, const MobTick& in) {
    if (!m.trader || in.level == nullptr || m.dead() || m.baby()) return;  // (a child has no job)
    tickVillagerLove(m);
    VillagerTrader& trader = *m.trader;
    const Level& level = *in.level;
    const bool check = m.age % 20 == 0;

    if (check && trader.profession.empty() && in.trades != nullptr) {
        const int bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
        std::array<int, 3> best{-1, -1, -1};
        std::string profession;
        int bestDistance = std::numeric_limits<int>::max();
        for (int dy = -4; dy <= 3; ++dy) {
            for (int dz = -16; dz <= 16; ++dz) {
                for (int dx = -16; dx <= 16; ++dx) {
                    const int distance = dx * dx + dz * dz;
                    if (distance > 16 * 16 || distance >= bestDistance) continue;
                    if (!level.isLoaded(bx + dx, bz + dz)) continue;
                    const Block block = level.block(bx + dx, by + dy, bz + dz);
                    const char* job = professionOfWorkstation(blockRegistry().type(block).name);
                    if (job == nullptr || *job == '\0') continue;
                    const std::array<int, 3> pos{bx + dx, by + dy, bz + dz};
                    if (workstationClaimed(m.id, pos)) continue;
                    best = pos;
                    bestDistance = distance;
                    profession = job;
                }
            }
        }
        if (best[0] >= 0 && !profession.empty()) {  // a free job site: it takes the profession the block gives, and becomes a novice
            trader.workstation = best;
            trader.profession = profession;
            trader.level = 1;
            trader.xp = 0;
            trader.offers.clear();
            addTrades(m, 1, in);
            falcon::log::line("villager #%d took the job of %s at %d %d %d\n", m.id, profession.c_str(), best[0], best[1], best[2]);
        }
    }

    if (check && !trader.profession.empty() && trader.workstation[0] >= 0) {  // the job site is still there, and still the same job
        const std::array<int, 3> pos = trader.workstation;
        if (level.isLoaded(pos[0], pos[2])) {
            const char* job = professionOfWorkstation(blockRegistry().type(level.block(pos[0], pos[1], pos[2])).name);
            if (job == nullptr || *job == '\0' || trader.profession != job) {  // Villager loses its job when its workstation is gone
                falcon::log::line("villager #%d lost the job of %s\n", m.id, trader.profession.c_str());
                trader.profession.clear();
                trader.level = 0;
                trader.xp = 0;
                trader.workstation = {-1, -1, -1};
                trader.offers.clear();
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Shots

void Mobs::shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId, int warmup) {
    Projectile p;
    p.kind = kind;
    p.id = nextId_++;
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.vx = vx;
    p.vy = vy;
    p.vz = vz;
    p.damage = damage;
    p.ownerId = ownerId;
    p.warmup = warmup;
    shots_.push_back(p);
}

// Whether a flying shot has just got into somebody: the player, or (for those that can meet one) a creature that is not its shooter. Looked at every step
// of its way, so a fast one cannot pass from one side of a body to the other between two ticks.
bool Mobs::shotArrived(const Projectile& p, const MobTick& in) {
    const auto inPlayer = [&](double x, double y, double z) {
        const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.2;
        return std::abs(x - in.player[0]) < hw && std::abs(z - in.player[2]) < hw && y > in.player[1] - 0.2 && y < in.player[1] + static_cast<double>(in.playerHeight) + 0.2;
    };
    if (in.playerTargetable && p.ownerId >= 0 && inPlayer(p.x, p.y, p.z) && !inPlayer(p.xo, p.yo, p.zo)) return true;
    const bool snowball = p.kind == Projectile::Kind::Snowball;
    const bool meetsCreatures = p.kind == Projectile::Kind::Arrow || (p.ownerId <= 0 && (snowball || p.kind == Projectile::Kind::SmallFireball ||
                                p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::DragonFireball));
    if (!meetsCreatures) return false;
    const Aabb now{p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25};
    const Aabb before{p.xo - 0.25, p.yo - 0.25, p.zo - 0.25, p.xo + 0.25, p.yo + 0.25, p.zo + 0.25};
    for (const Mob& m : mobs_) {
        if (m.dead() || m.id == p.ownerId || (snowball && m.species->kind != MobKind::Hostile)) continue;
        if (shotMeets(m, now) && !shotMeets(m, before) && std::find(p.pierced.begin(), p.pierced.end(), m.id) == p.pierced.end()) return true;
    }
    return false;
}

// ShulkerBullet.selectNextMoveDirection: the bullet picks the way it flies next, on the block grid, towards the player's block (the block of their
// feet, with their height half again up). Two blocks or more from that block's centre, it takes a free neighbour on an axis that leads it nearer,
// other than the axis it came along (avoidAxis, -1 for none); with none, a random free one (Direction.getRandom, five tries). Close to the target it
// flies straight at it. The steering velocity is 0.15 a tick towards the next point, kept for 10 to 50 ticks (flightSteps).
void shulkerBulletSelect(const Level& level, Projectile& p, const MobTick& in, int avoidAxis, const std::function<int(int)>& roll) {
    // Direction.values(): down, up, north, south, west, east
    static constexpr int kSteps[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    const int tx = fl(in.player[0]), tz = fl(in.player[2]);
    const double yOffset = static_cast<double>(in.playerHeight) * 0.5;
    const int ty = fl(in.player[1] + yOffset);
    double targetX = tx + 0.5, targetY = ty + yOffset, targetZ = tz + 0.5;
    int step = -1;  // the direction it takes (-1: none, when it is close to the target)
    const double cx = tx + 0.5 - p.x, cy = ty + 0.5 - p.y, cz = tz + 0.5 - p.z;
    if (cx * cx + cy * cy + cz * cz >= 4.0) {  // (BlockPos.closerToCenterThan two blocks)
        const int cur[3] = {fl(p.x), fl(p.y), fl(p.z)};
        const auto empty = [&](int dir) { return level.block(cur[0] + kSteps[dir][0], cur[1] + kSteps[dir][1], cur[2] + kSteps[dir][2]) == Block::Air; };
        std::vector<int> options;
        if (avoidAxis != 0) {
            if (cur[0] < tx && empty(5)) options.push_back(5);
            else if (cur[0] > tx && empty(4)) options.push_back(4);
        }
        if (avoidAxis != 1) {
            if (cur[1] < ty && empty(1)) options.push_back(1);
            else if (cur[1] > ty && empty(0)) options.push_back(0);
        }
        if (avoidAxis != 2) {
            if (cur[2] < tz && empty(3)) options.push_back(3);
            else if (cur[2] > tz && empty(2)) options.push_back(2);
        }
        step = roll(6);
        if (options.empty()) {
            for (int attempts = 5; !empty(step) && attempts > 0; --attempts) step = roll(6);
        } else {
            step = options[static_cast<std::size_t>(roll(static_cast<int>(options.size())))];
        }
        targetX = p.x + kSteps[step][0];
        targetY = p.y + kSteps[step][1];
        targetZ = p.z + kSteps[step][2];
    }
    p.shulkerStep = step < 0 ? std::array<int, 3>{0, 0, 0} : std::array<int, 3>{kSteps[step][0], kSteps[step][1], kSteps[step][2]};
    const double xa = targetX - p.x, ya = targetY - p.y, za = targetZ - p.z;
    const double distance = std::sqrt(xa * xa + ya * ya + za * za);
    if (distance == 0.0) {
        p.shulkerDelta = {0.0, 0.0, 0.0};
    } else {
        p.shulkerDelta = {xa / distance * 0.15, ya / distance * 0.15, za / distance * 0.15};
    }
    p.shulkerSteps = 10 + roll(5) * 10;
}

void Mobs::tickShots(const MobTick& in) {
    const Level& level = *in.level;
    const std::function<int(int)> roll = [this](int bound) { return randomInt(bound); };
    for (Projectile& p : shots_) {
        const int pcx = chunkOf(fl(p.x));
        const int pcz = chunkOf(fl(p.z));
        if (in.isChunkRendered && !in.isChunkRendered(pcx, pcz)) {
            p.age = 10000;
            continue;
        }
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        ++p.age;
        if (p.kind == Projectile::Kind::Fangs) {
            // EvokerFangs.tick: it stands where it was raised, bites eight ticks after coming up, and is gone twelve ticks after that. The bite is a
            // box of its own against the player's, six damage scaled by the difficulty (EvokerFangs.damage), and a shout.
            if (p.age == p.warmup + 8) {
                if (mobLogEnabled()) falcon::log::line("mob: a fang bites at %.2f %.2f %.2f\n", p.x, p.y, p.z);
                const double half = 0.5 + static_cast<double>(in.playerWidth) / 2.0;
                if (in.playerTargetable && std::abs(p.x - in.player[0]) < half && std::abs(p.z - in.player[2]) < half && in.player[1] < p.y + 1.5 &&
                    in.player[1] + static_cast<double>(in.playerHeight) > p.y) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x, p.z, 0.5f);
                    if (host_.sound) host_.sound("entity.evoker_fangs.attack", p.x, p.y + 0.2, p.z, 1.0f, 1.0f, true);
                }
            }
            if (p.age > p.warmup + 20) p.age = 100000;
            continue;
        }
        if (p.kind == Projectile::Kind::ShulkerBullet) {
            // ShulkerBullet.tick: while its target lives it steers its velocity towards its way (the delta, grown by 2.5% and kept within one) at a fifth
            // of the difference each tick; with none it falls (gravity 0.04). A hit is four damage and ten seconds of Levitation, and a block destroys it.
            if (!p.shulkerAimed) {  // (the constructor's selectNextMoveDirection, with the shulker's own attach axis unknown: none avoided)
                p.shulkerAimed = true;
                shulkerBulletSelect(level, p, in, -1, roll);
            }
            const bool alive = in.playerTargetable;
            if (alive) {
                for (double& d : p.shulkerDelta) d = std::clamp(d * 1.025, -1.0, 1.0);
                p.vx += (p.shulkerDelta[0] - p.vx) * 0.2;
                p.vy += (p.shulkerDelta[1] - p.vy) * 0.2;
                p.vz += (p.shulkerDelta[2] - p.vz) * 0.2;
            } else {
                p.vy -= 0.04;
            }
            p.x += p.vx;
            p.y += p.vy;
            p.z += p.vz;
            const double tx = in.player[0] - p.x, ty = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - p.y, tz = in.player[2] - p.z;
            const double length = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
            if (in.playerTargetable && length < 0.8) {
                const bool blocked = host_.shieldBlocks && host_.shieldBlocks(p.x - p.vx, p.z - p.vz);
                if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
                if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                if (host_.effectPlayer && !blocked) host_.effectPlayer("levitation", 200, 0);
                if (host_.sound) host_.sound("entity.shulker_bullet.hit", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (mobBlocks(level.block(fl(p.x), fl(p.y), fl(p.z)))) {
                if (host_.sound) host_.sound("entity.shulker_bullet.hit", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (alive) {
                // The server's grid steering (ShulkerBullet.tick, after the move): a step that runs out picks the next way, as does a step into a
                // cell with a solid floor, or one that leaves the target's block line on its axis.
                if (p.shulkerSteps > 0 && --p.shulkerSteps == 0) {
                    const int axis = p.shulkerStep[0] != 0 ? 0 : p.shulkerStep[1] != 0 ? 1 : p.shulkerStep[2] != 0 ? 2 : -1;
                    shulkerBulletSelect(level, p, in, axis, roll);
                }
                const int cur[3] = {fl(p.x), fl(p.y), fl(p.z)};
                if (p.shulkerStep[0] != 0 || p.shulkerStep[1] != 0 || p.shulkerStep[2] != 0) {
                    const int axis = p.shulkerStep[0] != 0 ? 0 : p.shulkerStep[1] != 0 ? 1 : 2;
                    const int next[3] = {cur[0] + p.shulkerStep[0], cur[1] + p.shulkerStep[1], cur[2] + p.shulkerStep[2]};
                    // (Level.loadedAndEntityCanStandOn: the block under the next cell is solid)
                    if (mobBlocks(level.block(next[0], next[1] - 1, next[2]))) {
                        shulkerBulletSelect(level, p, in, axis, roll);
                    } else {
                        const int feet[3] = {fl(in.player[0]), fl(in.player[1]), fl(in.player[2])};
                        if (cur[axis] == feet[axis]) shulkerBulletSelect(level, p, in, axis, roll);
                    }
                }
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Arrow && p.stuck > 0) {
            ++p.stuck;
            // AbstractArrow.shouldFall / startFalling: the block it was in has gone, so it drops with a little of a push.
            if (mobBlocks(level.block(p.inBlock[0], p.inBlock[1], p.inBlock[2]))) continue;
            p.stuck = 0;
            p.age = 0;
            p.vx = static_cast<double>(random()) * 0.2 - 0.1;
            p.vz = static_cast<double>(random()) * 0.2 - 0.1;
        }
        // AbstractHurtingProjectile.tick: a fireball or a skull gathers speed, a tenth of a block a tick more along its way, of which 0.95 is kept (0.8 in water).
        if (p.kind == Projectile::Kind::SmallFireball || p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::DragonFireball ||
            p.kind == Projectile::Kind::WitherSkull) {
            if (const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz); speed > 1.0e-7) {
                const double inertia = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater) ? 0.8 : 0.95;
                const double gain = (speed + 0.1) * inertia / speed;
                p.vx *= gain, p.vy *= gain, p.vz *= gain;
            }
        }
        // Short steps, so a fast arrow does not jump through a wall or a body, and one that hits stops there rather than a block or two past it.
        bool hitBlock = false;
        int hitX = 0, hitY = 0, hitZ = 0;  // (the block, once one is met: the arrow is left just outside it)
        const int steps = std::max(1, static_cast<int>(std::ceil(std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz) / 0.1)));
        for (int step = 0; step < steps && !hitBlock; ++step) {
            const double nextX = p.x + p.vx / steps, nextY = p.y + p.vy / steps, nextZ = p.z + p.vz / steps;
            if (mobBlocks(level.block(fl(nextX), fl(nextY), fl(nextZ)))) {
                hitBlock = true;
                hitX = fl(nextX);
                hitY = fl(nextY);
                hitZ = fl(nextZ);
            } else {
                p.x = nextX, p.y = nextY, p.z = nextZ;
                if (shotArrived(p, in)) break;
            }
        }
        // TargetBlock.onProjectileHit: the block it came to, the face it struck (it was flying along the axis of that face), and the point of
        // the hit -- the arrow's own, just short of the block again, which is the point TargetBlock reads its strength from.
        // A projectile that lands on a block is a game event (GameEvent.PROJECTILE_LAND, from the shot's owner): the wardens near by hear it, and
        // the player's own shot angers them at the player.
        if (hitBlock) hearVibration(hitX + 0.5, hitY + 0.5, hitZ + 0.5, false, playerSurvives_, p.ownerId == projectiles::kPlayerOwner);
        if (hitBlock && host_.projectileHitBlock) {
            const double ax = std::fabs(p.vx), ay = std::fabs(p.vy), az = std::fabs(p.vz);
            const int face = ax >= ay && ax >= az ? (p.vx > 0.0 ? 1 : 0) : ay >= az ? (p.vy > 0.0 ? 3 : 2) : (p.vz > 0.0 ? 5 : 4);
            host_.projectileHitBlock(hitX, hitY, hitZ, face, p.x, p.y, p.z, p.kind == Projectile::Kind::Arrow, p.flame, p);
        }
        if (p.kind == Projectile::Kind::WindCharge) {
            // AbstractWindCharge.onHitEntity: a creature it meets, other than the one that sent it, takes one point from the wind charge (the
            // windCharge source, with a knockback of 0.4), and the charge bursts there. A deflected one is the player's blow, and the kill it makes is
            // the player's, with the breeze_wind_charge as its direct entity (the blowback advancement).
            const Aabb point{p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25};
            bool metCreature = false;
            // Breeze.isInvulnerableTo: a breeze takes no harm from another breeze, and a breeze's charge is one (the source's entity is its owner).
            // The charge still bursts on it, with no blow and no push.
            bool ownerIsBreeze = false;
            for (const Mob& o : mobs_) {
                if (o.id == p.ownerId) ownerIsBreeze = std::string_view(o.species->id) == "breeze";
            }
            for (Mob& m : mobs_) {
                if (m.dead() || m.id == p.ownerId || !shotMeets(m, point)) continue;
                const bool invulnerable = ownerIsBreeze && std::string_view(m.species->id) == "breeze";
                const bool landed = !invulnerable && hurt(m.id, 1.0f, p.x - p.vx, p.z - p.vz, 0.4f, /*byPlayer=*/p.ownerId < 0);
                if (landed && m.dead() && p.ownerId < 0 && host_.playerProjectileKill) {
                    const double reach = std::hypot(m.x - in.player[0], m.z - in.player[2]);  // (the player's position at the kill)
                    host_.playerProjectileKill(std::string(m.species->id), "breeze_wind_charge", reach);
                }
                metCreature = true;
                break;
            }
            // BreezeWindCharge: a point of damage and a hard shove; it bursts on whatever it meets. The player's own charge, once turned back, never
            // meets the player who turned it (Projectile.canHitEntity: not the owner).
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.3;
            const bool met = p.ownerId != projectiles::kPlayerOwner && in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.5 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.3;
            if (met && host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 1.2f);
            if (met || hitBlock || metCreature) {
                if (host_.particle) host_.particle("gust_emitter_small", p.x, p.y, p.z, 1.0, 0.0, 0.0);
                if (host_.sound) host_.sound("entity.breeze.wind_burst", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Potion) {
            // ThrownSplashPotion: it breaks on a block or a body, and a player within four blocks of it gets what it holds.
            const double dx = in.player[0] - p.x, dy = in.player[1] + static_cast<double>(in.playerHeight) * 0.5 - p.y, dz = in.player[2] - p.z;
            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (hitBlock || distance < 0.8 || p.age > 100) {
                if (in.playerTargetable && distance < 4.0 && host_.arrowEffects) host_.arrowEffects(p.effects);
                if (host_.sound) host_.sound("entity.splash_potion.break", p.x, p.y, p.z, 1.0f, 1.0f, true);
                if (host_.particle) host_.particle("splash", p.x, p.y, p.z, 0.0, 0.0, 0.0);
                p.age = 100000;
            }
            p.vx *= 0.99;
            p.vy = p.vy * 0.99 - 0.05;
            p.vz *= 0.99;
            continue;
        }
        if (p.kind == Projectile::Kind::Spit) {
            // LlamaSpit: a point of damage on what it meets, a heavy fall, and it is seen as the specks it leaves.
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.25;
            const bool met = in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.25 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.25;
            if (met && host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
            if (host_.particle) host_.particle("poof", p.x, p.y, p.z, 0.0, 0.0, 0.0);
            if (met || hitBlock || p.age > 100) p.age = 100000;
            // LlamaSpit.tick: a spit that is in water is discarded, before it moves on (isInWater). Falcon looks at the cell it is in.
            else if (blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater)) p.age = 100000;
            p.vx *= 0.99;
            p.vy = p.vy * 0.99 - 0.06;
            p.vz *= 0.99;
            continue;
        }
        if (p.kind == Projectile::Kind::Trident) {
            // ThrownTrident from a mob: eight points to what it meets, and it stands where it lands (nobody may pick it up).
            if (p.stuck > 0) {
                ++p.stuck;
                continue;
            }
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.25;
            const bool met = in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.25 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.25;
            if (met) {
                if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.3f);
                if (host_.sound) host_.sound("item.trident.hit", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (hitBlock) {
                p.stuck = 1;
                p.inBlock = {hitX, hitY, hitZ};
                p.vx = p.vy = p.vz = 0.0;
                if (host_.sound) host_.sound("item.trident.hit_ground", p.x, p.y, p.z, 1.0f, 1.0f, true);
            } else {
                p.vx *= 0.99;
                p.vy = p.vy * 0.99 - 0.05;
                p.vz *= 0.99;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Snowball) {
            // Snowball.onHitEntity: a push for any monster, three damage for a blaze, and it breaks on what it meets.
            bool met = false;
            for (const Mob& m : mobs_) {
                if (m.dead() || m.species->kind != MobKind::Hostile || !m.box().intersects({p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25})) continue;
                const int id = m.id;
                if (std::string_view(m.species->id) == "blaze") hurt(id, p.damage, p.x - p.vx, p.z - p.vz, 0.4f, false);
                else push(id, 0.4f, -p.vx, -p.vz);
                met = true;
                break;
            }
            if (met || hitBlock || p.age > 100) {
                if (host_.particle) host_.particle("item_snowball", p.x, p.y, p.z, 0.0, 0.0, 0.0);
                p.age = 100000;
            }
            p.vx *= 0.99;
            p.vy = p.vy * 0.99 - 0.03;
            p.vz *= 0.99;
            continue;
        }
        if (p.kind == Projectile::Kind::WitherSkull) {
            // WitherSkull.onHit: eight damage and Wither II, and a small blast where it lands.
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.3;
            const bool met = in.playerTargetable && std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.3 &&
                             p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.3;
            if (met) {
                const bool blocked = host_.shieldBlocks && host_.shieldBlocks(p.x - p.vx, p.z - p.vz);
                if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.3f);
                if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                if (host_.effectPlayer && !blocked && in.difficulty >= 2) host_.effectPlayer("wither", in.difficulty >= 3 ? 800 : 200, 1);
            }
            if (met || hitBlock) {
                if (host_.explode && in.mobGriefing) host_.explode(p.x, p.y, p.z, 1.0f);
                p.age = 100000;
            }
            continue;
        }
        // The player's own arrow (projectiles::kPlayerOwner, a negative id): what it meets is a mob, and the blow counts as the player's
        // (Mobs::hurt's byPlayer, so a kill drops its loot and pays its experience exactly as a blow by hand does). A piercing arrow goes
        // through the body and on to the next.
        // (nobody's shot -- owner 0, a dispenser's -- meets creatures as well, and the kill is not the player's)
        // EnderMan.hurtServer: a projectile never reaches it; it is somewhere else before the arrow gets there.
        if (in.level != nullptr) {
            const Aabb dodge{p.x - 1.0, p.y - 1.0, p.z - 1.0, p.x + 1.0, p.y + 1.0, p.z + 1.0};
            for (Mob& m : mobs_) {
                if (m.dead() || m.id == p.ownerId || (m.species->traits & kMobTeleports) == 0 || !dodge.intersects(m.box())) continue;
                MobBrain brain(*this, m, in);
                (void)brain.teleportRandom();
            }
        }
        const bool mobArrow = p.ownerId > 0 && p.kind == Projectile::Kind::Arrow;  // (a skeleton's arrow meets whatever stands in its way)
        if (p.ownerId <= 0 || mobArrow) {
            const Aabb point{p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25};
            bool blast = false;  // a large fireball goes off where it met a creature (LargeFireball.onHit, which runs for an entity hit too)
            for (Mob& m : mobs_) {
                if (m.dead() || m.id == p.ownerId || !shotMeets(m, point) || std::find(p.pierced.begin(), p.pierced.end(), m.id) != p.pierced.end()) continue;
                if (m.dragonState && p.kind == Projectile::Kind::Arrow && dragonSits(m.dragonPhase)) {  // (AbstractDragonSittingPhase.onHurt: it burns the arrow and takes nothing)
                    p.flame = true;
                    p.vx *= -0.1;
                    p.vy *= -0.1;
                    p.vz *= -0.1;
                    break;
                }
                // Breeze.deflection: every projectile but its own wind charge bounces off the breeze (the deflects_projectiles tag is the breeze
                // alone), the way ProjectileDeflection.REVERSE sends it: its motion is multiplied by -0.5.
                if (p.kind != Projectile::Kind::WindCharge && std::string_view(m.species->id) == "breeze") {
                    p.vx *= -0.5;
                    p.vy *= -0.5;
                    p.vz *= -0.5;
                    if (host_.sound) host_.sound("entity.breeze.deflect", p.x, p.y, p.z, 1.0f, 1.0f, true);
                    break;
                }
                // AbstractArrow.onHitEntity: the damage is the arrow's own base damage times the speed it still has, and a critical arrow
                // (a full draw) gains a random part of half of it again.
                const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                if (p.crit) amount += static_cast<float>(randomInt(static_cast<int>(amount) / 2 + 2));
                const bool fireball = p.kind == Projectile::Kind::SmallFireball;
                const bool dragonFire = p.kind == Projectile::Kind::DragonFireball;  // (its blow is the fireball's own damage, and it sets nothing alight)
                // (LargeFireball.onHitEntity: a flat six, too, whatever speed it has gathered on the way)
                if (fireball || dragonFire || p.kind == Projectile::Kind::LargeFireball) amount = p.damage;
                // LivingEntity.hurt's own 0.4 knockback, then AbstractArrow.doKnockback's punch once the hit counted: a push along the arrow's horizontal
                // motion of level * 0.6 * (1 - knockback resistance), and a lift of 0.1. It goes straight into the velocity (Entity.push), not through LivingEntity.knockback.
                m.killedByFireball = p.kind == Projectile::Kind::LargeFireball && p.ownerId < 0;
                // The blow as the death's tables see it: a mob's arrow is its shooter's (attacker: skeleton), and the projectile is the direct attacker.
                const Mob* shooter = p.ownerId > 0 ? find(p.ownerId) : nullptr;
                m.killAttacker = shooter != nullptr ? std::string(shooter->species->id) : std::string();
                m.killDirect = p.kind == Projectile::Kind::Arrow ? "arrow" : (p.kind == Projectile::Kind::SmallFireball || p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::DragonFireball) ? "fireball" : "projectile";
                const bool landed = hurt(m.id, amount, p.x - p.vx, p.z - p.vz, 0.4f, /*byPlayer=*/p.ownerId < 0);
                m.killAttacker.clear();
                m.killDirect.clear();
                if (landed && m.dead() && p.ownerId < 0 && p.kind == Projectile::Kind::Arrow) {
                    // (a piercing arrow keeps every body it has killed: KilledByArrowTrigger gets that whole list)
                    p.killed.push_back(std::string(m.species->id));
                    const double reach = std::hypot(m.x - in.player[0], m.z - in.player[2]);  // (the player's position at the kill: the origin of a distance)
                    if (host_.arrowKill) host_.arrowKill(std::string(m.species->id), p.fromCrossbow, p.killed, reach);
                }
                if (landed && m.dead() && p.ownerId < 0 && (p.kind == Projectile::Kind::SmallFireball || p.kind == Projectile::Kind::LargeFireball) && host_.playerProjectileKill) {
                    // (a fireball the player threw, or sent back, that leaves the mob dead is the player's kill, as an arrow is)
                    const double reach = std::hypot(m.x - in.player[0], m.z - in.player[2]);
                    host_.playerProjectileKill(std::string(m.species->id), p.kind == Projectile::Kind::LargeFireball ? "fireball" : "small_fireball", reach);
                }
                if (landed && p.ownerId < 0 && p.kind == Projectile::Kind::Arrow && host_.playerArrowHurt) host_.playerArrowHurt(amount, p.spectral);
                // SpectralArrow.doPostHurtEffects: a spectral arrow that hurt a living thing gives it the glowing effect for its 200 ticks (the outline).
                if (landed && p.spectral && !m.dead()) addEffect(m.id, "glowing", 200, 0);
                m.killedByFireball = false;
                if (landed && p.knockback > 0.0f) {
                    const double horizontal = std::sqrt(p.vx * p.vx + p.vz * p.vz);
                    const double resist = 1.0 - static_cast<double>(meleeKnockbackResistance(m.species->id));
                    if (horizontal > 0.0 && resist > 0.0) {
                        const double scale = static_cast<double>(p.knockback) * 0.6 * resist / horizontal;
                        m.vx += p.vx * scale;
                        m.vy += 0.1;
                        m.vz += p.vz * scale;
                    }
                }
                if (p.flame || fireball) m.burn = std::max(m.burn, 100);
                if (dragonFire && host_.dragonBreath) host_.dragonBreath(p.x, p.y, p.z);  // (flame: four seconds alight, as fire aspect's own)
                for (const MobEffectSpec& spec : p.effects) addEffect(m.id, spec.id, spec.duration, spec.amplifier);
                // AbstractArrow.onHitEntity: an arrow plays its own soundEvent (ARROW_HIT, or CROSSBOW_HIT for a crossbow's arrow) where it hits
                // anything; ARROW_HIT_PLAYER is only the player's own packet, so a mob gets the arrow's sound, not that one.
                const char* hitSound = p.kind != Projectile::Kind::Arrow ? "entity.arrow.hit_player" : p.fromCrossbow ? "item.crossbow.hit" : "entity.arrow.hit";
                if (host_.sound) host_.sound(hitSound, p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
                if (p.pierce > 0) {
                    --p.pierce;
                    p.pierced.push_back(m.id);
                    continue;  // (through it, to the next body)
                }
                p.age = 100000;  // (gone)
                blast = p.kind == Projectile::Kind::LargeFireball;
                break;
            }
            // (after the list of creatures is done: a blast kills and moves them)
            if (blast && host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
            if (p.age > 600) continue;
        }
        // The player: the arrow's point within the box (a little larger than it).
        if (in.playerTargetable && p.ownerId >= 0) {
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.2;
            if (std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.2 && p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.2) {
                const bool blocked = host_.shieldBlocks && host_.shieldBlocks(p.x - p.vx, p.z - p.vz);
                if (p.kind == Projectile::Kind::Arrow) {
                    const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                    const float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(amount, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    // AbstractArrow.onHitEntity: an arrow that hurt the living thing stays in it, unless it pierces (a blocked one did not hurt).
                    if (!blocked && p.pierce <= 0 && host_.arrowStuckInPlayer) host_.arrowStuckInPlayer();
                    p.age = 100000;  // (gone)
                    if (host_.arrowEffects && !blocked && !p.effects.empty()) host_.arrowEffects(p.effects);
                    if (host_.sound) host_.sound("entity.arrow.hit_player", in.player[0], in.player[1], in.player[2], 1.0f, 1.0f, true);
                } else if (p.kind == Projectile::Kind::DragonFireball) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    if (host_.dragonBreath) host_.dragonBreath(p.x, p.y, p.z);
                    p.age = 100000;
                } else if (p.kind == Projectile::Kind::SmallFireball) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    if (host_.burnPlayer && !blocked) host_.burnPlayer(100);
                    p.age = 100000;
                } else if (p.kind == Projectile::Kind::LargeFireball) {
                    // LargeFireball.onHitEntity: a blow of the fireball's own six, then LargeFireball.onHit's blast of its power where it met the
                    // player (the explosion is made here, not at the end of the loop, because this path ends the shot's turn with a continue).
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (blocked && host_.projectileBlockedByShield) host_.projectileBlockedByShield();
                    if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
                    p.age = 100000;
                } else {
                    hitBlock = true;  // a ghast's fireball goes off on the player
                }
                continue;
            }
        }
        if (hitBlock) {
            if (p.kind == Projectile::Kind::Arrow) {
                p.stuck = 1;
                p.inBlock = {hitX, hitY, hitZ};
                p.flight = {p.vx, p.vy, p.vz};
                p.vx = p.vy = p.vz = 0.0;
                p.xo = p.x, p.yo = p.y, p.zo = p.z;
                // An arrow that stays in a block presses a wooden button there (ButtonBlock.entityInside), whoever shot it.
                if (host_.arrowInBlock) host_.arrowInBlock(hitX, hitY, hitZ);
                if (host_.sound) host_.sound("entity.arrow.hit", p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
            } else if (p.kind == Projectile::Kind::LargeFireball) {
                if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
                p.age = 100000;
            } else if (p.kind == Projectile::Kind::DragonFireball) {
                if (host_.dragonBreath) host_.dragonBreath(p.x, p.y, p.z);  // (DragonFireball.onHit: no blast, only the cloud)
                p.age = 100000;
            } else {
                // SmallFireball.onHitBlock: a fire in the cell it came from (a creature's only where creatures may change the world).
                if (host_.lightFire && (p.ownerId <= 0 || in.mobGriefing)) host_.lightFire(fl(p.x), fl(p.y), fl(p.z));
                p.age = 100000;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Arrow) {
            const bool wet = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater);
            const double drag = wet ? 0.6 : 0.99;
            p.vx *= drag;
            p.vy = p.vy * drag - 0.05;
            p.vz *= drag;
        }
    }
    shots_.erase(std::remove_if(shots_.begin(), shots_.end(),
                                [](const Projectile& p) { return p.age >= 10000 || (p.stuck == 0 && p.age > 600) || p.stuck > 1200; }),
                 shots_.end());
}

// ---------------------------------------------------------------------------------------------------------------

// NeutralMob.stopBeingAngry for every neutral mob that is angry: the player they were angry at is dead and forgiven.
void Mobs::forgiveDeadPlayers() {
    for (Mob& m : mobs_) {
        if (m.species->kind == MobKind::Neutral && m.angry > 0) {
            m.angry = 0;
            m.target = 0;
        }
    }
}

// Allay.JukeboxListener and LevelEventHandler.notifyNearbyEntities: a jukebox that starts to play is heard by an allay within ten blocks of it (the
// JUKEBOX_PLAY event's radius, from its eye), and by a parrot whose box is within three blocks of the jukebox's box. Each dances until its jukebox
// stops. An allay looks every twenty ticks that the jukebox is still ten blocks off (Allay.shouldStopDancing); a parrot looks every tick that it is
// within 3.46 blocks (Parrot.aiStep). A panicking allay does not dance (Allay.setDancing).
void Mobs::hearJukeboxes(const MobTick& in) {
    const std::set<std::array<int, 3>> now(in.playingJukeboxes.begin(), in.playingJukeboxes.end());
    for (const std::array<int, 3>& box : now) {
        if (jukeboxesPlaying_.count(box) != 0) continue;  // (it was playing before: nothing new to hear)
        const double cx = box[0] + 0.5, cy = box[1] + 0.5, cz = box[2] + 0.5;
        for (Mob& m : mobs_) {
            if (m.dead() || m.species == nullptr) continue;
            const std::string_view id = m.species->id;
            if (id == "allay") {
                if (m.panic > 0) continue;
                const double dx = cx - m.x, dy = cy - m.eyeY(), dz = cz - m.z;
                if (dx * dx + dy * dy + dz * dz > 10.0 * 10.0) continue;
                m.dancing = true;
                m.jukebox = box;
            } else if (id == "parrot") {
                const double half = static_cast<double>(m.width) * 0.5;
                const bool near = m.x + half > box[0] - 3.0 && m.x - half < box[0] + 4.0 && m.z + half > box[2] - 3.0 && m.z - half < box[2] + 4.0 &&
                                  m.y < box[1] + 4.0 && m.y + static_cast<double>(m.height) > box[1] - 3.0;
                if (!near) continue;
                m.dancing = true;
                m.jukebox = box;
            }
        }
    }
    // A jukebox that stopped: the ones dancing to it stop (Allay.JukeboxListener and Parrot.setRecordPlayingNearby with false).
    for (const std::array<int, 3>& box : jukeboxesPlaying_) {
        if (now.count(box) != 0) continue;
        for (Mob& m : mobs_) {
            if (m.dancing && m.jukebox == box) m.dancing = false;
        }
    }
    // The periodic checks: the jukebox must still play and be near (the allay's every twenty ticks, the parrot's every tick).
    for (Mob& m : mobs_) {
        if (!m.dancing || m.dead() || m.species == nullptr) continue;
        const std::string_view id = m.species->id;
        const double dx = m.jukebox[0] + 0.5 - m.x, dy = m.jukebox[1] + 0.5 - m.y, dz = m.jukebox[2] + 0.5 - m.z;
        const double reach = dx * dx + dy * dy + dz * dz;
        if (now.count(m.jukebox) == 0) {
            m.dancing = false;
        } else if (id == "allay" && m.age % 20 == 0 && reach >= 10.0 * 10.0) {
            m.dancing = false;
        } else if (id == "parrot" && reach >= 3.46 * 3.46) {
            m.dancing = false;
        }
    }
    jukeboxesPlaying_ = now;
}

void Mobs::tick(const MobTick& in) {
    universalAnger_ = in.universalAnger;
    if (in.level == nullptr) return;
    level_ = in.level;
    gameTime_ = in.gameTime;
    mobGriefing_ = in.mobGriefing;
    // The spawns and blocks the effects queued (bodyHurt, bodyDied) run here, where no loop over the mobs is in progress.
    if (!queued_.empty()) {
        std::vector<std::function<void()>> work;
        work.swap(queued_);
        for (const auto& action : work) action();
    }
    if (kitDifficultyOverride() < 0) kitDifficulty_ = in.difficulty;  // (a mob spawned between ticks is equipped at the world's difficulty)
    overworldTime_ = in.dayTime;  // (the regional difficulty of a mob spawned between ticks: difficultyAt)
    dimension_ = in.dimension;
    inhabited_ = in.inhabited;
    enchantments_ = in.enchantments;
    ++tickCount_;
    playerSurvives_ = in.playerTargetable;
    playerSpeed_ = std::hypot(in.player[0] - playerAt_[0], in.player[2] - playerAt_[1]);
    playerAt_ = {in.player[0], in.player[2]};
    openTestPack(in);
    hearJukeboxes(in);
    for (Mob& m : mobs_) m.jockeyed = false;
    for (const Mob& rider : mobs_) {
        if (rider.vehicle == 0 || rider.dead()) continue;
        if (Mob* under = find(rider.vehicle); under != nullptr && std::string_view(under->species->id) == "chicken") under->jockeyed = true;
    }
    shoulderTick(in);  // the parrots on the player's shoulders: the ambient sounds, and the dismount
    std::vector<int> sprung;  // the traps a player is near: sprung after the loop, because a spring spawns into the list
    for (Mob& m : mobs_) {
        const int mcx = chunkOf(fl(m.x));
        const int mcz = chunkOf(fl(m.z));
        if (in.isChunkRendered && !in.isChunkRendered(mcx, mcz)) continue;
        if (!in.level->isLoaded(fl(m.x), fl(m.z))) continue;  // (frozen where nothing is loaded)
        const double dx = m.x - in.player[0], dz = m.z - in.player[2];
        // Entity.tickInChunk: a mob lives in the loaded chunks, but its AI and physics only run within the simulation distance of the
        // player (the server sends mobs beyond it too, frozen; the game keeps passive animals the same way).
        const int tickChunks = in.simulationDistance > 0 ? in.simulationDistance : in.renderDistance;
        const double maxTickDist = tickChunks > 0 ? static_cast<double>(tickChunks) * 16.0 : 128.0;
        // The Ender Dragon is the boss of the arena: it ticks with its loaded chunk wherever its fight is, as the game's boss keeps to its own chunk ticket.
        if ((m.species->traits & kMobDragon) == 0 && dx * dx + dz * dz > maxTickDist * maxTickDist) continue;
        // A trap stands still and waits (SkeletonHorse.tick counts its time). SkeletonTrapGoal.canUse: a living player within 10 blocks springs it
        // (hasNearbyAlivePlayer, in three dimensions).
        if (m.trapped) {
            if (!m.dead()) ++m.trapTime;
            const double dy = m.y - in.player[1];
            if (!m.dead() && in.playerTargetable && dx * dx + dy * dy + dz * dz <= 100.0) sprung.push_back(m.id);
            continue;
        }
        // ShoulderRidingEntity.tick counts the cooldown every tick; LandOnOwnersShoulderGoal then settles a tamed parrot that is not sitting, not on a lead
        // and touching the player's box on the player's shoulder (landOnShoulder), and it leaves the world.
        if (std::string_view(m.species->id) == "parrot") {
            ++m.rideCooldown;
            if (m.tamed && !m.sitting && !m.leashed && m.rideCooldown > 100 && in.playerShoulderOk && !m.dead()) {
                const Aabb box = m.box();
                const double hw = in.playerWidth / 2.0;
                const bool touching = box.maxX >= in.player[0] - hw && box.minX <= in.player[0] + hw && box.maxZ >= in.player[2] - hw &&
                                      box.minZ <= in.player[2] + hw && box.maxY >= in.player[1] && box.minY <= in.player[1] + in.playerHeight;
                if (touching && landOnShoulder(m, in)) continue;
            }
        }
        tickMob(m, in);
        if (m.leashed) tickLead(m, in);
    }
    for (const int id : sprung) springTrap(id);
    // SkeletonHorse.tick: a trap that nothing sprang in 18000 ticks goes (no drops: it is discarded, not killed).
    remove([](const Mob& m) { return m.onShoulder; });  // (it settled on the player's shoulder: it is not in the world any more)
    remove([](const Mob& m) { return m.trapped && m.trapTime > 18000; });
    seatRiders();
    // LivingEntity.pushEntities and the max_entity_cramming rule: a mob squeezed in with that many others takes six points now and then (0 turns it off).
    const int maxCramming = in.maxEntityCramming;
    if (maxCramming > 0 && tickCount_ % 10 == 0 && mobs_.size() > static_cast<std::size_t>(maxCramming)) {
        std::vector<int> crammed;
        for (const Mob& m : mobs_) {
            if (m.dead()) continue;
            const Aabb box = m.box();
            const auto touching = std::count_if(mobs_.begin(), mobs_.end(), [&](const Mob& o) { return &o != &m && !o.dead() && box.intersects(o.box()); });
            if (touching >= maxCramming && randomInt(4) == 0) crammed.push_back(m.id);
        }
        for (const int id : crammed) hurt(id, 6.0f, find(id)->x, find(id)->z, 0.0f, false, true);
    }
    finishBirths(in.foods);  // (Animal.spawnChildFromBreeding's baby: a new mob goes in once every one of them has thought this tick)
    tickShots(in);
    despawn(in);
    mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), [](const Mob& m) { return m.dead() && m.deathTime >= ((m.species->traits & kMobDragon) != 0 ? 200 : 20); }), mobs_.end());
    if (in.difficulty == 0) {  // peaceful: the hostile ones are gone (not the Ender Dragon or its crystals: the boss fight is not a natural monster)
        mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(),
                                   [](const Mob& m) {
                                       return m.species->kind == MobKind::Hostile && (m.species->traits & (kMobDragon | kMobCrystal)) == 0;
                                   }),
                    mobs_.end());
    }
    naturalSpawning(in);
    populateChunks(in);
}

// ServerLevel.sendBlockUpdated: when a block's collision shape changed, every mob whose active path runs near that block re-plans
// (PathNavigation.shouldRecomputePath, then recomputePath). The list is collected first, as the game does, so recomputing one path
// cannot disturb the sweep over the others.
void Mobs::blockUpdated(int x, int y, int z, Block before, Block after) {
    if (level_ == nullptr) return;
    const VoxelShape shapeBefore = collisionShapes().shape(before);
    const VoxelShape shapeAfter = collisionShapes().shape(after);
    if (shapeBefore.empty() && shapeAfter.empty()) return;
    std::vector<Aabb> boxesBefore, boxesAfter;
    if (!shapeBefore.empty()) shapeBefore.boxes(boxesBefore);
    if (!shapeAfter.empty()) shapeAfter.boxes(boxesAfter);
    if (boxesBefore.size() == boxesAfter.size()) {
        bool same = true;
        for (std::size_t i = 0; i < boxesBefore.size(); ++i) {
            const Aabb& a = boxesBefore[i];
            const Aabb& b = boxesAfter[i];
            if (a.minX != b.minX || a.minY != b.minY || a.minZ != b.minZ || a.maxX != b.maxX || a.maxY != b.maxY || a.maxZ != b.maxZ) {
                same = false;
                break;
            }
        }
        if (same) return;  // (Shapes.joinIsNotEmpty with NOT_SAME: an unchanged collision shape is no news to the navigators)
    }
    MobTick navTick;
    navTick.level = level_;
    navTick.gameTime = gameTime_;
    const std::array<int, 3> pos{x, y, z};
    std::vector<int> affected;
    for (const Mob& m : mobs_) {
        if (m.dead()) continue;
        MobBrain brain(*this, const_cast<Mob&>(m), navTick);  // (only the navigation geometry is read)
        if (brain.shouldRecomputePath(pos)) affected.push_back(m.id);
    }
    for (const int id : affected) {
        if (Mob* m = find(id)) {
            MobBrain brain(*this, *m, navTick);
            brain.recomputePath();
        }
    }
}

bool mobTakesLead(const MobSpecies& species) {
    const std::string_view id = species.id;
    if (species.kind == MobKind::Hostile || (species.traits & (kMobDragon | kMobCrystal)) != 0) return false;
    return id != "villager" && id != "wandering_trader" && id != "spider" && id != "cave_spider" && id != "enderman" && id != "zombified_piglin" && id != "piglin";
}

// Leashable.tickLeash: past six blocks the lead drags what is on it towards the holder, past twelve it breaks and is left on the ground.
std::array<double, 3> Mobs::leadEnd(const Mob& m, const MobTick& in) const {
    if (m.leashHolder == 0) return m.leadHolder(in.player);
    // (Leashable.getLeashOffset: the holder's eyes; the offset's turn with its body is not taken)
    for (const Mob& holder : mobs_) {
        if (holder.id == m.leashHolder && !holder.dead()) return {holder.x, holder.y + (holder.eyeHeight > 0.0f ? holder.eyeHeight : 0.85f * holder.height), holder.z};
    }
    return {m.x, m.y, m.z};
}

void Mobs::tickLead(Mob& m, const MobTick& in) {
    const std::array<double, 3> held = leadEnd(m, in);
    const double dx = held[0] - m.x, dy = held[1] - m.y, dz = held[2] - m.z;
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    // (a knot goes when its fence does)
    const bool loose = m.tied && in.level->isLoaded(m.post[0], m.post[2]) && !blockRegistry().type(in.level->block(m.post[0], m.post[1], m.post[2])).name.ends_with("_fence");
    // (a lead on a mob goes when that mob is gone: Leashable drops it with its holder)
    const bool holderGone = m.leashHolder != 0 && !std::any_of(mobs_.begin(), mobs_.end(), [&](const Mob& o) { return o.id == m.leashHolder && !o.dead(); });
    // Leashable.leashSnapDistance: 12 blocks, and 16 for a ghast or a happy ghast (Ghast.leashSnapDistance, HappyGhast.leashSnapDistance).
    const bool ghastly = std::string_view(m.species->id) == "ghast" || std::string_view(m.species->id) == "happy_ghast";
    if (m.dead() || loose || holderGone || length > (ghastly ? 16.0 : 12.0)) {
        m.leashed = m.tied = false;
        m.leashHolder = 0;
        if (const auto lead = itemRegistry().find("lead"); lead && host_.dropItem) host_.dropItem(ItemStack(*lead, 1), m.x, m.y + 0.5, m.z);
        if (host_.sound) host_.sound("item.lead.break", m.x, m.y + 0.5, m.z, 1.0f, 1.0f, false);
        return;
    }
    if (length <= 6.0) return;
    const double nx = dx / length, ny = dy / length, nz = dz / length;
    m.vx += std::copysign(nx * nx * 0.4, nx);
    m.vy += std::copysign(ny * ny * 0.4, ny);
    m.vz += std::copysign(nz * nz * 0.4, nz);
    m.fallDistance = 0.0;
}

void Mobs::seatRiders() {
    for (Mob& rider : mobs_) {
        if (rider.vehicle == 0) continue;
        const Mob* under = find(rider.vehicle);
        if (under == nullptr || under->dead() || rider.dead()) {
            rider.vehicle = 0;
            continue;
        }
        rider.x = under->x;
        rider.y = under->y + (std::string_view(under->species->id) == "chicken" ? 0.45 : 0.6);
        rider.z = under->z;
        rider.vx = rider.vy = rider.vz = 0.0;
        rider.fallDistance = 0.0;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// A test aid

// FALCON_TEST_MOB_PACK="zombie,husk,evoker": a row of real mobs three blocks in front of the player, a little apart, put down on the first tick
// (a scripted capture cannot type /summon, and what a mob is rolled to wear is what a picture of it is for; FALCON_TEST_MOB_KIT below says at what
// difficulty that roll happens). Nothing is done for a species the table does not have.
void Mobs::openTestPack(const MobTick& in) {
    static const char* const list = std::getenv("FALCON_TEST_MOB_PACK");
    static bool done = false;
    if (list == nullptr || done) return;
    done = true;
    const double yaw = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees);
    const double fx = -std::sin(yaw), fz = std::cos(yaw);  // where the player looks
    const double sx = fz, sz = -fx;                        // and the row's own direction, across it
    std::string rest(list);
    int index = 0;
    while (!rest.empty()) {
        const std::size_t comma = rest.find(',');
        const std::string name = rest.substr(0, comma);
        rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
        if (name.empty()) continue;
        const double across = static_cast<double>(index) * 1.2;
        const double x = in.player[0] + fx * 3.0 + sx * across, z = in.player[2] + fz * 3.0 + sz * across;
        ++index;
        if (Mob* mob = spawn(name, x, in.player[1] + 0.1, z, /*persistent=*/true); mob != nullptr) {
            mob->yaw = mob->yawo = in.playerYaw + 180.0f;  // (it looks at the player)
            falcon::log::line("FALCON_TEST_MOB_PACK: %s #%d at %.1f %.1f %.1f\n", mob->species->id, mob->id, mob->x, mob->y, mob->z);
        } else {
            falcon::log::line("FALCON_TEST_MOB_PACK: no mob called '%s'\n", name.c_str());
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Saving

NbtTag Mobs::toNbt() const {
    NbtTag root = NbtTag::compound();
    std::vector<NbtTag> list;
    for (const Mob& m : mobs_) {
        if (m.dead() || m.heartBound) continue;  // (a heart brings a new creaking out after a reload)
        list.push_back(mobTag(m));
    }
    if (!list.empty()) root.put("mobs", NbtTag::ofList(std::move(list)));
    NbtTag chunks;
    chunks.type = NbtTag::Type::IntArray;
    for (const auto& c : populated_) {
        chunks.numbers.push_back(c.first);
        chunks.numbers.push_back(c.second);
    }
    root.put("populated", std::move(chunks));
    return root;
}

// One mob as the world saves it (an entry of the list Mobs.toNbt writes): its species, where it is, what it wears and carries, and the tags
// of the game's own save for its class (Entity, Mob and each class's addAdditionalSaveData). Also used to move a mob to another dimension.
NbtTag Mobs::mobTag(const Mob& m) const {
    const auto dbl = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Double;
        t.real = v;
        return t;
    };
    const auto flt = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Float;
        t.real = v;
        return t;
    };
    NbtTag t = NbtTag::compound();
    t.put("id", NbtTag::ofString(m.species->id));
    t.put("x", dbl(m.x)).put("y", dbl(m.y)).put("z", dbl(m.z));
    t.put("yaw", flt(static_cast<double>(m.yaw)));
    t.put("health", flt(static_cast<double>(m.health)));
    t.put("persistent", NbtTag::ofBool(m.persistent));
    if (std::string_view(m.species->id) == "rabbit") {  // (Rabbit.addAdditionalSaveData: RabbitType in the game's ids, brown 0 to black 5 and the killer 99; MoreCarrotTicks)
        t.put("RabbitType", NbtTag::ofInteger(NbtTag::Type::Int, m.variant == 7 ? 99 : std::max(0, m.variant - 1)));
        t.put("MoreCarrotTicks", NbtTag::ofInteger(NbtTag::Type::Int, m.moreCarrotTicks));
    } else if (m.variant != 0) {
        t.put("Variant", NbtTag::ofInteger(NbtTag::Type::Int, m.variant));
    }
    if (std::string_view(m.species->id) == "fox" && m.foxSleeping) t.put("Sleeping", NbtTag::ofBool(true));  // (Fox.addAdditionalSaveData)
    // (Fox.addAdditionalSaveData's Trusted list: the player it trusts, kept as a flag here; without it a fox fed by a player forgets them on a reload)
    if (std::string_view(m.species->id) == "fox" && m.trustsPlayer) t.put("Trusted", NbtTag::ofBool(true));
    if (std::string_view(m.species->id) == "dolphin") t.put("Moistness", NbtTag::ofInteger(NbtTag::Type::Int, m.moistness));  // (Dolphin.addAdditionalSaveData)
    // (Dolphin.addAdditionalSaveData: GotFish; the treasure it was sent to is kept with it, as the goal finds it once, when the fish is eaten)
    if (std::string_view(m.species->id) == "dolphin" && m.gotFish) {
        t.put("GotFish", NbtTag::ofBool(true));
        t.put("TreasureX", NbtTag::ofInteger(NbtTag::Type::Int, m.treasure[0]));
        t.put("TreasureZ", NbtTag::ofInteger(NbtTag::Type::Int, m.treasure[2]));
    }
    // (HappyGhast.addAdditionalSaveData: still_timeout, the ticks it stays still for a player standing on it)
    if (std::string_view(m.species->id) == "happy_ghast" && m.ghastStill != 0) t.put("still_timeout", NbtTag::ofInteger(NbtTag::Type::Int, m.ghastStill));
    // (Phantom.addAdditionalSaveData: anchor_pos, the point its circle goes round; a phantom is given one when it spawns)
    if (std::string_view(m.species->id) == "phantom" && m.phantomAnchor != std::array<int, 3>{}) {
        NbtTag anchor;
        anchor.type = NbtTag::Type::IntArray;
        for (const int part : m.phantomAnchor) anchor.numbers.push_back(part);
        t.put("anchor_pos", std::move(anchor));
    }
    // (CopperGolem.addAdditionalSaveData: next_weather_age, the tick of its next stage (-1 not set yet, -2 waxed), and weather_state)
    if (std::string_view(m.species->id) == "copper_golem") {
        t.put("next_weather_age", NbtTag::ofInteger(NbtTag::Type::Long, m.copperWeatherTick));
        static constexpr std::string_view kWeatherStates[] = {"unaffected", "exposed", "weathered", "oxidized"};  // WeatheringCopper.WeatherState
        t.put("weather_state", NbtTag::ofString(std::string(kWeatherStates[static_cast<std::size_t>(std::clamp(m.copperStage, 0, 3))])));
    }
    if (std::string_view(m.species->id) == "turtle") {  // (Turtle.addAdditionalSaveData: home_pos and has_egg)
        t.put("HomeX", NbtTag::ofInteger(NbtTag::Type::Int, m.turtleHome[0]));
        t.put("HomeY", NbtTag::ofInteger(NbtTag::Type::Int, m.turtleHome[1]));
        t.put("HomeZ", NbtTag::ofInteger(NbtTag::Type::Int, m.turtleHome[2]));
        t.put("HasEgg", NbtTag::ofBool(m.turtleHasEgg));
    }
    if (m.wanderTarget) {  // (WanderingTrader.addAdditionalSaveData: wander_target, the block it walks to)
        NbtTag target;
        target.type = NbtTag::Type::IntArray;
        for (const int part : *m.wanderTarget) target.numbers.push_back(part);
        t.put("wander_target", std::move(target));
    }
    if (std::string_view(m.species->id) == "panda") {
        t.put("MainGene", NbtTag::ofInteger(NbtTag::Type::Int, m.mainGene));
        t.put("HiddenGene", NbtTag::ofInteger(NbtTag::Type::Int, m.hiddenGene));
    }
    if (m.stateTicks != 0) t.put("StateTicks", NbtTag::ofInteger(NbtTag::Type::Int, m.stateTicks));
    if ((m.species->traits & kMobCube) != 0) t.put("Size", NbtTag::ofInteger(NbtTag::Type::Int, m.size));
    t.put("burn", NbtTag::ofInteger(NbtTag::Type::Int, m.burn));
    if (m.charged) t.put("powered", NbtTag::ofBool(true));
    if (m.hornsLost != 0) t.put("HornsLost", NbtTag::ofInteger(NbtTag::Type::Int, m.hornsLost));
    if (m.carried != Block::Air) t.put("carriedBlockState", NbtTag::ofString(std::string(blockRegistry().type(m.carried).name)));
    if (m.ignited) t.put("ignited", NbtTag::ofBool(true));
    if (m.conversion != 0) t.put("ConversionTime", NbtTag::ofInteger(NbtTag::Type::Int, m.conversion));
    if (m.freezeTime > 0) t.put("TicksFrozen", NbtTag::ofInteger(NbtTag::Type::Int, m.freezeTime));  // (Entity.addAdditionalSaveData)
    t.put("angry", NbtTag::ofInteger(NbtTag::Type::Int, m.angry));
    // The animals: AgeableMob's age (a baby's is negative), Animal's love, TamableAnimal's taming and sitting, and what a sheep or a collar was dyed
    // (the game's own tag names: Age, InLove, Tame, Sitting, CollarColor, Color, Sheared).
    t.put("Age", NbtTag::ofInteger(NbtTag::Type::Int, m.growingAge));
    t.put("InLove", NbtTag::ofInteger(NbtTag::Type::Int, m.love));
    // (AgeableMob.addAdditionalSaveData: AgeLocked. A golden dandelion's lock holds a tadpole's age; it is written only when set, and absent reads as unlocked.)
    if (m.ageLocked) t.put("AgeLocked", NbtTag::ofBool(true));
    if (m.captain) t.put("PatrolLeader", NbtTag::ofBool(true));
    if (m.canBreakDoors) t.put("CanBreakDoors", NbtTag::ofBool(true));  // (Zombie.addAdditionalSaveData; absent reads as false)
    t.put("Tame", NbtTag::ofBool(m.tamed));
    t.put("PlayerCreated", NbtTag::ofBool(m.playerCreated));
    if (!m.tags.empty()) {
        std::vector<NbtTag> tags;
        for (const std::string& tag : m.tags) tags.push_back(NbtTag::ofString(tag));
        t.put("Tags", NbtTag::ofList(std::move(tags)));
    }
    if (!m.customName.empty()) t.put("CustomName", NbtTag::ofString(m.customName));
    if (std::string_view(m.species->id) == "cushion") t.put("color", NbtTag::ofString(kAnimalDyes[static_cast<std::size_t>(std::clamp(m.variant, 0, 15))].name));
    if (std::string_view(m.species->id) == "mannequin") {
        if (m.profile) t.put("profile", *m.profile);
        t.put("pose", NbtTag::ofString(kMannequinPoses[static_cast<std::size_t>(std::clamp(m.stance, 0, 4))]));
        t.put("immovable", NbtTag::ofBool(m.immovable));
        if (!m.description.empty()) t.put("description", NbtTag::ofString(m.description));
        t.put("hide_description", NbtTag::ofBool(m.hideDescription));
    }
    t.put("Sitting", NbtTag::ofBool(m.sitting));
    t.put("CollarColor", NbtTag::ofInteger(NbtTag::Type::Int, m.collarColor));
    t.put("Color", NbtTag::ofInteger(NbtTag::Type::Int, m.woolColor));
    t.put("Sheared", NbtTag::ofBool(m.sheared));
    if (m.mount.saddled) t.put("Saddle", NbtTag::ofBool(true));
    if (isHorseKind(m.species->id)) t.put("Variant", NbtTag::ofInteger(NbtTag::Type::Int, m.mount.variant));
    if (m.mount.strength > 0) t.put("Strength", NbtTag::ofInteger(NbtTag::Type::Int, m.mount.strength));
    if (m.mount.chested) {
        t.put("ChestedHorse", NbtTag::ofBool(true));
        std::vector<NbtTag> items;
        for (std::size_t slot = 0; slot < m.mount.chest.size(); ++slot) {
            if (m.mount.chest[slot].isEmpty()) continue;
            NbtTag entry = NbtTag::compound();
            entry.put("Slot", NbtTag::ofInteger(NbtTag::Type::Int, static_cast<int>(slot))).put("item", stackToNbt(m.mount.chest[slot]));
            items.push_back(std::move(entry));
        }
        if (!items.empty()) t.put("Items", NbtTag::ofList(std::move(items)));
    }
    if (!m.mount.bodyArmor.isEmpty()) t.put("body_armor", stackToNbt(m.mount.bodyArmor));
    if (m.mount.temper > 0) t.put("Temper", NbtTag::ofInteger(NbtTag::Type::Int, m.mount.temper));
    if (m.baseSpeed > 0.0f) t.put("SpeedAttr", flt(static_cast<double>(m.baseSpeed)));
    if (m.baseHealth > 0.0f) t.put("HealthAttr", flt(static_cast<double>(m.baseHealth)));
    if (m.mount.jumpStrength > 0.0f) t.put("JumpStrength", flt(static_cast<double>(m.mount.jumpStrength)));
    {  // what it wears and holds (Mob's own tags: HandItems and ArmorItems, CanPickUpLoot, and the drop chance of every slot the game keeps)
        NbtTag kit = NbtTag::compound();
        for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
            if (m.equipment[slot].isEmpty()) continue;
            kit.put("slot" + std::to_string(slot), stackToNbt(m.equipment[slot]));
            kit.put("drop" + std::to_string(slot), flt(static_cast<double>(m.equipmentDropChance[slot])));
        }
        if (m.canPickUpLoot) kit.put("canPickUpLoot", NbtTag::ofBool(true));
        if (!kit.fields.empty()) t.put("equipment", std::move(kit));
    }
    if ((m.species->traits & kMobCrystal) != 0) {  // EndCrystal's own tags: ShowBottom, Invulnerable, beam_target
        t.put("ShowBottom", NbtTag::ofBool(!m.crystalHidesBase));
        if (m.crystalInvulnerable) t.put("Invulnerable", NbtTag::ofBool(true));
        if (m.hasBeamTarget) {
            NbtTag target;
            target.type = NbtTag::Type::IntArray;
            for (const int part : m.beamTarget) target.numbers.push_back(part);
            t.put("beam_target", std::move(target));
        }
    }
    if ((m.species->traits & kMobDragon) != 0) {  // EnderDragon's own tags: DragonPhase, sitting_damage_received, and the wing beat
        t.put("DragonPhase", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonPhase));
        t.put("DragonFlameCount", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonFlameCount));
        t.put("DragonXp", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonXp));
        t.put("sitting_damage_received", flt(static_cast<double>(m.sittingDamageReceived)));
        t.put("FlapTime", flt(static_cast<double>(m.flapTime)));
    }
    if (m.trader) {  // a villager's job, its experience, its job site and its offers (Villager's own NBT: Profession, Xp, Offers)
        const VillagerTrader& trader = *m.trader;
        NbtTag job = NbtTag::compound();
        if (!trader.profession.empty()) job.put("profession", NbtTag::ofString(trader.profession));
        job.put("food", NbtTag::ofInteger(NbtTag::Type::Int, trader.food));
        job.put("level", NbtTag::ofInteger(NbtTag::Type::Int, trader.level)).put("xp", NbtTag::ofInteger(NbtTag::Type::Int, trader.xp));
        if (trader.workstation[0] >= 0) {
            NbtTag site;
            site.type = NbtTag::Type::IntArray;
            for (const int part : trader.workstation) site.numbers.push_back(part);
            job.put("workstation", std::move(site));
        }
        std::vector<NbtTag> offers;
        for (const MerchantOffer& offer : trader.offers) {
            NbtTag o = NbtTag::compound();
            o.put("a", stackToNbt(offer.costA)).put("b", stackToNbt(offer.costB)).put("result", stackToNbt(offer.result));
            o.put("uses", NbtTag::ofInteger(NbtTag::Type::Int, offer.uses)).put("maxUses", NbtTag::ofInteger(NbtTag::Type::Int, offer.maxUses));
            o.put("xp", NbtTag::ofInteger(NbtTag::Type::Int, offer.xp)).put("demand", NbtTag::ofInteger(NbtTag::Type::Int, offer.demand));
            o.put("price", flt(static_cast<double>(offer.priceMultiplier)));
            o.put("special", NbtTag::ofInteger(NbtTag::Type::Int, offer.specialPriceDiff)).put("rewardExp", NbtTag::ofBool(offer.rewardExp));
            offers.push_back(std::move(o));
        }
        if (!offers.empty()) job.put("offers", NbtTag::ofList(std::move(offers)));
        job.put("restocksToday", NbtTag::ofInteger(NbtTag::Type::Int, trader.restocksToday));
        job.put("lastRestock", NbtTag::ofInteger(NbtTag::Type::Int, trader.lastRestock));
        job.put("lastRestockDay", NbtTag::ofInteger(NbtTag::Type::Int, trader.lastRestockDay));
        // (Villager.addAdditionalSaveData: the gossips, each with its target, type and value; and the clocks of the daily decay and of the last talk)
        std::vector<NbtTag> gossips;
        for (const auto& [target, values] : trader.gossip.gossips.entries()) {
            for (std::size_t type = 0; type < kGossipTypes; ++type) {
                if (values[type] == 0) continue;
                NbtTag g = NbtTag::compound();
                g.put("target", NbtTag::ofInteger(NbtTag::Type::Int, target)).put("type", NbtTag::ofInteger(NbtTag::Type::Int, static_cast<std::int64_t>(type)));
                g.put("value", NbtTag::ofInteger(NbtTag::Type::Int, values[type]));
                gossips.push_back(std::move(g));
            }
        }
        if (!gossips.empty()) job.put("gossips", NbtTag::ofList(std::move(gossips)));
        job.put("gossipDecay", NbtTag::ofInteger(NbtTag::Type::Long, trader.gossip.lastDecayTime));
        job.put("lastGossip", NbtTag::ofInteger(NbtTag::Type::Long, trader.gossip.lastGossipTime));
        t.put("trader", std::move(job));
    }
    if (m.leashed && m.leashHolder == 0) t.put("Leashed", NbtTag::ofBool(true));  // (a lead on another mob is not saved: its holder's id is not kept)
    if (m.tied) {
        NbtTag knot;
        knot.type = NbtTag::Type::IntArray;
        for (const int part : m.post) knot.numbers.push_back(part);
        t.put("LeashKnot", std::move(knot));
    }
    if (m.vehicle != 0) {  // (ids are not kept: the mount is named by its place in this list)
        int place = 0;
        for (const Mob& other : mobs_) {
            if (other.dead()) continue;
            if (other.id == m.vehicle) {
                t.put("RidingAt", NbtTag::ofInteger(NbtTag::Type::Int, place));
                break;
            }
            ++place;
        }
    }
    // (Entity.portalCooldown and the arrival at the matching portal, for a mob that came through one: see tickMobPortals)
    if (m.portalCooldown > 0) t.put("PortalCooldown", NbtTag::ofInteger(NbtTag::Type::Int, m.portalCooldown));
    if (m.portalArrival) t.put("PortalArrival", NbtTag::ofBool(true));
    return t;
}

void Mobs::fromNbt(const NbtTag& tag) {
    mobs_.clear();
    populated_.clear();
    if (const NbtTag* list = tag.get("mobs"); list != nullptr) {
        std::vector<int> ids;                         // by place in the list (0: not made)
        std::vector<std::pair<int, int>> riders;      // a rider's id and its mount's place
        for (const NbtTag& t : list->items) {
            Mob* m = spawn(t.getString("id"), t.getDouble("x"), t.getDouble("y"), t.getDouble("z"), t.getBool("persistent"));
            ids.push_back(m != nullptr ? m->id : 0);
            if (m == nullptr) continue;
            m->portalCooldown = static_cast<int>(t.getInt("PortalCooldown", 0));  // (Entity.portalCooldown, kept through a reload)
            m->portalArrival = t.getBool("PortalArrival");
            if (t.get("RidingAt") != nullptr) riders.emplace_back(m->id, static_cast<int>(t.getInt("RidingAt")));
            if ((m->species->traits & kMobCube) != 0) setCubeSize(*m, static_cast<int>(t.getInt("Size", m->size)));
            m->yaw = m->yawo = static_cast<float>(t.getDouble("yaw"));
            m->burn = static_cast<int>(t.getInt("burn"));
            m->charged = t.getBool("powered");
            m->hornsLost = static_cast<int>(t.getInt("HornsLost"));
            if (const auto carried = blockRegistry().find(t.getString("carriedBlockState"))) m->carried = *carried;
            m->ignited = t.getBool("ignited");
            m->conversion = static_cast<int>(t.getInt("ConversionTime"));
            m->freezeTime = static_cast<int>(t.getInt("TicksFrozen"));
            m->variant = static_cast<int>(t.getInt("Variant"));
            if (std::string_view(m->species->id) == "rabbit") {  // (Rabbit.readAdditionalSaveData; a save without RabbitType keeps the Variant read above)
                const int type = static_cast<int>(t.getInt("RabbitType", -1));
                if (type >= 0) m->variant = type == 99 ? 7 : std::min(type, 5) + 1;
                m->moreCarrotTicks = static_cast<int>(t.getInt("MoreCarrotTicks", 0));
            }
            if (std::string_view(m->species->id) == "turtle") {
                // (a save without a home takes the place the turtle stands on, as the game's read does)
                m->turtleHome = t.contains("HomeX") ? std::array<int, 3>{static_cast<int>(t.getInt("HomeX")), static_cast<int>(t.getInt("HomeY")), static_cast<int>(t.getInt("HomeZ"))}
                                                    : std::array<int, 3>{fl(m->x), fl(m->y), fl(m->z)};
                m->turtleHasEgg = t.getBool("HasEgg");
            }
            if (const NbtTag* target = t.get("wander_target"); target != nullptr && target->numbers.size() == 3) {  // (WanderingTrader.readAdditionalSaveData)
                m->wanderTarget = std::array<int, 3>{static_cast<int>(target->numbers[0]), static_cast<int>(target->numbers[1]), static_cast<int>(target->numbers[2])};
            }
            if (std::string_view(m->species->id) == "fox") {  // (Fox.readAdditionalSaveData)
                m->foxSleeping = t.getBool("Sleeping");
                m->trustsPlayer = t.getBool("Trusted");
            }
            if (std::string_view(m->species->id) == "dolphin" && t.getBool("GotFish")) {  // (Dolphin.readAdditionalSaveData)
                m->gotFish = true;
                m->treasure = {static_cast<int>(t.getInt("TreasureX")), 0, static_cast<int>(t.getInt("TreasureZ"))};
            }
            if (std::string_view(m->species->id) == "dolphin") m->moistness = static_cast<int>(t.getInt("Moistness", 2400));
            if (std::string_view(m->species->id) == "happy_ghast") m->ghastStill = static_cast<int>(t.getInt("still_timeout", 0));  // (HappyGhast.readAdditionalSaveData)
            if (std::string_view(m->species->id) == "phantom") {  // (Phantom.readAdditionalSaveData: anchor_pos)
                if (const NbtTag* anchor = t.get("anchor_pos"); anchor != nullptr && anchor->numbers.size() == 3) {
                    m->phantomAnchor = {static_cast<int>(anchor->numbers[0]), static_cast<int>(anchor->numbers[1]), static_cast<int>(anchor->numbers[2])};
                }
            }
            if (std::string_view(m->species->id) == "copper_golem") {  // (CopperGolem.readAdditionalSaveData: next_weather_age and weather_state)
                m->copperWeatherTick = t.getInt("next_weather_age", -1);
                const std::string state = t.getString("weather_state", "unaffected");
                m->copperStage = state == "exposed" ? 1 : state == "weathered" ? 2 : state == "oxidized" ? 3 : 0;
            }
            if (std::string_view(m->species->id) == "panda") {
                m->mainGene = static_cast<int>(t.getInt("MainGene"));
                m->hiddenGene = static_cast<int>(t.getInt("HiddenGene"));
                pandaAttributes(*m);
            }
            m->needsLook = false;  // (a saved mob looks as it did)
            m->stateTicks = static_cast<int>(t.getInt("StateTicks"));
            m->angry = static_cast<int>(t.getInt("angry"));
            m->growingAge = std::clamp(static_cast<int>(t.getInt("Age")), kAnimalBabyAge, kAnimalBreedCooldown);
            m->love = std::max(0, static_cast<int>(t.getInt("InLove")));
            m->ageLocked = t.getBool("AgeLocked", false);
            m->captain = t.getBool("PatrolLeader", false);
            m->canBreakDoors = t.getBool("CanBreakDoors", false);
            m->tamed = t.getBool("Tame");
            m->leashed = t.getBool("Leashed");
            if (const NbtTag* knot = t.get("LeashKnot"); m->leashed && knot != nullptr && knot->numbers.size() == 3) {
                m->tied = true;
                m->post = {static_cast<int>(knot->numbers[0]), static_cast<int>(knot->numbers[1]), static_cast<int>(knot->numbers[2])};
            }
            m->playerCreated = t.getBool("PlayerCreated");
            if (const NbtTag* tags = t.get("Tags"); tags != nullptr) {
                for (const NbtTag& entry : tags->items) m->tags.insert(entry.text);
            }
            m->customName = t.getString("CustomName");
            applyKillerRabbit(*m);  // (a killer bunny: its hostile species and its name, after the CustomName it was saved with)
            if (std::string_view(m->species->id) == "cushion") {
                m->immovable = true;
                for (std::size_t i = 0; i < kAnimalDyes.size(); ++i) {
                    if (t.getString("color") == kAnimalDyes[i].name) m->variant = static_cast<int>(i);
                }
            }
            if (std::string_view(m->species->id) == "mannequin") {
                if (const NbtTag* profile = t.get("profile")) m->profile = std::make_shared<const NbtTag>(*profile);
                const std::string stance = t.getString("pose");
                for (std::size_t i = 0; i < std::size(kMannequinPoses); ++i) {
                    if (stance == kMannequinPoses[i]) m->stance = static_cast<int>(i);
                }
                if (const NbtTag* v = t.get("immovable")) m->immovable = v->integer != 0;
                if (const NbtTag* v = t.get("hide_description")) m->hideDescription = v->integer != 0;
                m->description = t.getString("description");
                static constexpr std::array<float, 5> kHeights = {1.8f, 1.5f, 0.6f, 0.6f, 0.2f};  // Avatar's POSES
                m->height = kHeights[static_cast<std::size_t>(m->stance)];
                m->width = m->stance == 4 ? 0.2f : 0.6f;
            }
            if (!m->customName.empty()) m->persistent = true;
            m->sitting = t.getBool("Sitting");
            m->collarColor = std::clamp(static_cast<int>(t.getInt("CollarColor", kWolfCollarRed)), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->woolColor = std::clamp(static_cast<int>(t.getInt("Color")), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->sheared = t.getBool("Sheared");
            m->mount.saddled = t.getBool("Saddle");
            m->mount.variant = static_cast<int>(t.getInt("Variant", m->mount.variant));
            m->mount.strength = std::clamp(static_cast<int>(t.getInt("Strength", m->mount.strength)), 0, 5);
            m->mount.chested = t.getBool("ChestedHorse");
            m->mount.chest.clear();
            if (m->mount.chested) {
                m->mount.chest.resize(15);
                if (const NbtTag* items = t.get("Items"); items != nullptr) {
                    for (const NbtTag& entry : items->items) {
                        const int slot = static_cast<int>(entry.getInt("Slot"));
                        if (const NbtTag* stack = entry.get("item"); stack != nullptr && slot >= 0 && slot < 15) m->mount.chest[static_cast<std::size_t>(slot)] = stackFromNbt(*stack);
                    }
                }
            }
            m->mount.bodyArmor = ItemStack();
            if (const NbtTag* armor = t.get("body_armor"); armor != nullptr) m->mount.bodyArmor = stackFromNbt(*armor);
            m->mount.temper = std::clamp(static_cast<int>(t.getInt("Temper")), 0, 100);
            m->baseSpeed = static_cast<float>(t.getDouble("SpeedAttr"));
            // (a horse saved before it rolled its own numbers keeps the ones spawn() has just rolled for it)
            if (t.get("SpeedAttr") != nullptr || !isHorseKind(m->species->id)) m->baseSpeed = static_cast<float>(t.getDouble("SpeedAttr"));
            if (t.get("HealthAttr") != nullptr || !isHorseKind(m->species->id)) m->baseHealth = static_cast<float>(t.getDouble("HealthAttr"));
            m->mount.jumpStrength = static_cast<float>(t.getDouble("JumpStrength", static_cast<double>(m->mount.jumpStrength)));
            // What it wears and holds, as it was saved: the kit a loaded mob has is the saved one (the roll at spawn is overwritten, as the game's
            // own NBT overwrites the equipment of a mob it reads), so a zombie in an iron helmet does not come back in leather.
            m->equipment = {};
            m->equipmentDropChance = {{0.085f, 0.085f, 0.085f, 0.085f, 0.085f}};
            m->canPickUpLoot = false;
            if (const NbtTag* kit = t.get("equipment"); kit != nullptr && kit->type == NbtTag::Type::Compound) {
                for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
                    const std::string name = "slot" + std::to_string(slot);
                    if (const NbtTag* stack = kit->get(name); stack != nullptr) m->equipment[slot] = stackFromNbt(*stack);
                    m->equipmentDropChance[slot] = static_cast<float>(kit->getDouble("drop" + std::to_string(slot), 0.085));
                }
                m->canPickUpLoot = kit->getBool("canPickUpLoot");
            }
            m->health = std::min(static_cast<float>(t.getDouble("health", static_cast<double>(m->health))), m->healthValue());
            applyAgeSize(*m);  // (a baby's box is half its species' again)
            if ((m->species->traits & kMobCrystal) != 0) {
                m->crystalHidesBase = t.get("ShowBottom") != nullptr && !t.getBool("ShowBottom");
                m->crystalInvulnerable = t.getBool("Invulnerable");
                if (const NbtTag* target = t.get("beam_target"); target != nullptr && target->numbers.size() == 3) {
                    m->hasBeamTarget = true;
                    for (std::size_t i = 0; i < 3; ++i) m->beamTarget[i] = static_cast<int>(target->numbers[i]);
                }
            }
            if ((m->species->traits & kMobDragon) != 0) {
                setDragonPhase(*m, std::clamp(static_cast<int>(t.getInt("DragonPhase")), 0, 10));
                m->dragonFlameCount = static_cast<int>(t.getInt("DragonFlameCount"));
                m->dragonXp = static_cast<int>(t.getInt("DragonXp", 12000));
                m->sittingDamageReceived = static_cast<float>(t.getDouble("sitting_damage_received"));
                m->flapTime = m->oFlapTime = static_cast<float>(t.getDouble("FlapTime"));
                m->dragonCrystalId = -1;
            }
            const NbtTag* job = t.get("trader");
            if (job == nullptr || job->type != NbtTag::Type::Compound || !m->trader) continue;
            VillagerTrader& trader = *m->trader;
            trader.profession = job->getString("profession");
            trader.level = static_cast<int>(job->getInt("level"));
            trader.xp = static_cast<int>(job->getInt("xp"));
            trader.food = static_cast<int>(job->getInt("food"));
            trader.restocksToday = static_cast<int>(job->getInt("restocksToday"));
            trader.lastRestock = static_cast<int>(job->getInt("lastRestock"));
            trader.lastRestockDay = static_cast<int>(job->getInt("lastRestockDay", -1));
            trader.gossip = VillagerGossip{};
            if (const NbtTag* gossips = job->get("gossips"); gossips != nullptr) {
                for (const NbtTag& g : gossips->items) {
                    const auto type = static_cast<std::size_t>(g.getInt("type"));
                    if (type < kGossipTypes) trader.gossip.gossips.add(static_cast<int>(g.getInt("target")), static_cast<GossipType>(type), static_cast<int>(g.getInt("value")));
                }
            }
            trader.gossip.lastDecayTime = job->getInt("gossipDecay");
            trader.gossip.lastGossipTime = job->getInt("lastGossip");
            trader.workstation = {-1, -1, -1};
            if (const NbtTag* site = job->get("workstation"); site != nullptr && site->numbers.size() == 3) {
                trader.workstation = {static_cast<int>(site->numbers[0]), static_cast<int>(site->numbers[1]), static_cast<int>(site->numbers[2])};
            }
            trader.offers.clear();
            if (const NbtTag* offers = job->get("offers"); offers != nullptr) {
                for (const NbtTag& o : offers->items) {
                    MerchantOffer offer;
                    if (const NbtTag* a = o.get("a")) offer.costA = stackFromNbt(*a);
                    if (const NbtTag* b = o.get("b")) offer.costB = stackFromNbt(*b);
                    if (const NbtTag* result = o.get("result")) offer.result = stackFromNbt(*result);
                    if (offer.result.isEmpty()) continue;  // (an item this game does not know any more)
                    offer.uses = static_cast<int>(o.getInt("uses"));
                    offer.maxUses = static_cast<int>(o.getInt("maxUses", 1));
                    offer.xp = static_cast<int>(o.getInt("xp"));
                    offer.demand = static_cast<int>(o.getInt("demand"));
                    offer.specialPriceDiff = static_cast<int>(o.getInt("special"));
                    offer.priceMultiplier = static_cast<float>(o.getDouble("price"));
                    offer.rewardExp = o.getBool("rewardExp", true);
                    trader.offers.push_back(std::move(offer));
                }
            }
        }
        for (const auto& [riderId, place] : riders) {
            if (place < 0 || place >= static_cast<int>(ids.size())) continue;
            if (Mob* rider = find(riderId)) rider->vehicle = ids[static_cast<std::size_t>(place)];
        }
    }
    if (const NbtTag* chunks = tag.get("populated"); chunks != nullptr) {
        for (std::size_t i = 0; i + 1 < chunks->numbers.size(); i += 2) populated_.emplace(static_cast<int>(chunks->numbers[i]), static_cast<int>(chunks->numbers[i + 1]));
    }
}

}  // namespace falcon
