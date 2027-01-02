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
using namespace mobimpl;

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
    m.absorption = 0.0f;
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
    const float soaked = std::min(m->absorption, applied);  // (LivingEntity.actuallyHurt: the absorption hearts go first)
    m->absorption -= soaked;
    m->health -= applied - soaked;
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

namespace mobimpl {

// Panda.Gene.getRandom: the gene a panda gets from one of sixteen rolls (lazy, worried, playful, aggressive, brown, weak, or normal).
int pandaGeneFromRoll(int roll) {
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
void pandaAttributes(Mob& m) {
    const int variant = pandaVariant(m.mainGene, m.hiddenGene);
    m.variant = variant;  // (Panda.getVariant: the picture the renderer draws, 0 normal to 6 aggressive; a panda's genes are its only look)
    if (variant == 5) {
        m.baseHealth = 10.0f;
        m.health = std::min(m.health, 10.0f);
    }
    if (variant == 1) m.baseSpeed = 0.07f;
}

}  // namespace mobimpl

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
        villagerDigest(a);
        villagerDigest(b);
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
        const float healthMax = animalInherit(a->baseMaxHealth(), b->baseMaxHealth(), random());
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

}  // namespace falcon
