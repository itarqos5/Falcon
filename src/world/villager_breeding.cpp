// Villagers' children (Villager.canBreed, VillagerMakeLove): food off the ground makes them willing, and a free bed at the birth gives the child somewhere to be.
#include "falcon/util/log.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/mob.hpp"

#include <cmath>
#include <string_view>

namespace falcon {
namespace {

constexpr int kFoodToBreed = 12;  // Villager.canBreed: foodLevel plus what it carries
constexpr int kFoodKept = 48;     // Falcon keeps this many points at the most (the game is bounded by the villager's eight slots)

// Villager.FOOD_POINTS.
int foodPoints(std::string_view item) {
    if (item == "bread") return 4;
    if (item == "carrot" || item == "potato" || item == "beetroot") return 1;
    return 0;
}

int floorOf(double v) { return static_cast<int>(std::floor(v)); }

}  // namespace

bool Mobs::villagerTakesFood(Mob& m, ItemStack& stack) {
    if (!m.trader || stack.isEmpty() || m.trader->food >= kFoodKept) return false;
    const int points = foodPoints(stack.type().name);
    if (points <= 0) return false;
    while (stack.count > 0 && m.trader->food < kFoodKept) {
        m.trader->food += points;
        stack.shrink(1);
    }
    if (stack.isEmpty()) stack = ItemStack();
    if (host_.sound) host_.sound("entity.item.pickup", m.x, m.y, m.z, 0.2f, 2.0f, false);
    return true;
}

// The beds within reach against the villagers who are already sleeping in them or will be: one over is one for a child. (The game claims beds as
// points of interest and walks to them; Falcon counts them.)
bool Mobs::villagerHasSpareBed(const Mob& m, const MobTick& in) const {
    const Level& level = *in.level;
    const int bx = floorOf(m.x), by = floorOf(m.y), bz = floorOf(m.z);
    int villagers = 0;
    for (const Mob& other : mobs_) {
        if (!other.trader || other.dead()) continue;
        if (std::abs(other.x - m.x) <= 16.0 && std::abs(other.y - m.y) <= 4.0 && std::abs(other.z - m.z) <= 16.0) ++villagers;
    }
    int beds = 0;
    for (int y = by - 4; y <= by + 4; ++y) {
        for (int z = bz - 16; z <= bz + 16; ++z) {
            for (int x = bx - 16; x <= bx + 16; ++x) {
                if (!level.isLoaded(x, z)) continue;
                const Block block = level.block(x, y, z);
                const std::string_view name = blockRegistry().type(block).name;
                if (name.size() > 4 && name.substr(name.size() - 4) == "_bed" && blockRegistry().get(block, "part") == "head") ++beds;
            }
        }
    }
    return beds > villagers;
}

// Two grown, willing villagers near each other fall in love (VillagerMakeLove.checkExtraStartConditions asks for food and age, not for a bed); Animal's
// own walk does the rest. The bed is asked for when the child would be born (Mobs' seekPartner).
void Mobs::tickVillagerLove(Mob& m) {
    if (!m.trader || m.growingAge != 0 || m.love > 0 || m.trader->food < kFoodToBreed || m.age % 40 != 0) return;
    for (Mob& other : mobs_) {
        if (&other == &m || other.dead() || !other.trader || other.growingAge != 0 || other.love > 0 || other.trader->food < kFoodToBreed) continue;
        const double dx = other.x - m.x, dy = other.y - m.y, dz = other.z - m.z;
        if (dx * dx + dy * dy + dz * dz > 64.0) continue;
        m.love = other.love = kAnimalLoveTicks;
        emitAround(m, "heart", 5);
        emitAround(other, "heart", 5);
        falcon::log::line("villager #%d and #%d are willing\n", m.id, other.id);
        return;
    }
}

}  // namespace falcon
