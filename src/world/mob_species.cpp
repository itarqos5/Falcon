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
#include "mob_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string_view>

namespace falcon {
namespace mobimpl {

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
int ambientSoundInterval(std::string_view species, bool ridden) {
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
float soundVolume(std::string_view species, int size, bool baby) {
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

}  // namespace mobimpl
using namespace mobimpl;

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

}  // namespace falcon
