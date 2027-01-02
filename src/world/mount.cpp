#include "falcon/world/mount.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/breeding.hpp"
#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

constexpr double kMinHealth = 15.0, kMaxHealth = 30.0;  // generateMaxHealth: 15 + [0,8) + [0,9)
constexpr double kMinSpeed = 0.1125, kMaxSpeed = 0.3375;  // generateSpeed: (0.45 + 3 x [0,0.3)) x 0.25
constexpr double kMinJump = 0.4, kMaxJump = 1.0;          // generateJumpStrength: 0.4 + 3 x [0,0.2)
constexpr float kChestedSpeed = 0.175f, kChestedJump = 0.5f;  // AbstractChestedHorse.createBaseChestedHorseAttributes

constexpr const char* kHorseColors[7] = {"white", "creamy", "chestnut", "brown", "black", "gray", "darkbrown"};  // Variant
constexpr const char* kHorseMarkings[5] = {"", "white", "whitefield", "whitedots", "blackdots"};                  // Markings
constexpr const char* kLlamaColors[4] = {"creamy", "white", "brown", "gray"};                                     // Llama.Variant

int below(const std::function<float()>& random, int bound) { return std::min(bound - 1, static_cast<int>(random() * static_cast<float>(bound))); }

constexpr double kLavaSurface = 0.5;  // LiquidBlock's stable shape, what a strider's feet rest on

bool lavaAt(const Level& level, int x, int y, int z) { return blockRegistry().state(level.block(x, y, z)).has(kStateLava); }

}  // namespace

bool striderStands(const Level& level, const Mob& m) {
    if (std::string_view(m.species->id) != "strider") return false;
    const int x = static_cast<int>(std::floor(m.x)), y = static_cast<int>(std::floor(m.y)), z = static_cast<int>(std::floor(m.z));
    return lavaAt(level, x, y, z) && !lavaAt(level, x, y + 1, z) && m.y >= y + kLavaSurface - 1.0e-6;
}

void striderFloat(const Level& level, Mob& m) {
    if (std::string_view(m.species->id) != "strider" || m.dead()) return;
    const int x = static_cast<int>(std::floor(m.x)), y = static_cast<int>(std::floor(m.y)), z = static_cast<int>(std::floor(m.z));
    const bool here = lavaAt(level, x, y, z);
    m.mount.cold = !here && !lavaAt(level, x, y - 1, z);
    if (!here) return;
    if (lavaAt(level, x, y + 1, z)) {
        m.vy = std::max(m.vy, 0.0) + 0.05;  // under the surface: up it comes
    } else if (m.y < y + kLavaSurface + 0.1) {
        m.y = std::max(m.y, y + kLavaSurface);
        if (m.y <= y + kLavaSurface + 1.0e-6) {
            m.vy = 0.0;
            m.onGround = true;
            m.fallDistance = 0.0;
        }
    }
}

bool isHorseKind(std::string_view species) { return species == "horse" || species == "donkey" || species == "mule" || species == "llama"; }

// (Camel and CamelHusk are AbstractHorses in the game: the saddle is their equippable SADDLE slot, and a camel is always tamed.)
bool takesSaddle(std::string_view species) {
    return species == "horse" || species == "donkey" || species == "mule" || species == "pig" || species == "strider" || species == "camel" || species == "camel_husk" ||
           species.ends_with("nautilus");
}

bool canSaddle(const Mob& m) {
    return m.species != nullptr && takesSaddle(m.species->id) && !m.mount.saddled && !m.baby() && !m.dead() &&
           (!(isHorseKind(m.species->id) || std::string_view(m.species->id).ends_with("nautilus")) || m.tamed);
}

bool takesChest(std::string_view species) { return species == "donkey" || species == "mule" || species == "llama"; }

int mountColumns(const Mob& m) {
    if (!m.mount.chested) return 0;
    return std::string_view(m.species->id) == "llama" ? std::max(1, m.mount.strength) : 5;
}

