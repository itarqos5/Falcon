// What a creature does about the other creatures round it: running from them, hunting them, standing by the player against them. Each is a
// short form of one of the game's goals, tried before the species' ordinary brain (world/mob.cpp).
#include "mob_brain.hpp"

#include "falcon/world/block_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

namespace falcon {
namespace {

// The nearest live creature the test takes, within `range` and `reachY` blocks above or below. A targeting goal searches a box four blocks up and
// down (TargetGoal.getTargetableArea: inflate(range, 4, range)); an AvoidEntityGoal, three (inflate(maxDist, 3, maxDist)).
template <typename Test> Mob* nearest(MobActs& a, double range, Test test, double reachY = 4.0) {
    Mob* found = nullptr;
    double best = range * range;
    for (Mob& other : a.mobs.mobs()) {
        if (&other == &a.m || other.dead() || !test(other)) continue;
        const double x = other.x - a.m.x, y = other.y - a.m.y, z = other.z - a.m.z;
        if (std::abs(y) > reachY || x * x + y * y + z * z >= best) continue;
        best = x * x + y * y + z * z;
        found = &other;
    }
    return found;
}

// The same search for an AvoidEntityGoal, whose targeting is TargetingConditions.forCombat() without ignoreLineOfSight: a creature the mob cannot
// see is no threat to it, so the nearest one it picks is the nearest one in sight (TargetingConditions.test, the Sensing check).
template <typename Test> Mob* nearestSeen(MobActs& a, double range, Test test, double reachY = 4.0) {
    return nearest(a, range, [&](const Mob& other) { return test(other) && a.canSeeMob(other); }, reachY);
}

// AvoidEntityGoal: a path to a place eight blocks further from what frightens it. Within seven blocks of it the game runs at the sprint
// speed (AvoidEntityGoal.tick: distanceToSqr < 49), further off at the walk speed; `sprint` 0 keeps the walk speed throughout.
void fleeFrom(MobActs& a, double fromX, double fromZ, float speed, float sprint = 0.0f) {
    Mob& m = a.m;
    double x = m.x - fromX, z = m.z - fromZ;
    const double length = std::sqrt(x * x + z * z);
    if (sprint > 0.0f && length < 7.0) speed = sprint;
    if (length < 1.0e-3) x = 1.0, z = 0.0;
    else x /= length, z /= length;
    a.walkTo(m.x + x * 8.0, m.y, m.z + z * 8.0, speed);
    a.lookAhead();
}

// MeleeAttackGoal against another creature: it walks up and strikes once a second. The prey is the goal's target entity, kept after
// even out of sight (followingTargetEvenIfNotSeen true), as the hunting goals of the game do.
void strike(MobActs& a, Mob& victim, float damage) {
    Mob& m = a.m;
    bool attack = false;
    if (!a.meleeGoal(victim.x, victim.y, victim.z, victim.eyeY(), static_cast<double>(victim.width), static_cast<double>(victim.height), victim.id,
                     a.canSeeMob(victim), true, 1.0f, attack)) {
        return;
    }
    if (!attack) return;
    a.resetAttackCooldown();
    a.mobs.hurt(victim.id, damage, m.x, m.z, 0.4f, false);
    // Fox.FoxMeleeAttackGoal.checkAndPerformAttack: the bite is the fox's own sound, after each blow it lands (the other hunters have none).
    if (std::string_view(m.species->id) == "fox") a.sound("entity.fox.bite", 1.0f, 1.0f);
}

}  // namespace

// EatBlockGoal's test: short grass at the sheep's feet, or a grass block under it (the two things it can graze on).
static bool sheepHasGrass(MobActs& a, const Mob& m) {
    const BlockRegistry& registry = blockRegistry();
    const int x = static_cast<int>(std::floor(m.x)), y = static_cast<int>(std::floor(m.y + 0.1)), z = static_cast<int>(std::floor(m.z));
    return std::string_view(registry.type(a.level.block(x, y, z)).name) == "short_grass" || std::string_view(registry.type(a.level.block(x, y - 1, z)).name) == "grass_block";
}

// Sheep.ate, after EatBlockGoal.tick has found the grass: the short grass at its feet goes (when mobGriefing allows), or else the grass block under it
// turns to dirt. Either way the sheep is unshorn, and a lamb grows a minute. Nothing found: nothing is eaten.
static void sheepEats(MobActs& a, Mob& m) {
    const BlockRegistry& registry = blockRegistry();
    const int x = static_cast<int>(std::floor(m.x)), y = static_cast<int>(std::floor(m.y + 0.1)), z = static_cast<int>(std::floor(m.z));
    if (std::string_view(registry.type(a.level.block(x, y, z)).name) == "short_grass") {
        if (a.in.mobGriefing) a.setBlock(x, y, z, Block::Air);
    } else if (std::string_view(registry.type(a.level.block(x, y - 1, z)).name) == "grass_block") {
        if (a.in.mobGriefing) {
            if (const auto dirt = registry.find("dirt")) a.setBlock(x, y - 1, z, *dirt);
        }
    } else {
        return;
    }
    m.sheared = false;
    if (m.baby()) m.growingAge = std::min(0, m.growingAge + 1200);
    if (m.growingAge == 0) a.mobs.setAge(m.id, 0);
}

// SnowGolem.aiStep: it melts where the biome is too warm for it, and leaves a layer of snow under each of its four corners.
static void snowGolem(MobActs& a) {
    Mob& m = a.m;
    const int y = static_cast<int>(std::floor(m.y));
    std::string biome;
    if (a.in.biomeAt && a.in.biomeAt(static_cast<int>(std::floor(m.x)), y, static_cast<int>(std::floor(m.z)), biome)) {
        const bool warm = a.in.dimension == 1 || biome.find("desert") != std::string::npos || biome.find("savanna") != std::string::npos || biome.find("badlands") != std::string::npos;
        if (warm) {
            if (m.age % 10 == 0) a.mobs.hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
            return;
        }
        if (biome.find("jungle") != std::string::npos) return;  // (too warm for the trail, not warm enough to melt it)
    }
    if (!a.in.mobGriefing || !m.onGround) return;
    const BlockRegistry& registry = blockRegistry();
    const auto snow = registry.find("snow");
    if (!snow) return;
    for (int i = 0; i < 4; ++i) {
        const int x = static_cast<int>(std::floor(m.x + static_cast<double>(i % 2 * 2 - 1) * 0.25));
        const int z = static_cast<int>(std::floor(m.z + static_cast<double>(i / 2 % 2 * 2 - 1) * 0.25));
        if (registry.isAir(a.level.block(x, y, z)) && registry.state(a.level.block(x, y - 1, z)).has(kStateOpaqueCube)) a.setBlock(x, y, z, *snow);
    }
}

// EndermanTakeBlockGoal and EndermanLeaveBlockGoal: now and then it picks a block of #enderman_holdable off the ground near it, and much
// later puts it down again somewhere else.
static void endermanBlocks(MobActs& a) {
    Mob& m = a.m;
    if (!a.in.mobGriefing) return;
    const BlockRegistry& registry = blockRegistry();
    const bool empty = m.carried == Block::Air;
    if (a.randomInt(empty ? 20 : 2000) != 0) return;
    const int x = static_cast<int>(std::floor(m.x - 2.0 + static_cast<double>(a.random()) * (empty ? 4.0 : 2.0) + (empty ? 0.0 : 1.0)));
    const int y = static_cast<int>(std::floor(m.y + static_cast<double>(a.random()) * (empty ? 3.0 : 2.0)));
    const int z = static_cast<int>(std::floor(m.z - 2.0 + static_cast<double>(a.random()) * (empty ? 4.0 : 2.0) + (empty ? 0.0 : 1.0)));
    if (!a.level.isLoaded(x, z)) return;
    const Block there = a.level.block(x, y, z);
    if (empty) {
        const std::string_view name = registry.type(there).name;
        static constexpr std::string_view kHoldable[] = {"dandelion", "torchflower", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip",
            "oxeye_daisy", "cornflower", "lily_of_the_valley", "wither_rose", "brown_mushroom", "red_mushroom", "grass_block", "dirt", "coarse_dirt", "podzol", "rooted_dirt", "moss_block",
            "mud", "muddy_mangrove_roots", "mycelium", "sand", "red_sand", "gravel", "clay", "cactus", "melon", "pumpkin", "carved_pumpkin", "tnt", "crimson_fungus", "crimson_nylium",
            "crimson_roots", "warped_fungus", "warped_nylium", "warped_roots"};
        if (std::find(std::begin(kHoldable), std::end(kHoldable), name) != std::end(kHoldable) && a.setBlock(x, y, z, Block::Air)) m.carried = there;
    } else if (registry.isAir(there) && registry.state(a.level.block(x, y - 1, z)).has(kStateOpaqueCube) && a.setBlock(x, y, z, m.carried)) {
        m.carried = Block::Air;
    }
}

// VillagerMakeLove's neighbour in the schedule, SleepInBed: the rest activity runs from 12000 round to tick 10 of the next day (villager_schedule.json's
// villager_activity track: rest at 12000, idle again at 10). A villager claims a bed within sixteen blocks that no other has taken (the HOME memory,
// acquired at any hour and kept while the bed stands), makes for it when the rest activity comes, and stays on it until the activity changes.
static bool villagerRest(MobActs& a) {
    Mob& m = a.m;
    const long long time = ((a.in.dayTime % 24000) + 24000) % 24000;
    const bool rest = a.in.dimension == 0 && (time < 10 || time >= 12000);
    if (a.in.dimension != 0) return false;
    const BlockRegistry& registry = blockRegistry();
    const auto isBed = [&](int x, int y, int z) {
        const Block b = a.level.block(x, y, z);
        return registry.type(b).name.ends_with("_bed") && registry.get(b, "part") == "head";
    };
    if (m.bed[1] >= 0 && a.level.isLoaded(m.bed[0], m.bed[2]) && !isBed(m.bed[0], m.bed[1], m.bed[2])) m.bed = {-1, -1, -1};
    if (m.bed[1] < 0) {
        if (m.age % 100 != 0) return false;
        const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
        int best = 16 * 16 + 1;
        for (int dy = -2; dy <= 3; ++dy) {
            for (int dz = -16; dz <= 16; ++dz) {
                for (int dx = -16; dx <= 16; ++dx) {
                    const int distance = dx * dx + dz * dz;
                    if (distance >= best || !a.level.isLoaded(bx + dx, bz + dz) || !isBed(bx + dx, by + dy, bz + dz)) continue;
                    const std::array<int, 3> at{bx + dx, by + dy, bz + dz};
                    bool taken = false;
                    for (const Mob& other : a.mobs.mobs()) taken = taken || (&other != &m && other.bed == at);
                    if (taken) continue;
                    best = distance;
                    m.bed = at;
                }
            }
        }
        if (m.bed[1] < 0) return false;
    }
    if (!rest) return false;
    m.resting = true;
    const double x = m.bed[0] + 0.5 - m.x, z = m.bed[2] + 0.5 - m.z;
    if (x * x + z * z < 1.0) a.stop();
    else a.walkTo(m.bed[0] + 0.5, m.bed[1], m.bed[2] + 0.5, 0.5f);
    a.lookAhead();
    return true;
}

// VillagerProfession's workSound, as Villager.playWorkSound makes it. The jobs with no sound (the nitwit, and no job) make none.
static const char* villagerWorkSound(std::string_view job) {
    static constexpr std::pair<std::string_view, const char*> kSounds[] = {
        {"armorer", "entity.villager.work_armorer"},
        {"butcher", "entity.villager.work_butcher"},
        {"cartographer", "entity.villager.work_cartographer"},
        {"cleric", "entity.villager.work_cleric"},
        {"farmer", "entity.villager.work_farmer"},
        {"fisherman", "entity.villager.work_fisherman"},
        {"fletcher", "entity.villager.work_fletcher"},
        {"leatherworker", "entity.villager.work_leatherworker"},
        {"librarian", "entity.villager.work_librarian"},
        {"mason", "entity.villager.work_mason"},
        {"shepherd", "entity.villager.work_shepherd"},
        {"toolsmith", "entity.villager.work_toolsmith"},
        {"weaponsmith", "entity.villager.work_weaponsmith"},
    };
    for (const auto& [name, sound] : kSounds) {
        if (job == name) return sound;
    }
    return nullptr;
}

// Villager.shouldRestock and Villager.restock, run when the work starts (WorkAtPoi.start): a new day (more than 12000 ticks since the last
// restock, or the day counter has gone up) clears the count of restocks; then a villager with a used-up offer puts its offers back in stock, at
// most twice a day and 2400 ticks apart (allowedToRestock).
static void villagerRestockAtWork(Mob& m, long long gameTime) {
    VillagerTrader& trader = *m.trader;
    const int day = static_cast<int>(gameTime / 24000);
    const bool isNewDay = gameTime > static_cast<long long>(trader.lastRestock) + 12000 || (trader.lastRestockDay > 0 && day > trader.lastRestockDay);
    trader.lastRestockDay = day;
    if (isNewDay) {
        trader.lastRestock = static_cast<int>(gameTime);
        // Villager.catchUpDemand: the restocks that did not happen yesterday still move the demand, as restocks of unsold offers.
        const int missed = 2 - trader.restocksToday;
        if (missed > 0) {
            for (MerchantOffer& offer : trader.offers) offer.resetUses();
        }
        for (int i = 0; i < missed; ++i) {
            for (MerchantOffer& offer : trader.offers) offer.updateDemand();
        }
        trader.restocksToday = 0;
    }
    const bool allowed = trader.restocksToday == 0 || (trader.restocksToday < 2 && gameTime > static_cast<long long>(trader.lastRestock) + 2400);
    const bool needs = std::any_of(trader.offers.begin(), trader.offers.end(), [](const MerchantOffer& offer) { return offer.uses > 0; });
    if (!allowed || !needs) return;
    for (MerchantOffer& offer : trader.offers) offer.updateDemand();  // (Villager.restock: the demand moves by what was sold, then the stock is back)
    for (MerchantOffer& offer : trader.offers) offer.resetUses();
    ++trader.restocksToday;
    trader.lastRestock = static_cast<int>(gameTime);
}

// The work activity (villager_schedule.json's villager_activity track: work from 2000 to 9000 of the day). A villager with a job site walks to it
// (SetWalkTargetFromBlockMemory for JOB_SITE, at 0.5) and stands by it once within 1.73 blocks of its centre (WorkAtPoi.checkExtraStartConditions).
// There, every 300 ticks and on a coin flip, it plays its profession's work sound (WorkAtPoi.start, Villager.playWorkSound).
// The restock that goes with the work (WorkAtPoi.start: Villager.shouldRestock, then restock) is made here too, not on a timer.
static bool villagerWork(MobActs& a) {
    Mob& m = a.m;
    if (!m.trader || m.trader->workstation[0] < 0) return false;
    const long long time = ((a.in.dayTime % 24000) + 24000) % 24000;
    if (a.in.dimension != 0 || time < 2000 || time >= 9000) return false;
    const std::array<int, 3> site = m.trader->workstation;
    const double sx = site[0] + 0.5, sy = site[1] + 0.5, sz = site[2] + 0.5;
    const double dx = sx - m.x, dy = sy - m.y, dz = sz - m.z;
    // (a farmer sees to its fields between its turns at the composter)
    long long due = m.trader->workCheck;
    if (due > a.in.gameTime) due = 0;
    std::array<double, 3> field{};
    if (a.in.gameTime - due < 300 && a.mobs.villagerFarm(m, a.in, field)) {
        a.walkTo(field[0], field[1], field[2], 0.5f);
        a.lookAt(field[0], field[1], field[2]);
        return true;
    }
    if (dx * dx + dy * dy + dz * dz >= 1.73 * 1.73) {
        a.walkTo(sx, site[1], sz, 0.5f);
        return true;
    }
    a.stop();
    // (WorkAtPoi.lastCheck: a time ahead of the world's clock is from an earlier world, so that one starts again)
    long long last = m.trader->workCheck;
    if (last > a.in.gameTime) last = 0;
    // (checkExtraStartConditions: the 300-tick wait first, and only then the coin flip)
    if (a.in.gameTime - last < 300 || a.randomInt(2) != 0) return true;
    m.trader->workCheck = a.in.gameTime;
    if (const char* sound = villagerWorkSound(m.trader->profession)) {
        const float first = a.random();
        const float second = a.random();
        a.sound(sound, 1.0f, (first - second) * 0.2f + 1.0f);  // (Villager.getVoicePitch)
    }
    villagerRestockAtWork(m, a.in.gameTime);
    a.mobs.villagerWorkComposter(m, a.in);
    return true;
}

// Whether a bell stands within four blocks of the villager: SocializeAtBell wants its meeting point (the bell) closer to the villager than four.
static bool bellNear(const MobActs& a) {
    const Mob& m = a.m;
    const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
    for (int y = by - 4; y <= by + 4; ++y) {
        for (int z = bz - 4; z <= bz + 4; ++z) {
            for (int x = bx - 4; x <= bx + 4; ++x) {
                if (!a.level.isLoaded(x, z) || blockRegistry().type(a.level.block(x, y, z)).name != "bell") continue;
                const double cx = x + 0.5 - m.x, cy = y + 0.5 - m.y, cz = z + 0.5 - m.z;
                if (cx * cx + cy * cy + cz * cz < 16.0) return true;
            }
        }
    }
    return false;
}

// The meet activity (villager_schedule.json's villager_activity track: meet from 9000 to 11000 of the day; VillagerGoalPackages.getMeetPackage).
// SocializeAtBell: one tick in a hundred, a villager at a bell that sees another villager within sqrt 32 walks to it at 0.3. Once the two are within
// sqrt 5 (TradeWithVillager) they stand together, and the one who talks takes up to ten gossips of the other's (Villager.gossip), when neither of them
// has passed gossip on in the last 1200 ticks. (The meeting point is the bell that is near, not a remembered one.)
static bool villagerMeet(MobActs& a) {
    Mob& m = a.m;
    if (!m.trader) return false;
    VillagerTrader& trader = *m.trader;
    const long long time = ((a.in.dayTime % 24000) + 24000) % 24000;
    if (a.in.dimension != 0 || time < 9000 || time >= 11000) {
        trader.meetPartner = 0;
        return false;
    }
    Mob* partner = trader.meetPartner != 0 ? a.mobs.find(trader.meetPartner) : nullptr;
    if (partner != nullptr && (partner->dead() || !partner->trader || !a.canSeeMob(*partner))) {
        partner = nullptr;
        trader.meetPartner = 0;
    }
    if (partner == nullptr) {
        if (a.randomInt(100) != 0 || !bellNear(a)) return false;
        int pick = 0;
        double best = 32.0;  // (distanceToSqr(body) <= 32)
        for (const Mob& other : a.mobs.mobs()) {
            if (&other == &m || other.dead() || !other.trader) continue;
            const double dx = other.x - m.x, dy = other.y - m.y, dz = other.z - m.z;
            const double d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > best || !a.canSeeMob(other)) continue;
            best = d2;
            pick = other.id;
        }
        if (pick == 0) return false;
        partner = a.mobs.find(pick);
        if (partner == nullptr || !partner->trader) return false;
        trader.meetPartner = pick;
    }
    const double dx = partner->x - m.x, dy = partner->y - m.y, dz = partner->z - m.z;
    if (dx * dx + dy * dy + dz * dz > 5.0) {  // (SocializeAtBell's walk: 0.3, and TradeWithVillager waits until within sqrt 5)
        a.walkToEntity(partner->x, partner->y, partner->z, 0.3f);
        return true;
    }
    a.stop();
    const long long now = a.in.gameTime;
    VillagerGossip& mine = villagerGossipAt(trader.gossip, now);
    VillagerGossip& theirs = villagerGossipAt(partner->trader->gossip, now);
    const auto ready = [now](const VillagerGossip& g) { return now < g.lastGossipTime || now >= g.lastGossipTime + 1200; };
    if (ready(mine) && ready(theirs)) {
        mine.gossips.transferFrom(theirs.gossips, [&a](int total) { return a.randomInt(total); }, 10);
        mine.lastGossipTime = now;
        theirs.lastGossipTime = now;
    }
    a.mobs.villagerShare(m, *partner);
    return true;
}

