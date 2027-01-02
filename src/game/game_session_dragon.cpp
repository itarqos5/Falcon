// GameSession: the fight in the End. The first time the player arrives the Ender Dragon is there, with an end crystal on top of each of the ten pillars; the crystals heal it; when it is
// dead the exit portal opens at the middle of the island, with the dragon egg above it, and the first gateway of the ring appears. (the phases of the dragon are in world/mob.cpp; the
// gateways and their outer islands are here too: TheEndGatewayBlockEntity and EndPodiumFeature.)
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"

#include "falcon/gfx/texture_manager.hpp"
#include "falcon/render/hand_renderer.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <random>
#include <string_view>
#include <utility>

namespace falcon {
namespace {

constexpr double kPiD = 3.14159265358979323846;
// EnderDragonFight.gateways: the twenty angles of the ring of gateways round the central island (2 * (-PI + i * PI / 20)).
constexpr double kGatewayAngleStep = 0.15707963267948966;

const Mob* findDragon(const Mobs& mobs) {
    for (const Mob& m : mobs.mobs()) {
        if (std::string(m.species->id) == "ender_dragon") return &m;
    }
    return nullptr;
}

int countCrystals(const Mobs& mobs) {
    int n = 0;
    for (const Mob& m : mobs.mobs()) {
        if (!m.dead() && (m.species->traits & kMobCrystal) != 0) ++n;
    }
    return n;
}

std::array<int, 3> hubGatewayPos(int index) {
    const double angle = 2.0 * (-kPiD + kGatewayAngleStep * static_cast<double>(index));
    return {static_cast<int>(std::floor(96.0 * std::cos(angle))), 75, static_cast<int>(std::floor(96.0 * std::sin(angle)))};
}

bool isBlockNamedIn(const BlockRegistry& registry, Block b, std::string_view name) {
    return b != Block::Air && registry.type(registry.state(b).block).name == name;
}

}  // namespace

// EnderDragonFight.createNewDragon: at the origin, 128 blocks up, facing a random way, in the holding pattern.
void GameSession::createDragon(int experience) {
    if (Mob* dragon = mobSim_->spawn("ender_dragon", 0.0, 128.0, 0.0, true)) {
        dragon->yaw = dragon->yawo = randomFloat() * 360.0f;
        mobSim_->setDragonPhase(*dragon, kDragonHolding);
        dragon->dragonXp = experience;  // (EnderDragon.tickDeath: 12000 the first kill, 500 after)
    }
}

// EnderDragonFight.tryRespawn: with the dragon dead, a crystal three blocks out from the middle of the exit portal on each of its four sides.
void GameSession::tryRespawnDragon() {
    if (dimension_ != 2 || !mobSim_ || !dragonDead_ || respawnStage_ >= 0 || exitPortalY_ < 0) return;
    static constexpr int kSides[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
    std::vector<int> found;
    for (const auto& side : kSides) {
        const double x = side[0] * 3, y = exitPortalY_ + 1, z = side[1] * 3;
        const Aabb cell{x, y, z, x + 1.0, y + 1.0, z + 1.0};
        bool any = false;
        for (const Mob& m : mobSim_->mobs()) {
            if ((m.species->traits & kMobCrystal) == 0 || m.dead() || !cell.intersects(m.box())) continue;
            any = true;
            if (std::find(found.begin(), found.end(), m.id) == found.end()) found.push_back(m.id);
        }
        if (!any) return;
    }
    // respawnDragon: the portal shuts, and the ritual begins.
    makeExitPortal(false);
    respawnStage_ = 0;
    respawnTime_ = 0;
    respawnCrystals_ = std::move(found);
}

// DragonRespawnStage.SUMMONING_PILLARS's end: the pillar is cleared, blown up and made again with its crystal, which nothing can break and which
// beams at the sky over the portal.
void GameSession::rebuildEndSpike(const EndSpike& spike) {
    const auto obsidian = registry_->find("obsidian"), bedrock = registry_->find("bedrock"), fire = registry_->find("fire"), bars = registry_->find("iron_bars");
    if (!obsidian || !bedrock || !fire || !bars) return;
    const auto put = [&](int x, int y, int z, Block block) {
        if (y < kMinY || y >= kMaxY) return;
        if (renderer_.level().isLoaded(x, z) && renderer_.level().block(x, y, z) == block) return;
        writeEndBlock(x, y, z, block);
    };
    portalEdit_ = true;
    for (int x = spike.centerX - 10; x <= spike.centerX + 10; ++x) {
        for (int y = spike.height - 10; y <= spike.height + 10; ++y) {
            for (int z = spike.centerZ - 10; z <= spike.centerZ + 10; ++z) put(x, y, z, Block::Air);
        }
    }
    if (physics_) physics_->explodeByBlock(spike.centerX + 0.5, spike.height, spike.centerZ + 0.5, 5.0f);
    // EndSpikeFeature.placeSpike
    const int radius = spike.radius;
    for (int x = spike.centerX - radius; x <= spike.centerX + radius; ++x) {
        for (int z = spike.centerZ - radius; z <= spike.centerZ + radius; ++z) {
            const int dx = x - spike.centerX, dz = z - spike.centerZ;
            for (int y = 0; y <= spike.height + 10; ++y) {
                if (dx * dx + dz * dz <= radius * radius + 1 && y < spike.height) put(x, y, z, *obsidian);
                else if (y > 65) put(x, y, z, Block::Air);
            }
        }
    }
    if (spike.guarded) {
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dz = -2; dz <= 2; ++dz) {
                for (int dy = 0; dy <= 3; ++dy) {
                    const bool top = dy == 3, xEdge = std::abs(dx) == 2 || top, zEdge = std::abs(dz) == 2 || top;
                    if (std::abs(dx) != 2 && std::abs(dz) != 2 && !top) continue;
                    Block state = *bars;
                    state = registry_->with(state, "north", xEdge && dz != -2 ? "true" : "false");
                    state = registry_->with(state, "south", xEdge && dz != 2 ? "true" : "false");
                    state = registry_->with(state, "west", zEdge && dx != -2 ? "true" : "false");
                    state = registry_->with(state, "east", zEdge && dx != 2 ? "true" : "false");
                    put(spike.centerX + dx, spike.height + dy, spike.centerZ + dz, state);
                }
            }
        }
    }
    put(spike.centerX, spike.height, spike.centerZ, *bedrock);
    put(spike.centerX, spike.height + 1, spike.centerZ, *fire);
    portalEdit_ = false;
    if (Mob* crystal = mobSim_->spawn("end_crystal", spike.centerX + 0.5, static_cast<double>(spike.height) + 1.0, spike.centerZ + 0.5, true)) {
        crystal->crystalInvulnerable = true;
        crystal->hasBeamTarget = true;
        crystal->beamTarget = {0, 128, 0};
    }
}

