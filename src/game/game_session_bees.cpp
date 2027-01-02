// Bees and the hives they live in (Bee and its goals, BeehiveBlock, BeehiveBlockEntity).
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_tags.hpp"
#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace falcon {

namespace {

constexpr std::size_t kHiveRoom = 3;  // BeehiveBlockEntity.MAX_OCCUPANTS
constexpr int kStayEmptyTicks = 600, kStayNectarTicks = 2400;
constexpr int kPollinateTicks = 400;  // BeePollinateGoal
constexpr int kCropsPerNectar = 10;

bool isHiveName(const std::string& name) { return name == "beehive" || name == "bee_nest"; }

// The cell a hive's mouth opens on.
std::array<int, 3> hiveFront(const std::array<int, 3>& pos, std::string_view facing) {
    if (facing == "north") return {pos[0], pos[1], pos[2] - 1};
    if (facing == "south") return {pos[0], pos[1], pos[2] + 1};
    if (facing == "west") return {pos[0] - 1, pos[1], pos[2]};
    return {pos[0] + 1, pos[1], pos[2]};
}

}  // namespace

// CampfireBlock.isSmokeyPos: a lit campfire within five blocks under the hive keeps the bees calm.
bool GameSession::smokedFromBelow(const std::array<int, 3>& pos) const {
    for (int dy = 1; dy <= 5; ++dy) {
        const Block block = renderer_.level().block(pos[0], pos[1] - dy, pos[2]);
        const std::string& name = registry_->type(block).name;
        if (name.ends_with("campfire") && registry_->get(block, "lit") == "true") return true;
    }
    return false;
}

// BeehiveBlockEntity.emptyAllLivingFromHive and BeehiveBlock.angerNearbyBees.
void GameSession::releaseBees(const std::array<int, 3>& pos, bool angry) {
    if (remote_ || !mobSim_ || !registry_) return;
    const auto found = storages_.all().find(pos);
    if (found != storages_.all().end() && found->second->kind == StorageKind::Beehive) {
        std::vector<HiveBee> bees;
        bees.swap(found->second->bees);
        for (const HiveBee& bee : bees) {
            if (Mob* mob = mobSim_->spawn("bee", pos[0] + 0.5, pos[1] + 1.0, pos[2] + 0.5, true); mob != nullptr) {
                mob->nectar = bee.nectar;
                if (angry) mob->angry = 600;
            }
        }
    }
    if (!angry) return;
    std::vector<int> near;
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead() || std::string_view(m.species->id) != "bee") continue;
        if (std::abs(m.x - pos[0]) <= 8.0 && std::abs(m.y - pos[1]) <= 8.0 && std::abs(m.z - pos[2]) <= 8.0) near.push_back(m.id);
    }
    for (const int id : near) {
        if (Mob* m = mobSim_->find(id); m != nullptr && m->stateTicks == 0) m->angry = 600;
    }
}

