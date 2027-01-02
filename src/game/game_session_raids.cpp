// Village raids (Raid, Raids, BadOmenMobEffect, RaidOmenMobEffect): bad omen carried into a village becomes raid omen, and when
// that runs out the waves of raiders come for it. One raid at a time, which is not saved with the world.
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {

constexpr int kRaidOmenTicks = 600;
constexpr int kRaidWaveCooldown = 300;  // DEFAULT_PRE_RAID_TICKS
constexpr int kRaidTimeout = 48000;
constexpr int kRaidCelebration = 600;
constexpr double kRaidRadius = 112.0;   // RAID_REMOVAL_THRESHOLD_SQR
constexpr const char* kRaidBar = "falcon:raid";

// Raid.RaiderType: how many of each come in each wave, before the difficulty's extras.
struct RaiderKind {
    const char* species;
    int perWave[8];
};
constexpr RaiderKind kRaiderKinds[] = {{"vindicator", {0, 0, 2, 0, 1, 4, 2, 5}},
                                       {"evoker", {0, 0, 0, 0, 0, 1, 1, 2}},
                                       {"pillager", {0, 4, 3, 3, 4, 4, 4, 2}},
                                       {"witch", {0, 0, 0, 0, 3, 0, 0, 1}},
                                       {"ravager", {0, 0, 0, 1, 0, 1, 0, 2}}};

int raidGroups(int difficulty) { return difficulty <= 0 ? 0 : difficulty == 1 ? 3 : difficulty == 2 ? 5 : 7; }

}  // namespace

// ServerLevel.isVillage, as far as Falcon can tell one: there are villagers about. Their middle is where a raid goes.
bool GameSession::villageMiddle(double x, double y, double z, double range, std::array<int, 3>& middle) const {
    if (!mobSim_) return false;
    double sx = 0.0, sy = 0.0, sz = 0.0;
    int count = 0;
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead() || std::string_view(m.species->id) != "villager") continue;
        const double dx = m.x - x, dy = m.y - y, dz = m.z - z;
        if (dx * dx + dy * dy + dz * dz > range * range) continue;
        sx += m.x;
        sy += m.y;
        sz += m.z;
        ++count;
    }
    if (count == 0) return false;
    middle = {static_cast<int>(std::floor(sx / count)), static_cast<int>(std::floor(sy / count)), static_cast<int>(std::floor(sz / count))};
    return true;
}

// Raid.findRandomSpawnPos: on a ring about the village, far off while there is time and closer as the wave comes due.
bool GameSession::raidSpawnPos(int cooldownTicks, int tries, std::array<int, 3>& out) {
    const float howFar = 0.22f * static_cast<float>(cooldownTicks / 20) - 0.24f;
    const float start = randomFloat() * 6.2831855f;
    const Level& level = renderer_.level();
    for (int i = 0; i < tries; ++i) {
        const float angle = start + 3.14159265f * static_cast<float>(i) / 8.0f;
        const int x = raid_->center[0] + static_cast<int>(std::floor(std::cos(angle) * 32.0f * howFar)) + randomInt(3) * static_cast<int>(std::floor(howFar));
        const int z = raid_->center[2] + static_cast<int>(std::floor(std::sin(angle) * 32.0f * howFar)) + randomInt(3) * static_cast<int>(std::floor(howFar));
        if (!level.isLoaded(x, z)) continue;
        for (int y = std::min(kMaxY - 3, raid_->center[1] + 96); y > std::max(kMinY + 1, raid_->center[1] - 96); --y) {
            if (collisionShapes().shape(level.block(x, y - 1, z)).empty()) continue;
            if (!collisionShapes().shape(level.block(x, y, z)).empty() || !collisionShapes().shape(level.block(x, y + 1, z)).empty()) break;
            out = {x, y, z};
            return true;
        }
    }
    return false;
}