// EnderDragonFight.tick while it is calling the dragon back, and DragonRespawnStage.
void GameSession::tickDragonRespawn() {
    std::vector<Mob*> crystals;
    for (const int id : respawnCrystals_) {
        if (Mob* m = mobSim_->find(id); m != nullptr && !m->dead()) crystals.push_back(m);
    }
    // EnderDragonFight.onCrystalDestroyed / abortRespawnSequence: one of the four broken and the ritual is off.
    const auto releaseSpikeCrystals = [&] {  // resetSpikeCrystals
        for (const EndSpike& spike : endSpikes(info_.seed)) {
            for (const Mob& m : mobSim_->mobs()) {
                if ((m.species->traits & kMobCrystal) == 0 || std::abs(m.x - spike.centerX) > spike.radius || std::abs(m.z - spike.centerZ) > spike.radius) continue;
                if (Mob* crystal = mobSim_->find(m.id)) crystal->crystalInvulnerable = crystal->hasBeamTarget = false;
            }
        }
    };
    if (crystals.size() != respawnCrystals_.size()) {
        respawnStage_ = -1;
        for (Mob* crystal : crystals) crystal->hasBeamTarget = false;
        releaseSpikeCrystals();
        makeExitPortal(true);
        return;
    }
    const auto aim = [&](int x, int y, int z) {
        for (Mob* crystal : crystals) {
            crystal->hasBeamTarget = true;
            crystal->beamTarget = {x, y, z};
        }
    };
    const auto next = [&](int stage) {
        respawnStage_ = stage;
        respawnTime_ = 0;
    };
    const auto growl = [&] {  // level event 3001
        const std::array<double, 3> at = {0.5, 128.5, 0.5};
        playWorldSound("entity.ender_dragon.growl", SoundSource::Hostile, 64.0f, 0.8f + randomFloat() * 0.3f, &at);
    };
    const int time = respawnTime_++;
    switch (respawnStage_) {
        case 0:  // START
            aim(0, 128, 0);
            next(1);
            break;
        case 1:  // PREPARING_TO_SUMMON_PILLARS
            if (time >= 100) next(2);
            else if (time == 0 || time == 50 || time == 51 || time == 52 || time >= 95) growl();
            break;
        case 2: {  // SUMMONING_PILLARS: a pillar every two seconds
            if (time % 40 != 0 && time % 40 != 39) break;
            const auto spikes = endSpikes(info_.seed);
            const auto index = static_cast<std::size_t>(time / 40);
            if (index >= spikes.size()) {
                if (time % 40 == 0) next(3);
                break;
            }
            if (time % 40 == 0) aim(spikes[index].centerX, spikes[index].height + 1, spikes[index].centerZ);
            else rebuildEndSpike(spikes[index]);  // (the list of mobs has moved under crystals: it is not used after this)
            break;
        }
        default:  // SUMMONING_DRAGON
            if (time >= 100) {
                respawnStage_ = -1;
                dragonDead_ = false;
                releaseSpikeCrystals();
                std::vector<std::array<double, 3>> at;
                for (const Mob* crystal : crystals) at.push_back({crystal->x, crystal->y, crystal->z});
                mobSim_->remove([&](const Mob& m) { return std::find(respawnCrystals_.begin(), respawnCrystals_.end(), m.id) != respawnCrystals_.end(); });
                for (const std::array<double, 3>& where : at) {
                    if (physics_) physics_->explode(where[0], where[1], where[2], 6.0f, false, /*breakBlocks=*/false);
                }
                createDragon(500);
            } else if (time == 0) {
                aim(0, 128, 0);
            } else if (time >= 80 || time < 5) {
                growl();
            }
            break;
    }
}

void GameSession::startDragonFight() {
    if (!mobSim_ || dimension_ != 2) return;
    const Level& level = renderer_.level();
    // The podium lies across the four chunks round the middle: all of them are there before it and the dragon are made (tickDragonFight asks again).
    if (!level.isLoaded(-4, -4) || !level.isLoaded(4, -4) || !level.isLoaded(-4, 4) || !level.isLoaded(4, 4)) return;
    if (!exitPortalBuilt_) {
        // EnderDragonFight.scanState: no active exit portal and no portal found yet -> the inactive podium (the bedrock fountain that opens when the dragon dies).
        makeExitPortal(dragonDead_);
        exitPortalBuilt_ = true;
    }
    if (dragonDead_) return;
    const bool wasStarted = dragonStarted_;
    dragonStarted_ = true;
    if (findDragon(*mobSim_) != nullptr) return;  // (it is there already: saved with the End, or this is a return to it)
    createDragon(dragonPreviouslyKilled_ ? 500 : 12000);
    if (!wasStarted || countCrystals(*mobSim_) == 0) {
        for (const EndSpike& spike : endSpikes(info_.seed)) mobSim_->spawn("end_crystal", spike.centerX + 0.5, static_cast<double>(spike.height) + 1.0, spike.centerZ + 0.5, true);
    }
    falcon::log::line("the Ender Dragon and its ten crystals are in the End\n");
}

