// Villagers' children (Villager.canBreed, VillagerMakeLove): food off the ground makes them willing, and a free bed at the birth gives the child somewhere to be.
#include "falcon/util/log.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/mob.hpp"

#include <cmath>
#include <string_view>

namespace falcon {
namespace {

constexpr int kFoodToBreed = 12;  // Villager.canBreed: foodLevel plus what it carries

// Villager.FOOD_POINTS.
int foodPoints(std::string_view item) {
    if (item == "bread") return 4;
    if (item == "carrot" || item == "potato" || item == "beetroot") return 1;
    return 0;
}

int floorOf(double v) { return static_cast<int>(std::floor(v)); }

bool isItem(const ItemStack& stack, std::string_view name) { return !stack.isEmpty() && stack.type().name == name; }

// #villager_picks_up, and what its #villager_plantable_seeds plant.
bool wanted(std::string_view item) {
    return item == "bread" || item == "wheat" || item == "beetroot" || item == "wheat_seeds" || item == "potato" || item == "carrot" || item == "beetroot_seeds" ||
           item == "torchflower_seeds" || item == "pitcher_pod";
}
const char* plantedBy(std::string_view item) {
    if (item == "wheat_seeds") return "wheat";
    if (item == "potato") return "potatoes";
    if (item == "carrot") return "carrots";
    if (item == "beetroot_seeds") return "beetroots";
    if (item == "torchflower_seeds") return "torchflower_crop";
    if (item == "pitcher_pod") return "pitcher_crop";
    return nullptr;
}

int countOf(const VillagerTrader& t, std::string_view item) {
    int n = 0;
    for (const ItemStack& stack : t.inventory) n += isItem(stack, item) ? stack.count : 0;
    return n;
}
int pointsCarried(const VillagerTrader& t) {  // countFoodPointsInInventory
    int n = 0;
    for (const ItemStack& stack : t.inventory) n += stack.isEmpty() ? 0 : foodPoints(stack.type().name) * stack.count;
    return n;
}

// SimpleContainer.addItem: onto piles of the same first, then an empty slot. What does not fit stays in `stack`.
void addTo(VillagerTrader& t, ItemStack& stack) {
    for (ItemStack& slot : t.inventory) {
        if (stack.isEmpty()) return;
        if (slot.isEmpty() || !isSameItemSameComponents(slot, stack)) continue;
        const int moved = std::min(stack.count, slot.maxStackSize() - slot.count);
        slot.count += moved;
        stack.shrink(moved);
    }
    for (ItemStack& slot : t.inventory) {
        if (stack.isEmpty()) return;
        if (!slot.isEmpty()) continue;
        slot = stack;
        stack = ItemStack();
    }
}

}  // namespace

bool Mobs::villagerTakesFood(Mob& m, ItemStack& stack) {
    if (!m.trader || stack.isEmpty() || !wanted(stack.type().name)) return false;
    const int before = stack.count;
    addTo(*m.trader, stack);
    if (!stack.isEmpty() && stack.count == before) return false;
    if (stack.isEmpty()) stack = ItemStack();
    if (host_.sound) host_.sound("entity.item.pickup", m.x, m.y, m.z, 0.2f, 2.0f, false);
    return true;
}

// Villager.eatUntilFull and digestFood(12).
void Mobs::villagerDigest(Mob& m) {
    VillagerTrader& t = *m.trader;
    for (ItemStack& stack : t.inventory) {
        const int points = stack.isEmpty() ? 0 : foodPoints(stack.type().name);
        while (points > 0 && t.food < kFoodToBreed && stack.count > 0) {
            t.food += points;
            stack.shrink(1);
        }
        if (stack.isEmpty()) stack = ItemStack();
    }
    t.food = std::max(0, t.food - kFoodToBreed);
}

// HarvestFarmland (the farmer's work package): a ripe crop beside it is broken, bare farmland sown from its seeds, twenty ticks between one
// place and the next. The places are those about the job site (the game strolls it among the farmland its sensor remembers).
bool Mobs::villagerFarm(Mob& m, const MobTick& in, std::array<double, 3>& to) {
    VillagerTrader& t = *m.trader;
    if (t.profession != "farmer" || !in.mobGriefing) return false;
    const Level& level = *in.level;
    const BlockRegistry& registry = blockRegistry();
    const ItemStack* seeds = nullptr;
    for (const ItemStack& stack : t.inventory) {
        if (!stack.isEmpty() && plantedBy(stack.type().name) != nullptr) {
            seeds = &stack;
            break;
        }
    }
    const auto ripe = [&](Block block) {  // CropBlock.isMaxAge
        const std::string& name = registry.type(block).name;
        if (name == "beetroots") return registry.get(block, "age") == "3";
        return (name == "wheat" || name == "carrots" || name == "potatoes") && registry.get(block, "age") == "7";
    };
    const auto bare = [&](int x, int y, int z) { return registry.isAir(level.block(x, y, z)) && registry.type(level.block(x, y - 1, z)).name == "farmland"; };
    const auto valid = [&](int x, int y, int z) { return level.isLoaded(x, z) && (ripe(level.block(x, y, z)) || (seeds != nullptr && bare(x, y, z))); };
    if (t.farm[1] <= -1000 || !valid(t.farm[0], t.farm[1], t.farm[2])) {
        t.farm = {0, -1000, 0};
        if (m.age % 20 != 0) return false;
        std::vector<std::array<int, 3>> found;
        for (int y = t.workstation[1] - 4; y <= t.workstation[1] + 4; ++y) {
            for (int z = t.workstation[2] - 8; z <= t.workstation[2] + 8; ++z) {
                for (int x = t.workstation[0] - 8; x <= t.workstation[0] + 8; ++x) {
                    if (valid(x, y, z)) found.push_back({x, y, z});
                }
            }
        }
        if (found.empty()) return false;
        t.farm = found[static_cast<std::size_t>(randomInt(static_cast<int>(found.size())))];
    }
    const int x = t.farm[0], y = t.farm[1], z = t.farm[2];
    to = {x + 0.5, static_cast<double>(y), z + 0.5};
    const double dx = to[0] - m.x, dz = to[2] - m.z;
    if (dx * dx + dz * dz > 1.2 * 1.2 || std::abs(to[1] - m.y) > 1.5 || in.gameTime < t.farmOk) return true;
    if (ripe(level.block(x, y, z))) {
        if (host_.harvestCrop) host_.harvestCrop(x, y, z);
        return true;  // (sown on a later tick: the spot is bare now)
    }
    for (ItemStack& stack : t.inventory) {
        const char* crop = stack.isEmpty() ? nullptr : plantedBy(stack.type().name);
        if (crop == nullptr) continue;
        const auto block = registry.parse(crop);
        if (!block || !host_.setBlock || !host_.setBlock(x, y, z, *block)) break;
        if (host_.sound) host_.sound("item.crop.plant", x + 0.5, y, z + 0.5, 1.0f, 1.0f, false);
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        break;
    }
    t.farm = {0, -1000, 0};
    t.farmOk = in.gameTime + 20;
    return true;
}

// WorkAtComposter.useWorkstation.
void Mobs::villagerWorkComposter(Mob& m, const MobTick& in) {
    VillagerTrader& t = *m.trader;
    const BlockRegistry& registry = blockRegistry();
    const int x = t.workstation[0], y = t.workstation[1], z = t.workstation[2];
    const Block composter = in.level->block(x, y, z);
    if (registry.type(composter).name != "composter") return;
    // makeBread: three wheat a loaf, three loaves at a time, while it holds no more than thirty-six.
    const auto bread = itemRegistry().find("bread");
    const int loaves = std::min(3, countOf(t, "wheat") / 3);
    if (bread && countOf(t, "bread") <= 36 && loaves > 0) {
        int left = loaves * 3;
        for (ItemStack& stack : t.inventory) {
            if (left <= 0 || !isItem(stack, "wheat")) continue;
            const int used = std::min(left, stack.count);
            stack.shrink(used);
            left -= used;
            if (stack.isEmpty()) stack = ItemStack();
        }
        ItemStack made(*bread, loaves);
        addTo(t, made);
        if (!made.isEmpty() && host_.dropItem) host_.dropItem(made, m.x, m.y + 0.5, m.z);
    }
    // compostItems: a ready composter is emptied, then up to twenty spare seeds go in, ten of each kind kept back.
    if (registry.get(composter, "level") == "8") {
        const auto meal = itemRegistry().find("bone_meal");
        if (meal && host_.dropItem) host_.dropItem(ItemStack(*meal), x + 0.5, y + 1.0, z + 0.5);
        if (host_.setBlock) host_.setBlock(x, y, z, registry.with(composter, "level", "0"));
        if (host_.sound) host_.sound("block.composter.empty", x + 0.5, y + 0.5, z + 0.5, 1.0f, 1.0f, false);
    }
    int amount = 20;
    std::array<int, 2> seen{};
    for (int slot = static_cast<int>(t.inventory.size()) - 1; slot >= 0 && amount > 0; --slot) {
        ItemStack& stack = t.inventory[static_cast<std::size_t>(slot)];
        const int kind = isItem(stack, "wheat_seeds") ? 0 : isItem(stack, "beetroot_seeds") ? 1 : -1;
        if (kind < 0) continue;
        const int count = stack.count;
        seen[static_cast<std::size_t>(kind)] += count;
        const int spare = std::min({seen[static_cast<std::size_t>(kind)] - 10, amount, count});
        if (spare <= 0) continue;
        amount -= spare;
        const std::string item = stack.type().name;
        for (int i = 0; i < spare; ++i) {
            if (!host_.compost || !host_.compost(x, y, z, item)) return;
            stack.shrink(1);
        }
        if (stack.isEmpty()) stack = ItemStack();
    }
}

// TradeWithVillager.tick and throwHalfStack.
void Mobs::villagerShare(Mob& m, const Mob& partner) {
    VillagerTrader& t = *m.trader;
    if (!partner.trader) return;
    const auto throwHalf = [&](const auto& match) {
        for (ItemStack& stack : t.inventory) {
            if (stack.isEmpty() || !match(stack)) continue;
            int n = 0;
            if (stack.count > stack.maxStackSize() / 2) n = stack.count / 2;
            else if (stack.count > 24) n = stack.count - 24;
            else continue;
            ItemStack thrown = stack;
            thrown.count = n;
            stack.shrink(n);
            if (host_.throwItem) host_.throwItem(thrown, m.x, m.eyeY() - 0.3, m.z, partner.x, partner.y, partner.z);
            return;
        }
    };
    const bool farmer = t.profession == "farmer";
    if (pointsCarried(t) >= 24 && (farmer || pointsCarried(*partner.trader) < 12)) throwHalf([](const ItemStack& s) { return foodPoints(s.type().name) > 0; });
    if (farmer && countOf(t, "wheat") > 32) throwHalf([](const ItemStack& s) { return s.type().name == "wheat"; });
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
    if (!m.trader || m.growingAge != 0 || m.love > 0 || m.trader->food + pointsCarried(*m.trader) < kFoodToBreed || m.age % 40 != 0) return;
    for (Mob& other : mobs_) {
        if (&other == &m || other.dead() || !other.trader || other.growingAge != 0 || other.love > 0 || other.trader->food + pointsCarried(*other.trader) < kFoodToBreed) continue;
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