std::string coatPicture(std::string_view species, int variant) {
    if (species == "horse") return std::string("horse/horse_") + kHorseColors[std::clamp(variant & 255, 0, 6)];
    if (species == "llama") return std::string("llama/llama_") + kLlamaColors[std::clamp(variant, 0, 3)];
    return {};
}

std::string markingsPicture(std::string_view species, int variant) {
    const int markings = std::clamp(variant >> 8, 0, 4);
    if (species != "horse" || markings == 0) return {};
    return std::string("horse/horse_markings_") + kHorseMarkings[markings];
}

int inheritCoat(std::string_view species, int first, int second, const std::function<float()>& random) {
    if (species == "llama") return below(random, 2) == 0 ? first : second;
    if (species != "horse") return 0;
    const int roll = below(random, 9);
    const int color = roll < 4 ? (first & 255) : roll < 8 ? (second & 255) : below(random, 7);
    const int marked = below(random, 5);
    const int markings = marked < 2 ? (first >> 8) : marked < 4 ? (second >> 8) : below(random, 5);
    return color | (markings << 8);
}

std::string horseArmorMaterial(std::string_view item) {
    constexpr std::string_view kSuffix = "_horse_armor";
    if (item.size() <= kSuffix.size() || item.substr(item.size() - kSuffix.size()) != kSuffix) return {};
    const std::string_view material = item.substr(0, item.size() - kSuffix.size());
    return material == "golden" ? std::string("gold") : std::string(material);
}

std::string nautilusArmorMaterial(std::string_view item) {
    // The five nautilus armours (copper, iron, golden, diamond, netherite): the picture folders are named by the material, golden as gold.
    constexpr std::string_view kSuffix = "_nautilus_armor";
    if (item.size() <= kSuffix.size() || item.substr(item.size() - kSuffix.size()) != kSuffix) return {};
    const std::string_view material = item.substr(0, item.size() - kSuffix.size());
    return material == "golden" ? std::string("gold") : std::string(material);
}

std::string llamaCarpetMaterial(std::string_view item) {
    // Only the sixteen dye carpets have an Equippable for a llama (allowed entities llama and trader_llama); moss carpets do not.
    constexpr std::string_view kSuffix = "_carpet";
    if (item.size() <= kSuffix.size() || item.substr(item.size() - kSuffix.size()) != kSuffix) return {};
    const std::string_view dye = item.substr(0, item.size() - kSuffix.size());
    for (const AnimalDye& entry : kAnimalDyes) {
        if (dye == entry.name) return std::string(dye);
    }
    return {};
}

std::string_view steeringItem(std::string_view species) {
    if (species == "pig") return "carrot_on_a_stick";
    if (species == "strider") return "warped_fungus_on_a_stick";
    return {};
}

bool startBoost(MountState& mount, float draw) {
    if (mount.boostTotal > 0) return false;
    mount.boostTime = 0;
    mount.boostTotal = std::min(980, 140 + static_cast<int>(draw * 841.0f));
    return true;
}

float boostFactor(const MountState& mount) {
    if (mount.boostTotal <= 0) return 1.0f;
    return 1.0f + 1.15f * std::sin(static_cast<float>(mount.boostTime) / static_cast<float>(mount.boostTotal) * 3.14159265f);
}

void steerMount(Mob& m) {
    m.yaw = m.mount.riderYaw;  // AbstractHorse.getRiddenRotation: the body and head turn with the rider, the pitch by half
    m.headYaw = 0.0f;
    m.headPitch = m.mount.riderPitch * 0.5f;
    m.moveSpeed = m.mount.ahead != 0.0f || m.mount.sideways != 0.0f ? 1.0f : 0.0f;
    m.path.clear();
    if (m.mount.boostTotal > 0 && ++m.mount.boostTime > m.mount.boostTotal) m.mount.boostTotal = 0;
    // Pig.getRiddenInput and getRiddenSpeed: straight ahead whatever the keys say, at 0.225 of its own speed (Strider: 0.55 of 0.175).
    const std::string_view species = m.species->id;
    if (species == "pig" || species == "strider") {
        m.mount.ahead = 1.0f;
        m.mount.sideways = 0.0f;
        m.moveSpeed = boostFactor(m.mount) * (species == "pig" ? 0.225f : (m.mount.cold ? 0.35f : 0.55f) * 0.175f / m.species->speed);
    }
}