// EndPodiumFeature.place: the bedrock dish at the middle of the island (PODIUM_RADIUS 4, the rim within 3.5, the inner 2.5 bedrock below and portal/air at the podium's level), the
// four-block pillar in the middle with a torch on each side, and the clearing above it. Active: the ring within 2.5 is the exit portal and what stood above is cleared.
void GameSession::makeExitPortal(bool active) {
    const auto bedrock = registry_->find("bedrock"), endStone = registry_->find("end_stone"), portal = registry_->find("end_portal"), torch = registry_->find("wall_torch");
    if (!bedrock || !endStone || !portal) return;
    const Level& level = renderer_.level();
    if (!level.isLoaded(0, 0)) return;
    if (exitPortalY_ < 0) {
        // EnderDragonFight.findExitPortal: a podium already there is the one to use again (its height is not saved): the ring of bedrock round the middle.
        for (int y = kMaxY - 1; y > kMinY && exitPortalY_ < 0; --y) {
            if (isBlockNamed(level.block(3, y, 0), "bedrock") && isBlockNamed(level.block(-3, y, 0), "bedrock") && isBlockNamed(level.block(0, y, 3), "bedrock") &&
                isBlockNamed(level.block(0, y, -3), "bedrock")) {
                exitPortalY_ = y;
            }
        }
    }
    if (exitPortalY_ < 0) {
        // EnderDragonFight.spawnExitPortal: the heightmap at (0, 0), less one, down past any bedrock (but not below 63), at least minY + 1.
        int top = kMaxY - 1;
        while (top > kMinY && (level.block(0, top, 0) == Block::Air || registry_->isAir(level.block(0, top, 0)))) --top;
        int y0 = top;  // getHeightmapPos(...).below(): the highest blocking block itself
        while (y0 > 63 && isBlockNamed(level.block(0, y0, 0), "bedrock")) --y0;
        exitPortalY_ = std::max(kMinY + 1, y0);
    }
    const int y0 = exitPortalY_;
    portalEdit_ = true;
    // EndPodiumFeature.place: its distances are in all three directions (BlockPos.closerThan), so what is cleared above is a low dome, not a shaft. The
    // podium lies across four chunks: one not loaded gets its part when it is made (writeEndBlock).
    for (int dx = -4; dx <= 4; ++dx) {
        for (int dz = -4; dz <= 4; ++dz) {
            for (int dy = -1; dy <= 3; ++dy) {
                const int distanceSq = dx * dx + dy * dy + dz * dz;
                const bool insideRim = distanceSq < 7;  // closerThan(origin, 2.5)
                if (!insideRim && distanceSq >= 13) continue;  // closerThan(origin, 3.5)
                Block put = Block::Air;
                if (dy < 0) put = insideRim ? *bedrock : *endStone;
                else if (dy == 0) put = !insideRim ? *bedrock : active ? *portal : Block::Air;
                writeEndBlock(dx, y0 + dy, dz, put);
            }
        }
    }
    for (int i = 0; i < 4; ++i) writeEndBlock(0, y0 + i, 0, *bedrock);  // the pillar in the middle (it overwrites the portal's centre at its level)
    if (torch) {
        const char* facing[4] = {"north", "south", "west", "east"};
        const int offset[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (int i = 0; i < 4; ++i) writeEndBlock(offset[i][0], y0 + 2, offset[i][1], registry_->with(*torch, "facing", facing[i]));
    }
    portalEdit_ = false;
}

// EnderDragonFight.setDragonKilled: on the first kill the dragon egg goes on the pillar (the game places it at the heightmap position above the podium).
void GameSession::placeDragonEgg() {
    if (dragonEggPlaced_ || exitPortalY_ < 0) return;
    const auto egg = registry_->find("dragon_egg");
    if (!egg) return;
    portalEdit_ = true;
    setBlock(0, exitPortalY_ + 4, 0, *egg);
    portalEdit_ = false;
    dragonEggPlaced_ = true;
}

// A block written for the End's own structures: straight into the world when the chunk is loaded (so it is lit and meshed), else into the dimension's edits, which the
// chunk gets back when it is made.
bool GameSession::writeEndBlock(int x, int y, int z, Block block) {
    if (y < kMinY || y >= kMaxY) return false;
    if (renderer_.level().isLoaded(x, z)) return setBlock(x, y, z, block);
    if (!edits_) return false;
    edits_->set(x, y, z, block);
    return true;
}

// EndGatewayFeature.place: the gateway block between its bedrock caps, in a 3 x 5 x 3 box of air.
void GameSession::placeEndGatewayAt(int x, int y, int z) {
    const auto gateway = registry_->find("end_gateway");
    const auto bedrock = registry_->find("bedrock");
    if (!gateway || !bedrock) return;
    portalEdit_ = true;
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const bool sameX = dx == 0, sameY = dy == 0, sameZ = dz == 0;
                Block wanted;
                if (sameX && sameY && sameZ) wanted = *gateway;
                else if (sameY) wanted = Block::Air;
                else if (std::abs(dy) == 2 && sameX && sameZ) wanted = *bedrock;
                else if ((sameX || sameZ) && std::abs(dy) != 2) wanted = *bedrock;
                else wanted = Block::Air;
                writeEndBlock(x + dx, y + dy, z + dz, wanted);
            }
        }
    }
    portalEdit_ = false;
    endGatewayPositions_.push_back({x, y, z});
    storages_.ensure({x, y, z}, StorageKind::EndGateway);
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.end_gateway.spawn", SoundSource::Blocks, 1.0f, 1.0f, &at);
}

