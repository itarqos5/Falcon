#include "falcon/world/mob.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr float kDegrees = 57.29577951308232f;

int fl(double v) { return static_cast<int>(std::floor(v)); }

// The mobs Falcon knows. Health, speed, damage, follow range and drops are the game's.
const std::vector<MobSpecies>& makeSpecies() {
    static const std::vector<MobSpecies> table = {
        {"pig", MobKind::Passive, 10.0f, 0.25f, 0.0f, 16.0f, 0, 1, {{{"porkchop", 1, 3, 1.0f}}}},
        {"cow", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"beef", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"sheep", MobKind::Passive, 8.0f, 0.23f, 0.0f, 16.0f, 0, 1, {{{"mutton", 1, 2, 1.0f}, {"white_wool", 1, 1, 1.0f}}}},
        {"chicken", MobKind::Passive, 4.0f, 0.25f, 0.0f, 16.0f, kMobNoFallDamage | kMobLaysEggs | kMobSlowFall, 1, {{{"chicken", 1, 1, 1.0f}, {"feather", 0, 2, 1.0f}}}},
        {"copper_golem", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"copper_ingot", 0, 1, 1.0f}}}},
        {"zombie", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"iron_ingot", 1, 1, 0.025f}}}},
        {"husk", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, 0, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"iron_ingot", 1, 1, 0.025f}}}},
        {"skeleton", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"stray", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"bogged", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"wither_skeleton", MobKind::Hostile, 20.0f, 0.25f, 3.0f, 16.0f, kMobFireImmune, 5, {{{"coal", 0, 1, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"creeper", MobKind::Hostile, 20.0f, 0.25f, 0.0f, 16.0f, kMobCreeper, 5, {{{"gunpowder", 0, 2, 1.0f}}}},
        {"spider", MobKind::Hostile, 16.0f, 0.3f, 2.0f, 16.0f, kMobNeutralInDaylight | kMobLeaps | kMobClimbs, 5, {{{"string", 0, 2, 1.0f}, {"spider_eye", 1, 1, 0.33f}}}},
        {"cave_spider", MobKind::Hostile, 12.0f, 0.3f, 2.0f, 16.0f, kMobLeaps | kMobClimbs, 5, {{{"string", 0, 2, 1.0f}, {"spider_eye", 1, 1, 0.33f}}}},
        {"iron_golem", MobKind::Neutral, 100.0f, 0.25f, 7.0f, 16.0f, kMobAngryWhenHurt, 5, {{{"iron_ingot", 0, 2, 1.0f}, {"poppy", 0, 2, 1.0f}}}},
        {"snow_golem", MobKind::Passive, 4.0f, 0.2f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{{"snowball", 0, 15, 1.0f}}}},
        {"piglin", MobKind::Neutral, 16.0f, 0.23f, 5.0f, 35.0f, kMobAngryWhenHurt | kMobFireImmune, 5, {{{"gold_nugget", 0, 1, 1.0f}}}},
        {"piglin_brute", MobKind::Hostile, 50.0f, 0.23f, 7.0f, 35.0f, kMobFireImmune, 5, {{{"gold_nugget", 0, 1, 1.0f}}}},
        {"drowned", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, 0, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"copper_ingot", 1, 1, 0.11f}}}},
        {"zombie_villager", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}}}},
        {"villager", MobKind::Passive, 20.0f, 0.5f, 0.0f, 16.0f, 0, 1, {{}}},
        {"wandering_trader", MobKind::Passive, 20.0f, 0.5f, 0.0f, 16.0f, 0, 1, {{}}},
        {"pillager", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 35.0f, kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"emerald", 0, 1, 1.0f}}}},
        {"vindicator", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 35.0f, 0, 5, {{{"emerald", 0, 1, 1.0f}}}},
        {"evoker", MobKind::Hostile, 24.0f, 0.5f, 5.0f, 35.0f, 0, 10, {{{"emerald", 0, 1, 1.0f}}}},
        {"illusioner", MobKind::Hostile, 32.0f, 0.5f, 5.0f, 35.0f, 0, 5, {{}}},
        {"witch", MobKind::Hostile, 26.0f, 0.25f, 0.0f, 35.0f, 0, 5, {{{"glowstone_dust", 0, 1, 0.5f}, {"redstone", 0, 1, 0.5f}}}},
        {"mooshroom", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"beef", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"wolf", MobKind::Neutral, 8.0f, 0.3f, 3.0f, 16.0f, kMobAngryWhenHurt, 1, {{}}},
        {"horse", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"donkey", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"mule", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"goat", MobKind::Neutral, 10.0f, 0.2f, 2.0f, 16.0f, kMobAngryWhenHurt, 1, {{{"mutton", 1, 2, 1.0f}}}},
        {"fox", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"ocelot", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"cat", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"llama", MobKind::Neutral, 30.0f, 0.2f, 2.0f, 16.0f, kMobAngryWhenHurt, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"polar_bear", MobKind::Neutral, 30.0f, 0.25f, 6.0f, 16.0f, kMobAngryWhenHurt, 1, {{{"cod", 0, 2, 1.0f}}}},
        {"panda", MobKind::Passive, 20.0f, 0.15f, 0.0f, 16.0f, 0, 1, {{{"bamboo", 0, 2, 1.0f}}}},
        {"hoglin", MobKind::Hostile, 40.0f, 0.3f, 6.0f, 35.0f, kMobFireImmune, 5, {{{"porkchop", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"rabbit", MobKind::Passive, 3.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{{"rabbit", 0, 1, 1.0f}, {"rabbit_hide", 0, 1, 1.0f}}}},
        {"bat", MobKind::Passive, 6.0f, 0.1f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 0, {{}}},
        {"silverfish", MobKind::Hostile, 8.0f, 0.3f, 1.0f, 16.0f, 0, 5, {{}}},
        {"endermite", MobKind::Hostile, 8.0f, 0.3f, 2.0f, 16.0f, 0, 3, {{}}},
        {"slime", MobKind::Hostile, 16.0f, 0.2f, 0.0f, 16.0f, kMobLeaps, 1, {{{"slime_ball", 0, 2, 1.0f}}}},
        {"squid", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"ink_sac", 1, 3, 1.0f}}}},
        {"turtle", MobKind::Passive, 30.0f, 0.1f, 0.0f, 16.0f, 0, 1, {{{"seagrass", 0, 2, 1.0f}}}},
        {"parrot", MobKind::Passive, 6.0f, 0.3f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1, {{{"feather", 1, 2, 1.0f}}}},
        {"bee", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1, {{}}},
        {"strider", MobKind::Passive, 20.0f, 0.2f, 0.0f, 16.0f, kMobFireImmune, 1, {{{"string", 2, 5, 1.0f}}}},
        {"phantom", MobKind::Hostile, 20.0f, 0.3f, 2.0f, 35.0f, kMobFlies | kMobNoFallDamage, 5, {{{"phantom_membrane", 0, 1, 1.0f}}}},
        {"warden", MobKind::Hostile, 500.0f, 0.3f, 30.0f, 35.0f, 0, 5, {{{"sculk_catalyst", 1, 1, 1.0f}}}},
        {"enderman", MobKind::Neutral, 40.0f, 0.3f, 7.0f, 64.0f, kMobTeleports | kMobAngryWhenLookedAt | kMobHurtByWater, 5, {{{"ender_pearl", 0, 1, 1.0f}}}},
        {"zombified_piglin", MobKind::Neutral, 20.0f, 0.23f, 5.0f, 35.0f, kMobAngryWhenHurt | kMobFireImmune, 5, {{{"rotten_flesh", 0, 1, 1.0f}, {"gold_nugget", 0, 1, 1.0f}}}},
        {"blaze", MobKind::Hostile, 20.0f, 0.23f, 6.0f, 48.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage, 10, {{{"blaze_rod", 0, 1, 1.0f}}}},
        {"ender_dragon", MobKind::Hostile, 200.0f, 0.4f, 10.0f, 150.0f, kMobFlies | kMobFireImmune | kMobNoFallDamage | kMobDragon, 12000, {{{"dragon_egg", 0, 0, 1.0f}}}},
        {"end_crystal", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCrystal | kMobFireImmune | kMobNoFallDamage, 0, {{}}},
        {"ghast", MobKind::Hostile, 10.0f, 0.1f, 0.0f, 100.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage, 5, {{{"ghast_tear", 0, 1, 1.0f}, {"gunpowder", 0, 2, 1.0f}}}},
        // The four fish a bucket carries (MobBucketItem). They are fish: no attack, no brain worth the name, and what a catch gives.
        {"cod", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"cod", 1, 1, 1.0f}}}},
        {"salmon", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"salmon", 1, 1, 1.0f}}}},
        {"pufferfish", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"pufferfish", 1, 1, 1.0f}}}},
        {"tropical_fish", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{}}},
    };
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
        const double up = collideAabb(level, box, 0.0, 0.6, 0.0)[1];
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