// LivingEntity.maxUpStep: the STEP_HEIGHT attribute, which the species set in their createAttributes (the default is 0.6). Camel takes 1.5 over
// AbstractHorse's 1.0; the horses, the llamas and the skeleton and zombie horses (AbstractHorse.createBaseHorseAttributes) take 1.0.
double mountStepHeight(std::string_view species) {
    if (species == "camel" || species == "camel_husk") return 1.5;
    if (species == "creaking") return 1.0625;
    for (const std::string_view taller : {"horse", "donkey", "mule", "llama", "trader_llama", "skeleton_horse", "zombie_horse", "axolotl", "turtle", "iron_golem",
                                          "copper_golem", "enderman", "frog", "drowned", "ravager"}) {
        if (species == taller) return 1.0;
    }
    return 0.6;
}

MountFood mountFood(std::string_view species, std::string_view item) {
    if (species == "llama") {
        if (item == "wheat") return {2.0f, 10, 3, false};
        if (item == "hay_block") return {10.0f, 90, 6, true};
        return {};
    }
    if (!isHorseKind(species)) return {};
    if (item == "wheat") return {2.0f, 20, 3, false};
    if (item == "sugar") return {1.0f, 30, 3, false};
    if (item == "hay_block") return {20.0f, 180, 0, false};
    if (item == "apple" || item == "carrot") return {3.0f, 60, 3, false};
    if (item == "red_mushroom") return {3.0f, 0, 3, false};
    if (item == "golden_carrot") return {4.0f, 60, 5, true};
    if (item == "golden_apple" || item == "enchanted_golden_apple") return {10.0f, 240, 10, true};
    return {};
}

bool mountSpeciesMate(std::string_view first, std::string_view second) {
    const auto equine = [](std::string_view s) { return s == "horse" || s == "donkey"; };
    return (equine(first) && equine(second)) || (first == "llama" && second == "llama");
}

bool mountCanParent(const Mob& m) { return m.tamed && !m.baby() && m.health >= m.healthValue(); }

bool Mobs::feedMount(int id, std::string_view item) {
    Mob* m = find(id);
    if (m == nullptr || m->dead()) return false;
    const MountFood food = mountFood(m->species->id, item);
    if (!food.edible()) return false;
    bool used = false;
    const bool llama = std::string_view(m->species->id) == "llama";
    // AbstractHorse.handleEating: a tamed grown one falls in love on a golden carrot or apple, and a mule too (it has no canMate, so the love
    // only shows as hearts and never finds a partner).
    if (food.love && m->tamed && animalCanFallInLove(m->growingAge, m->love)) {
        m->love = kAnimalLoveTicks;
        m->loveFromPlayer = true;  // (AbstractHorse.handleEating: setInLove(player), so the love cause is the player who fed it)
        emitAround(*m, "heart", 7);
        used = true;
    }
    if (food.heal > 0.0f && m->health < m->healthValue()) {
        m->health = std::min(m->healthValue(), m->health + food.heal);
        used = true;
    }
    // AbstractHorse.handleEating: a baby grows on the food only when it is not age-locked (a golden dandelion holds it, AgeableMob.isAgeLocked).
    if (m->baby() && food.growSeconds > 0 && !m->ageLocked) {  // AgeableMob.ageUp: seconds, twenty ticks each
        emitAround(*m, "happy_villager", 1);
        m->growingAge = std::min(0, m->growingAge + food.growSeconds * 20);
        if (m->growingAge == 0) applyAgeSize(*m);
        used = true;
    }
    if (food.temper > 0 && (used || !m->tamed) && m->mount.temper < mountMaxTemper(llama)) {
        m->mount.temper = std::min(mountMaxTemper(llama), m->mount.temper + food.temper);
        used = true;
    }
    if (used && host_.sound) host_.sound(llama ? std::string("entity.llama.eat") : std::string("entity.") + m->species->id + ".eat", m->x, m->y + 0.5, m->z, 1.0f, 1.0f + (random() - random()) * 0.2f, false);
    return used;
}