// Panda.aiStep and PandaSneezeGoal: a baby panda that is not doing anything else starts a sneeze one tick in 6000, and a weak one (both genes
// weak) one tick in 500 as well (the 500 roll comes first, then the 6000 one). The sneeze counts twenty ticks: PANDA_PRE_SNEEZE on the first, and
// when it is over Panda.afterSneeze: PANDA_SNEEZE, the sneeze particle out of the front of the head, and the panda_sneeze gift (a slime ball one
// time in 700). (The particle's velocity and the adult pandas that jump at the sneeze are not made: MobActs has neither.)
void pandaSneeze(MobActs& a) {
    Mob& m = a.m;
    if (!m.sneezing) {
        const bool weak = m.mainGene == 5 && m.hiddenGene == 5;  // (Panda.getVariant is WEAK: a recessive gene that both genes share)
        if (m.baby() && (weak ? a.randomInt(500) == 0 || a.randomInt(6000) == 0 : a.randomInt(6000) == 0)) m.sneezing = true;
        return;
    }
    if (++m.sneezeCounter == 1) a.sound("entity.panda.pre_sneeze", 1.0f, 1.0f);
    if (m.sneezeCounter <= 20) return;
    m.sneezing = false;
    m.sneezeCounter = 0;
    const double reach = (static_cast<double>(m.width) + 1.0) * 0.5;
    const double radians = static_cast<double>(m.yaw) * 0.017453292;
    a.particle("sneeze", m.x - reach * std::sin(radians), m.eyeY() - 0.1, m.z + reach * std::cos(radians));
    a.sound("entity.panda.sneeze", 1.0f, 1.0f);
    // Panda.afterSneeze: the gift table gameplay/panda_sneeze (a slime ball one time in 700). dropItem applies the mob_drops rule.
    const MobsHost& host = a.mobs.host();
    if (host.rollTable && host.dropItem) {
        for (const ItemStack& stack : host.rollTable("gameplay/panda_sneeze", mobLootOf(m, false, nullptr))) host.dropItem(stack, m.x, m.y, m.z);
    }
}