// Raid.spawnGroup: the wave's raiders, the first who can bear the banner leading it, ravagers ridden in the late waves.
void GameSession::spawnRaidWave(const std::array<int, 3>& at) {
    Raid& raid = *raid_;
    const int wave = raid.wavesSpawned + 1;
    const bool bonus = raid.omenLevel > 1 && raid.wavesSpawned == raid.waves;
    bool led = false;
    raid.totalHealth = 0.0f;
    const auto join = [&](const char* species) -> int {
        Mob* mob = mobSim_->spawn(species, at[0] + 0.5, at[1], at[2] + 0.5, true);
        if (mob == nullptr) return 0;
        mob->raidWave = wave;
        mob->raidHome = raid.center;
        // (Raider.canBeLeader: the witch and the ravager carry no banner)
        if (!led && std::string_view(species) != "witch" && std::string_view(species) != "ravager") {
            led = true;
            mobSim_->makeCaptain(*mob);
        }
        raid.totalHealth += mob->health;
        raid.raiders.push_back(mob->id);
        return mob->id;
    };
    for (const RaiderKind& kind : kRaiderKinds) {
        const std::string_view species = kind.species;
        int count = kind.perWave[bonus ? raid.waves : wave];
        int extra = 0;
        if (species == "vindicator" || species == "pillager") extra = difficulty_ == 1 ? randomInt(2) : difficulty_ == 2 ? 1 : 2;
        else if (species == "witch") extra = difficulty_ > 1 && wave > 2 && wave != 4 ? 1 : 0;
        else if (species == "ravager") extra = difficulty_ > 1 && bonus ? 1 : 0;
        if (extra > 0) count += randomInt(extra + 1);
        int ravagers = 0;
        for (int i = 0; i < count; ++i) {
            const int id = join(kind.species);
            if (id == 0) break;
            if (species != "ravager") continue;
            const char* rider = nullptr;
            if (wave == raidGroups(2)) rider = "pillager";
            else if (wave >= raidGroups(3)) rider = ravagers == 0 ? "evoker" : "vindicator";
            ++ravagers;
            if (rider == nullptr) continue;
            if (const int riding = join(rider); riding != 0) {
                if (Mob* m = mobSim_->find(riding); m != nullptr) m->vehicle = id;
            }
        }
    }
    raid.spawnPos.reset();
    ++raid.wavesSpawned;
    const std::array<double, 3> where{player_.x + (at[0] - player_.x) * 0.2, player_.y, player_.z + (at[2] - player_.z) * 0.2};
    playWorldSound("event.raid.horn", SoundSource::Neutral, 64.0f, 1.0f, &where);
}