// EndIslandFeature: the little ball of end stone a gateway makes when its far end falls in the void (a radius of 4 to 6, each layer a block lower and half a block smaller).
void GameSession::placeEndIslandAt(int x, int y, int z) {
    const auto endStone = registry_->find("end_stone");
    if (!endStone) return;
    float size = static_cast<float>(rng_() % 3u) + 4.0f;
    int layer = 0;
    while (size > 0.5f) {
        for (int dx = static_cast<int>(std::floor(-size)); dx <= static_cast<int>(std::ceil(size)); ++dx) {
            for (int dz = static_cast<int>(std::floor(-size)); dz <= static_cast<int>(std::ceil(size)); ++dz) {
                if (static_cast<float>(dx * dx + dz * dz) <= (size + 1.0f) * (size + 1.0f)) writeEndBlock(x + dx, y + layer, z + dz, *endStone);
            }
        }
        size -= static_cast<float>(rng_() % 2u) + 0.5f;
        --layer;
    }
}

// EnderDragonFight.spawnNewGateway: one of the twenty places of the ring at radius 96 (the indices shuffled; the last taken), at y 75.
void GameSession::spawnNewGateway() {
    if (dragonGatewayOrder_.empty()) {
        dragonGatewayOrder_.resize(20);
        for (int i = 0; i < 20; ++i) dragonGatewayOrder_[static_cast<std::size_t>(i)] = i;
        std::shuffle(dragonGatewayOrder_.begin(), dragonGatewayOrder_.end(), rng_);
    }
    const int index = dragonGatewayOrder_.back();
    dragonGatewayOrder_.pop_back();
    const std::array<int, 3> pos = hubGatewayPos(index);
    placeEndGatewayAt(pos[0], pos[1], pos[2]);
    falcon::log::line("end gateway at %d %d %d\n", pos[0], pos[1], pos[2]);
}