// MobBucketItem's own pairs (the item a fish is carried in) and their way back.
namespace {
constexpr struct {
    const char* species;
    const char* bucket;
} kFishBuckets[4] = {{"cod", "cod_bucket"}, {"salmon", "salmon_bucket"}, {"pufferfish", "pufferfish_bucket"}, {"tropical_fish", "tropical_fish_bucket"}};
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

Mobs::Mobs(MobsHost host, std::uint64_t seed) : host_(std::move(host)), rng_(seed ^ 0x6d6f62734d6f6273ull), tradeRng_(static_cast<std::mt19937::result_type>(seed ^ 0x7472616465526e67ull)) {}

Mob* Mobs::spawn(const std::string& type, double x, double y, double z, bool persistent) {
    const MobSpecies* species = mobSpecies(type);
    if (species == nullptr) return nullptr;
    Mob m;
    m.id = nextId_++;
    m.species = species;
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
    m.persistent = persistent;
    m.ambientTimer = -randomInt(80);
    m.eggTimer = 6000 + randomInt(6000);
    m.flyAngle = random() * 6.28318f;
    if (type == "villager") m.trader.emplace();  // (a villager is born with no job: it takes one from a workstation, Villager.assignProfessionWhenSpawned)
    mobs_.push_back(std::move(m));
    return &mobs_.back();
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
        if (m.dead()) continue;
        const Aabb b = m.box();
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
        }
    }
    if (found >= 0 && distance != nullptr) *distance = best;
    return found;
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

bool Mobs::hurt(int id, float amount, double fromX, double fromZ, float knockback, bool byPlayer) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || amount <= 0.0f) return false;
    float applied = amount;
    if (m->invulnerable > 10) {  // In the half second after a hit only a stronger one counts, for the difference
        if (amount <= m->lastHurt) return false;
        applied = amount - m->lastHurt;
        m->lastHurt = amount;
    } else {
        m->lastHurt = amount;
        m->invulnerable = 20;
        m->hurtTime = 10;
    }
    m->health -= applied;
    if (knockback > 0.0f) push(id, knockback, fromX - m->x, fromZ - m->z);  // (pushed away from where the blow came from)
    const bool hostile = m->species->kind != MobKind::Passive;
    const std::string base = std::string("entity.") + m->species->id + ".";
    if (host_.sound && !m->dead()) host_.sound(base + "hurt", m->x, m->y + 0.5, m->z, 1.0f, 1.0f + (random() - random()) * 0.2f, hostile);
    // What the blow makes it do.
    if (m->species->kind == MobKind::Passive) {
        m->panic = 100;
        m->path.clear();
    } else {
        m->target = 1;
        if ((m->species->traits & (kMobAngryWhenHurt | kMobAngryWhenLookedAt | kMobNeutralInDaylight)) != 0 && byPlayer) m->angry = 600 + randomInt(400);
        if ((m->species->traits & kMobAngryWhenHurt) != 0) {  // the others near it join in
            for (Mob& other : mobs_) {
                if (&other != m && other.species == m->species && std::abs(other.x - m->x) < 16.0 && std::abs(other.z - m->z) < 16.0 && std::abs(other.y - m->y) < 10.0) {
                    other.angry = 600 + randomInt(400);
                    other.target = 1;
                }
            }
        }
    }
    if (m->dead()) {
        if (byPlayer) m->lastHurt = -1.0f;  // (marks who did it, for the drops and the experience)
        die(*m);
    }
    return true;
}

void Mobs::die(Mob& m) {
    m.health = 0.0f;
    m.deathTime = 0;
    m.path.clear();
    if ((m.species->traits & kMobCrystal) != 0) {  // an end crystal blows up (EndCrystal.hurt: an explosion of power 6)
        if (host_.explode) host_.explode(m.x, m.y + 0.5, m.z, 6.0f);
        m.deathTime = 100;
        return;
    }
    const bool byPlayer = m.lastHurt < 0.0f;
    const bool hostile = m.species->kind != MobKind::Passive;
    if (host_.sound) host_.sound(std::string("entity.") + m.species->id + ".death", m.x, m.y + 0.5, m.z, 1.0f, 1.0f + (random() - random()) * 0.2f, hostile);
    // A baby leaves nothing behind: an animal that has not grown up drops no loot and pays no experience (the game's baby mobs drop neither).
    if (m.baby()) return;
    if (host_.dropItem) {
        for (const MobDrop& drop : m.species->drops) {
            if (drop.item == nullptr) break;
            if (random() >= drop.chance) continue;
            const int n = drop.min + (drop.max > drop.min ? randomInt(drop.max - drop.min + 1) : 0);
            const auto item = itemRegistry().find(drop.item);
            if (n <= 0 || !item) continue;
            host_.dropItem(ItemStack(*item, n), m.x, m.y + 0.3, m.z);
        }
    }
    // The experience a kill pays is dropped where the mob fell, as orbs that have to be walked into (LivingEntity.die and
    // ExperienceOrb.award); it is not added to the bar from here.
    if (byPlayer && host_.addExperience) host_.addExperience(m.species->xp > 1 ? m.species->xp : 1 + randomInt(3), m.x, m.y + 0.5, m.z);
}

