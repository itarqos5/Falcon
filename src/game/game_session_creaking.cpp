// Creaking hearts (CreakingHeartBlockEntity): a heart between two pale oak logs wakes at night and brings out a creaking that only lasts as
// long as the heart does. Falcon keeps no block entity for them: the chunks in reach are searched a few at a time.
#include <cmath>
#include <cstdlib>

#include "falcon/game/game_session.hpp"
#include "falcon/world/mob.hpp"

namespace falcon {
namespace {

bool paleLog(const BlockRegistry& registry, Block block, std::string_view axis) {
    const std::string_view name = registry.type(block).name;
    return (name == "pale_oak_log" || name == "pale_oak_wood" || name == "stripped_pale_oak_log" || name == "stripped_pale_oak_wood") && registry.get(block, "axis") == axis;
}

}  // namespace

// The creaking comes apart without a death (Creaking.tearDown).
void GameSession::tearDownCreaking(int mobId) {
    const Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr) return;
    // Creaking.tearDown: sendParticles of BLOCK_CRUMBLE from the middle of its box, spread over 30% of each side each way (a gaussian spread): 100 bits of
    // pale oak wood, then 10 of the creaking heart in its awake state (the two blocks of the body it is made of).
    const Aabb box = mob->box();
    const double cx = (box.minX + box.maxX) / 2.0, cy = (box.minY + box.maxY) / 2.0, cz = (box.minZ + box.maxZ) / 2.0;
    const double sx = (box.maxX - box.minX) * 0.3, sy = (box.maxY - box.minY) * 0.3, sz = (box.maxZ - box.minZ) * 0.3;
    const auto crumble = [&](const std::string& name, int count) {
        const auto block = registry_->find(name);
        if (!block) return;
        const int layer = static_cast<int>(models_.render(*block).particleLayer);
        for (int i = 0; i < count; ++i) particles_.spawnCrumbleBit(cx + gaussian() * sx, cy + gaussian() * sy, cz + gaussian() * sz, layer, 0xFFFFFFu);
    };
    crumble("pale_oak_wood", 100);
    if (const auto heart = registry_->find("creaking_heart")) {
        const auto awake = registry_->with(*heart, "creaking_heart_state", "awake");
        const int layer = static_cast<int>(models_.render(awake).particleLayer);
        for (int i = 0; i < 10; ++i) particles_.spawnCrumbleBit(cx + gaussian() * sx, cy + gaussian() * sy, cz + gaussian() * sz, layer, 0xFFFFFFu);
    }
    const std::array<double, 3> where = {mob->x, mob->y + 1.0, mob->z};
    playWorldSound("entity.creaking.death", SoundSource::Hostile, 1.0f, 1.0f, &where);
    mobSim_->remove([mobId](const Mob& m) { return m.id == mobId; });
}

// The player broke it: its creaking twitches and dies (creakingDeathEffects), and one that grew pays experience.
void GameSession::breakCreakingHeart(Block broken, int x, int y, int z, bool survival) {
    if (const auto found = creakingHearts_.find({x, y, z}); found != creakingHearts_.end()) {
        if (Mob* mob = mobSim_ ? mobSim_->find(found->second.mob) : nullptr; mob != nullptr) {
            mob->heartBound = false;
            const std::array<double, 3> where = {mob->x, mob->y + 1.0, mob->z};
            playWorldSound("entity.creaking.twitch", SoundSource::Hostile, 1.0f, 1.0f, &where);
            mobSim_->hurt(mob->id, 1000.0f, player_.x, player_.z, 0.0f, true, true);
        }
        creakingHearts_.erase(found);
    }
    if (survival && registry_->get(broken, "natural") == "true") xpOrbs().spawn(20 + static_cast<int>(randomFloat() * 5.0f), x + 0.5, y + 0.5, z + 0.5, 0.0, 0.0, 0.0);
}

