#include "game_session_internal.hpp"
#include "falcon/util/log.hpp"

#include <cmath>
#include <string>

namespace falcon {

namespace {

bool isSpawnerBlock(const BlockRegistry& registry, Block b) { return registry.type(b).name == "spawner"; }

std::uint32_t hashPos(int x, int y, int z) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x9E3779B1u;
    h ^= static_cast<std::uint32_t>(y) * 0x85EBCA77u;
    h ^= static_cast<std::uint32_t>(z) * 0xC2B2AE3Du;
    h ^= h >> 15;
    return h;
}

}  // namespace

std::string GameSession::defaultSpawnerMob(int x, int y, int z) const {
    if (dimension_ == 1) return "blaze";  // (a fortress's blaze spawner; the Nether has no other natural spawner)
    if (dimension_ == 2) return "endermite";
    // A spawner's mob is the building's own (the game writes it in the block entity): the stronghold's rooms hold
    // silverfish, a mineshaft's cave spiders, and a dungeon's zombie, skeleton or spider is the random one. The
    // structure blocks around it are the clue here, since the chunk's decoration does not carry block entities.
    const Level& level = renderer_.level();
    bool stronghold = false, mineshaft = false;
    for (int dy = -3; dy <= 3 && !(stronghold && mineshaft); ++dy) {
        for (int dz = -4; dz <= 4 && !(stronghold && mineshaft); ++dz) {
            for (int dx = -4; dx <= 4; ++dx) {
                const Block block = level.block(x + dx, y + dy, z + dz);
                if (registry_->isAir(block)) continue;
                const std::string& name = registry_->type(registry_->state(block).block).name;
                if (name.find("stone_bricks") != std::string::npos || name == "iron_bars") {
                    stronghold = true;
                    break;
                }
                if (name == "oak_planks" || name == "oak_fence" || name == "rail" || name == "powered_rail" || name == "detector_rail") mineshaft = true;
            }
        }
    }
    if (stronghold) return "silverfish";
    if (mineshaft || (y < -8 && (hashPos(x, y, z) & 3u) == 0)) return "cave_spider";
    static constexpr const char* kOverworld[] = {"zombie", "skeleton", "spider"};
    return kOverworld[hashPos(x, y, z) % 3];
}

// BaseSpawner: the monster spawner block. Its state lives in the block storages (BlockStorage::spawner), so it is saved
// with the world like a chest's contents. A spawner block that the player has not touched (a fortress's blaze spawner,
// a dungeon's, a stronghold's) gets its mob the first time its chunk is searched for spawners.
// BaseSpawner.clientTick: smoke and flame about the cage while someone is within sixteen blocks.
void GameSession::tickSpawnerFlames() {
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Spawner) continue;
        const double dx = pos[0] + 0.5 - player_.x, dy = pos[1] + 0.5 - player_.y, dz = pos[2] + 0.5 - player_.z;
        if (dx * dx + dy * dy + dz * dz > 256.0 || !registry_ || registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name != "spawner") continue;
        const double x = pos[0] + randomFloat(), y = pos[1] + randomFloat(), z = pos[2] + randomFloat();
        particles_.spawnNamed("smoke", x, y, z, 0.0, 0.0, 0.0);
        particles_.spawnNamed("flame", x, y, z, 0.0, 0.0, 0.0);
    }
}