// GiveGiftToHero.getLootTableToThrow: a baby's gift, the unemployed's for a villager with no workstation (and a nitwit), else its profession's table.
static std::string heroGiftTable(const Mob& m) {
    static constexpr std::array<const char*, 13> kJobs = {"armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher",
                                                          "leatherworker", "librarian", "mason", "shepherd", "toolsmith", "weaponsmith"};
    if (m.baby()) return "gameplay/hero_of_the_village/baby_gift";
    if (m.trader) {
        for (const char* job : kJobs) {
            if (m.trader->profession == job) return std::string("gameplay/hero_of_the_village/") + job + "_gift";
        }
    }
    return "gameplay/hero_of_the_village/unemployed_gift";
}

// Fox.isPathClear: the way from the fox to its prey is open. At six points along the line between them, the blocks from one to three above the
// fox's feet can all be replaced (air, water, grass).
static bool foxPathClear(MobActs& a, const Mob& prey) {
    const Mob& m = a.m;
    const BlockRegistry& registry = blockRegistry();
    const double xd = prey.x - m.x, zd = prey.z - m.z;
    for (int i = 0; i < 6; ++i) {
        const double t = static_cast<double>(i) / 6.0;
        const int x = static_cast<int>(std::floor(m.x + xd * t)), z = static_cast<int>(std::floor(m.z + zd * t));
        for (int j = 1; j < 4; ++j) {
            if (!registry.state(a.level.block(x, static_cast<int>(std::floor(m.y + j)), z)).has(kStateReplaceable)) return false;
        }
    }
    return true;
}

// Fox.FoxEatBerriesGoal (priority 10): a fox looks for a ripe sweet berry bush (age 2 or more) within twelve blocks across and one up, and
// retries every twenty ticks when it finds none (MoveToBlockGoal's nextStartTick). It walks to within two blocks, waits 40 ticks there and picks:
// the bush goes back to age 1, and the berries are one or two, plus one from a bush at age 3. The first goes into its mouth when
// it holds nothing; the rest are dropped (popResource, here where the fox stands). Picking needs mob griefing. Glow berries are not made.
static bool foxEatBerries(MobActs& a) {
    Mob& m = a.m;
    const BlockRegistry& registry = blockRegistry();
    const auto ageOf = [&](std::array<int, 3> p) { return std::atoi(std::string(registry.get(a.level.block(p[0], p[1], p[2]), "age")).c_str()); };
    if (!m.berryBush) {
        if (a.randomInt(20) != 0) return false;
        const int fx = static_cast<int>(std::floor(m.x)), fy = static_cast<int>(std::floor(m.y)), fz = static_cast<int>(std::floor(m.z));
        double best = -1.0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -12; dx <= 12; ++dx) {
                for (int dz = -12; dz <= 12; ++dz) {
                    const int x = fx + dx, y = fy + dy, z = fz + dz;
                    if (std::string_view(registry.type(a.level.block(x, y, z)).name) != "sweet_berry_bush" || ageOf({x, y, z}) < 2) continue;
                    const double distSq = static_cast<double>(dx * dx + dy * dy + dz * dz);
                    if (best < 0.0 || distSq < best) {
                        best = distSq;
                        m.berryBush = std::array<int, 3>{x, y, z};
                    }
                }
            }
        }
        if (!m.berryBush) return false;
        m.stateTicks = 0;
    }
    const std::array<int, 3> bush = *m.berryBush;
    if (std::string_view(registry.type(a.level.block(bush[0], bush[1], bush[2])).name) != "sweet_berry_bush" || ageOf(bush) < 2) {
        m.berryBush.reset();  // (isValidTarget no longer holds)
        return false;
    }
    const double dx = bush[0] + 0.5 - m.x, dy = bush[1] - m.y, dz = bush[2] + 0.5 - m.z;
    if (dx * dx + dy * dy + dz * dz > 4.0) {  // (acceptedDistance 2)
        m.stateTicks = 0;
        if (m.pathIndex >= m.path.size()) a.walkTo(bush[0] + 0.5, bush[1], bush[2] + 0.5, 1.2f);
        return true;
    }
    if (m.stateTicks < 40) {  // (ticksWaited)
        ++m.stateTicks;
        a.stop();
        return true;
    }
    m.berryBush.reset();
    if (!a.in.mobGriefing) return true;
    const int age = ageOf(bush);
    a.setBlock(bush[0], bush[1], bush[2], registry.with(a.level.block(bush[0], bush[1], bush[2]), "age", "1"));
    int count = 1 + a.randomInt(2) + (age == 3 ? 1 : 0);
    if (m.equipment[kMobHand].isEmpty()) {
        if (const auto berries = itemRegistry().find("sweet_berries")) m.equipment[kMobHand] = ItemStack(*berries, 1);
        --count;
    }
    if (count > 0) a.drop("sweet_berries", count);
    a.sound("block.sweet_berry_bush.pick_berries", 1.0f, 1.0f);
    return true;
}

// Fox.StalkPreyGoal and Fox.FoxPounceGoal, for the chicken or rabbit a fox hunts: within six blocks of it, with a clear way, the fox crouches and
// stands still (its crouch grows a fifth a tick, up to five). Fully crouched, it leaps at the prey (0.8 towards it and 0.9 up, added to its
// motion) and bites each tick it is within two blocks, until it lands. Not ported: the prey's facing check in FoxPounceGoal.canUse.
// True when it took the tick; false leaves the chase to the caller.
static bool foxStalk(MobActs& a, Mob& prey) {
    Mob& m = a.m;
    if (m.foxPounce > 0) {  // FoxPounceGoal.tick
        ++m.foxPounce;
        a.lookAt(prey.x, prey.eyeY(), prey.z);
        const double dx = prey.x - m.x, dy = prey.y - m.y, dz = prey.z - m.z;
        if (dx * dx + dy * dy + dz * dz <= 4.0) a.mobs.hurt(prey.id, 2.0f, m.x, m.z, 0.4f, false);  // (doHurtTarget: the fox's 2 points)
        if (m.onGround && m.foxPounce > 1) {  // canContinueToUse fails once it has landed
            m.foxPounce = 0;
            m.foxCrouching = false;
            m.foxCrouch = 0.0f;
        }
        return true;
    }
    const double dx = prey.x - m.x, dy = prey.y - m.y, dz = prey.z - m.z;
    const double distSq = dx * dx + dy * dy + dz * dz;
    // StalkPreyGoal.canUse: from six blocks, and not while the way is blocked (its stop() then leaves it standing up).
    if (distSq > 36.0 || !foxPathClear(a, prey)) {
        m.foxCrouching = false;
        m.foxCrouch = 0.0f;
        return false;
    }
    m.foxCrouching = true;
    m.foxCrouch = std::min(5.0f, m.foxCrouch + 0.2f);  // Fox.aiStep: crouchAmount grows 0.2 a tick, to 5
    a.stop();
    a.lookAt(prey.x, prey.eyeY(), prey.z);
    if (m.foxCrouch < 5.0f) return true;  // (isFullyCrouched: the pounce waits for it)
    const double len = std::sqrt(distSq);
    if (len > 1.0e-6) {  // FoxPounceGoal.start: setDeltaMovement(delta + (uv.x * 0.8, 0.9, uv.z * 0.8))
        m.vx += dx / len * 0.8;
        m.vy += 0.9;
        m.vz += dz / len * 0.8;
    }
    m.foxPounce = 1;
    return true;
}

// Wolf.registerGoals' BegGoal (priority 9, 8 blocks): a player within eight blocks holding bone or what a wolf eats makes it sit up interested, its
// head tilted and its eyes on them, for 40 to 80 ticks (adjustedTickDelay). It stops when they let go, step off, or the time runs out, and starts
// again if they are still holding it. Interest is what tilts the head (Wolf.isInterested, interestedAngle in mob.cpp).
static void wolfBegs(MobActs& a) {
    Mob& m = a.m;
    const bool near = a.in.playerTargetable && a.distSq <= 64.0;
    bool holds = false;
    for (const Item held : a.in.playerHolds) {
        if (held != Item::Air && (held == a.in.boneItem || (a.in.foods != nullptr && a.in.foods->isFood("wolf", held)))) holds = true;
    }
    if (m.interested && (!near || !holds || m.begTicks <= 0)) m.interested = false;  // (canContinueToUse)
    if (!m.interested && near && holds) {                                           // (canUse, then start: the look time)
        m.interested = true;
        m.begTicks = 40 + a.randomInt(40);
    }
    if (m.interested) {  // (tick: look at the player, and count the time down)
        a.lookAt(a.in.player[0], a.in.playerEyeY, a.in.player[2]);
        --m.begTicks;
    }
}

// Fox.SleepGoal's canSleep (FoxBehaviorGoal.hasShelter, alertable): by day (Level.isBrightOutside, darkening under 4), under cover (the sky
// not seen from the cell over its head, Level.canSeeSky as the column's top block), and nothing alertable within twelve blocks across and six
// up. What is alertable: a chicken, a rabbit or a monster, a wolf, cat or parrot that is not tame, and a player who is not trusted, not asleep and
// not sneaking (FoxAlertableEntitiesSelector). Not ported: the powder snow test, and the village test of SeekShelterGoal.
static bool foxCanSleep(MobActs& a) {
    const Mob& m = a.m;
    if (a.in.darkSteps >= 4.0f) return false;
    const int hx = static_cast<int>(std::floor(m.x)), hz = static_cast<int>(std::floor(m.z));
    const int top = a.mobs.host().surfaceY ? a.mobs.host().surfaceY(hx, hz) : 0;
    if (static_cast<int>(std::floor(m.y + static_cast<double>(m.height))) >= top) return false;  // (canSeeSky: the cell over its head is at or above the heightmap, the first open cell over the column)
    for (const Mob& other : a.mobs.mobs()) {
        if (&other == &m || other.dead()) continue;
        const double dx = other.x - m.x, dy = other.y - m.y, dz = other.z - m.z;
        if (std::abs(dy) > 6.0 || dx * dx + dz * dz > 144.0) continue;
        const std::string_view id = other.species->id;
        if (id == "fox") continue;
        if (id == "chicken" || id == "rabbit" || other.species->kind == MobKind::Hostile) return false;
        if ((id == "wolf" || id == "cat" || id == "parrot") && !other.tamed) return false;
    }
    const double px = a.in.player[0] - m.x, py = a.in.player[1] - m.y, pz = a.in.player[2] - m.z;
    const bool playerAlertable = a.in.playerTargetable && !m.trustsPlayer && !a.in.playerSleeping && !a.in.playerSneaking;
    if (playerAlertable && std::abs(py) <= 6.0 && px * px + pz * pz <= 144.0) return false;
    return true;
}

