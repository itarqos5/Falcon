// GameSession: the conduit (ConduitBlockEntity). In water, inside a frame of prismarine, it gives conduit power to a player who is wet.
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/mob.hpp"
#include "falcon/world/weather.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

using namespace session;

// ConduitBlockEntity.updateShape: water all through the three-cube round it, then the prismarine and sea lanterns in the three rings of the
// five-cube. Sixteen of them wake it.
int GameSession::conduitFrameSize(int x, int y, int z, std::vector<std::array<int, 3>>* blocks) const {
    const Level& world = renderer_.level();
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (!registry_->state(world.block(x + dx, y + dy, z + dz)).has(kStateWater)) return 0;
            }
        }
    }
    int frame = 0;
    for (int dx = -2; dx <= 2; ++dx) {
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dz = -2; dz <= 2; ++dz) {
                const int ax = std::abs(dx), ay = std::abs(dy), az = std::abs(dz);
                const bool ring = (dx == 0 && (ay == 2 || az == 2)) || (dy == 0 && (ax == 2 || az == 2)) || (dz == 0 && (ax == 2 || ay == 2));
                if ((ax <= 1 && ay <= 1 && az <= 1) || !ring) continue;
                const std::string& name = registry_->type(world.block(x + dx, y + dy, z + dz)).name;
                if (name == "prismarine" || name == "prismarine_bricks" || name == "dark_prismarine" || name == "sea_lantern") {
                    ++frame;
                    if (blocks != nullptr) blocks->push_back({x + dx, y + dy, z + dz});
                }
            }
        }
    }
    return frame;
}

// ConduitBlockEntity.updateAndAttackTarget: a monster that is wet and within eight blocks is picked, and takes four points of magic damage
// every two seconds for as long as it stays one.
void GameSession::conduitAttack(int x, int y, int z) {
    if (!mobSim_) return;
    const auto prey = [&](const Mob& m) {
        if (m.dead() || m.species == nullptr) return false;
        const std::string_view id = m.species->id;  // (the game's Enemy: the ones that only hunt by night are monsters all the same)
        if (m.species->kind != MobKind::Hostile && id != "spider" && id != "cave_spider" && id != "enderman" && id != "zombified_piglin") return false;
        if (std::abs(m.x - (x + 0.5)) > 8.5 || std::abs(m.y - (y + 0.5)) > 8.5 || std::abs(m.z - (z + 0.5)) > 8.5) return false;
        return m.inWater || rainsAt(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)), static_cast<int>(std::floor(m.z)));
    };
    int& target = conduitTargets_[{x, y, z}];
    const Mob* found = nullptr;
    if (target > 0) {
        // ConduitBlockEntity.updateDestroyTarget: a kept target only has to be alive and within eight blocks of the conduit (its block
        // position closer than 8.0), wet or not. When it is not, it is dropped and the next pick waits for the next tick.
        found = mobSim_->find(target);
        const bool kept = found != nullptr && !found->dead() && std::pow(std::floor(found->x) - x, 2) + std::pow(std::floor(found->y) - y, 2) +
                                                                 std::pow(std::floor(found->z) - z, 2) < 64.0;
        if (!kept) {
            target = 0;
            found = nullptr;
        }
    } else {
        std::vector<const Mob*> near;
        for (const Mob& m : mobSim_->mobs()) {
            if (prey(m)) near.push_back(&m);
        }
        found = near.empty() ? nullptr : near[static_cast<std::size_t>(randomInt(static_cast<int>(near.size())))];
        target = found != nullptr ? found->id : 0;
    }
    if (found == nullptr) return;
    const std::array<double, 3> where = {found->x, found->y, found->z};
    playWorldSound("block.conduit.attack.target", SoundSource::Blocks, 1.0f, 1.0f, &where);
    mobSim_->hurt(found->id, 4.0f, found->x, found->z, 0.0f, false, true);
}