void GameSession::tickCreakingHearts() {
    if (remote_ || !mobSim_ || !registry_) return;
    const Level& level = renderer_.level();
    const std::optional<int> heartBlock = registry_->findBlock("creaking_heart");
    if (!heartBlock) return;
    const auto isHeart = [&](Block b) { return static_cast<int>(registry_->state(b).block) == *heartBlock; };
    const auto cellOf = [](double v) { return static_cast<int>(std::floor(v)); };
    // Two of the 7 x 7 chunks about the player a tick: a heart only acts with a player within 32 blocks.
    for (int n = 0; n < 2; ++n) {
        const int k = static_cast<int>(creakingScan_++ % 49);
        const auto found = level.chunks().find(ChunkPos{chunkOf(cellOf(player_.x)) + k % 7 - 3, chunkOf(cellOf(player_.z)) + k / 7 - 3});
        if (found == level.chunks().end() || found->second == nullptr) continue;
        std::array<Block, kSectionVolume> decoded{};
        for (int sy = 0; sy < kSectionCount; ++sy) {
            const SectionPtr& section = found->second->sections[static_cast<std::size_t>(sy)];
            if (section == nullptr || section->isUniform()) continue;
            section->decode(decoded.data());
            for (int i = 0; i < kSectionVolume; ++i) {
                if (!isHeart(decoded[static_cast<std::size_t>(i)])) continue;
                creakingHearts_.try_emplace({found->first.x * 16 + (i & 15), kMinY + sy * 16 + (i >> 8), found->first.z * 16 + ((i >> 4) & 15)});
            }
        }
    }

    const long long time = dayTime_ % daycycle::kTicksPerDay;
    const bool night = dimension_ == 0 && time >= 12600 && time < 23401;  // (EnvironmentAttributes.CREAKING_ACTIVE)
    for (auto it = creakingHearts_.begin(); it != creakingHearts_.end();) {
        const auto& [x, y, z] = it->first;
        CreakingHeart& heart = it->second;
        if (!level.isLoaded(x, z)) {
            ++it;
            continue;
        }
        const Block block = level.block(x, y, z);
        if (!isHeart(block)) {
            tearDownCreaking(heart.mob);
            it = creakingHearts_.erase(it);
            continue;
        }
        const std::array<double, 3> centre = {x + 0.5, y + 0.5, z + 0.5};
        Mob* creaking = heart.mob != 0 ? mobSim_->find(heart.mob) : nullptr;
        if (creaking == nullptr || creaking->dead()) {
            heart.mob = 0;
            creaking = nullptr;
        }
        // CreakingHeartBlockEntity.emitParticles: `count` motes go from a point in the creaking's box to one in the heart's block (or back, when
        // towardsCreaking), each a TrailParticle of that way's colour, for 10 to 49 ticks. Sent with the override, so the spawn policy does not stop them.
        const auto emitTrails = [&](int count, bool towardsCreaking) {
            if (creaking == nullptr) return;
            const double half = static_cast<double>(creaking->width) / 2.0;
            for (int i = 0; i < count; ++i) {
                const double sx = creaking->x - half + static_cast<double>(randomFloat()) * 2.0 * half;
                const double sy = creaking->y + static_cast<double>(randomFloat()) * static_cast<double>(creaking->height);
                const double sz = creaking->z - half + static_cast<double>(randomFloat()) * 2.0 * half;
                const double dx = x + static_cast<double>(randomFloat()), dy = y + static_cast<double>(randomFloat()), dz = z + static_cast<double>(randomFloat());
                // (the heart's block is the destination; when the trail goes towards the creaking, the two swap places)
                const std::array<double, 3> from = towardsCreaking ? std::array<double, 3>{dx, dy, dz} : std::array<double, 3>{sx, sy, sz};
                const std::array<double, 3> to = towardsCreaking ? std::array<double, 3>{sx, sy, sz} : std::array<double, 3>{dx, dy, dz};
                ParticleOptions trail;
                // 16545810 (0xFC7812) towards the creaking, 6250335 (0x5F5F5F) away from it.
                trail.colour = towardsCreaking ? std::array<float, 3>{252.0f / 255.0f, 120.0f / 255.0f, 18.0f / 255.0f} : std::array<float, 3>{95.0f / 255.0f, 95.0f / 255.0f, 95.0f / 255.0f};
                trail.target = to;
                trail.duration = randomInt(40) + 10;
                particles_.spawnWithOptions("trail", from[0], from[1], from[2], 0.0, 0.0, 0.0, trail, true);
            }
        };
        // creakingHurt: a blow on the creaking is heard from the heart, which weeps resin onto its tree.
        if (creaking != nullptr && creaking->heartHurt) {
            creaking->heartHurt = false;
            if (heart.emitter <= 0) {
                emitTrails(20, false);
                heart.emitter = 100;
                if (registry_->get(block, "creaking_heart_state") == "awake") {
                    for (int i = 0, clumps = 2 + static_cast<int>(randomFloat() * 2.0f); i < clumps; ++i) spreadResin(x, y, z);
                }
            }
        }
        if (heart.emitter > 50) {  // (serverTick: one mote each way while the blow is fresh)
            emitTrails(1, true);
            emitTrails(1, false);
        }
        if (heart.emitter > 0 && heart.emitter-- % 10 == 0) {
            playWorldSound("block.creaking_heart.hurt", SoundSource::Blocks, static_cast<float>(heart.emitter) / 200.0f + 0.5f, 1.0f, &centre);
        }
        // computeAnalogOutputSignal, every tick: 15 beside the heart, one less each 32/15 blocks the creaking is from its bottom centre, 0 with none.
        int signal = 0;
        if (creaking != nullptr) {
            const double dx = creaking->x - (x + 0.5), dy = creaking->y - y, dz = creaking->z - (z + 0.5);
            signal = 15 - static_cast<int>(std::floor(std::min(std::sqrt(dx * dx + dy * dy + dz * dz), 32.0) / 32.0 * 15.0));
        }
        if (signal != heart.signal) {
            heart.signal = signal;
            if (redstone_) redstone_->blockChanged(x, y, z);
        }
        if (heart.ticker-- > 0) {
            ++it;
            continue;
        }
        heart.ticker = 20 + static_cast<int>(randomFloat() * 5.0f);
        const std::string_view axis = registry_->get(block, "axis");
        const int ax = axis == "x", ay = axis == "y", az = axis == "z";
        const bool logs = paleLog(*registry_, level.block(x + ax, y + ay, z + az), axis) && paleLog(*registry_, level.block(x - ax, y - ay, z - az), axis);
        const std::string_view state = !logs && creaking == nullptr ? "uprooted" : night ? "awake" : "dormant";
        if (registry_->get(block, "creaking_heart_state") != state) setBlock(x, y, z, registry_->with(block, "creaking_heart_state", state));
        if (creaking != nullptr) {
            const double dx = creaking->x - centre[0], dy = creaking->y - y, dz = creaking->z - centre[2];
            if ((!night && creaking->customName.empty()) || dx * dx + dy * dy + dz * dz > 34.0 * 34.0) {
                tearDownCreaking(heart.mob);
                heart.mob = 0;
            }
        } else if (state == "awake" && difficulty_ > 0 && info_.gameType != 3 && gameRuleOn("spawn_monsters")) {
            const double px = player_.x - x, py = player_.y - y, pz = player_.z - z;
            if (px * px + py * py + pz * pz <= 32.0 * 32.0) heart.mob = spawnCreaking(x, y, z);
        }
        ++it;
    }
    // A creaking whose heart no longer claims it is torn down.
    std::vector<int> orphans;
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.heartBound || m.dead()) continue;
        const auto found = creakingHearts_.find(m.heartPos);
        if (found == creakingHearts_.end() || found->second.mob != m.id) orphans.push_back(m.id);
    }
    for (const int id : orphans) tearDownCreaking(id);
}