// Monster.getWalkTargetValue: -Level.getPathfindingCostFromLightLevels, which is 0.5 minus the light curve (LevelReader: the raw light over 15, curved
// v / (4 - 3v) by the dimension's ambient light, which is 0 in the overworld). Below zero is a lit cell, a good place to hide from the sun.
static float monsterWalkTargetValue(MobActs& a, int x, int y, int z) {
    int sky = 0, block = 0;
    if (a.mobs.host().light) a.mobs.host().light(x, y, z, sky, block);
    const float v = static_cast<float>(std::max(sky, block)) / 15.0f;
    return 0.5f - v / (4.0f - 3.0f * v);
}

// FleeSunGoal (AbstractSkeleton, priority 3, before the wolf avoidance that is added after it): a skeleton on fire in daylight, with no target and
// no helmet, and the sky over its head, walks to a cell out of the sky. getHidePos tries ten random cells within ten blocks across, three up and
// down, and takes the first that cannot see the sky and has a walk value below zero. The goal runs while that path is not done (canContinueToUse).
static bool fleeSun(MobActs& a) {
    Mob& m = a.m;
    if (m.sunFleeing) {
        if (m.target != 0 || m.path.empty() || m.pathIndex >= m.path.size()) {
            m.sunFleeing = false;
            return false;
        }
        a.walkTo(m.sunFleeTo[0], m.sunFleeTo[1], m.sunFleeTo[2], 1.0f);
        return true;
    }
    if (m.target != 0 || m.burn <= 0 || !a.in.daylightBurns || a.in.darkSteps >= 4.0f || !m.equipment[kMobHead].isEmpty()) return false;
    // Level.canSeeSky: the cell is above the highest block of its column (the heightmap is the first open cell over it).
    if (!a.mobs.host().surfaceY) return false;
    const auto skyAt = [&](int x, int y, int z) { return y > a.mobs.host().surfaceY(x, z); };
    const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
    if (!skyAt(bx, by, bz)) return false;
    for (int i = 0; i < 10; ++i) {
        const int x = bx + a.randomInt(20) - 10, y = by + a.randomInt(6) - 3, z = bz + a.randomInt(20) - 10;
        if (skyAt(x, y, z) || monsterWalkTargetValue(a, x, y, z) >= 0.0f) continue;
        m.sunFleeing = true;
        m.sunFleeTo = {x + 0.5, static_cast<double>(y), z + 0.5};
        a.walkTo(m.sunFleeTo[0], m.sunFleeTo[1], m.sunFleeTo[2], 1.0f);
        return true;
    }
    return false;
}

// Fox.SleepGoal (priority 7): a fox that is not moving, and has waited out its countdown (reducedTickDelay(140), one in seventy ticks the count
// runs down), lies down where it is when foxCanSleep holds. It wakes when it is in the water, has a target, or there is thunder (Fox.tick), and
// when foxCanSleep stops holding, and then waits a new countdown. Its start clears the crouch and the walk. Returns true while it lies there.
static bool foxSleep(MobActs& a) {
    Mob& m = a.m;
    if (m.foxSleeping) {
        if (m.inWater || m.target != 0 || a.in.thundering || !foxCanSleep(a)) {  // (canContinueToUse fails: stop() clears the states)
            m.foxSleeping = false;
            m.foxSleepCountdown = a.randomInt(70);
            return false;
        }
        a.stop();
        a.lookAhead();
        return true;
    }
    if (m.pathIndex < m.path.size()) return false;  // (the movement input is not zero: canUse is false)
    if (m.foxSleepCountdown > 0) {  // (canSleep's countdown, which runs only while the fox stands still)
        --m.foxSleepCountdown;
        return false;
    }
    if (!foxCanSleep(a)) return false;
    m.foxSleeping = true;  // start(): not sitting, not crouching, not interested, and the walk stops
    m.foxCrouching = false;
    m.foxCrouch = 0.0f;
    a.stop();
    a.lookAhead();
    return true;
}

// The cell a coordinate lies in (the game's Mth.floor).
static int floorCell(double v) { return static_cast<int>(std::floor(v)); }

// Panda.getVariant (Panda.Gene.getVariantFromGenes, as mob.cpp's pandaVariant): a recessive main gene (brown, weak) shows only when the hidden one
// is the same. The variants are 0 normal, 1 lazy, 2 worried, 3 playful, 4 brown, 5 weak, 6 aggressive.
static int pandaVariantOf(const Mob& m) {
    if (m.mainGene == 4 || m.mainGene == 5) return m.mainGene == m.hiddenGene ? m.mainGene : 0;
    return m.mainGene;
}

// Panda.canPerformAction: not on its back, not scared (worried in a thunderstorm), not eating, not rolling and not sitting.
static bool pandaCanAct(const Mob& m, const MobTick& in) {
    const bool scared = pandaVariantOf(m) == 2 && in.thundering;
    return !m.pandaOnBack && !scared && m.pandaEat == 0 && !m.pandaRolling && !m.sitting;
}

// The panda's goals and its own ticking (Panda.tick, handleRoll, handleEating), in the game's priority order: a worried panda avoids a player within
// eight blocks and a monster within four (PandaAvoidGoal, 2.0); a sitting one eats the bamboo it holds (PandaSitGoal, handleEating: one tick in 80
// to start, 20 ticks of eating, and past 100 the item is gone); a lazy one lies on its back (PandaLieOnBackGoal); a baby or a playful one rolls
// (PandaRollGoal: 32 ticks of roll, the speed and the lift of handleRoll); an aggressive one fights the player who struck it (PandaAttackGoal, 1.2).
// Returns true while it took the tick. Not ported: the walk to bamboo on the ground, the alert of other aggressive pandas, and the breeding refusal.
static bool pandaGoals(MobActs& a) {
    Mob& m = a.m;
    const int variant = pandaVariantOf(m);
    const bool lazy = variant == 1, worried = variant == 2, playful = variant == 3, aggressive = variant == 6;
    const bool baby = m.baby();
    const bool scared = worried && a.in.thundering;
    constexpr double kPiRad = 3.14159265358979323846;

    // Panda.tick: a worried one in a thunderstorm, out of the water, sits down and stops eating; otherwise it gets up unless it is eating.
    if (worried) {
        if (scared && !m.inWater) {
            m.sitting = true;
            m.pandaEat = 0;
        } else if (m.pandaEat == 0) {
            m.sitting = false;
        }
    }
    // Panda.tick's handleRoll: the roll lasts 32 ticks. The first tick throws it forward (0.2 a tick, or 0.1 for a baby) and up by 0.27; the rest keep
    // that speed, and at the 7th, 15th and 23rd it stops to bounce, with 0.27 up when it is on the ground.
    if (m.pandaRolling) {
        if (++m.pandaRollCount > 32) {
            m.pandaRolling = false;
            m.pandaRollCount = 0;
        } else if (m.pandaRollCount == 1) {
            const double angle = static_cast<double>(m.yaw) * kPiRad / 180.0, mult = baby ? 0.1 : 0.2;
            m.pandaRollX = m.vx - std::sin(angle) * mult;
            m.pandaRollZ = m.vz + std::cos(angle) * mult;
            m.vx = m.pandaRollX;
            m.vy = 0.27;
            m.vz = m.pandaRollZ;
        } else if (m.pandaRollCount != 7 && m.pandaRollCount != 15 && m.pandaRollCount != 23) {
            m.vx = m.pandaRollX;
            m.vz = m.pandaRollZ;
        } else {
            m.vx = 0.0;
            m.vz = 0.0;
            if (m.onGround) m.vy = 0.27;
        }
        a.stop();
        return true;
    }
    if (!m.pandaRolling) m.pandaRollCount = 0;

    // PandaAvoidGoal (priority 6): a worried panda walks away from a player it can see within eight blocks, and from a monster within four.
    if (worried && pandaCanAct(m, a.in)) {
        if (a.in.playerTargetable && a.distSq <= 64.0 && a.canSeePlayer()) {
            fleeFrom(a, a.in.player[0], a.in.player[2], 2.0f);
            return true;
        }
        if (Mob* monster = nearestSeen(a, 4.0, [](const Mob& o) { return o.species->kind == MobKind::Hostile; })) {
            fleeFrom(a, monster->x, monster->z, 2.0f);
            return true;
        }
    }

    // PandaAttackGoal (priority 3, with the fight the player started): an aggressive one that was struck keeps to its attacker while it is within
    // thirty-two blocks, and gives up when it is not, or when the player cannot be hit.
    if (aggressive && m.target != 0) {
        if (!a.in.playerTargetable || a.distSq > 32.0 * 32.0) {
            m.target = 0;
        } else if (pandaCanAct(m, a.in)) {
            bool attack = false;
            if (a.meleeGoal(a.in.player[0], a.in.player[1], a.in.player[2], a.in.playerEyeY, static_cast<double>(a.in.playerWidth),
                            static_cast<double>(a.in.playerHeight), 0, a.canSeePlayer(), true, 1.2f, attack)) {
                if (attack) {  // (Panda's ATTACK_DAMAGE 6)
                    a.resetAttackCooldown();
                    a.hurtPlayer(6.0f, 0.4f);
                }
                return true;
            }
        }
    }

    // PandaSitGoal (priority 7): a grown panda that is holding bamboo and can act sits down to eat it. It gets up (and drops what it holds, with a wait
    // before it may sit again: 10 to 59 seconds when lazy, 10 to 159 otherwise) one tick in 600 while it is not lazy, or one in 2000 in any case.
    const bool holds = !m.equipment[kMobHand].isEmpty();
    if (!m.sitting && holds && !baby && !m.inWater && m.pandaSitCooldown <= m.age && pandaCanAct(m, a.in)) {
        m.sitting = true;  // (tryToSit: the navigation stops, the panda sits)
        a.stop();
        a.lookAhead();
        return true;
    }
    if (m.sitting && holds && !scared) {
        const bool keep = !m.inWater && (lazy || a.randomInt(600) != 1) ? a.randomInt(2000) != 1 : false;
        if (keep) {
            a.stop();
            a.lookAhead();
            return true;
        }
        const std::string name = m.equipment[kMobHand].type().name;
        a.drop(name.c_str(), m.equipment[kMobHand].count);
        m.equipment[kMobHand] = ItemStack();
        m.pandaSitCooldown = m.age + (lazy ? a.randomInt(50) + 10 : a.randomInt(150) + 10) * 20;
        m.sitting = false;
    }

    // Panda.handleEating: a sitting panda with bamboo starts to eat one tick in 80; it eats for 80 ticks at least, and then stops one tick in 20. Past 100
    // ticks of eating, the bamboo (panda_eats_from_ground: bamboo and cake) is gone.
    const bool eatsItem = holds;
    if (m.pandaEat == 0 && m.sitting && !scared && eatsItem && a.randomInt(80) == 1) {
        m.pandaEat = 1;
    } else if (!eatsItem || !m.sitting) {
        m.pandaEat = 0;
    }
    if (m.pandaEat > 0) {
        if (m.pandaEat > 80 && a.randomInt(20) == 1) {
            if (m.pandaEat > 100) {
                const std::string name = m.equipment[kMobHand].type().name;
                if (name == "bamboo" || name == "cake") {
                    m.equipment[kMobHand] = ItemStack();
                    m.sitting = false;
                }
            }
            m.pandaEat = 0;
        } else {
            ++m.pandaEat;
        }
    }

    // PandaLieOnBackGoal (priority 8): a lazy panda that can act lies on its back one tick in 200 (reducedTickDelay(400)), after its 200-tick cooldown.
    // It stays until a one in 1000 (a one in 2000 halved) or until it is in the water, and a lazy one is not moved by the one in 300.
    if (m.pandaOnBack) {
        const bool keep = !m.inWater && (lazy || a.randomInt(300) != 1) ? a.randomInt(1000) != 1 : false;
        if (keep) {
            a.stop();
            a.lookAhead();
            return true;
        }
        m.pandaOnBack = false;
        m.pandaBackCooldown = m.age + 200;
    } else if (m.pandaBackCooldown < m.age && lazy && pandaCanAct(m, a.in) && a.randomInt(200) == 1) {
        m.pandaOnBack = true;
        m.pandaBackCooldown = 0;
        a.stop();
        a.lookAhead();
        return true;
    }

    // PandaRollGoal (priority 12): a baby, or a playful panda on the ground that can act, rolls when the block it would step onto is air (one tick in
    // 30 for a playful one, and one in 250 otherwise), or with no such block it rolls one tick in 250 (a playful one one in 30 first).
    if ((baby || playful) && m.onGround && pandaCanAct(m, a.in)) {
        const double angle = static_cast<double>(m.yaw) * kPiRad / 180.0;
        const double xDir = -std::sin(angle), zDir = std::cos(angle);
        const int xStep = std::fabs(xDir) > 0.5 ? (xDir > 0.0 ? 1 : -1) : 0;
        const int zStep = std::fabs(zDir) > 0.5 ? (zDir > 0.0 ? 1 : -1) : 0;
        bool roll = blockRegistry().isAir(a.level.block(floorCell(m.x) + xStep, floorCell(m.y) - 1, floorCell(m.z) + zStep));
        if (!roll) roll = (playful && a.randomInt(30) == 1) ? true : a.randomInt(250) == 1;
        if (roll) {
            m.pandaRolling = true;  // (roll(true): the roll's ticks are counted from the next)
            m.pandaRollCount = 0;
            return true;
        }
    }
    return false;
}