void GameSession::tickBees() {
    if (remote_ || !mobSim_ || !registry_ || !blockTags_) return;
    const Level& level = renderer_.level();
    const bool stayIn = dayTime_ % 24000 >= 12000 || weather_.raining;  // (the bees_stay_in_hive environment attribute)

    // BeehiveBlockEntity.serverTick: those inside wait their time, then come out at the mouth with their honey.
    std::vector<std::pair<std::array<int, 3>, Block>> honeyed;
    for (auto& [pos, allocation] : storages_.all()) {
        BlockStorage& storage = *allocation;
        if (storage.kind != StorageKind::Beehive || storage.bees.empty() || !level.isLoaded(pos[0], pos[2])) continue;
        Block block = level.block(pos[0], pos[1], pos[2]);
        if (!isHiveName(registry_->type(block).name)) continue;
        const std::array<int, 3> mouth = hiveFront(pos, registry_->get(block, "facing"));
        const bool blocked = !collisionShapes().shape(level.block(mouth[0], mouth[1], mouth[2])).empty();
        bool changed = false;
        for (auto bee = storage.bees.begin(); bee != storage.bees.end();) {
            if (bee->ticks++ <= bee->minTicks || stayIn || blocked) {
                ++bee;
                continue;
            }
            Mob* mob = mobSim_->spawn("bee", mouth[0] + 0.5, mouth[1] + 0.2, mouth[2] + 0.5, true);
            if (mob == nullptr) break;
            mob->hive = pos;
            if (bee->nectar) {
                const int honey = std::atoi(std::string(registry_->get(block, "honey_level")).c_str());
                if (honey < 5) {
                    const int next = std::min(5, honey + (randomInt(100) == 0 ? 2 : 1));
                    block = registry_->with(block, "honey_level", std::to_string(next));
                    changed = true;
                }
            }
            const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            playWorldSound("block.beehive.exit", SoundSource::Blocks, 1.0f, 1.0f, &at);
            bee = storage.bees.erase(bee);
        }
        // BeehiveBlockEntity.serverTick: while it still holds bees, one tick in 200 it hums (block.beehive.work at the hive's centre, no lift).
        if (!storage.bees.empty() && randomFloat() < 0.005f) {
            const std::array<double, 3> hum = {pos[0] + 0.5, static_cast<double>(pos[1]), pos[2] + 0.5};
            playWorldSound("block.beehive.work", SoundSource::Blocks, 1.0f, 1.0f, &hum);
        }
        if (changed) honeyed.emplace_back(pos, block);
    }
    for (const auto& [pos, block] : honeyed) setBlock(pos[0], pos[1], pos[2], block);

    // The bees that are out: each has somewhere to be going.
    std::vector<int> ids;
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.dead() && std::string_view(m.species->id) == "bee") ids.push_back(m.id);
    }
    for (const int id : ids) {
        Mob* m = mobSim_->find(id);
        if (m == nullptr || m->stateTicks > 0 || m->angry > 0) continue;  // (a stung or an angry one minds neither flowers nor home)
        const auto steer = [m](double x, double y, double z) {
            m->flyTargetX = x;
            m->flyTargetY = y;
            m->flyTargetZ = z;
            m->flyTimer = 2;
        };
        if (m->hive) {
            const auto home = storages_.all().find(*m->hive);
            if (home == storages_.all().end() || home->second->kind != StorageKind::Beehive) m->hive.reset();
        }
        if (!m->hive && (gameTime_ + id) % 100 == 0) {  // BeeLocateHiveGoal: the nearest with room, within twenty blocks
            double best = 20.0 * 20.0;
            for (const auto& [pos, allocation] : storages_.all()) {
                if (allocation->kind != StorageKind::Beehive || allocation->bees.size() >= kHiveRoom) continue;
                const double dx = pos[0] + 0.5 - m->x, dy = pos[1] + 0.5 - m->y, dz = pos[2] + 0.5 - m->z;
                if (const double far = dx * dx + dy * dy + dz * dz; far < best) {
                    best = far;
                    m->hive = pos;
                }
            }
        }
        if ((m->nectar || stayIn) && m->hive) {  // BeeGoToHiveGoal and BeeEnterHiveGoal
            const std::array<int, 3> pos = *m->hive;
            const Block block = level.block(pos[0], pos[1], pos[2]);
            const std::array<int, 3> mouth = hiveFront(pos, registry_->get(block, "facing"));
            const double dx = mouth[0] + 0.5 - m->x, dy = mouth[1] + 0.3 - m->y, dz = mouth[2] + 0.5 - m->z;
            if (dx * dx + dy * dy + dz * dz < 1.5 * 1.5) {
                BlockStorage& home = storages_.ensure(pos, StorageKind::Beehive);
                if (home.bees.size() >= kHiveRoom) {
                    m->hive.reset();
                    continue;
                }
                home.bees.push_back(HiveBee{0, m->nectar ? kStayNectarTicks : kStayEmptyTicks, m->nectar});
                const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
                playWorldSound("block.beehive.enter", SoundSource::Blocks, 1.0f, 1.0f, &at);
                m->health = 0.0f;  // (gone into the hive, not dead of anything)
                m->deathTime = 100;
                continue;
            }
            steer(mouth[0] + 0.5, mouth[1] + 0.3, mouth[2] + 0.5);
            continue;
        }
        if (m->nectar) {  // BeeGrowCropGoal: what it flies over grows, ten times a load
            if (randomInt(3) == 0) particles_.spawnNamed("falling_nectar", m->x + (randomFloat() - 0.5) * 0.6, m->y, m->z + (randomFloat() - 0.5) * 0.6, 0.0, 0.0, 0.0);
            if (m->cropsGrown < kCropsPerNectar && randomInt(30) == 0) {
                const int x = static_cast<int>(std::floor(m->x)), z = static_cast<int>(std::floor(m->z));
                for (int down = 1; down <= 2; ++down) {
                    const int y = static_cast<int>(std::floor(m->y)) - down;
                    const Block crop = level.block(x, y, z);
                    if (registry_->isAir(crop) || !blockTags_->contains("#minecraft:bee_growables", static_cast<std::size_t>(registry_->state(crop).block))) continue;
                    const std::string_view age = registry_->get(crop, "age");
                    if (age.empty()) continue;
                    const int next = std::atoi(std::string(age).c_str()) + 1;
                    const Block grown = registry_->with(crop, "age", std::to_string(next));
                    if (grown == crop || registry_->get(grown, "age") != std::to_string(next)) continue;  // (ripe already)
                    setBlock(x, y, z, grown);
                    for (int i = 0; i < 15; ++i) particles_.spawnNamed("happy_villager", x + randomFloat(), y + randomFloat(), z + randomFloat(), 0.0, 0.0, 0.0);
                    ++m->cropsGrown;
                    break;
                }
            }
            continue;
        }
        // BeePollinateGoal: to a flower within five blocks, and four hundred ticks about it.
        if (!m->flower && (gameTime_ + id) % 200 == 0) {
            std::vector<std::array<int, 3>> flowers;
            const int cx = static_cast<int>(std::floor(m->x)), cy = static_cast<int>(std::floor(m->y)), cz = static_cast<int>(std::floor(m->z));
            for (int dy = -5; dy <= 5; ++dy) {
                for (int dz = -5; dz <= 5; ++dz) {
                    for (int dx = -5; dx <= 5; ++dx) {
                        const Block block = level.block(cx + dx, cy + dy, cz + dz);
                        if (!registry_->isAir(block) && blockTags_->contains("#minecraft:bee_attractive", static_cast<std::size_t>(registry_->state(block).block))) {
                            flowers.push_back({cx + dx, cy + dy, cz + dz});
                        }
                    }
                }
            }
            if (!flowers.empty()) m->flower = flowers[static_cast<std::size_t>(randomInt(static_cast<int>(flowers.size())))];
        }
        if (!m->flower) continue;
        const std::array<int, 3> at = *m->flower;
        const Block block = level.block(at[0], at[1], at[2]);
        if (registry_->isAir(block) || !blockTags_->contains("#minecraft:bee_attractive", static_cast<std::size_t>(registry_->state(block).block))) {
            m->flower.reset();
            m->pollinating = 0;
            continue;
        }
        // (it hovers, shifting a little from one side of the bloom to another)
        const double sway = std::sin(static_cast<double>(gameTime_ + id) * 0.15) * 0.3;
        steer(at[0] + 0.5 + sway, at[1] + 0.9, at[2] + 0.5 - sway);
        const double dx = at[0] + 0.5 - m->x, dy = at[1] + 0.9 - m->y, dz = at[2] + 0.5 - m->z;
        if (dx * dx + dy * dy + dz * dz > 1.0) continue;
        if (++m->pollinating % 55 == 0) {
            const std::array<double, 3> here = {m->x, m->y, m->z};
            playWorldSound("entity.bee.pollinate", SoundSource::Neutral, 1.0f, 1.0f, &here);
        }
        if (m->pollinating >= kPollinateTicks) {
            m->nectar = true;
            m->cropsGrown = 0;
            m->pollinating = 0;
            m->flower.reset();
        }
    }
}

}  // namespace falcon