// ---------------------------------------------------------------------------------------------------------------
// The animals (world/breeding.hpp)

// AgeableMob's box: a baby's is half of the size its species' renderer gives.
void Mobs::applyAgeSize(Mob& m) const {
    float w = 0.0f, h = 0.0f;
    if (m.species == nullptr || !MobRenderer::sizeOf(m.species->id, w, h)) return;
    const float scale = animalScale(m.growingAge);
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
    m->love = kAnimalLoveTicks;
    falcon::log::line("animal: %s #%d is in love\n", m->species->id, m->id);
    return Fed::InLove;
}

// TamableAnimal.tame, with the chance of the species (Wolf, Cat and Ocelot one in three, Parrot one in ten, the ridden horse family one in three). The
// caller rolls nothing: the attempt has already cost it the bone, the cod or the seeds, as the game does.
bool Mobs::tame(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || m->tamed) return false;
    const AnimalRule* rule = animalRule(m->species->id);
    if (rule == nullptr || rule->tameOneIn <= 0) return false;
    if (randomInt(rule->tameOneIn) != 0) return false;  // (the game's smoke instead of hearts)
    m->tamed = true;
    m->sitting = false;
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

// Sheep.shear: one to three wool of its colour (Sheep.shear's 1 + random(3)), and it is left shorn until it has eaten some grass.
int Mobs::shear(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || std::string_view(m->species->id) != "sheep") return 0;
    if (m->sheared || m->baby()) return 0;
    m->sheared = true;
    m->woolTimer = kSheepRegrowTicks / 2 + randomInt(kSheepRegrowTicks);
    const int count = 1 + randomInt(3);
    falcon::log::line("animal: sheep #%d shorn (%d wool)\n", m->id, count);
    return count;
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
    births_.push_back({a.id, b.id});
}

// And its second half: the baby between them, at half the size, with the mean of their speed and health (Animal's attribute inheritance, drawn a
// twentieth either way), and the player paid the one to seven points a new animal is worth.
void Mobs::finishBirths() {
    for (const std::array<int, 2>& birth : births_) {
        const Mob* a = find(birth[0]);
        const Mob* b = find(birth[1]);
        if (a == nullptr || b == nullptr || a->dead() || b->dead() || a->species != b->species) continue;
        // Everything the baby needs of its parents is read before it is put into the list: that list is what holds them, and it may move.
        const std::string type = a->species->id;
        const int idA = a->id, idB = b->id;
        const float speed = animalInherit(a->speedValue(), b->speedValue(), random());
        const float healthMax = animalInherit(a->healthValue(), b->healthValue(), random());
        const double x = (a->x + b->x) * 0.5, y = a->y, z = (a->z + b->z) * 0.5;
        Mob* baby = spawn(type, x, y, z);
        if (baby == nullptr) continue;
        baby->growingAge = kAnimalBabyAge;
        baby->baseSpeed = speed;
        baby->baseHealth = healthMax;
        baby->health = baby->healthValue();
        applyAgeSize(*baby);
        // Animal.spawnChildFromBreeding drops the one to seven points a new animal is worth as an ExperienceOrb between its parents.
        if (host_.addExperience) host_.addExperience(kAnimalBreedXpMin + randomInt(kAnimalBreedXpMax - kAnimalBreedXpMin + 1), x, y + 0.5, z);
        falcon::log::line("animal: %s #%d born of #%d and #%d at %.1f %.1f %.1f (speed %.2f, health %.1f)\n", baby->species->id, baby->id, idA, idB, baby->x, baby->y, baby->z,
                          static_cast<double>(baby->speedValue()), static_cast<double>(baby->healthValue()));
    }
    births_.clear();
}

// ---------------------------------------------------------------------------------------------------------------
// The brain

struct MobBrain {
    Mobs& mobs;
    Mob& m;
    const MobTick& in;
    const Level& level;
    double dx, dy, dz, distSq;  // to the player's feet

    MobBrain(Mobs& mobs_, Mob& m_, const MobTick& in_) : mobs(mobs_), m(m_), in(in_), level(*in_.level) {
        dx = in.player[0] - m.x;
        dy = in.player[1] - m.y;
        dz = in.player[2] - m.z;
        distSq = dx * dx + dy * dy + dz * dz;
    }
    [[nodiscard]] const MobSpecies& sp() const { return *m.species; }
    [[nodiscard]] bool has(std::uint32_t trait) const { return (sp().traits & trait) != 0; }

    [[nodiscard]] bool canSeePlayer() const {
        return lineClear(level, m.x, m.eyeY(), m.z, in.player[0], in.playerEyeY, in.player[2]);
    }

    void stop() {
        m.moveSpeed = 0.0f;
        m.path.clear();
    }

    // A path was found: the walk starts from here, and the stuck check starts counting from here too.
    void takePath(std::vector<std::array<int, 3>> path, const std::array<int, 3>& goal) {
        m.path = std::move(path);
        m.pathIndex = 0;
        m.pathGoal = goal;
        m.stuckCheckTimer = 0;
        m.stuckCheckX = m.x;
        m.stuckCheckZ = m.z;
    }