// Zombie.ZombieAttackTurtleEggGoal, a RemoveBlockGoal (priority 4, so only with no target). Its MoveToBlockGoal searches for a turtle egg with air on
// and over it, 24 blocks across and three up, in the game's ring order (MoveToBlockGoal.findNearestBlock). It walks to within 1.14 blocks of the
// egg's top, and there bounces on it: a rise of 0.3 the tick after it arrives, then a fall of 0.3 every second tick. The egg breaks after 60 ticks
// (the zombie's sounds: ZOMBIE_DESTROY_EGG every sixth of those ticks, then TURTLE_EGG_BREAK). Nothing found: the next search is in 100 to 200
// ticks (reducedTickDelay of 200 + nextInt(200)); one found: the next in 10 (reducedTickDelay(20)). Returns true while it runs.
static bool zombieEggs(MobActs& a) {
    Mob& m = a.m;
    Mob::EggStomp& g = m.eggStomp;
    const BlockRegistry& registry = blockRegistry();
    const auto eggAt = [&](int x, int y, int z) { return std::string_view(registry.type(a.level.block(x, y, z)).name) == "turtle_egg"; };
    // TurtleEggBlock.isValidTarget, the RemoveBlockGoal's: an egg, with air above it and above that.
    const auto valid = [&](const std::array<int, 3>& s) {
        return eggAt(s[0], s[1], s[2]) && registry.isAir(a.level.block(s[0], s[1] + 1, s[2])) && registry.isAir(a.level.block(s[0], s[1] + 2, s[2]));
    };
    // MoveToBlockGoal.canContinueToUse.
    if (g.running && !(g.tryTicks >= -g.maxStay && g.tryTicks <= 1200 && valid(*g.spot))) {
        g.running = false;  // (stop: the mob's fall distance is reset, so that the stomp does not count as a fall)
        m.fallDistance = 1.0;
    }
    if (!g.running) {
        if (!a.in.mobGriefing) return false;  // (canUse: the mobGriefing rule)
        if (g.nextStart > 0) {
            --g.nextStart;
            return false;
        }
        // MoveToBlockGoal.findNearestBlock: the rings round the mob, nearest first, the height order 0, 1, -1, 2, -2, 3, -3 of the game.
        std::array<int, 3> found{};
        bool have = false;
        const int mx = floorCell(m.x), my = floorCell(m.y), mz = floorCell(m.z);
        for (int y = 0; y <= 3 && !have; y = y > 0 ? -y : 1 - y) {
            for (int r = 0; r < 24 && !have; ++r) {
                for (int x = 0; x <= r && !have; x = x > 0 ? -x : 1 - x) {
                    for (int z = x < r && x > -r ? r : 0; z <= r && !have; z = z > 0 ? -z : 1 - z) {
                        const int bx = mx + x, by = my + y - 1, bz = mz + z;
                        if (valid({bx, by, bz})) {
                            found = {bx, by, bz};
                            have = true;
                        }
                    }
                }
            }
        }
        if (!have) {
            g.nextStart = (200 + a.randomInt(200) + 1) / 2;  // (reducedTickDelay: half, rounded up)
            return false;
        }
        g.nextStart = 10;  // (canUse: reducedTickDelay(20))
        // RemoveBlockGoal.start and MoveToBlockGoal.start: walk to it, the stay is 1200 to 2400 ticks.
        g.spot = found;
        g.running = true;
        g.tryTicks = 0;
        g.maxStay = a.randomInt(a.randomInt(1200) + 1200) + 1200;
        g.sinceReached = 0;
        a.walkTo(found[0] + 0.5, found[1] + 1.0, found[2] + 0.5, 1.0f);
    }
    // MoveToBlockGoal.tick: the egg's top centre (1.5 above its floor) is within 1.14 blocks of the feet, or else it walks on (re-pathed every 40 tries).
    const std::array<int, 3> s = *g.spot;
    const double dx = s[0] + 0.5 - m.x, dy = s[1] + 1.5 - m.y, dz = s[2] + 0.5 - m.z;
    if (dx * dx + dy * dy + dz * dz >= 1.14 * 1.14) {
        g.reached = false;
        ++g.tryTicks;
        if (g.tryTicks % 40 == 0) a.walkTo(s[0] + 0.5, s[1] + 1.0, s[2] + 0.5, 1.0f);
    } else {
        g.reached = true;
        --g.tryTicks;
    }
    // RemoveBlockGoal.tick: the egg it stands by is the one at its feet, or else the one under it, west, east, north, south, or two below.
    if (g.reached) {
        const int fx = floorCell(m.x), fy = floorCell(m.y), fz = floorCell(m.z);
        const std::array<std::array<int, 3>, 6> cells{{{fx, fy, fz}, {fx, fy - 1, fz}, {fx - 1, fy, fz}, {fx + 1, fy, fz}, {fx, fy, fz - 1}, {fx, fy, fz + 1}}};
        std::array<int, 3> eat{};
        bool hasEgg = false;
        for (const auto& c : cells) {
            if (eggAt(c[0], c[1], c[2])) {
                eat = c;
                hasEgg = true;
                break;
            }
        }
        if (!hasEgg && eggAt(fx, fy - 2, fz)) {
            eat = {fx, fy - 2, fz};
            hasEgg = true;
        }
        if (hasEgg) {
            if (g.sinceReached > 0) m.vy = 0.3;
            if (g.sinceReached % 2 == 0) {
                m.vy = -0.3;
                if (g.sinceReached % 6 == 0) a.sound("entity.zombie.destroy_egg", 0.5f, 0.9f + a.random() * 0.2f);
            }
            if (g.sinceReached > 60) {
                a.setBlock(eat[0], eat[1], eat[2], Block::Air);
                a.sound("entity.turtle.egg_break", 0.7f, 0.9f + a.random() * 0.2f);
            }
            ++g.sinceReached;
        }
    }
    return true;
}

// The nearest block the test takes, within eight blocks across and four up of the mob, by Manhattan distance (the sensors' findBlocksInBoxByManhattanDistance
// (8, 4): PiglinSpecificSensor.findNearestRepellent, HoglinSpecificSensor.findNearestRepellent).
template <typename Repels> static bool nearestBlock(MobActs& a, const Mob& m, std::array<int, 3>& at, Repels repels) {
    const int fx = floorCell(m.x), fy = floorCell(m.y), fz = floorCell(m.z);
    int best = -1;
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -8; dx <= 8; ++dx) {
            for (int dz = -8; dz <= 8; ++dz) {
                const int x = fx + dx, y = fy + dy, z = fz + dz;
                if (!repels(a.level.block(x, y, z))) continue;
                const int distance = std::abs(dx) + std::abs(dy) + std::abs(dz);
                if (best < 0 || distance < best) {
                    best = distance;
                    at = {x, y, z};
                }
            }
        }
    }
    return best >= 0;
}

// DoorBlock.isWoodenDoor: a wooden door (the copper ones are not wooden, and the iron ones are never opened by hand).
static bool woodenDoorAt(MobActs& a, int x, int y, int z) {
    const std::string_view name = blockRegistry().type(a.level.block(x, y, z)).name;
    if (!name.ends_with("_door") || name.find("copper") != std::string_view::npos) return false;
    return mobDoorOpensByHand(name);
}

// DoorBlock.isOpen on a wooden door: false for anything else, as DoorInteractGoal.isOpen counts a missing door as shut.
static bool woodenDoorOpenAt(MobActs& a, int x, int y, int z) {
    return woodenDoorAt(a, x, y, z) && blockRegistry().get(a.level.block(x, y, z), "open") == "true";
}

// DoorInteractGoal.canUse's search: the block above the foot of each of the next two path nodes (within 1.5 blocks across), else the block above
// the mob's own cell.
static bool findBreakDoor(MobActs& a, std::array<int, 3>& door) {
    const Mob& m = a.m;
    if (m.path.empty() || m.pathIndex >= m.path.size()) return false;  // (the path is done)
    const std::size_t last = std::min(m.pathIndex + 2, m.path.size());
    for (std::size_t i = 0; i < last; ++i) {
        const auto& node = m.path[i];
        door = {node[0], node[1] + 1, node[2]};
        const double dx = door[0] - m.x, dz = door[2] - m.z;
        if (dx * dx + dz * dz <= 2.25 && woodenDoorAt(a, door[0], door[1], door[2])) return true;
    }
    door = {static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)) + 1, static_cast<int>(std::floor(m.z))};
    return woodenDoorAt(a, door[0], door[1], door[2]);
}