// TheEndGatewayBlockEntity, in the End only. A gateway of the inner ring takes the player to the outer islands (creating an island and a gateway back when there is nothing
// there yet: findOrCreateValidTeleportPos + spawnGatewayPortal); one of the outer islands brings them back to the ground near the gateway of the inner ring it belongs to
// (its exit is that gateway's position, and findExitPosition picks the tallest block round it). x/y/z is the gateway block entered.
bool GameSession::endGatewayDestination(int x, int, int z, std::array<double, 3>& out) {
    if (dimension_ != 2 || !registry_) return false;
    const BlockRegistry& registry = *registry_;
    const worldgen::OverworldGenerator* generator = activeGenerator();
    if (generator == nullptr) return false;
    std::map<std::pair<int, int>, std::shared_ptr<Chunk>> chunks;
    const WorldEdits* editStore = edits_.get();
    const auto generated = [&](int cx, int cz) -> const Chunk* {
        const auto key = std::make_pair(cx, cz);
        const auto known = chunks.find(key);
        if (known != chunks.end()) return known->second.get();
        std::shared_ptr<Chunk> chunk = generator->generate(cx, cz);
        const Chunk* raw = chunk.get();
        chunks.emplace(key, std::move(chunk));
        return raw;
    };
    const auto blockAt = [&](int bx, int by, int bz) -> Block {
        if (by < kMinY || by >= kMaxY) return Block::Air;
        if (renderer_.level().isLoaded(bx, bz)) return renderer_.level().block(bx, by, bz);
        if (editStore != nullptr) {
            const Block edited = editStore->get(bx, by, bz, Block::Air);
            if (edited != Block::Air) return edited;
        }
        const Chunk* chunk = generated(chunkOf(bx), chunkOf(bz));
        return chunk != nullptr ? chunk->at(bx & 15, by, bz & 15) : Block::Air;
    };
    const auto isFull = [&](Block b) { return b != Block::Air && registry.state(b).has(kStateFullCollision); };
    const auto isBedrock = [&](Block b) { return isBlockNamedIn(registry, b, "bedrock"); };
    const auto isGateway = [&](Block b) { return isBlockNamedIn(registry, b, "end_gateway"); };
    // TheEndGatewayBlockEntity.findTallestBlock: the highest full block in the square of `radius` columns round (ix, iz) that is not the gateway itself (the centre is skipped
    // when includeBedrock is false, as in the game), from the top of the world down; the bedrock is taken only when told to (and never the gateway block, which the game's
    // own pass has not placed when it first looks).
    const auto tallest = [&](int ix, int iy, int iz, int radius, bool includeBedrock, bool skipCentre) -> std::array<int, 3> {
        bool found = false;
        int bx = ix, by = iy, bz = iz;
        for (int dz = -radius; dz <= radius; ++dz) {
            for (int dx = -radius; dx <= radius; ++dx) {
                if (skipCentre && dx == 0 && dz == 0) continue;
                for (int scanY = kMaxY - 1; scanY > (found ? by : kMinY); --scanY) {
                    const Block b = blockAt(ix + dx, scanY, iz + dz);
                    if (!isFull(b) || isGateway(b) || (!includeBedrock && isBedrock(b))) continue;
                    if (!found || scanY > by) {
                        found = true;
                        by = scanY;
                        bx = ix + dx;
                        bz = iz + dz;
                    }
                    break;
                }
            }
        }
        return {bx, by, bz};
    };
    const auto findExitPosition = [&](const std::array<int, 3>& exitPortal) -> std::array<double, 3> {
        // EndGatewayBlockEntity.findExitPosition: the tallest block near the portal (its own cell passed over, bedrock not counted), and the first free block above it.
        const std::array<int, 3> tallestBlock = tallest(exitPortal[0], exitPortal[1] + 2, exitPortal[2], 5, false, true);
        return {static_cast<double>(tallestBlock[0]) + 0.5, static_cast<double>(tallestBlock[1] + 1), static_cast<double>(tallestBlock[2]) + 0.5};
    };
    const double radial = std::sqrt(static_cast<double>(x) * x + static_cast<double>(z) * z);
    if (radial < 300.0) {
        // A gateway of the inner ring: the far end on the ring of outer islands (TheEndGatewayBlockEntity.findOrCreateValidTeleportPos and spawnGatewayPortal).
        if (radial < 1.0e-6) return false;
        const double dirX = static_cast<double>(x) / radial, dirZ = static_cast<double>(z) / radial;
        double tentX = dirX * 1024.0, tentZ = dirZ * 1024.0;
        const auto chunkEmpty = [&](double px, double pz) -> bool {
            const Chunk* chunk = generated(static_cast<int>(std::floor(px / 16.0)), static_cast<int>(std::floor(pz / 16.0)));
            if (chunk == nullptr) return true;
            for (const SectionPtr& section : chunk->sections) {
                if (section && (!section->isUniform() || section->uniform != Block::Air)) return false;
            }
            return true;
        };
        // Back past a non-empty chunk, then forward past the empty ones to the first that has land (up to 16 steps each, as the game does).
        int tries = 16;
        while (!chunkEmpty(tentX, tentZ)) {
            if (--tries <= 0) break;
            tentX -= dirX * 16.0;
            tentZ -= dirZ * 16.0;
        }
        tries = 16;
        while (chunkEmpty(tentX, tentZ)) {
            if (--tries <= 0) break;
            tentX += dirX * 16.0;
            tentZ += dirZ * 16.0;
        }
        const int chunkX = static_cast<int>(std::floor(tentX / 16.0)), chunkZ = static_cast<int>(std::floor(tentZ / 16.0));
        const auto endStone = registry.find("end_stone");
        // findValidSpawnInChunk: end stone with two blocks of room above it, nearest to the origin of the world.
        bool foundSpawn = false;
        int spawnX = 0, spawnZ = 0;
        double bestDistance = 0.0;
        if (endStone) {
            const int minX = chunkX * 16, minZ = chunkZ * 16;
            int topSection = -1;
            const auto known = chunks.find({chunkX, chunkZ});
            if (known != chunks.end() && known->second) {
                for (int s = kSectionCount - 1; s >= 0; --s) {
                    if (known->second->sections[static_cast<std::size_t>(s)]) {
                        topSection = s;
                        break;
                    }
                }
            } else if (const Chunk* chunk = generated(chunkX, chunkZ)) {
                for (int s = kSectionCount - 1; s >= 0; --s) {
                    if (chunk->sections[static_cast<std::size_t>(s)]) {
                        topSection = s;
                        break;
                    }
                }
            }
            const int topY = topSection >= 0 ? std::min(kMaxY - 1, kMinY + (topSection + 1) * kSectionSize) : 30;
            for (int bz = minZ; bz < minZ + 16; ++bz) {
                for (int bx = minX; bx < minX + 16; ++bx) {
                    for (int by = 30; by <= topY; ++by) {
                        if (!isBlockNamedIn(registry, blockAt(bx, by, bz), "end_stone")) continue;
                        if (isFull(blockAt(bx, by + 1, bz)) || isFull(blockAt(bx, by + 2, bz))) continue;
                        const double ox = bx + 0.5, oy = by + 0.5, oz = bz + 0.5;
                        const double distance = ox * ox + oy * oy + oz * oz;
                        if (!foundSpawn || distance < bestDistance) {
                            foundSpawn = true;
                            bestDistance = distance;
                            spawnX = bx;
                            spawnZ = bz;
                        }
                    }
                }
            }
        }
        int baseX = spawnX, baseZ = spawnZ;
        if (!foundSpawn) {
            // EndIslandFeature, at the block containing (tentX + 0.5, 75, tentZ + 0.5): made only when the island is not there yet (the first use of this gateway).
            baseX = static_cast<int>(std::floor(tentX + 0.5));
            baseZ = static_cast<int>(std::floor(tentZ + 0.5));
            bool islandThere = false;
            if (endStone) {
                for (int dy = 0; dy >= -8 && !islandThere; --dy) islandThere = blockAt(baseX, 75 + dy, baseZ) == *endStone;
            }
            if (!islandThere) placeEndIslandAt(baseX, 75, baseZ);
        }
        // The tallest ground around the chunk's spawn or the island (no bedrock: the outer islands have none, and this keeps the answer the same once the return gateway stands there).
        const std::array<int, 3> ground = tallest(baseX, 75, baseZ, 16, false, false);
        const int gatewayX = ground[0], gatewayZ = ground[2];
        const int gatewayY = ground[1] + 10;
        if (!isBlockNamedIn(registry, blockAt(gatewayX, gatewayY, gatewayZ), "end_gateway")) {
            placeEndGatewayAt(gatewayX, gatewayY, gatewayZ);
            falcon::log::line("end gateway: an outer island portal at %d %d %d\n", gatewayX, gatewayY, gatewayZ);
        }
        out = findExitPosition({gatewayX, gatewayY, gatewayZ});
        return true;
    }
    // A gateway of the outer islands: back to the ground near the inner ring's gateway whose ray it lies on (the block entity keeps that gateway as its exit).
    const double angle = std::atan2(static_cast<double>(z), static_cast<double>(x));
    int bestIndex = 0;
    double bestDot = -2.0;
    for (int i = 0; i < 20; ++i) {
        const double candidate = 2.0 * (-kPiD + kGatewayAngleStep * static_cast<double>(i));
        const double dot = std::cos(candidate) * std::cos(angle) + std::sin(candidate) * std::sin(angle);
        if (dot > bestDot) {
            bestDot = dot;
            bestIndex = i;
        }
    }
    out = findExitPosition(hubGatewayPos(bestIndex));
    return true;
}