// ConduitBlockEntity.animationTick and the ambient sounds of serverTick, every tick for each conduit that is awake: motes of nautilus drawn
// in from the frame, and from its prey.
void GameSession::animateConduits() {
    for (auto& [pos, conduit] : activeConduits_) {
        const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
        if (gameTime_ % 80 == 0) playWorldSound("block.conduit.ambient", SoundSource::Blocks, 1.0f, 1.0f, &at);
        if (gameTime_ > conduit.nextShortSound) {
            conduit.nextShortSound = gameTime_ + 60 + randomInt(40);
            playWorldSound("block.conduit.ambient.short", SoundSource::Blocks, 1.0f, 1.0f, &at);
        }
        double bob = std::sin(static_cast<double>(gameTime_ + 35) * 0.1) / 2.0 + 0.5;
        bob = (bob * bob + bob) * 0.3;
        const double ex = pos[0] + 0.5, ey = pos[1] + 1.5 + bob, ez = pos[2] + 0.5;
        for (const std::array<int, 3>& block : conduit.frame) {
            if (randomInt(50) != 0) continue;
            particles_.spawnNamed("nautilus", ex, ey, ez, -0.5 + randomFloat() + (block[0] - pos[0]), -2.0 + randomFloat() + (block[1] - pos[1]),
                                  -0.5 + randomFloat() + (block[2] - pos[2]));
        }
        const auto target = conduitTargets_.find(pos);
        const Mob* prey = target != conduitTargets_.end() && target->second > 0 && mobSim_ ? mobSim_->find(target->second) : nullptr;
        if (prey != nullptr && !prey->dead()) {
            const double width = static_cast<double>(prey->width);
            particles_.spawnNamed("nautilus", prey->x, prey->y + prey->height * 0.85, prey->z, (-0.5 + randomFloat()) * (3.0 + width),
                                  -1.0 + randomFloat() * static_cast<double>(prey->height), (-0.5 + randomFloat()) * (3.0 + width));
        }
    }
}

void GameSession::tickConduits() {
    if (remote_) return;
    animateConduits();
    if (gameTime_ % 40 != 0) return;
    std::map<std::array<int, 3>, ActiveConduit> awake;
    constexpr int kChunks = 6;  // a whole frame reaches 96 blocks
    const bool wet = !dead_ && (player_.inWater || rainsAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.eyeY())), static_cast<int>(std::floor(player_.z))));
    const Level& world = renderer_.level();
    const int cx = chunkOf(static_cast<int>(std::floor(player_.x))), cz = chunkOf(static_cast<int>(std::floor(player_.z)));
    for (int dz = -kChunks; dz <= kChunks; ++dz) {
        for (int dx = -kChunks; dx <= kChunks; ++dx) {
            const Chunk* chunk = world.chunk({cx + dx, cz + dz});
            if (chunk == nullptr) continue;
            for (int s = 0; s < kSectionCount; ++s) {
                const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
                if (!section || section->isUniform()) continue;
                bool candidate = section->palette.empty();  // (a section with too many kinds for a palette is looked through)
                for (const Block entry : section->palette) candidate = candidate || registry_->type(entry).name == "conduit";
                if (!candidate) continue;
                for (int i = 0; i < kSectionVolume; ++i) {
                    if (registry_->type(section->atIndex(i)).name != "conduit") continue;
                    const int x = (cx + dx) * 16 + (i & 15), y = kMinY + s * 16 + ((i >> 8) & 15), z = (cz + dz) * 16 + ((i >> 4) & 15);
                    ActiveConduit conduit;
                    const int frame = conduitFrameSize(x, y, z, &conduit.frame);
                    if (frame < 16) continue;
                    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
                    if (const auto was = activeConduits_.find({x, y, z}); was != activeConduits_.end()) conduit.nextShortSound = was->second.nextShortSound;
                    else playWorldSound("block.conduit.activate", SoundSource::Blocks, 1.0f, 1.0f, &at);
                    awake[{x, y, z}] = std::move(conduit);
                    // ConduitBlockEntity.applyEffects: sixteen blocks of reach for every seven of the frame.
                    const double reach = frame / 7 * 16;
                    const double px = std::floor(player_.x) - x, py = std::floor(player_.y) - y, pz = std::floor(player_.z) - z;
                    if (wet && px * px + py * py + pz * pz < reach * reach) addEffect("conduit_power", 260, 0, true, true);
                    // (ConduitBlockEntity.updateHunting: only a whole frame hunts; a conduit that stops hunting drops its target at once)
                    if (frame >= 42) conduitAttack(x, y, z);
                    else conduitTargets_.erase({x, y, z});
                }
            }
        }
    }
    // The ones that were awake and are not any more (broken, drained, its frame taken) go quiet with their own sound.
    for (const auto& [pos, conduit] : activeConduits_) {
        if (awake.count(pos) != 0) continue;
        const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
        playWorldSound("block.conduit.deactivate", SoundSource::Blocks, 1.0f, 1.0f, &at);
        conduitTargets_.erase(pos);
    }
    activeConduits_ = std::move(awake);
}

}  // namespace falcon