// BreakDoorGoal (priority 1, added by Zombie.setCanBreakDoors): a zombie that can break doors, on hard with mobGriefing, stops by the wooden door it
// runs into (horizontalCollision) and knocks at it until, after 240 ticks (twelve seconds), the door is gone. The goal sets no movement flag, so the
// zombie goes on with its path and its blows meanwhile. Not done: the crack that shows on the door, and the swing of the arm.
void breakDoorGoal(MobActs& a) {
    Mob& m = a.m;
    if (!m.canBreakDoors) return;
    const bool hard = a.in.difficulty == 3;
    // canContinueToUse: the door is still shut, the mob is within two blocks of its centre, and it is hard.
    if (m.breakingDoor) {
        const auto& d = m.breakDoor;
        const double cx = d[0] + 0.5 - m.x, cy = d[1] + 0.5 - m.y, cz = d[2] + 0.5 - m.z;
        if (m.breakTime > 240 || woodenDoorOpenAt(a, d[0], d[1], d[2]) || cx * cx + cy * cy + cz * cz >= 4.0 || !hard) m.breakingDoor = false;
    }
    // canUse: mobGriefing, hard, the path has run into something, and a wooden door the mob can reach is shut.
    if (!m.breakingDoor) {
        if (!m.horizontalCollision || !a.in.mobGriefing || !hard) return;
        std::array<int, 3> door{};
        if (!findBreakDoor(a, door) || woodenDoorOpenAt(a, door[0], door[1], door[2])) return;
        m.breakingDoor = true;  // (start: breakTime back to 0, and the door it works at)
        m.breakTime = 0;
        m.breakDoor = door;
    }
    // tick: a knock at the door now and then (levelEvent 1019, the zombie's attack sound on a wooden door), then the count; at 240 the door
    // and its other half go (levelEvent 1021, the break sound).
    if (a.randomInt(20) == 0) a.sound("entity.zombie.attack_wooden_door", 2.0f, 1.0f);
    ++m.breakTime;
    if (m.breakTime == 240) {
        const auto& d = m.breakDoor;
        const BlockRegistry& reg = blockRegistry();
        if (woodenDoorAt(a, d[0], d[1], d[2])) {
            const Block b = a.level.block(d[0], d[1], d[2]);
            const int other = reg.get(b, "half") == "lower" ? d[1] + 1 : d[1] - 1;
            a.setBlock(d[0], d[1], d[2], Block::Air);
            if (reg.state(a.level.block(d[0], other, d[2])).block == reg.state(b).block) a.setBlock(d[0], other, d[2], Block::Air);
        }
        a.sound("entity.zombie.break_wooden_door", 2.0f, 1.0f);
    }
}