void GameSession::tickRaid() {
    if (remote_ || !mobSim_) return;
    const bool plays = survivalBars() && vitals_.health > 0.0f;
    // BadOmenMobEffect: in a village, bad omen turns into raid omen.
    if (plays && difficulty_ != 0 && dimension_ == 0 && gameTime_ % 20 == 0 && !raid_ && hasEffect("bad_omen")) {
        std::array<int, 3> middle{};
        if (villageMiddle(player_.x, player_.y, player_.z, 48.0, middle)) {
            raidOmenLevel_ = effectAmplifier("bad_omen") + 1;
            removeEffect("bad_omen");
            addEffect("raid_omen", kRaidOmenTicks, raidOmenLevel_ - 1, true);
            raidOmenPos_ = std::array<int, 3>{static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z))};
            raidOmenEnds_ = gameTime_ + kRaidOmenTicks;
        }
    }
    // RaidOmenMobEffect: when it runs out the raid begins where it was taken on; milk calls it off.
    if (raidOmenPos_ && !hasEffect("raid_omen")) {
        std::array<int, 3> middle{};
        // RaidOmenMobEffect -> Raids.createOrExtendRaid returns null while the raids rule is off.
        if (gameTime_ >= raidOmenEnds_ - 2 && difficulty_ != 0 && !raid_ && gameRuleOn("raids") &&
            villageMiddle((*raidOmenPos_)[0], (*raidOmenPos_)[1], (*raidOmenPos_)[2], 64.0, middle)) {
            Raid raid;
            raid.center = middle;
            raid.dimension = dimension_;
            raid.omenLevel = std::min(raidOmenLevel_, 5);
            raid.waves = raidGroups(difficulty_);
            raid.cooldown = kRaidWaveCooldown;
            raid_ = std::move(raid);
            addStat("custom/raid_trigger");
        }
        raidOmenPos_.reset();
    }
    if (!raid_ || raid_->dimension != dimension_) return;
    Raid& raid = *raid_;
    const auto stop = [this] {
        overlays().bossBars().remove(kRaidBar);
        raid_.reset();
    };
    // Raids.tick: with the raids rule off, a raid in progress is stopped at once.
    if (!gameRuleOn("raids")) {
        stop();
        return;
    }
    const auto bar = [&](std::string name, float progress) {
        BossBar drawn;
        drawn.id = kRaidBar;
        drawn.name = plainStyledText(name);
        drawn.progress = std::clamp(progress, 0.0f, 1.0f);
        drawn.color = BossBarColor::Red;
        drawn.style = BossBarStyle::Notched10;
        overlays().bossBars().add(std::move(drawn));
    };
    if (difficulty_ == 0) return stop();
    if (raid.status != 0) {  // over: the result stays on the bar for half a minute
        if (++raid.celebration >= kRaidCelebration) return stop();
        if (raid.celebration % 20 == 0) {
            bar(services_.language.get(raid.status == 1 ? "event.minecraft.raid.victory.full" : "event.minecraft.raid.defeat.full"), raid.status == 1 ? 0.0f : 1.0f);
        }
        return;
    }
    if (!renderer_.level().isLoaded(raid.center[0], raid.center[2])) {
        overlays().bossBars().remove(kRaidBar);
        return;
    }
    std::array<int, 3> middle{};
    if (!villageMiddle(raid.center[0], raid.center[1], raid.center[2], 96.0, middle)) {
        if (raid.wavesSpawned == 0) return stop();
        raid.status = 2;
        return;
    }
    if (++raid.ticks >= kRaidTimeout) return stop();

    // The raiders still standing, and their health between them.
    float health = 0.0f;
    raid.raiders.erase(std::remove_if(raid.raiders.begin(), raid.raiders.end(),
                                      [&](int id) {
                                          const Mob* m = mobSim_->find(id);
                                          if (m == nullptr || m->dead()) return true;
                                          const double dx = m->x - raid.center[0], dz = m->z - raid.center[2];
                                          if (dx * dx + dz * dz >= kRaidRadius * kRaidRadius) return true;
                                          health += m->health;
                                          return false;
                                      }),
                       raid.raiders.end());
    const int alive = static_cast<int>(raid.raiders.size());
    const bool bonusWave = raid.omenLevel > 1;
    const bool more = bonusWave ? raid.wavesSpawned <= raid.waves : raid.wavesSpawned < raid.waves;
    const std::string title = services_.language.get("event.minecraft.raid");

    if (alive == 0 && more) {
        if (raid.cooldown <= 0) {
            if (raid.cooldown == 0 && raid.wavesSpawned > 0) {
                raid.cooldown = kRaidWaveCooldown;
                return;
            }
        } else {
            std::array<int, 3> at{};
            if (!raid.spawnPos && raid.cooldown % 5 == 0 && raidSpawnPos(raid.cooldown, 8, at)) raid.spawnPos = at;
            --raid.cooldown;
            bar(title, static_cast<float>(kRaidWaveCooldown - raid.cooldown) / static_cast<float>(kRaidWaveCooldown));
        }
    }
    if (raid.cooldown == 0 && alive == 0 && (raid.wavesSpawned < raid.waves || (bonusWave && raid.wavesSpawned == raid.waves))) {
        std::array<int, 3> at{};
        if (raid.spawnPos) {
            spawnRaidWave(*raid.spawnPos);
        } else if (raidSpawnPos(0, 20, at)) {
            spawnRaidWave(at);
        } else if (++raid.failures > 5) {
            return stop();
        }
        return;
    }
    if (alive > 0) {
        std::string name = title;
        if (alive <= 2) {
            std::string remaining = services_.language.get("event.minecraft.raid.raiders_remaining");
            if (const std::size_t at = remaining.find("%s"); at != std::string::npos) remaining.replace(at, 2, std::to_string(alive));
            name += " - " + remaining;
        }
        bar(std::move(name), raid.totalHealth > 0.0f ? health / raid.totalHealth : 0.0f);
    }
    if (raid.wavesSpawned > 0 && !more && alive == 0 && ++raid.postTicks >= 40) {
        raid.status = 1;
        if (plays) {
            addEffect("hero_of_the_village", 48000, raid.omenLevel - 1, true);
            addStat("custom/raid_win");
            advancementEvent("hero_of_the_village");
        }
    }
}

}  // namespace falcon