bool Mobs::buckRider(Mob& m) {
    if (randomInt(50) != 0) return true;  // (the goal looks every other tick, one time in twenty-five)
    const bool llama = std::string_view(m.species->id) == "llama";
    if (randomInt(mountMaxTemper(llama)) < m.mount.temper) {  // AbstractHorse.tameWithName
        m.tamed = true;
        emitAround(m, "heart", 7);
        return false;
    }
    m.mount.temper = std::min(mountMaxTemper(llama), m.mount.temper + 5);
    m.mount.ridden = false;
    emitAround(m, "smoke", 7);
    if (host_.sound) host_.sound(std::string("entity.") + m.species->id + ".angry", m.x, m.y + 1.0, m.z, 1.0f, 1.0f, false);
    return false;
}

void rollMountAttributes(Mob& m, const std::function<float()>& random) {
    if (m.species == nullptr || !isHorseKind(m.species->id)) return;
    const float first = static_cast<float>(below(random, 8)), second = static_cast<float>(below(random, 9));
    m.baseHealth = 15.0f + first + second;
    m.health = m.baseHealth;
    if (std::string_view(m.species->id) == "horse") {  // Horse.finalizeSpawn: a colour and markings
        const int color = below(random, 7);
        m.mount.variant = color | (below(random, 5) << 8);
    }
    if (std::string_view(m.species->id) == "llama") {
        m.mount.variant = below(random, 4);
    }
    if (std::string_view(m.species->id) == "llama") {  // Llama.setRandomStrength: 1 to 3, now and then up to 5
        const int most = random() < 0.04f ? 5 : 3;
        m.mount.strength = 1 + std::min(most - 1, static_cast<int>(random() * static_cast<float>(most)));
    }
    if (std::string_view(m.species->id) != "horse") {
        m.baseSpeed = kChestedSpeed;
        m.mount.jumpStrength = kChestedJump;
        return;
    }
    const float a = random(), b = random(), c = random();
    m.baseSpeed = (0.45f + 0.3f * (a + b + c)) * 0.25f;
    const float d = random(), e = random(), f = random();
    m.mount.jumpStrength = 0.4f + 0.2f * (d + e + f);
}

double foalAttribute(double first, double second, double min, double max, float a, float b, float c) {
    first = std::clamp(first, min, max);
    second = std::clamp(second, min, max);
    const double margin = 0.15 * (max - min);
    const double span = std::abs(first - second) + margin * 2.0;
    const double mean = (first + second) / 2.0;
    const double draw = (static_cast<double>(a) + static_cast<double>(b) + static_cast<double>(c)) / 3.0 - 0.5;
    const double value = mean + span * draw;
    if (value > max) return max - (value - max);
    if (value < min) return min + (min - value);
    return value;
}

void inheritMountAttributes(Mob& baby, const Mob& first, const Mob& second, const std::function<float()>& random) {
    const auto mix = [&](double a, double b, double min, double max) {
        const float x = random(), y = random(), z = random();
        return static_cast<float>(foalAttribute(a, b, min, max, x, y, z));
    };
    baby.baseHealth = mix(first.healthValue(), second.healthValue(), kMinHealth, kMaxHealth);
    baby.baseSpeed = mix(first.baseSpeed, second.baseSpeed, kMinSpeed, kMaxSpeed);
    baby.mount.jumpStrength = mix(first.mount.jumpStrength, second.mount.jumpStrength, kMinJump, kMaxJump);
    baby.health = baby.healthValue();
    baby.mount.variant = inheritCoat(baby.species->id, first.mount.variant, second.mount.variant, random);
}

}  // namespace falcon