bool tickGoals(MobActs& a) {
    Mob& m = a.m;
    const std::string_view id = m.species->id;
    m.resting = false;  // (villagerRest says when it is)
    if (id == "snow_golem") snowGolem(a);
    if (id == "wolf" && !m.dead()) wolfBegs(a);
    if (id == "enderman" && m.target == 0) endermanBlocks(a);
    // PiglinAi.admireGoldItem: it stands over the ingot for six seconds, then throws something back for it.
    if (id == "piglin" && m.stateTicks > 0) {
        if (m.hurtTime > 0 || m.angry > 0) {
            m.stateTicks = 0;
        } else {
            a.stop();
            m.headPitch = 30.0f;
            if (--m.stateTicks == 0) a.barter();
            return true;
        }
    }
    // Cat.updateLieDownAmount and updateRelaxStateOneAmount, every tick: a cat lying down (here, on its bed: the relax goal sets both its lying and its
    // relaxed state) comes down by 0.15 a tick and its tail by 0.08; when it gets up, 0.22 and 0.13. The relaxed head moves by 0.1 and back by 0.13.
    if (id == "cat") {
        m.lieDownO = m.lieDown;
        m.lieDownTailO = m.lieDownTail;
        m.relaxOneO = m.relaxOne;
        if (m.relaxing) {
            m.lieDown = std::min(1.0f, m.lieDown + 0.15f);
            m.lieDownTail = std::min(1.0f, m.lieDownTail + 0.08f);
            m.relaxOne = std::min(1.0f, m.relaxOne + 0.1f);
        } else {
            m.lieDown = std::max(0.0f, m.lieDown - 0.22f);
            m.lieDownTail = std::max(0.0f, m.lieDownTail - 0.13f);
            m.relaxOne = std::max(0.0f, m.relaxOne - 0.13f);
        }
    }
    // Cat.CatRelaxOnOwnerGoal: a tamed cat near its owner, while the owner sleeps, walks to the bed and lies on it. When the owner gets up after a full
    // night's sleep, the cat that lay there may give a morning gift (Cat.giveMorningGift), at the chance of the overworld's timeline: the
    // gameplay/cat_waking_up_gift_chance track is 0.7 from tick 23667 to the next dawn and 0 before it.
    if (id == "cat" && m.tamed && !m.sitting && !m.baby() && a.in.dimension == 0) {
        const double pdx = m.x - a.in.player[0], pdz = m.z - a.in.player[2];
        if (a.in.playerSleeping && pdx * pdx + pdz * pdz <= 100.0) {
            const double bdx = m.x - a.in.playerBed[0], bdz = m.z - a.in.playerBed[2];
            if (bdx * bdx + bdz * bdz < 1.21) {
                m.relaxing = true;
                a.stop();
            } else {
                a.walkToEntity(a.in.playerBed[0], a.in.playerBed[1], a.in.playerBed[2], 1.1f);
            }
            return true;
        }
        if (m.relaxing) {  // the owner has got up: the cat that lay on the bed may give its gift
            m.relaxing = false;
            const long long clock = a.in.dayTime % 24000;
            const float chance = clock >= 23667 || clock < 362 ? 0.7f : 0.0f;
            if (a.in.playerWokeLongSleep && a.random() < chance) a.catGift();
        }
    }
// Creeper.registerGoals: AvoidEntityGoal for ocelots and cats, at six blocks.
    if (id == "creeper") {
        if (const Mob* cat = nearest(a, 6.0, [](const Mob& o) { const std::string_view s = o.species->id; return s == "cat" || s == "ocelot"; }, 3.0)) {
            m.fuseDir = -1;
            fleeFrom(a, cat->x, cat->z, 1.0f, 1.2f);
            return true;
        }
    }
    // AbstractSkeleton.registerGoals: the skeleton family keeps away from wolves.
    if (id == "skeleton" || id == "stray" || id == "bogged" || id == "wither_skeleton" || id == "parched") {
        if (fleeSun(a)) return true;  // AbstractSkeleton: FleeSunGoal (priority 3) is added before the wolf AvoidEntityGoal
        if (const Mob* wolf = nearestSeen(a, 6.0, [](const Mob& o) { return std::string_view(o.species->id) == "wolf"; }, 3.0)) {
            fleeFrom(a, wolf->x, wolf->z, 1.0f, 1.2f);  // (AbstractSkeleton: AvoidEntityGoal on Wolf, 6 blocks, walk 1.0, sprint 1.2)
            return true;
        }
    }
    // Spider.registerGoals (priority 2): an AvoidEntityGoal on an Armadillo within six blocks that is not scared (isScared is a state other than idle),
    // at 1.0 walking and 1.2 sprinting within seven. CaveSpider inherits it. A spider keeps clear of it even when it is hunting.
    if (id == "spider" || id == "cave_spider") {
        if (const Mob* armadillo = nearestSeen(a, 6.0, [](const Mob& o) { return std::string_view(o.species->id) == "armadillo" && o.armadilloState == 0; }, 3.0)) {
            fleeFrom(a, armadillo->x, armadillo->z, 1.0f, 1.2f);
            return true;
        }
    }
    // Pillager and Vindicator.registerGoals: an AvoidEntityGoal on a Creaking within eight blocks, at 1.0 walking and 1.2 sprinting.
    if (id == "pillager" || id == "vindicator") {
        if (const Mob* creaking = nearestSeen(a, 8.0, [](const Mob& o) { return std::string_view(o.species->id) == "creaking"; }, 3.0)) {
            fleeFrom(a, creaking->x, creaking->z, 1.0f, 1.2f);
            return true;
        }
    }
    // Evoker.registerGoals: an AvoidEntityGoal on a Player within eight blocks (priority 2, 0.6 walking, 1.0 sprinting within seven), and on a
    // Creaking (priority 3, the same speeds).
    if (id == "evoker") {
        if (a.in.playerTargetable && a.distSq < 64.0 && a.canSeePlayer()) {
            fleeFrom(a, a.in.player[0], a.in.player[2], 0.6f, 1.0f);
            return true;
        }
        if (const Mob* creaking = nearestSeen(a, 8.0, [](const Mob& o) { return std::string_view(o.species->id) == "creaking"; }, 3.0)) {
            fleeFrom(a, creaking->x, creaking->z, 0.6f, 1.0f);
            return true;
        }
    }
    // VillagerHostilesSensor: a villager runs from what it can see coming for it, each at the sensor's own distance.
    if (id == "villager" || id == "wandering_trader") {
        const Mob* threat = nullptr;
        double closest = 0.0;
        for (const Mob& other : a.mobs.mobs()) {
            const std::string_view s = other.species->id;
            // (A villager's sensor list, VillagerHostilesSensor. A wandering trader has its own AvoidEntityGoals instead: no ravager, and a vindicator at 8.)
            const bool trader = id == "wandering_trader";
            double reach = 0.0;
            if (s == "pillager") reach = 15.0;
            else if (s == "evoker" || s == "illusioner") reach = 12.0;
            else if (s == "ravager") reach = trader ? 0.0 : 12.0;
            else if (s == "vindicator") reach = trader ? 8.0 : 10.0;
            else if (s == "zoglin") reach = 10.0;
            else if (s == "zombie" || s == "husk" || s == "drowned" || s == "zombie_villager" || s == "vex") reach = 8.0;
            if (other.dead() || reach == 0.0) continue;
            const double x = other.x - m.x, y = other.y - m.y, z = other.z - m.z, d2 = x * x + y * y + z * z;
            if (d2 > reach * reach || (threat != nullptr && d2 >= closest)) continue;
            threat = &other;
            closest = d2;
        }
        if (threat != nullptr) {
            // (A villager's panic package walks away from a hostile at f * 1.5 = 0.75; a wandering trader's AvoidEntityGoals all use 0.5.)
            fleeFrom(a, threat->x, threat->z, id == "wandering_trader" ? 0.5f : 0.75f);
            return true;
        }
        if (id == "villager" && villagerRest(a)) return true;
        if (id == "villager" && villagerWork(a)) return true;
        if (id == "villager" && villagerMeet(a)) return true;
        // GiveGiftToHero: a villager that can see a player with the hero of the village effect within sixteen blocks counts down to its next gift
        // (600 to 6600 ticks, and only while the hero is in sight). Then it walks to the hero and, within five blocks, throws one roll of its gift table.
        if (id == "villager" && m.trader && a.in.playerHasHero && a.distSq <= 256.0 && a.canSeePlayer()) {
            if (m.giftCountdown > 0) {
                --m.giftCountdown;
            } else if (a.distSq <= 25.0) {
                a.heroGift(heroGiftTable(m));
                m.giftCountdown = 600 + a.randomInt(6000);
                return true;
            } else {
                a.walkToEntity(a.in.player[0], a.in.player[1], a.in.player[2], 0.5f);
                return true;
            }
        }
    }
    // Zombie.addBehaviourGoals: with no player to go for, the zombie kind goes for villagers and golems. A villager one kills rises again as a
    // zombie villager on Hard, half the time on Normal (Zombie.killedEntity).
    // Drowned.registerGoals: DrownedGoToWaterGoal (priority 1) and DrownedGoToBeachGoal (priority 5). In the bright daylight, out of the water, a drowned
    // walks to water: a water block picked at random from ten blocks either side, two below to five above its feet (ten tries). At night, in the water
    // at sea level or above it (a drowned's y is at least sea level less three), it walks to the nearest land it can stand on, with two air blocks above
    // (MoveToBlockGoal's search within eight blocks across and two up; the nearest is taken here, not the game's first in its search order). Both keep
    // the walk until it is done, so nothing else of the drowned's runs meanwhile (the game's MOVE flag).
    const bool toWater = id == "drowned" && !m.inWater && a.in.darkSteps < 4.0f;
    const bool toBeach = id == "drowned" && m.inWater && a.in.darkSteps >= 4.0f && m.y >= 60.0;
    if (toWater || toBeach) {
        const BlockRegistry& registry = blockRegistry();
        const int fx = static_cast<int>(std::floor(m.x)), fy = static_cast<int>(std::floor(m.y)), fz = static_cast<int>(std::floor(m.z));
        if (m.pathIndex < m.path.size()) return true;  // (still walking to the water or the beach)
        if (toWater) {
            for (int i = 0; i < 10; ++i) {
                const int x = fx + a.randomInt(20) - 10, y = fy + 2 - a.randomInt(8), z = fz + a.randomInt(20) - 10;
                if (std::string_view(registry.type(a.level.block(x, y, z)).name) == "water") {  // (the game's Blocks.WATER, not any waterlogged block)
                    a.walkTo(x + 0.5, y, z + 0.5, 1.0f);
                    return true;
                }
            }
        } else {  // toBeach (the sea is at 63; a drowned at 60 or above is near enough to it)
            int bestX = 0, bestY = 0, bestZ = 0;
            double best = -1.0;
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -8; dx <= 8; ++dx) {
                    for (int dz = -8; dz <= 8; ++dz) {
                        const int x = fx + dx, y = fy + dy, z = fz + dz;
                        if (!registry.isAir(a.level.block(x, y + 1, z)) || !registry.isAir(a.level.block(x, y + 2, z))) continue;
                        if (!registry.state(a.level.block(x, y, z)).has(kStateOpaqueCube)) continue;
                        const double distSq = static_cast<double>(dx * dx + dy * dy + dz * dz);
                        if (best < 0.0 || distSq < best) {
                            best = distSq;
                            bestX = x;
                            bestY = y;
                            bestZ = z;
                        }
                    }
                }
            }
            if (best >= 0.0) {
                a.walkTo(bestX + 0.5, bestY + 1.0, bestZ + 0.5, 1.0f);
                return true;
            }
        }
    }
    if ((id == "zombie" || id == "husk" || id == "drowned" || id == "zombie_villager") && m.target == 0 && a.in.difficulty > 0) {
        if (Mob* prey = nearest(a, 16.0, [](const Mob& o) { const std::string_view s = o.species->id; return s == "villager" || s == "wandering_trader" || s == "iron_golem"; })) {
            const float damage = a.in.difficulty >= 3 ? m.species->attack * 1.5f : m.species->attack;
            if (std::string_view(prey->species->id) == "villager" && prey->health <= damage && a.in.difficulty >= 2 && (a.in.difficulty >= 3 || a.randomInt(2) == 0)) {
                const double x = prey->x - m.x, z = prey->z - m.z;
                if (x * x + z * z < 2.0) {
                    a.mobs.convert(*prey, "zombie_villager");
                    prey->persistent = true;
                    a.sound("entity.zombie.infect", 1.0f, 1.0f);
                    return true;
                }
            }
            strike(a, *prey, damage);
            return true;
        }
    }
    // Zombie.registerGoals: ZombieAttackTurtleEggGoal (priority 4), below the attack it makes on a player or a villager, so it runs only with no target.
    if ((id == "zombie" || id == "husk" || id == "drowned" || id == "zombie_villager") && m.target == 0 && zombieEggs(a)) return true;
    // IronGolem.registerGoals: it goes for any monster but a creeper, and its blow (7.5 to 21.5) throws what it hits into the air.
    if (id == "iron_golem" && m.target == 0) {
        if (Mob* foe = nearest(a, 16.0, [](const Mob& o) { return o.species->kind == MobKind::Hostile && std::string_view(o.species->id) != "creeper" && (o.species->traits & (kMobDragon | kMobCrystal)) == 0; })) {
            const int cooldown = m.attackCooldown;
            const int victim = foe->id;
            strike(a, *foe, 7.5f + a.random() * 14.0f);
            if (cooldown <= 1 && m.attackCooldown == 20) {
                if (Mob* thrown = a.mobs.find(victim)) thrown->vy += 0.4;
                a.sound("entity.iron_golem.attack", 1.0f, 1.0f);
            }
            return true;
        }
    }
    // IronGolem's OfferFlowerGoal (priority 5, below the attack): on a bright day, one tick in 8000, a villager within six blocks is given a poppy. It is
    // held out for the goal's 200 ticks (400 reduced by Goal.reducedTickDelay), the golem looks at the villager, and the poppy is put away when it stops.
    // (Only the villager is a candidate here: the game's other candidate, the copper golem, takes the poppy on its antenna.) The light is the sky
    // darkening under 4 (Level.isBrightOutside); a fixed-time world (the Nether, the End) is not told apart.
    if (id == "iron_golem") {
        if (m.target != 0) m.offerFlowerTick = 0;  // (an attack, a higher goal, stops the offer: OfferFlowerGoal.stop)
        if (m.offerFlowerTick == 0 && a.in.darkSteps < 4.0f && a.randomInt(8000) == 0) {
            if (Mob* villager = nearest(a, 6.0, [](const Mob& o) { return std::string_view(o.species->id) == "villager"; })) {
                m.offerFlowerTick = 200;
                m.offerFlowerTo = villager->id;
            }
        }
        if (m.offerFlowerTick > 0) {
            if (const Mob* to = a.mobs.find(m.offerFlowerTo)) a.lookAt(to->x, to->eyeY(), to->z);
            a.stop();
            if (--m.offerFlowerTick == 0) m.offerFlowerTo = 0;
            return true;
        }
    }
    // SnowGolem.registerGoals: a snowball a second at any monster within ten blocks (RangedAttackGoal, 1.6 fast and twelve astray).
    if (id == "snow_golem") {
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (const Mob* foe = nearest(a, 10.0, [](const Mob& o) { return o.species->kind == MobKind::Hostile && (o.species->traits & (kMobDragon | kMobCrystal)) == 0; })) {
            a.stop();
            a.turnBody(static_cast<float>(std::atan2(-(foe->x - m.x), foe->z - m.z) * 57.29577951308232), 30.0f);
            a.lookAt(foe->x, foe->eyeY(), foe->z);
            if (m.shootCooldown <= 0) {
                m.shootCooldown = 20;
                const double x = foe->x - m.x, z = foe->z - m.z, y = foe->eyeY() - 1.1 - m.eyeY() + std::sqrt(x * x + z * z) * 0.2;
                const double length = std::max(1.0e-6, std::sqrt(x * x + y * y + z * z));
                const auto spread = [&] { return static_cast<double>(a.random() - a.random()) * 0.0172275 * 12.0; };
                a.mobs.shoot(Projectile::Kind::Snowball, m.x, m.eyeY() - 0.1, m.z, (x / length + spread()) * 1.6, (y / length + spread()) * 1.6, (z / length + spread()) * 1.6, 3.0f, m.id);
                a.sound("entity.snow_golem.shoot", 1.0f, 0.4f / (a.random() * 0.4f + 0.8f));
            }
            return true;
        }
    }
    // Wolf.registerGoals (priority 3, above the hunting): a wild wolf keeps from a llama (a trader llama too) within 24 blocks, at 1.5 walking and
    // 1.5 sprinting within seven blocks. WolfAvoidEntityGoal.canUse runs the llama's strength against a roll of 0 to 4 (so a strength 5 llama always
    // scares it, a strength 1 one one time in five), and the goal drops the wolf's target when it starts. The roll is made when the wolf is not
    // already on its run (canUse is polled only while the goal is not running); a run ends when its path does.
    if (id == "wolf" && !m.tamed && m.pathIndex >= m.path.size()) {
        if (const Mob* llama = nearestSeen(a, 24.0, [](const Mob& o) { const std::string_view s = o.species->id; return s == "llama" || s == "trader_llama"; }, 3.0)) {
            if (llama->mount.strength >= a.randomInt(5)) {
                m.target = 0;
                fleeFrom(a, llama->x, llama->z, 1.5f, 1.5f);
                return true;
            }
        }
    }
    // OwnerHurtTargetGoal: a tamed wolf that is not sitting goes for what its owner hits.
    if (id == "wolf" && m.tamed && !m.sitting && a.mobs.ownerFoe() != 0) {
        Mob* foe = a.mobs.find(a.mobs.ownerFoe());
        if (foe != nullptr && !foe->dead() && foe != &m) {
            const double x = foe->x - m.x, z = foe->z - m.z;
            if (x * x + z * z < 24.0 * 24.0) {
                strike(a, *foe, 4.0f);
                return true;
            }
        }
    }
    // Cat.reassessTameGoals: an untamed cat keeps from a player within sixteen blocks (CatAvoidEntityGoal at 0.8, sprinting at 1.33 within seven
    // blocks), unless the player holds out the fish it would be tempted by (its TemptGoal comes first).
    if (id == "cat" && !m.tamed && a.in.playerTargetable && a.distSq < 256.0 && a.canSeePlayer()) {
        const bool offered = a.in.foods != nullptr && (a.in.foods->isFood(id, a.in.playerHolds[0]) || a.in.foods->isFood(id, a.in.playerHolds[1]));
        if (!offered) {
            fleeFrom(a, a.in.player[0], a.in.player[2], a.distSq < 49.0 ? 1.33f : 0.8f);
            return true;
        }
    }
    // Fox.DefendTrustedTargetGoal (target priority 3, a NearestAttackableTargetGoal with a random interval of 10): a fox that trusts the player goes
    // for the creature that last struck the player, when it is within ten blocks and that blow is one it has not answered yet (the timestamp). It
    // starts with FOX_AGGRO, wakes up, and keeps at the creature until it is dead or more than 32 blocks off (the fox's follow range).
    if (id == "fox" && m.trustsPlayer) {
        if (m.defendFoe != 0) {
            Mob* foe = a.mobs.find(m.defendFoe);
            const double x = foe != nullptr ? foe->x - m.x : 0.0, z = foe != nullptr ? foe->z - m.z : 0.0;
            if (foe == nullptr || foe->dead() || x * x + z * z > 32.0 * 32.0) {
                m.defendFoe = 0;
            } else {
                strike(a, *foe, 2.0f);  // (the fox's ATTACK_DAMAGE 2)
                return true;
            }
        }
        if (a.mobs.playerHurtStamp() != m.defendStamp && a.randomInt(10) == 0) {
            const int attacker = a.mobs.playerHurtBy();
            Mob* foe = attacker != 0 ? a.mobs.find(attacker) : nullptr;
            if (foe != nullptr && !foe->dead() && foe != &m) {
                const double x = foe->x - m.x, z = foe->z - m.z;
                if (x * x + z * z <= 10.0 * 10.0) {
                    m.defendStamp = a.mobs.playerHurtStamp();
                    m.defendFoe = attacker;
                    m.foxSleeping = false;  // (Fox.wakeUp)
                    a.sound("entity.fox.aggro", 1.0f, 1.0f);
                    strike(a, *foe, 2.0f);
                    return true;
                }
            }
        }
    }
    // Rabbit, Fox and Ocelot.registerGoals' AvoidEntityGoals: from the player (unless they hold out its food), and from what preys on it.
    // (A killer bunny, the EVIL variant, has none of these: RabbitAvoidEntityGoal.canUse is false for it. It is the hostile copy of the rabbit.)
    if ((id == "rabbit" && m.species->kind != MobKind::Hostile) || id == "fox" || id == "ocelot") {
        // (Ocelot.registerGoals: its AvoidEntityGoal on Player is 16 blocks, at 0.8 and sprinting at 1.33; Cat's is the same.)
        const double wary = id == "rabbit" ? 8.0 : 16.0;
        // (A fox has no TemptGoal, so the food in a player's hand does not hold it back: only the rabbit and the ocelot have one.)
        const bool offered = id != "fox" && a.in.foods != nullptr && (a.in.foods->isFood(id, a.in.playerHolds[0]) || a.in.foods->isFood(id, a.in.playerHolds[1]));
        // Fox.registerGoals' AvoidEntityGoal on Player: not from a player it trusts (Fox.trusts).
        const bool trusted = id == "fox" && m.trustsPlayer;
        // Fox.AVOID_PLAYERS: a sneaking player (Entity.isDiscrete) does not scare it.
        const bool sneaking = id == "fox" && a.in.playerSneaking;
        // The walk and sprint speeds of each AvoidEntityGoal: Rabbit 2.2 and 2.2 (its player, wolf and monster goals alike), Fox 1.6 and 1.4,
        // Ocelot 0.8 and 1.33.
        const float walk = id == "rabbit" ? 2.2f : id == "fox" ? 1.6f : 0.8f;
        const float sprint = id == "rabbit" ? 2.2f : id == "fox" ? 1.4f : 1.33f;
        if (!m.tamed && !offered && !trusted && !sneaking && a.in.playerTargetable && a.distSq < wary * wary && a.canSeePlayer()) {
            fleeFrom(a, a.in.player[0], a.in.player[2], walk, sprint);
            return true;
        }
        // Fox.registerGoals: an AvoidEntityGoal on an untamed Wolf and on a PolarBear, eight blocks. Rabbit: a wolf at ten (not the ocelot's).
        const Mob* threat = nearestSeen(a, id == "fox" ? 8.0 : 10.0, [&](const Mob& o) {
            const std::string_view s = o.species->id;
            if (id == "fox") return (s == "wolf" && !o.tamed) || s == "polar_bear";
            return s == "wolf" && id != "ocelot";
        }, 3.0);
        // Rabbit.registerGoals: RabbitAvoidEntityGoal on a Monster within four blocks.
        if (threat == nullptr && id == "rabbit") threat = nearestSeen(a, 4.0, [](const Mob& o) { return o.species->kind == MobKind::Hostile; }, 3.0);
        if (threat != nullptr) {
            fleeFrom(a, threat->x, threat->z, walk, sprint);
            return true;
        }
    }
    // Wolf, Cat, Ocelot and Fox.registerGoals: what each hunts. Every wolf goes for skeletons; the hunting of animals is a wild one's.
    if (id == "wolf" || id == "cat" || id == "ocelot" || id == "fox") {
        if (!m.sitting && !m.baby() && m.target == 0 && m.love == 0) {
            const bool wolf = id == "wolf", fox = id == "fox", wild = !m.tamed;
            Mob* prey = nearest(a, 10.0, [&](const Mob& o) {
                const std::string_view s = o.species->id;
                // Turtle.BABY_ON_LAND_SELECTOR: a baby turtle out of the water is prey for a wild wolf, cat and ocelot (their turtle goals).
                const bool landTurtle = s == "turtle" && o.baby() && !o.inWater;
                if (wolf) return s == "skeleton" || s == "stray" || s == "wither_skeleton" || s == "bogged" || (wild && (s == "sheep" || s == "rabbit" || s == "fox" || landTurtle));
                if (fox) return s == "chicken" || s == "rabbit" || s == "cod" || s == "salmon" || s == "tropical_fish";
                // Cat.registerGoals hunts rabbits; Ocelot.registerGoals hunts chickens (and not rabbits).
                return wild && (id == "ocelot" ? s == "chicken" || landTurtle : s == "rabbit" || landTurtle);
            });
            if (prey != nullptr) {
                // A fox stalks and pounces on a chicken or a rabbit before it strikes (foxStalk); the rest is a chase and a bite.
                if (fox && (std::string_view(prey->species->id) == "chicken" || std::string_view(prey->species->id) == "rabbit") && foxStalk(a, *prey)) return true;
                // (the ATTACK_DAMAGE of each: wolf 4, fox 2, cat and ocelot 3, from their createAttributes)
                strike(a, *prey, wolf ? 4.0f : fox ? 2.0f : 3.0f);
                return true;
            }
        }
        if (id == "fox") {  // not hunting now: the crouch and the pounce are over
            m.foxCrouching = false;
            m.foxCrouch = 0.0f;
            m.foxPounce = 0;
        }
    }
    // PiglinAi: it keeps away from the rotting (zombified piglins and zoglins), and with no one else to fight goes for wither skeletons and hoglins.
    if (id == "piglin" || id == "piglin_brute") {
        if (const Mob* rot = nearest(a, 6.0, [](const Mob& o) { const std::string_view s = o.species->id; return s == "zombified_piglin" || s == "zoglin"; }); rot != nullptr && id == "piglin") {
            fleeFrom(a, rot->x, rot->z, 1.0f);
            return true;
        }
        if (m.target == 0 && !m.baby()) {
            const bool brute = id == "piglin_brute";
            if (Mob* foe = nearest(a, 12.0, [&](const Mob& o) { const std::string_view s = o.species->id; return s == "wither_skeleton" || (!brute && s == "hoglin"); })) {
                strike(a, *foe, m.species->attack);
                return true;
            }
        }
    }
    // PiglinAi.avoidRepellent (the idle activity, after the hunting of hoglins and the wither skeletons): a piglin with nothing to fight walks away
    // from a repellent it can see within eight blocks across and four up, eight blocks from it at the walk speed.
    // (The piglin repellents of the piglin_repellents tag: soul fire, a soul torch, lantern or wall torch, and a soul campfire only when lit.)
    if (id == "piglin" && m.target == 0) {
        std::array<int, 3> repellent{};
        const BlockRegistry& registry = blockRegistry();
        const auto soulLight = [&](Block b) {
            const std::string_view name = registry.type(b).name;
            return name == "soul_fire" || name == "soul_torch" || name == "soul_lantern" || name == "soul_wall_torch" ||
                   (name == "soul_campfire" && registry.get(b, "lit") == "true");
        };
        if (nearestBlock(a, m, repellent, soulLight)) {
            fleeFrom(a, repellent[0] + 0.5, repellent[2] + 0.5, 1.0f);
            return true;
        }
    }
    // HoglinAi (idle and fight): a hoglin with a repellent in reach (the hoglin_repellents tag: warped fungus, a nether portal, a respawn anchor) is
    // passive, so it does not attack, and it walks away from the block at the walk speed (BecomePassiveIfMemoryPresent, SetWalkTargetAwayFrom 8).
    // (The game keeps it passive for 200 ticks after it leaves the block; that pacifying is not kept here.)
    if (id == "hoglin") {
        std::array<int, 3> repellent{};
        const auto hoglinRepels = [](Block b) {
            const std::string_view name = blockRegistry().type(b).name;
            return name == "warped_fungus" || name == "potted_warped_fungus" || name == "nether_portal" || name == "respawn_anchor";
        };
        if (nearestBlock(a, m, repellent, hoglinRepels)) {
            m.target = 0;
            fleeFrom(a, repellent[0] + 0.5, repellent[2] + 0.5, 1.0f);
            return true;
        }
    }
    // EatBlockGoal (priority 5, any sheep): one tick in 500 (in 25 for a lamb; the game's 1000 and 50, halved by Goal.adjustedTickDelay) when there is grass
    // to eat, it stops and grazes for 20 ticks (40 halved). With two ticks left it eats (Sheep.ate). Its head dips for the client's own 40-tick count.
    if (id == "sheep") {
        if (m.eatGoalTick > 0) {
            --m.eatGoalTick;
            a.stop();
            if (m.eatGoalTick == 2) sheepEats(a, m);
            return true;
        }
        if (a.randomInt(m.baby() ? 25 : 500) == 0 && sheepHasGrass(a, m)) {
            m.eatGoalTick = 20;
            m.eatAnimTick = 40;
            a.stop();
            return true;
        }
    }
    if (id == "fox" && foxSleep(a)) return true;  // (Fox.SleepGoal, priority 7: above the berries, below the hunting and the flight)
    if (id == "fox" && foxEatBerries(a)) return true;  // (Fox.FoxEatBerriesGoal, priority 10: after the hunting, before the rest)
    // Enderman.registerGoals: with nothing else to do it goes for endermites.
    if (id == "enderman" && m.target == 0) {
        if (Mob* mite = nearest(a, 16.0, [](const Mob& o) { return std::string_view(o.species->id) == "endermite"; })) {
            strike(a, *mite, m.species->attack);
            return true;
        }
    }
    // Endermite.aiStep: two minutes and it is gone.
    if (id == "endermite" && !m.persistent && m.age > 2400) a.mobs.hurt(m.id, 1000.0f, m.x, m.z, 0.0f, false, true);
    if (id == "panda" && pandaGoals(a)) return true;
    if (id == "panda") pandaSneeze(a);
    return false;
}

}  // namespace falcon