// SpawnUtil.trySpawnMob, ON_TOP_OF_COLLIDER_NO_LEAVES: five tries within 16 across and 8 up or down. 0 when none found room.
int GameSession::spawnCreaking(int x, int y, int z) {
    const Level& level = renderer_.level();
    for (int attempt = 0; attempt < 5; ++attempt) {
        const int sx = x + static_cast<int>(randomFloat() * 33.0f) - 16, sz = z + static_cast<int>(randomFloat() * 33.0f) - 16;
        if (!level.isLoaded(sx, sz)) continue;
        for (int sy = y + 8; sy >= y - 8; --sy) {
            const Block below = level.block(sx, sy - 1, sz);
            if (!mobBlocks(below) || registry_->type(below).name.ends_with("_leaves")) continue;
            if (mobBlocks(level.block(sx, sy, sz)) || mobBlocks(level.block(sx, sy + 1, sz)) || mobBlocks(level.block(sx, sy + 2, sz))) continue;
            Mob* made = mobSim_->spawn("creaking", sx + 0.5, sy, sz + 0.5, /*persistent=*/true);
            if (made == nullptr) return 0;
            made->heartBound = true;
            made->heartPos = {x, y, z};
            const std::array<double, 3> at = {sx + 0.5, sy + 1.0, sz + 0.5};
            const std::array<double, 3> centre = {x + 0.5, y + 0.5, z + 0.5};
            playWorldSound("entity.creaking.spawn", SoundSource::Hostile, 1.0f, 1.0f, &at);
            playWorldSound("block.creaking_heart.spawn", SoundSource::Blocks, 1.0f, 1.0f, &centre);
            return made->id;
        }
    }
    return 0;
}