// SpawnerRenderer: the mob of a spawner, turning inside its block. submitEntityInSpawner places it at the block's origin, turns it about Y by
// 10 times the spin, sinks it by a fifth, tips it back 30 degrees and scales it (0.53125, or that over its biggest box side when it is bigger
// than a block). The transform is (scale * Ry * Rx) with the translation (0.5, 0.4, 0.5) + Ry * (0, -0.2, 0), handed to the mob as its outside.
void GameSession::renderSpawnerMobs(const std::array<double, 3>& camPos) {
    if (remote_ || !mobs_ || storages_.size() == 0) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    const std::array<float, 2> envFog = renderer_.envFog();
    const double partial = partialTick_;
    for (const auto& [pos, storage] : storages_.all()) {
        const bool trial = storage->kind == StorageKind::TrialSpawner;
        if (!trial && storage->kind != StorageKind::Spawner) continue;
        if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        const Block spawnerBlock = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(spawnerBlock).name != (trial ? "trial_spawner" : "spawner")) continue;
        // A spawner's own mob, or a trial spawner's display mob while it spins (TrialSpawnerRenderer.extractSpawnerData, submitted the same way).
        std::string mob;
        double oSpin = 0.0, spin = 0.0;
        if (trial) {
            const std::string_view state = registry_->get(spawnerBlock, "trial_spawner_state");
            if (state != "waiting_for_players" && state != "active") continue;  // (TrialSpawnerState.hasSpinningMob)
            mob = trialDisplayMob(dataRoot_, storage->trial, registry_->get(spawnerBlock, "ominous") == "true", hashPos(pos[0], pos[1], pos[2]));
            oSpin = storage->trial.oSpin;
            spin = storage->trial.spin;
        } else {
            if (storage->spawner.mob.empty()) continue;
            mob = storage->spawner.mob;
            oSpin = storage->spawner.oSpin;
            spin = storage->spawner.spin;
        }
        if (mob.empty()) continue;
        const double dx = pos[0] + 0.5 - camPos[0], dy = pos[1] + 0.5 - camPos[1], dz = pos[2] + 0.5 - camPos[2];
        if (dx * dx + dy * dy + dz * dz > 64.0 * 64.0) continue;  // (BlockEntityRenderer.getViewDistance)
        float width = 0.6f, height = 1.8f;
        if (!MobRenderer::sizeOf(mob, width, height)) continue;
        float scale = 0.53125f;
        if (const float biggest = std::max(width, height); biggest > 1.0f) scale /= biggest;
        const double turn = (oSpin + (spin - oSpin) * partial) * 10.0 * 3.14159265358979 / 180.0;  // Mth.lerp * 10, in radians
        const double tilt = -30.0 * 3.14159265358979 / 180.0;
        const double cy = std::cos(turn), sy = std::sin(turn), cx = std::cos(tilt), sx = std::sin(tilt);
        // Ry * Rx (Falcon's rotY and rotX), then the scale over the rotation, then the translation.
        const double ry[3][3] = {{cy, 0, sy}, {0, 1, 0}, {-sy, 0, cy}};
        const double rx[3][3] = {{1, 0, 0}, {0, cx, -sx}, {0, sx, cx}};
        double m[3][3] = {};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                for (int k = 0; k < 3; ++k) m[r][c] += ry[r][k] * rx[k][c];
                m[r][c] *= scale;
            }
        }
        // (0.5, 0.4, 0.5) plus Ry * (0, -0.2, 0): the middle column of Ry is (0, 1, 0), so the sink is the same whatever the turn
        const double tx = 0.5, ty = 0.4 - 0.2, tz = 0.5;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(pos[0], pos[1], pos[2], sky, block);
        MobPose pose;
        pose.position = {static_cast<double>(pos[0]), static_cast<double>(pos[1]), static_cast<double>(pos[2])};
        pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
        pose.skyLight = sky;
        pose.blockLight = block;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) pose.outside[static_cast<std::size_t>(r * 4 + c)] = m[r][c];
        }
        pose.outside[3] = tx;
        pose.outside[7] = ty;
        pose.outside[11] = tz;
        mobs_->render(viewProj, camPos, mob, pose, fogColor, fogRange, envFog);
    }
}