// TheEndGatewayBlockEntity.portalTick for every gateway of the End: its age goes up; one that is dark counts its cooldown down, and one that is not
// fires its attention (triggerCooldown: dark for 40 ticks) every 2400 ticks.
void GameSession::tickEndGateways() {
    if (remote_ || dimension_ != 2) return;
    for (auto& entry : storages_.all()) {
        BlockStorage* gateway = entry.second.get();
        if (gateway->kind != StorageKind::EndGateway) continue;
        ++gateway->gatewayAge;
        if (gateway->gatewayCooldown > 0) --gateway->gatewayCooldown;
        else if (gateway->gatewayAge % 2400 == 0) gateway->gatewayCooldown = 40;
    }
}

// TheEndGatewayBlockEntity's teleportation: the player is put on the ground at the far portal, at rest, and the gateway stays dark for its cooldown (40 ticks). The
// chunks there may have to be loaded first, so the loading screen holds them, as a /tp does.
void GameSession::teleportInEnd(double x, double y, double z) {
    const std::array<double, 3> from = {player_.x, player_.y, player_.z};
    player_.setPosition(x, y, z);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
    playWorldSound("block.portal.travel", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f, &from);
    holdForLoading();
    falcon::log::line("end gateway: the player is at %.2f %.2f %.2f\n", x, y, z);  // (a test aid)
}

void GameSession::tickDragonFight() {
    if (!mobSim_ || dimension_ != 2) return;
    if (!exitPortalBuilt_ || (!dragonStarted_ && !dragonDead_)) startDragonFight();
    if (!exitPortalBuilt_) return;
    if (respawnStage_ >= 0) tickDragonRespawn();
    const Mob* dragon = findDragon(*mobSim_);
    if (dragon != nullptr && dragon->dead() && dragon->deathTime >= 180 && dragon->deathTime <= 200) {
        // EnderDragon.tickDeath: a big bang somewhere on it every tick of the last second.
        const double px = dragon->x + (static_cast<double>(randomFloat()) - 0.5) * 8.0;
        const double py = dragon->y + 2.0 + (static_cast<double>(randomFloat()) - 0.5) * 4.0;
        const double pz = dragon->z + (static_cast<double>(randomFloat()) - 0.5) * 8.0;
        explosionParticles(px, py, pz, 6.0f);
    }
    if (dragonDead_ && exitPortalY_ >= 0) {
        // EndPortalBlock.animateTick: a portal swirl over a block of the open exit portal's ring.
        for (int tries = 0; tries < 4; ++tries) {
            const int dx = static_cast<int>(randomFloat() * 5.0f) - 2, dz = static_cast<int>(randomFloat() * 5.0f) - 2;
            if (dx == 0 && dz == 0) continue;
            if (dx * dx + dz * dz > 6) continue;
            particles_.spawnNamed("portal", static_cast<double>(dx) + randomFloat(), static_cast<double>(exitPortalY_) + randomFloat() * 0.5, static_cast<double>(dz) + randomFloat(),
                                  (static_cast<double>(randomFloat()) - 0.5) * 0.6, (static_cast<double>(randomFloat()) - 0.5) * 0.4, (static_cast<double>(randomFloat()) - 0.5) * 0.6, true);
            break;
        }
    }
    for (const std::array<int, 3>& gateway : endGatewayPositions_) {
        const double gx = gateway[0] + 0.5 - player_.x, gy = gateway[1] + 0.5 - player_.y, gz = gateway[2] + 0.5 - player_.z;
        if (gx * gx + gy * gy + gz * gz > 64.0 * 64.0) continue;
        // EndGatewayBlock.animateTick: the portal swirls of a gateway, drawn in towards its middle.
        for (int i = 0; i < 2; ++i) {
            const double ox = static_cast<double>(randomFloat()) - 0.5, oy = static_cast<double>(randomFloat()) - 0.5, oz = static_cast<double>(randomFloat()) - 0.5;
            particles_.spawnNamed("portal", gateway[0] + 0.5 + ox * 1.4, gateway[1] + 0.5 + oy * 1.4, gateway[2] + 0.5 + oz * 1.4, -ox * 0.25, -oy * 0.25, -oz * 0.25, true);
        }
    }
    if (dragonDead_ || !dragonStarted_) return;
    if (dragon == nullptr) {  // it is gone (it was removed 200 ticks after its death): the fight is won
        dragonDead_ = true;
        dragonPreviouslyKilled_ = true;
        makeExitPortal(true);
        placeDragonEgg();
        spawnNewGateway();
        falcon::log::line("the Ender Dragon is dead: the exit portal is open\n");
    }
}

namespace {

// A rotation as the renderer's PoseStack composes them (column vectors, the last applied first).
struct Turn {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    [[nodiscard]] Turn operator*(const Turn& o) const {
        Turn r;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j];
        }
        return r;
    }
    [[nodiscard]] std::array<double, 3> apply(const std::array<double, 3>& v) const {
        return {m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2], m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2], m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2]};
    }
    static Turn x(double a) { return {{{1, 0, 0}, {0, std::cos(a), -std::sin(a)}, {0, std::sin(a), std::cos(a)}}}; }
    static Turn y(double a) { return {{{std::cos(a), 0, std::sin(a)}, {0, 1, 0}, {-std::sin(a), 0, std::cos(a)}}}; }
    static Turn z(double a) { return {{{std::cos(a), -std::sin(a), 0}, {std::sin(a), std::cos(a), 0}, {0, 0, 1}}}; }
};

// java.util.Random's generator, which the death rays are seeded with.
struct RaySeed {
    std::uint64_t state = (432ULL ^ 0x5DEECE66DULL) & ((1ULL << 48) - 1);
    float next() {
        state = (state * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1);
        return static_cast<float>(state >> 24) * 5.9604645e-8f;
    }
};

}  // namespace