// spreadResin: a clump on a free face of a pale oak log within two logs of the heart.
void GameSession::spreadResin(int x, int y, int z) {
    static constexpr int kSides[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    static constexpr const char* kFaceBack[6] = {"west", "east", "down", "up", "north", "south"};  // the face of the clump that is against the log
    const Level& level = renderer_.level();
    const auto clump = registry_->find("resin_clump");
    if (!clump) return;
    const auto isLog = [&](Block b) {
        const std::string_view name = registry_->type(b).name;
        return name.find("pale_oak_log") != std::string_view::npos || name.find("pale_oak_wood") != std::string_view::npos;
    };
    std::vector<std::array<int, 3>> logs{{x, y, z}};
    std::size_t from = 0;
    for (int depth = 0; depth < 2; ++depth) {
        for (const std::size_t to = logs.size(); from < to; ++from) {
            const std::array<int, 3> at = logs[from];
            for (const auto& side : kSides) {
                const std::array<int, 3> next{at[0] + side[0], at[1] + side[1], at[2] + side[2]};
                if (logs.size() < 64 && isLog(level.block(next[0], next[1], next[2]))) logs.push_back(next);
            }
        }
    }
    struct Spot {
        std::array<int, 3> at;
        int side;
    };
    std::vector<Spot> spots;
    for (std::size_t i = 1; i < logs.size(); ++i) {
        for (int s = 0; s < 6; ++s) {
            const std::array<int, 3> at{logs[i][0] + kSides[s][0], logs[i][1] + kSides[s][1], logs[i][2] + kSides[s][2]};
            const Block there = level.block(at[0], at[1], at[2]);
            const bool water = registry_->type(there).name == "water" && registry_->get(there, "level") == "0";
            if (registry_->isAir(there) || water || (registry_->type(there).name == "resin_clump" && registry_->get(there, kFaceBack[s]) != "true")) spots.push_back({at, s});
        }
    }
    if (spots.empty()) return;
    const Spot& spot = spots[std::min(spots.size() - 1, static_cast<std::size_t>(randomFloat() * static_cast<float>(spots.size())))];
    const Block there = level.block(spot.at[0], spot.at[1], spot.at[2]);
    Block made = registry_->type(there).name == "resin_clump" ? there : *clump;
    if (registry_->type(there).name == "water") made = registry_->with(made, "waterlogged", "true");
    setBlock(spot.at[0], spot.at[1], spot.at[2], registry_->with(made, kFaceBack[spot.side], "true"));
    const std::array<double, 3> where = {spot.at[0] + 0.5, spot.at[1] + 0.5, spot.at[2] + 0.5};
    playWorldSound("block.resin.place", SoundSource::Blocks, 1.0f, 1.0f, &where);
}

}  // namespace falcon