void GameSession::tickSpawners() {
    tickSpawnerFlames();
    if (remote_ || !mobSim_ || !registry_) return;
    const Level& level = renderer_.level();
    const Block spawnerState = registry_->parse("spawner").value_or(Block::Air);
    if (spawnerState == Block::Air) return;
    const std::uint16_t spawnerBlock = registry_->state(spawnerState).block;
    // (the trial chambers' two blocks are found by the same walk)
    const std::uint16_t trialBlock = registry_->state(registry_->parse("trial_spawner").value_or(Block::Air)).block;
    const std::uint16_t vaultBlock = registry_->state(registry_->parse("vault").value_or(Block::Air)).block;
    const std::uint16_t nestBlock = registry_->state(registry_->parse("bee_nest").value_or(Block::Air)).block;
    // Search newly loaded chunks a few at a time. Only the heights where structures put spawners are walked.
    if (gameTime_ % 10 == 0) {
        const int pcx = chunkOf(static_cast<int>(std::floor(player_.x))), pcz = chunkOf(static_cast<int>(std::floor(player_.z)));
        const int reach = std::max(2, renderDistance() + 1);
        int scanned = 0;
        for (const auto& [cp, chunk] : level.chunks()) {
            if (scanned >= 8) break;
            if (chunk == nullptr) continue;
            if (std::abs(cp.x - pcx) > reach || std::abs(cp.z - pcz) > reach) continue;
            if (!spawnerScanned_.insert(cp).second) continue;
            ++scanned;
            const int sy0 = dimension_ == 1 ? 4 : (dimension_ == 2 ? 6 : 0);
            const int sy1 = dimension_ == 2 ? 11 : 11;
            std::array<Block, kSectionVolume> decoded{};
            for (int sy = sy0; sy <= sy1; ++sy) {
                const SectionPtr& sec = chunk->sections[static_cast<std::size_t>(sy)];
                if (sec == nullptr || sec->isUniform()) continue;
                sec->decode(decoded.data());
                for (int idx = 0; idx < kSectionVolume; ++idx) {
                    const std::uint16_t found = registry_->state(decoded[static_cast<std::size_t>(idx)]).block;
                    if (found != spawnerBlock && found != trialBlock && found != vaultBlock && found != nestBlock) continue;
                    const int lx = idx & 15, lz = (idx >> 4) & 15, ly = idx >> 8;
                    const std::array<int, 3> pos{cp.x * 16 + lx, kMinY + sy * 16 + ly, cp.z * 16 + lz};
                    // BeehiveDecorator: a nest the world grew has two or three bees in it (one already seen keeps what it has).
                    if (found == nestBlock) {
                        if (storages_.find(pos) != nullptr) continue;
                        BlockStorage& nest = storages_.ensure(pos, StorageKind::Beehive);
                        for (int bee = 2 + randomInt(2); bee > 0; --bee) nest.bees.push_back({randomInt(599), 600, false});
                        continue;
                    }
                    if (found != spawnerBlock) {
                        storages_.ensure(pos, found == trialBlock ? StorageKind::TrialSpawner : StorageKind::Vault);
                        continue;
                    }
                    BlockStorage& storage = storages_.ensure(pos, StorageKind::Spawner);
                    if (storage.spawner.mob.empty()) storage.spawner.mob = defaultSpawnerMob(pos[0], pos[1], pos[2]);
                }
            }
        }
    }
    // BaseSpawner.clientTick: the display mob turns a little every tick, faster the nearer the next spawn (spin + 1000 / (delay + 200), mod 360).
    // It runs whatever the game rule says, as the client's tick does.
    for (auto& [pos, allocation] : storages_.all()) {
        BlockStorage& storage = *allocation;
        if (storage.kind != StorageKind::Spawner || !level.isLoaded(pos[0], pos[2])) continue;
        if (!isSpawnerBlock(*registry_, level.block(pos[0], pos[1], pos[2]))) continue;
        SpawnerState& sp = storage.spawner;
        sp.oSpin = sp.spin;
        sp.spin = std::fmod(sp.spin + 1000.0 / (static_cast<double>(sp.delay) + 200.0), 360.0);
    }
    if (!gameRuleOn("spawner_blocks_work") || storages_.size() == 0) return;
    for (auto& [pos, allocation] : storages_.all()) {
        BlockStorage& storage = *allocation;
        if (storage.kind != StorageKind::Spawner) continue;
        if (!level.isLoaded(pos[0], pos[2])) continue;
        if (!isSpawnerBlock(*registry_, level.block(pos[0], pos[1], pos[2]))) continue;
        SpawnerState& sp = storage.spawner;
        static const bool logSpawners = std::getenv("FALCON_SPAWNER_LOG") != nullptr;
        if (sp.mob.empty() || mobSpecies(sp.mob) == nullptr) { sp.delay = 20; continue; }
        const double cx = pos[0] + 0.5, cy = pos[1] + 0.5, cz = pos[2] + 0.5;
        const double pdx = player_.x - cx, pdy = player_.eyeY() - cy, pdz = player_.z - cz;
        const bool near = pdx * pdx + pdy * pdy + pdz * pdz <= static_cast<double>(sp.requiredPlayerRange) * sp.requiredPlayerRange;
        if (logSpawners && gameTime_ % 20 == 0) falcon::log::line("spawner %d %d %d: %s delay %d near %d\n", pos[0], pos[1], pos[2], sp.mob.c_str(), sp.delay, near ? 1 : 0);
        if (!near) { if (sp.delay > 20) sp.delay = 20; continue; }
        if (sp.delay > 0) { --sp.delay; continue; }
        // Count the same kind within the spawner's reach: BaseSpawner.maxNearbyEntities.
        int nearby = 0;
        const double reach = sp.spawnRange + 2.0;
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.species == nullptr || sp.mob != m.species->id) continue;
            const double dx = m.x - cx, dy = m.y - cy, dz = m.z - cz;
            if (dx * dx + dy * dy + dz * dz <= reach * reach) ++nearby;
        }
        if (nearby < sp.maxNearby) {
            bool spawnedAny = false;
            for (int attempt = 0; attempt < sp.spawnCount; ++attempt) {
                const double sx = cx + (static_cast<double>(randomFloat()) - randomFloat()) * sp.spawnRange;
                const double sy = pos[1] + static_cast<int>(randomFloat() * 3.0f) - 1;  // (pos.getY() + random.nextInt(3) - 1: on a block, not between)
                const double sz = cz + (static_cast<double>(randomFloat()) - randomFloat()) * sp.spawnRange;
                const int bx = static_cast<int>(std::floor(sx)), by = static_cast<int>(std::floor(sy)), bz = static_cast<int>(std::floor(sz));
                if (by <= kMinY || by >= kMaxY - 2) continue;
                const Block feet = level.block(bx, by, bz), head = level.block(bx, by + 1, bz);
                if (!(registry_->isAir(feet) || registry_->state(feet).has(kStateReplaceable)) || !registry_->isAir(head)) continue;
                if (std::abs(sx - player_.x) < 0.8 && std::abs(sz - player_.z) < 0.8 && std::abs(sy - player_.y) < 1.8) continue;
                // SpawnPlacements.checkSpawnRules: a monster wants the dark (Monster.isDarkEnoughToSpawn) and none come on peaceful. Blazes,
                // silverfish and endermites take any light (checkAnyLightMonsterSpawnRules and their own rules).
                if (const MobSpecies* species = mobSpecies(sp.mob); species != nullptr && species->kind == MobKind::Hostile) {
                    if (difficulty_ == 0) continue;
                    if (sp.mob != "blaze" && sp.mob != "silverfish" && sp.mob != "endermite") {
                        int skyLight = 0, blockLight = 0;
                        renderer_.lightAt(bx, by, bz, skyLight, blockLight);
                        if (skyLight > static_cast<int>(randomFloat() * 32.0f) || (dimension_ != 1 && blockLight > 0)) continue;
                        if (rawBrightnessAt(bx, by, bz) > (dimension_ == 1 ? 7 : static_cast<int>(randomFloat() * 8.0f))) continue;
                    }
                }
                Mob* mob = mobSim_->spawn(sp.mob, sx, sy, sz, false);
                if (mob == nullptr) break;
                mob->yaw = mob->yawo = static_cast<float>(randomFloat() * 360.0 - 180.0);
                spawnedAny = true;
                levelEventParticles(2004, pos[0], pos[1], pos[2], 0);  // the cage's burst of smoke and flame
                // Mob.spawnAnim: twenty puffs about the body.
                for (int i = 0; i < 20; ++i) {
                    const double w = mob->width, h = mob->height;
                    particles_.spawnNamed("poof", sx + (randomFloat() * 2.0 - 1.0) * w, sy + randomFloat() * h, sz + (randomFloat() * 2.0 - 1.0) * w,
                                          (randomFloat() - 0.5) * 0.04, (randomFloat() - 0.5) * 0.04, (randomFloat() - 0.5) * 0.04);
                }
                if (logSpawners) falcon::log::line("spawner spawned %s at %.1f %.1f %.1f\n", sp.mob.c_str(), sx, sy, sz);
            }
            if (!spawnedAny) continue;  // (BaseSpawner: with nothing spawned the delay stays at 0 and it tries again next tick)
        }
        sp.delay = 200 + static_cast<int>(randomFloat() * 601.0f);  // BaseSpawner: minSpawnDelay 200, maxSpawnDelay 800
    }
}

}  // namespace falcon