    // Walks towards a cell with a path, found again now and then (a path takes some time to make: only a few are made each tick).
    void walkTo(double tx, double ty, double tz, float speed) {
        const std::array<int, 3> goal{fl(tx), fl(ty), fl(tz)};
        const double goalMoved = std::abs(goal[0] - m.pathGoal[0]) + std::abs(goal[1] - m.pathGoal[1]) + std::abs(goal[2] - m.pathGoal[2]);
        const bool done = m.pathIndex >= m.path.size();
        if (--m.repathTimer <= 0 || (done && goalMoved > 0) || goalMoved > 3) {
            if (mobs.pathBudget_ > 0) {
                --mobs.pathBudget_;
                takePath(findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, mobPathBudget(sp()), false), goal);
                m.repathTimer = 10 + mobs.randomInt(10);
            } else {
                m.repathTimer = 1;
            }
        }
        follow(speed);
        // Nothing left of the path but the goal is close: straight at it.
        if (m.pathIndex >= m.path.size() && std::abs(tx - m.x) + std::abs(tz - m.z) < 3.0) {
            const double ddx = tx - m.x, ddz = tz - m.z;
            if (ddx * ddx + ddz * ddz > 0.04) {
                m.moveSpeed = speed;
                turnBody(yawTo(ddx, ddz), 90.0f);
                if (m.horizontalCollision && m.onGround) m.wantsJump = true;
            }
        }
    }

    void follow(float speed) {
        // PathNavigation.doStuckDetection: every five seconds, a mob that has not got a block and a half away from where it was has its path thrown away and thinks again
        // (it is pushing against something the path did not know about).
        if (++m.stuckCheckTimer > 100) {
            const double sx = m.x - m.stuckCheckX, sz = m.z - m.stuckCheckZ;
            m.stuckCheckTimer = 0;
            m.stuckCheckX = m.x;
            m.stuckCheckZ = m.z;
            if (sx * sx + sz * sz < 2.25) {
                stop();
                m.repathTimer = 0;
                return;
            }
        }
        while (m.pathIndex < m.path.size()) {
            const auto& node = m.path[m.pathIndex];
            const double nx = node[0] + 0.5, nz = node[2] + 0.5;
            const double ddx = nx - m.x, ddz = nz - m.z;
            if (ddx * ddx + ddz * ddz < 0.25 && std::abs(node[1] - m.y) < 1.1) {
                ++m.pathIndex;
                continue;
            }
            m.moveSpeed = speed;
            turnBody(yawTo(ddx, ddz), 90.0f);
            // Jump when a wall stops it, or when the next cell is a block higher and it is nearly there (a mob climbs one block; a step of 0.6 needs no jump).
            const bool stepUp = node[1] > m.y + 0.5;
            if (m.onGround && (m.horizontalCollision || (stepUp && ddx * ddx + ddz * ddz < 2.25))) m.wantsJump = true;
            return;
        }
    }

    void turnBody(float target, float maxStep) {
        const float d = std::clamp(wrapDegrees(target - m.yaw), -maxStep, maxStep);
        m.yaw += d;
    }

    // The head follows what the mob looks at (the player, or straight ahead), at most 75 degrees off the body.
    void lookAt(double tx, double ty, double tz) {
        const double ddx = tx - m.x, ddz = tz - m.z, ddy = ty - m.eyeY();
        const float wantYaw = std::clamp(wrapDegrees(yawTo(ddx, ddz) - m.yaw), -75.0f, 75.0f);
        const float wantPitch = std::clamp(static_cast<float>(-std::atan2(ddy, std::sqrt(ddx * ddx + ddz * ddz))) * kDegrees, -40.0f, 40.0f);
        m.headYaw += std::clamp(wantYaw - m.headYaw, -30.0f, 30.0f);
        m.headPitch += std::clamp(wantPitch - m.headPitch, -20.0f, 20.0f);
    }
    void lookAhead() {
        m.headYaw *= 0.8f;
        m.headPitch *= 0.8f;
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
        if (animalRule(sp().id) == nullptr) return false;
        if (m.baby()) return followParent();
        if (m.love > 0) return seekPartner();
        if (m.tamed) return followOwner();
        return false;
    }

    // Animal.getBreedingPartner (what BreedGoal asks for): the nearest of its kind that is in love too, within eight blocks. At a block and a half the
    // two make their baby; further off it walks to it, turning as it goes.
    bool seekPartner() {
        Mob* partner = nullptr;
        const double reach = kAnimalLoveRange * kAnimalLoveRange;
        double best = reach;
        for (Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species) continue;
            if (!animalCanMate(m.growingAge, m.love, other.growingAge, other.love)) continue;
            if (std::abs(other.y - m.y) > 4.0) continue;
            const double ddx = other.x - m.x, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddz * ddz;
            if (d2 < best) {
                best = d2;
                partner = &other;
            }
        }
        if (partner == nullptr) return false;  // (in love on its own: it wanders until one of its kind comes along)
        if (best > kAnimalBreedDistance * kAnimalBreedDistance) {
            walkTo(partner->x, partner->y, partner->z, 1.0f);
            return true;
        }
        m.moveSpeed = 0.0f;
        m.path.clear();
        turnBody(yawTo(partner->x - m.x, partner->z - m.z), 30.0f);
        lookAt(partner->x, partner->y + static_cast<double>(partner->height) * 0.5, partner->z);
        mobs.breed(m, *partner);  // (the baby is made once every mob has thought: see Mobs::finishBirths)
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
        walkTo(parent->x, parent->y, parent->z, 1.0f);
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
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
            return true;
        }
        if (distSq < 25.0) lookAt(in.player[0], in.playerEyeY, in.player[2]);
        return false;
    }

    // ---- passive ----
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
                walkTo(m.x + std::cos(a) * r, m.y, m.z + std::sin(a) * r, 1.4f);
            } else {
                follow(1.4f);
            }
            lookAhead();
            return;
        }
        if (animalGoals()) return;
        if (m.pathIndex < m.path.size()) {
            follow(1.0f);
            if (++m.stuckTimer > 100) stop();
        } else {
            m.stuckTimer = 0;
            // RandomStrollGoal: now and then one random place within ten blocks.
            if (mobs.randomInt(120) == 0 && mobs.pathBudget_ > 0) {
                const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
                if (level.isLoaded(tx, tz)) {
                    --mobs.pathBudget_;
                    const std::array<int, 3> goal{tx, fl(m.y), tz};
                    takePath(findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, mobPathBudget(sp()), false), goal);
                }
            }
        }
        if (distSq < 36.0 && in.playerTargetable && mobs.randomInt(50) < 3) m.flyTimer = 40;  // LookAtPlayerGoal: it looks for two seconds
        if (m.flyTimer > 0) {
            --m.flyTimer;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else {
            lookAhead();
        }
        if (has(kMobLaysEggs) && --m.eggTimer <= 0) {
            m.eggTimer = 6000 + mobs.randomInt(6000);
            if (mobs.host_.sound) mobs.host_.sound("entity.chicken.egg", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
            const auto egg = itemRegistry().find("egg");
            if (egg && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*egg, 1), m.x, m.y + 0.1, m.z);
        }
    }

    // ---- who it hunts ----
    bool wantsPlayer() {
        if (!in.playerTargetable || in.difficulty == 0) return false;
        const float follow = sp().follow;
        if (distSq > static_cast<double>(follow) * static_cast<double>(follow)) return false;
        if (m.angry > 0) return true;
        if (has(kMobAngryWhenLookedAt)) {  // EnderMan.isLookingAtMe: the player's view is on its head and it can be seen
            const double ddx = m.x - in.player[0], ddy = m.eyeY() - in.playerEyeY, ddz = m.z - in.player[2];
            const double length = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
            if (length < 1.0e-6) return false;
            const double yawRad = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees), pitchRad = static_cast<double>(in.playerPitch) / static_cast<double>(kDegrees);
            const double lx = -std::sin(yawRad) * std::cos(pitchRad), ly = -std::sin(pitchRad), lz = std::cos(yawRad) * std::cos(pitchRad);
            const double dot = (lx * ddx + ly * ddy + lz * ddz) / length;
            if (dot > 1.0 - 0.025 / length && canSeePlayer()) {
                if (mobs.host_.sound) mobs.host_.sound("entity.enderman.stare", m.x, m.eyeY(), m.z, 2.5f, 1.0f, true);
                m.angry = 600;
                return true;
            }
            return false;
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
            if (animalGoals()) return;  // (a wolf or a llama in love, a tamed one that sits: it does not wander)
            wander();
            return;
        }
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        const double dist = std::sqrt(distSq);
        if (has(kMobCreeper)) return creeper(dist);
        if (has(kMobArcher)) return archer(dist);
        if (has(kMobFireballs)) return;  // (the flying brains steer themselves)
        // Melee: along a path to the player, and a blow when it is near enough (MeleeAttackGoal).
        walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        if (m.attackCooldown > 0) --m.attackCooldown;
        const double reach = static_cast<double>(m.width) * 2.0;
        if (distSq <= reach * reach + static_cast<double>(in.playerWidth) && std::abs(dy) < 1.6 && m.attackCooldown <= 0) {
            m.attackCooldown = 20;
            if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack, in.difficulty), m.x, m.z, 0.4f);
        }
        if (has(kMobLeaps) && m.onGround && dist > 2.0 && dist < 4.0 && std::abs(dy) < 1.5 && mobs.randomInt(10) == 0) {  // LeapAtTargetGoal
            m.vx += dx / dist * 0.4 + m.vx * 0.2;
            m.vz += dz / dist * 0.4 + m.vz * 0.2;
            m.vy = 0.4;
        }
        if (has(kMobTeleports)) enderman(dist);
    }

    void wander() {
        if (m.pathIndex < m.path.size()) {
            follow(0.8f);
            if (++m.stuckTimer > 100) stop();
        } else {
            m.stuckTimer = 0;
            if (mobs.randomInt(120) == 0 && mobs.pathBudget_ > 0) {  // (RandomStrollGoal, at 0.8)
                const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
                if (level.isLoaded(tx, tz)) {
                    --mobs.pathBudget_;
                    const std::array<int, 3> goal{tx, fl(m.y), tz};
                    takePath(findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, mobPathBudget(sp()), false), goal);
                }
            }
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
            m.moveSpeed = 0.0f;
            m.path.clear();
            if (before < 0 && mobs.host_.sound) mobs.host_.sound("entity.creeper.primed", m.x, m.y, m.z, 1.0f, 0.5f, true);
        } else {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        }
    }

    void archer(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 14.0 || !sees) {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        } else {
            m.moveSpeed = 0.0f;
            m.path.clear();
            turnBody(yawTo(dx, dz), 30.0f);
            if (dist < 5.0 && m.onGround) {  // too close: back off
                m.moveSpeed = 0.6f;
                m.yaw = yawTo(-dx, -dz);
            }
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (sees && dist < 15.0 && m.shootCooldown <= 0) {
            m.shootCooldown = 20;  // (RangedBowAttackGoal: one arrow a second at every difficulty; the difficulty only spoils the aim)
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
            if (mobs.host_.sound) mobs.host_.sound("entity.skeleton.shoot", m.x, m.eyeY(), m.z, 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f), true);
        }
    }

    void enderman(double dist) {
        // EndermanLookForPlayerGoal.tick: stared at from close by, it steps away; far off, it appears beside the player.
        if (++m.teleportTimer >= 30 && dist > 16.0 && wantsLookTeleport()) {
            m.teleportTimer = 0;
            teleportNear(in.player[0], in.player[1], in.player[2]);
        } else if (dist < 4.0 && m.teleportTimer > 40 && mobs.randomInt(30) == 0) {
            m.teleportTimer = 0;
            teleportRandom();
        }
    }
    bool wantsLookTeleport() { return mobs.randomInt(3) == 0; }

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
        if (mobs.host_.sound) {
            mobs.host_.sound("entity.enderman.teleport", ox, oy, oz, 1.0f, 1.0f, true);
            mobs.host_.sound("entity.enderman.teleport", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
        return true;
    }
    bool teleportRandom() {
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

    // ---- the Ender Dragon (a few of the game's phases: the holding pattern, the charge at the player, the strafe with fireballs) ----
    void dragon() {
        const bool hasPlayer = in.playerTargetable && in.dimension == 2;
        m.target = hasPlayer ? 1 : 0;
        ++m.flyTimer;
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (m.shootCooldown > 0) --m.shootCooldown;
        double tx = 0.0, ty = 78.0, tz = 0.0, speed = 1.0;
        if (m.burst == 1 && hasPlayer) {  // charge: straight at the player, and a blow when it gets there
            tx = in.player[0];
            ty = in.player[1] + 1.0;
            tz = in.player[2];
            speed = 1.5;
            if (distSq < 64.0 && m.attackCooldown <= 0) {
                m.attackCooldown = 40;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(10.0f, in.difficulty), m.x, m.z, 1.6f);
                if (mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.growl", m.x, m.y, m.z, 5.0f, 0.8f + mobs.random() * 0.3f, true);
            }
            if (distSq < 16.0 || m.flyTimer > 140) {
                m.burst = 0;
                m.flyTimer = 0;
            }
        } else {  // the holding pattern: a ring of fifty blocks round the island, rising and falling
            m.flyAngle += 0.018f;
            const double a = static_cast<double>(m.flyAngle);
            tx = std::cos(a) * 48.0;
            tz = std::sin(a) * 48.0;
            ty = 80.0 + std::sin(a * 3.0) * 8.0;
            speed = 1.1;
            if (m.burst == 2 && hasPlayer) {  // the strafe: fire at the player as it goes round
                if (m.shootCooldown <= 0 && distSq < 100.0 * 100.0) {
                    m.shootCooldown = 40;
                    const double vx = in.player[0] - m.x, vy = in.player[1] + 1.0 - (m.y - 2.0), vz = in.player[2] - m.z;
                    const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                    mobs.shoot(Projectile::Kind::LargeFireball, m.x, m.y - 2.0, m.z, vx / l * 1.0, vy / l * 1.0, vz / l * 1.0, 6.0f, m.id);
                    if (mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.shoot", m.x, m.y, m.z, 5.0f, 1.0f, true);
                }
                if (m.flyTimer > 300) {
                    m.burst = 0;
                    m.flyTimer = 0;
                }
            } else if (m.flyTimer > 360 && hasPlayer) {  // after a while, one or the other
                m.burst = mobs.randomInt(2) == 0 ? 1 : 2;
                m.flyTimer = 0;
            }
        }
        const double ddx = tx - m.x, ddy = ty - m.y, ddz = tz - m.z;
        const double len = std::max(1.0e-6, std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz));
        m.vx += (ddx / len * speed - m.vx) * 0.05;
        m.vy += (ddy / len * speed - m.vy) * 0.05;
        m.vz += (ddz / len * speed - m.vz) * 0.05;
        const float desired = yawTo(m.vx, m.vz);
        turnBody(desired, 6.0f);
        const double horizontal = std::sqrt(m.vx * m.vx + m.vz * m.vz);
        m.headPitch = std::clamp(static_cast<float>(-std::atan2(m.vy, std::max(horizontal, 0.05))) * kDegrees, -30.0f, 30.0f);
        if (m.age % 10 == 0 && m.health < m.healthValue()) {  // an end crystal within 32 blocks heals it (EnderDragon.checkCrystals)
            for (const Mob& other : mobs.mobs_) {
                if ((other.species->traits & kMobCrystal) != 0 && !other.dead() && std::abs(other.x - m.x) < 32.0 && std::abs(other.y - m.y) < 40.0 && std::abs(other.z - m.z) < 32.0) {
                    m.health = std::min(m.healthValue(), m.health + 1.0f);
                    break;
                }
            }
        }
        if (m.age % 200 == 0 && mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.ambient", m.x, m.y, m.z, 5.0f, 1.0f, true);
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
                const double vx = in.player[0] - m.x, vy = in.player[1] + 1.0 - (m.y + static_cast<double>(m.height) / 2.0), vz = in.player[2] - m.z;
                const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                mobs.shoot(Projectile::Kind::LargeFireball, m.x, m.y + static_cast<double>(m.height) / 2.0, m.z, vx / l * 1.0, vy / l * 1.0, vz / l * 1.0, 6.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.ghast.shoot", m.x, m.y, m.z, 10.0f, 1.0f, true);
            }
        } else {  // blaze: volleys of three small fireballs, a few seconds apart
            if (dist > 40.0) return;
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.burst == 0 && m.attackCooldown <= 0) {
                m.burst = 3;
                m.attackCooldown = 100;
                m.shootCooldown = 0;
            }
            if (m.burst > 0 && --m.shootCooldown <= 0) {
                m.shootCooldown = 6;
                --m.burst;
                const double vx = in.player[0] - m.x, vy = in.player[1] + 0.5 - (m.y + static_cast<double>(m.height) / 2.0), vz = in.player[2] - m.z;
                const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                mobs.shoot(Projectile::Kind::SmallFireball, m.x, m.y + static_cast<double>(m.height) * 0.6, m.z, vx / l * 0.9, vy / l * 0.9, vz / l * 0.9, 5.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.blaze.shoot", m.x, m.y, m.z, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------
// One tick of one mob

void Mobs::tickMob(Mob& m, const MobTick& in) {
    const Level& level = *in.level;
    m.xo = m.x;
    m.yo = m.y;
    m.zo = m.z;
    m.yawo = m.yaw;
    ++m.age;
    if (m.hurtTime > 0) --m.hurtTime;
    if (m.invulnerable > 0) --m.invulnerable;
    const MobSpecies& sp = *m.species;
    const bool flies = (sp.traits & kMobFlies) != 0;
    if ((sp.traits & kMobCrystal) != 0) return;  // (an end crystal hangs where it is until something hurts it)

    // ---- AgeableMob's age, and Animal's love ----
    // The age counts towards 0: a baby's up to being grown (twenty minutes), a parent's down through the five minutes it takes to be ready again. At 0
    // it has grown up, and its box is the species' again.
    if (m.growingAge != 0) {
        m.growingAge += m.growingAge < 0 ? 1 : -1;
        if (m.growingAge == 0) applyAgeSize(m);
    }
    if (m.growingAge != 0) m.love = 0;  // (Animal.aiStep: hearts are only for a grown animal that is not in a cooldown)
    if (m.love > 0) --m.love;           // (the hearts of the game are particles Falcon does not draw: the clock is what matters)

    if (m.dead()) {  // the fall to its side: it lies there for a second, then it is gone
        ++m.deathTime;
        m.moveSpeed = 0.0f;
    } else {
        MobBrain brain(*this, m, in);
        m.moveSpeed = 0.0f;
        m.wantsJump = false;
        if (sp.kind == MobKind::Passive) brain.passive();
        else if ((sp.traits & kMobDragon) != 0) brain.dragon();
        else if (flies) brain.flyer();
        else brain.hostile();
        // Creeper: the fuse swells or calms; at 30 (a second and a half) it goes off. Creeper.explodeCreeper: power 3, and Explosion's hurt for the player and the mobs alike
        // ((impact² + impact) / 2 * 7 * power + 1 at the middle of the blast, nothing past six blocks); only the blocks themselves are held back by mobGriefing.
        if ((sp.traits & kMobCreeper) != 0) {
            m.fuse = std::clamp(m.fuse + m.fuseDir, 0, 30);
            if (m.fuse >= 30) {
                constexpr float kPower = 3.0f;
                constexpr double kReach = 6.0;
                const double ex = m.x, ey = m.y + static_cast<double>(m.height) / 2.0, ez = m.z;
                m.health = 0.0f;
                m.deathTime = 100;  // (gone at once)
                if (host_.explode && in.mobGriefing) host_.explode(ex, ey, ez, kPower);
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

    if (!m.dead()) {
        // Sheep: a shorn one grows its wool back after a while, and eats the grass it stands on to do it (EatBlockGoal and Sheep.eat's turning the grass
        // into dirt; Falcon checks what is under it instead of hunting for a grass block, and has its own timer for how long that takes).
        if (m.sheared && std::string_view(sp.id) == "sheep" && !m.baby()) {
            if (m.woolTimer > 0 && --m.woolTimer == 0) {
                const int gx = fl(m.x), gy = fl(m.y - 0.5), gz = fl(m.z);
                if (level.isLoaded(gx, gz) && std::string_view(registry.type(level.block(gx, gy, gz)).name) == "grass_block") {
                    const auto dirt = registry.find("dirt");
                    if (dirt && host_.setBlock) host_.setBlock(gx, gy, gz, *dirt);
                    m.sheared = false;
                } else {
                    m.woolTimer = 200 + randomInt(200);  // (no grass under it yet: it tries again later)
                }
            }
        }
        const bool fireImmune = (sp.traits & kMobFireImmune) != 0;
        if (m.inLava && !fireImmune) {
            if (m.age % 10 == 0) hurt(m.id, 4.0f, m.x, m.z, 0.0f, false);
            m.burn = 300;
        }
        if (m.burn > 0) {
            --m.burn;
            if (m.inWater) m.burn = 0;
            if (m.burn % 20 == 0 && !fireImmune) {
                m.invulnerable = 0;
                hurt(m.id, 1.0f, m.x, m.z, 0.0f, false);
            }
        }
        if ((sp.traits & kMobBurnsInDaylight) != 0 && in.daylightBurns && isDay(in.dayTime) && !m.inWater && host_.light) {
            int sky = 0, block = 0;
            host_.light(fl(m.x), fl(m.y + static_cast<double>(m.height) - 0.1), fl(m.z), sky, block);
            if (sky >= 15) m.burn = std::max(m.burn, 160);  // (sunlight on its head: Zombie.isSunBurnTick)
        }
        if ((sp.traits & kMobHurtByWater) != 0 && m.inWater && m.age % 10 == 0) {
            hurt(m.id, 1.0f, m.x, m.z, 0.0f, false);
            MobBrain brain(*this, m, in);
            (void)brain.teleportRandom();
        }
        if (m.y < static_cast<double>(kMinY) - 64.0) {
            m.invulnerable = 0;
            hurt(m.id, 4.0f, m.x, m.z, 0.0f, false);
        }
        // Ambient sounds: LivingEntity ambient timer (one in a thousand a tick, once the counter is up).
        if (randomInt(1000) < m.ambientTimer++) {
            m.ambientTimer = -80;
            if (host_.sound) host_.sound(std::string("entity.") + sp.id + ".ambient", m.x, m.y + 0.5, m.z, 1.0f, 1.0f + (random() - random()) * 0.2f, sp.kind != MobKind::Passive);
        }
    }

    // ---- motion ----
    if ((sp.traits & kMobDragon) != 0) {  // (it flies through the blocks it meets; the dying one hangs there)
        if (m.dead()) m.vx = m.vy = m.vz = 0.0;
        m.x += m.vx;
        m.y += m.vy;
        m.z += m.vz;
    } else if (flies) {
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        m.vx *= 0.91;
        m.vy *= 0.91;
        m.vz *= 0.91;
        if (m.dead()) m.vy -= 0.04;
    } else {
        const double yawRad = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        const double fx = -std::sin(yawRad), fz = std::cos(yawRad);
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
        const float speed = m.speedValue() * m.moveSpeed;
        // What a walking mob pushes itself with: Mob.setSpeed makes its forward input its speed too, and the input is 0.98 of that, so it speeds up by its speed times itself (a player's
        // input is 1, so a player speeds up by the speed alone): a zombie (0.23) walks at about 2.3 blocks a second, a panicking pig at about 4.
        const double input = static_cast<double>(speed) * 0.98;
        if (m.inWater) {
            if (m.moveSpeed > 0.0f) { m.vx += fx * 0.02 * input; m.vz += fz * 0.02 * input; }
            if (m.moveSpeed > 0.0f && m.horizontalCollision) m.vy += 0.04;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            m.vx *= 0.8;
            m.vz *= 0.8;
            m.vy = m.vy * 0.8 - 0.02;
            m.fallDistance = 0.0;
        } else if (m.inLava) {
            if (m.moveSpeed > 0.0f) { m.vx += fx * 0.02 * input; m.vz += fz * 0.02 * input; }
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
            const double accel = (m.onGround ? groundSpeed : 0.02) * input;
            m.vx += fx * accel;
            m.vz += fz * accel;
            const bool wasGround = m.onGround;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            if (m.onGround && !wasGround) {  // landed: the fall is paid for
                const double fall = m.fallDistance;
                if (fall > 3.0 && (sp.traits & kMobNoFallDamage) == 0 && !m.dead()) {
                    m.invulnerable = 0;
                    hurt(m.id, static_cast<float>(std::ceil(fall - 3.0)), m.x, m.z, 0.0f, false);
                }
            }
            if (m.onGround) m.fallDistance = 0.0;
            m.vy = (m.vy - 0.08) * 0.98;
            if ((sp.traits & kMobSlowFall) != 0 && m.vy < -0.1) m.vy = -0.1;  // a chicken flaps
            m.vx *= friction;
            m.vz *= friction;
        }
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
            if (host_.sound) host_.sound(std::string("entity.") + sp.id + ".step", m.x, m.y, m.z, 0.15f, 1.0f, sp.kind != MobKind::Passive);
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
// the job and its offers away; and a used-up offer comes back twice a day (Villager.restock, its restock timer and its two a day).
void Mobs::tickVillager(Mob& m, const MobTick& in) {
    if (!m.trader || in.level == nullptr || m.dead()) return;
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

    if (trader.offers.empty()) return;
    // Restock: twice a day, 2400 ticks apart, and only when something has been used (Villager.shouldRestock / restock).
    const int day = static_cast<int>(in.gameTime / 24000);
    if (trader.lastRestockDay != day) {
        trader.lastRestockDay = day;
        trader.restocksToday = 0;
    }
    if (trader.restocksToday >= 2 || in.gameTime - trader.lastRestock < 2400) return;
    const bool used = std::any_of(trader.offers.begin(), trader.offers.end(), [](const MerchantOffer& offer) { return offer.uses > 0; });
    if (!used) return;
    for (MerchantOffer& offer : trader.offers) offer.resetUses();
    ++trader.restocksToday;
    trader.lastRestock = static_cast<int>(in.gameTime);
    falcon::log::line("villager #%d restocked (%d of 2 today)\n", m.id, trader.restocksToday);
}

// ---------------------------------------------------------------------------------------------------------------
// Shots

void Mobs::shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId) {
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
    shots_.push_back(p);
}

void Mobs::tickShots(const MobTick& in) {
    const Level& level = *in.level;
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
        if (p.kind == Projectile::Kind::Arrow && p.stuck > 0) {
            ++p.stuck;
            continue;
        }
        // Two half steps, so a fast arrow does not jump through a wall.
        bool hitBlock = false;
        for (int step = 0; step < 2 && !hitBlock; ++step) {
            p.x += p.vx / 2.0;
            p.y += p.vy / 2.0;
            p.z += p.vz / 2.0;
            if (mobBlocks(level.block(fl(p.x), fl(p.y), fl(p.z)))) {
                hitBlock = true;
                p.x -= p.vx / 2.0;
                p.y -= p.vy / 2.0;
                p.z -= p.vz / 2.0;
            }
        }
        // The player: the arrow's point within the box (a little larger than it).
        if (in.playerTargetable) {
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.2;
            if (std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.2 && p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.2) {
                if (p.kind == Projectile::Kind::Arrow) {
                    const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                    const float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(amount, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
                    p.age = 100000;  // (gone)
                    if (host_.sound) host_.sound("entity.arrow.hit_player", in.player[0], in.player[1], in.player[2], 1.0f, 1.0f, true);
                } else if (p.kind == Projectile::Kind::SmallFireball) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (host_.burnPlayer) host_.burnPlayer(100);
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
                p.vx = p.vy = p.vz = 0.0;
                if (host_.sound) host_.sound("entity.arrow.hit", p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
            } else if (p.kind == Projectile::Kind::LargeFireball) {
                if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
                p.age = 100000;
            } else {
                p.age = 100000;  // (a small fireball sets fire to what it hits: no fire is lit yet)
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
                                [](const Projectile& p) { return p.age > 600 || (p.kind == Projectile::Kind::Arrow && p.stuck > 1200); }),
                 shots_.end());
}

// ---------------------------------------------------------------------------------------------------------------

void Mobs::tick(const MobTick& in) {
    if (in.level == nullptr) return;
    ++tickCount_;
    pathBudget_ = 3;
    for (Mob& m : mobs_) {
        const int mcx = chunkOf(fl(m.x));
        const int mcz = chunkOf(fl(m.z));
        if (in.isChunkRendered && !in.isChunkRendered(mcx, mcz)) continue;
        if (!in.level->isLoaded(fl(m.x), fl(m.z))) continue;  // (frozen where nothing is loaded)
        const double dx = m.x - in.player[0], dz = m.z - in.player[2];
        const double maxRenderDist = in.renderDistance > 0 ? static_cast<double>(in.renderDistance) * 16.0 : 128.0;
        if (dx * dx + dz * dz > maxRenderDist * maxRenderDist && m.species->kind != MobKind::Passive) continue;
        tickMob(m, in);
    }
    finishBirths();  // (Animal.spawnChildFromBreeding's baby: a new mob goes in once every one of them has thought this tick)
    tickShots(in);
    despawn(in);
    mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), [](const Mob& m) { return m.dead() && m.deathTime >= ((m.species->traits & kMobDragon) != 0 ? 200 : 20); }), mobs_.end());
    if (in.difficulty == 0) {  // peaceful: the hostile ones are gone
        mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), [](const Mob& m) { return m.species->kind == MobKind::Hostile; }), mobs_.end());
    }
    naturalSpawning(in);
    populateChunks(in);
}

// ---------------------------------------------------------------------------------------------------------------
// Saving

NbtTag Mobs::toNbt() const {
    NbtTag root = NbtTag::compound();
    std::vector<NbtTag> list;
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
    for (const Mob& m : mobs_) {
        if (m.dead()) continue;
        NbtTag t = NbtTag::compound();
        t.put("id", NbtTag::ofString(m.species->id));
        t.put("x", dbl(m.x)).put("y", dbl(m.y)).put("z", dbl(m.z));
        t.put("yaw", flt(static_cast<double>(m.yaw)));
        t.put("health", flt(static_cast<double>(m.health)));
        t.put("persistent", NbtTag::ofBool(m.persistent));
        t.put("burn", NbtTag::ofInteger(NbtTag::Type::Int, m.burn));
        t.put("angry", NbtTag::ofInteger(NbtTag::Type::Int, m.angry));
        // The animals: AgeableMob's age (a baby's is negative), Animal's love, TamableAnimal's taming and sitting, and what a sheep or a collar was dyed
        // (the game's own tag names: Age, InLove, Tame, Sitting, CollarColor, Color, Sheared).
        t.put("Age", NbtTag::ofInteger(NbtTag::Type::Int, m.growingAge));
        t.put("InLove", NbtTag::ofInteger(NbtTag::Type::Int, m.love));
        t.put("Tame", NbtTag::ofBool(m.tamed));
        t.put("Sitting", NbtTag::ofBool(m.sitting));
        t.put("CollarColor", NbtTag::ofInteger(NbtTag::Type::Int, m.collarColor));
        t.put("Color", NbtTag::ofInteger(NbtTag::Type::Int, m.woolColor));
        t.put("Sheared", NbtTag::ofBool(m.sheared));
        if (m.baseSpeed > 0.0f) t.put("SpeedAttr", flt(static_cast<double>(m.baseSpeed)));
        if (m.baseHealth > 0.0f) t.put("HealthAttr", flt(static_cast<double>(m.baseHealth)));
        if (m.trader) {  // a villager's job, its experience, its job site and its offers (Villager's own NBT: Profession, Xp, Offers)
            const VillagerTrader& trader = *m.trader;
            NbtTag job = NbtTag::compound();
            if (!trader.profession.empty()) job.put("profession", NbtTag::ofString(trader.profession));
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
            t.put("trader", std::move(job));
        }
        list.push_back(std::move(t));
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

void Mobs::fromNbt(const NbtTag& tag) {
    mobs_.clear();
    populated_.clear();
    if (const NbtTag* list = tag.get("mobs"); list != nullptr) {
        for (const NbtTag& t : list->items) {
            Mob* m = spawn(t.getString("id"), t.getDouble("x"), t.getDouble("y"), t.getDouble("z"), t.getBool("persistent"));
            if (m == nullptr) continue;
            m->yaw = m->yawo = static_cast<float>(t.getDouble("yaw"));
            m->burn = static_cast<int>(t.getInt("burn"));
            m->angry = static_cast<int>(t.getInt("angry"));
            m->growingAge = std::clamp(static_cast<int>(t.getInt("Age")), kAnimalBabyAge, kAnimalBreedCooldown);
            m->love = std::max(0, static_cast<int>(t.getInt("InLove")));
            m->tamed = t.getBool("Tame");
            m->sitting = t.getBool("Sitting");
            m->collarColor = std::clamp(static_cast<int>(t.getInt("CollarColor", kWolfCollarRed)), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->woolColor = std::clamp(static_cast<int>(t.getInt("Color")), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->sheared = t.getBool("Sheared");
            if (m->sheared) m->woolTimer = kSheepRegrowTicks / 2;
            m->baseSpeed = static_cast<float>(t.getDouble("SpeedAttr"));
            m->baseHealth = static_cast<float>(t.getDouble("HealthAttr"));
            m->health = std::min(static_cast<float>(t.getDouble("health", static_cast<double>(m->health))), m->healthValue());
            applyAgeSize(*m);  // (a baby's box is half its species' again)
            const NbtTag* job = t.get("trader");
            if (job == nullptr || job->type != NbtTag::Type::Compound || !m->trader) continue;
            VillagerTrader& trader = *m->trader;
            trader.profession = job->getString("profession");
            trader.level = static_cast<int>(job->getInt("level"));
            trader.xp = static_cast<int>(job->getInt("xp"));
            trader.restocksToday = static_cast<int>(job->getInt("restocksToday"));
            trader.lastRestock = static_cast<int>(job->getInt("lastRestock"));
            trader.lastRestockDay = static_cast<int>(job->getInt("lastRestockDay", -1));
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
    }
    if (const NbtTag* chunks = tag.get("populated"); chunks != nullptr) {
        for (std::size_t i = 0; i + 1 < chunks->numbers.size(); i += 2) populated_.emplace(static_cast<int>(chunks->numbers[i]), static_cast<int>(chunks->numbers[i + 1]));
    }
}

}  // namespace falcon