// EnderDragonRenderer.submitCrystalBeams: an eight-sided tube from two blocks over `from` along `delta`, dark and thin at this end and white and wide at
// the far one, with the streaks of the beam picture running along it.
void GameSession::renderCrystalBeam(const std::array<double, 3>& camPos, const std::array<double, 3>& from, const std::array<double, 3>& delta, float ageTicks) {
    const double flat = std::sqrt(delta[0] * delta[0] + delta[2] * delta[2]);
    const double length = std::sqrt(flat * flat + delta[1] * delta[1]);
    if (length < 1.0e-3) return;
    if (!crystalBeamTried_) {
        crystalBeamTried_ = true;
        if (const auto image = TextureManager::decode(resources_, "entity/end_crystal/end_crystal_beam.png")) {
            crystalBeamTexture_ = Texture2D(*image, FilterMode::Nearest);
            crystalBeamTexture_.bind(0);  // (its streaks run on past the picture's end)
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        }
    }
    if (crystalBeamTexture_.id() == 0) return;
    const Turn turn = Turn::y(-std::atan2(delta[2], delta[0]) - kPiD / 2.0) * Turn::x(-std::atan2(flat, delta[1]) - kPiD / 2.0);
    const auto corner = [&](double x, double y, double z, float u, float v, float shade) {
        const std::array<double, 3> p = turn.apply({x, y, z});
        SpriteRenderer::Corner out;
        out.position = {static_cast<float>(from[0] + p[0] - camPos[0]), static_cast<float>(from[1] + 2.0 + p[1] - camPos[1]), static_cast<float>(from[2] + p[2] - camPos[2])};
        out.u = u;
        out.v = v;
        out.color = {shade, shade, shade, 1.0f};
        return out;
    };
    const float v0 = -ageTicks * 0.01f, v1 = static_cast<float>(length / 32.0) - ageTicks * 0.01f;
    SpriteRenderer& sprites = renderer_.sprites();
    sprites.begin(renderer_.viewProjection(), renderer_.fogColor(), renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f), crystalBeamTexture_, nullptr,
                  renderer_.lightmapTexture(), /*fullbright=*/true);
    double lastSin = 0.0, lastCos = 0.75;
    float lastU = 0.0f;
    for (int i = 1; i <= 8; ++i) {
        const double sin = std::sin(i * 2.0 * kPiD / 8.0) * 0.75, cos = std::cos(i * 2.0 * kPiD / 8.0) * 0.75;
        const float u = static_cast<float>(i) / 8.0f;
        const auto a = corner(lastSin * 0.2, lastCos * 0.2, 0.0, lastU, v0, 0.0f);
        const auto b = corner(lastSin, lastCos, length, lastU, v1, 1.0f);
        const auto c = corner(sin, cos, length, u, v1, 1.0f);
        const auto d = corner(sin * 0.2, cos * 0.2, 0.0, u, v0, 0.0f);
        sprites.triangle(a, b, c);
        sprites.triangle(a, c, d);
        lastSin = sin;
        lastCos = cos;
        lastU = u;
    }
    sprites.end(true, SpriteBlend::Alpha);
}

// EnderDragonRenderer.submitRays: the light that breaks out of a dying dragon, more rays and longer the further gone it is.
void GameSession::renderDragonRays(const std::array<double, 3>& camPos, const Mob& dragon) {
    if (!dragon.dragonState) return;
    const float partial = partialTick_;
    const float death = (static_cast<float>(dragon.deathTime) + partial) / 200.0f;
    if (dragon.deathTime <= 0 || death <= 0.0f) return;
    const DragonFlightHistory& flight = dragon.dragonState->history;
    const double heading = flight.get(7, 0.0f).yRot, climb = flight.get(5, 0.0f).y - flight.get(10, 0.0f).y;
    const Turn body = Turn::y(-heading * kPiD / 180.0) * Turn::x(climb * 10.0 * kPiD / 180.0);
    const std::array<double, 3> at = {dragon.xo + (dragon.x - dragon.xo) * partial, dragon.yo + (dragon.y - dragon.yo) * partial, dragon.zo + (dragon.z - dragon.zo) * partial};
    const auto world = [&](const std::array<double, 3>& v) {
        const double x = v[0], y = v[1] - 1.0 - 1.501, z = v[2] - 2.0;
        const std::array<double, 3> p = body.apply({-x, -y, z + 1.0});
        return std::array<float, 3>{static_cast<float>(at[0] + p[0] - camPos[0]), static_cast<float>(at[1] + p[1] - camPos[1]), static_cast<float>(at[2] + p[2] - camPos[2])};
    };
    if (whiteTexture_.id() == 0) {
        Image white;
        white.width = white.height = 1;
        white.rgba = {255, 255, 255, 255};
        whiteTexture_ = Texture2D(white, FilterMode::Nearest);
    }
    const float overDrive = std::clamp(death > 0.8f ? (death - 0.8f) / 0.2f : 0.0f, 0.0f, 1.0f);
    const int count = static_cast<int>(std::floor((death + death * death) / 2.0f * 60.0f));
    SpriteRenderer& sprites = renderer_.sprites();
    sprites.begin(renderer_.viewProjection(), renderer_.fogColor(), renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f), whiteTexture_, nullptr,
                  renderer_.lightmapTexture(), /*fullbright=*/true);
    RaySeed random;
    Turn pose;
    constexpr float kTau = 6.2831855f;
    constexpr double kHalfRoot3 = 0.8660254037844386;
    for (int i = 0; i < count; ++i) {
        const float a = random.next() * kTau, b = random.next() * kTau, c = random.next() * kTau;
        const float d = random.next() * kTau, e = random.next() * kTau, f = random.next() * kTau + death * (kTau / 4.0f);
        pose = pose * Turn::x(a) * Turn::y(b) * Turn::z(c) * Turn::x(d) * Turn::y(e) * Turn::z(f);
        const double length = random.next() * 20.0f + 5.0f + overDrive * 10.0f;
        const double width = random.next() * 2.0f + 1.0f + overDrive * 2.0f;
        const auto corner = [&](const std::array<double, 3>& v, const std::array<float, 4>& color) {
            SpriteRenderer::Corner out;
            out.position = world(pose.apply(v));
            out.color = color;
            return out;
        };
        const std::array<float, 4> inner = {1.0f, 1.0f, 1.0f, 1.0f - overDrive}, outer = {1.0f, 0.0f, 1.0f, 0.0f};
        const auto origin = corner({0.0, 0.0, 0.0}, inner);
        const auto left = corner({-kHalfRoot3 * width, length, -0.5 * width}, outer);
        const auto right = corner({kHalfRoot3 * width, length, -0.5 * width}, outer);
        const auto bottom = corner({0.0, length, width}, outer);
        sprites.triangle(origin, left, right);
        sprites.triangle(origin, right, bottom);
        sprites.triangle(origin, bottom, left);
    }
    sprites.end(false, SpriteBlend::Additive);
}

// The beam from the crystal that is healing the dragon, and the light of a dying one.
void GameSession::renderDragonBeams(const std::array<double, 3>& camPos) {
    if (!mobSim_ || dimension_ != 2) return;
    const float partial = partialTick_;
    const auto bob = [](float age) {  // EndCrystalRenderer.getY
        const float h = std::sin(age * 0.2f) / 2.0f + 0.5f;
        return static_cast<double>((h * h + h) * 0.4f - 1.4f);
    };
    // EndCrystalRenderer: a crystal with a beam target (while the dragon is being called back) is joined to it.
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.hasBeamTarget || m.dead()) continue;
        const float age = static_cast<float>(m.age) + partial;
        const std::array<double, 3> target = {m.beamTarget[0] + 0.5, m.beamTarget[1] + 0.5, m.beamTarget[2] + 0.5};
        renderCrystalBeam(camPos, target, {m.x - target[0], m.y + bob(age) - target[1], m.z - target[2]}, age);
    }
    const Mob* dragon = nullptr;
    for (const Mob& m : mobSim_->mobs()) {
        if ((m.species->traits & kMobDragon) != 0) {
            dragon = &m;
            break;
        }
    }
    if (dragon == nullptr) return;
    if (dragon->dead()) {
        renderDragonRays(camPos, *dragon);
        return;
    }
    if (dragon->dragonCrystalId < 0) return;
    const Mob* crystal = mobSim_->find(dragon->dragonCrystalId);
    if (crystal == nullptr || crystal->dead()) return;
    const std::array<double, 3> at = {dragon->xo + (dragon->x - dragon->xo) * partial, dragon->yo + (dragon->y - dragon->yo) * partial, dragon->zo + (dragon->z - dragon->zo) * partial};
    const float age = static_cast<float>(crystal->age) + partial;
    renderCrystalBeam(camPos, at, {crystal->x - at[0], crystal->y + bob(age) - at[1], crystal->z - at[2]}, age);
}

// BossHealthOverlay.render: every boss bar, twelve units from the top and nineteen apart, its name centred over it and its fill drawn as far as the
// progress. The Ender Dragon's own bar is one of them - the game's server adds a boss event for the fight, so there is one drawing for the dragon and for
// whatever a mod puts up, not two - and it is the first, because the fight started before anything a mod added.
void GameSession::drawBossBars(GuiGraphics& g, int guiWidth, int guiHeight) {
    std::vector<BossBar> withDragon;  // (only built when the fight is on: otherwise the list is used as it is)
    const std::vector<BossBar>* bars = &overlays_.bossBars().bars();
    const Mob* dragon = mobSim_ != nullptr && dimension_ == 2 ? findDragon(*mobSim_) : nullptr;
    if (mobSim_ != nullptr) {  // WitherBoss.bossEvent: a purple bar for each one
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || std::string_view(m.species->id) != "wither") continue;
            BossBar bar;
            bar.id = "falcon:wither";
            bar.name = plainStyledText(services_.language.get("entity.minecraft.wither"));
            bar.progress = m.health / m.healthValue();
            bar.color = BossBarColor::Purple;
            if (withDragon.empty()) withDragon = *bars;
            withDragon.insert(withDragon.begin(), std::move(bar));
        }
        if (!withDragon.empty()) bars = &withDragon;
    }
    if (dragon != nullptr) {  // (the fight's bar goes only once the dragon is gone)
        BossBar bar;
        bar.id = "falcon:ender_dragon";
        bar.name = plainStyledText(services_.language.get("entity.minecraft.ender_dragon"));
        bar.progress = dragon->species->health > 0.0f ? dragon->health / dragon->species->health : 0.0f;
        bar.color = BossBarColor::Pink;
        if (withDragon.empty()) withDragon = *bars;
        withDragon.insert(withDragon.begin(), std::move(bar));
        bars = &withDragon;
    }
    if (bars->empty()) return;
    const std::vector<BossBarSlot> slots = bossBarSlots(guiWidth, guiHeight, bars->size());
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const BossBar& bar = (*bars)[i];
        const BossBarSlot& slot = slots[i];
        if (!bar.name.empty()) {  // the name, centred over the bar (BossHealthOverlay draws it after the bar, nine above it)
            drawStyled(g, bar.name, static_cast<float>(guiWidth / 2 - styledWidth(g, bar.name) / 2), static_cast<float>(slot.nameY), 0xFFFFFF, true);
        }
        g.blitSprite(bossBarBackgroundSprite(bar.color, bar.style), slot.x, slot.y, slot.width, slot.height);
        const int filled = bossBarFill(bar.progress);
        if (filled > 0) {  // only the filled part of the progress picture, cut at the edge rather than squashed into it
            g.pushScissor(slot.x, slot.y, slot.x + filled, slot.y + slot.height);
            g.blitSprite(bossBarProgressSprite(bar.color), slot.x, slot.y, slot.width, slot.height);
            g.popScissor();
        }
    }
}

}  // namespace falcon
