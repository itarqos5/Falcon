// The sculk shrieker and the warden it calls (SculkShriekerBlock, SculkShriekerBlockEntity, WardenSpawnTracker). The warning
// level is not saved with the world.
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {

constexpr int kShriekTicks = 90;
constexpr int kWarningCooldown = 200;    // WardenSpawnTracker.WARNING_LEVEL_INCREASE_COOLDOWN
constexpr int kWarningDecay = 12000;     // DECREASE_WARNING_LEVEL_EVERY_INTERVAL
constexpr int kMaxWarning = 4;

}  // namespace

// SculkShriekerBlockEntity.tryShriek: one that the world grew warns first, and stays silent while the last warning is fresh
// or a warden is already about.
void GameSession::shriek(const std::array<int, 3>& pos) {
    const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
    if (registry_->type(block).name != "sculk_shrieker" || shriekers_.count(pos) != 0) return;
    const bool responds = registry_->get(block, "can_summon") == "true" && difficulty_ != 0 && gameRuleOn("spawn_wardens");
    if (responds) {
        if (gameTime_ < wardenCooldownUntil_) return;
        if (mobSim_) {
            for (const Mob& m : mobSim_->mobs()) {
                if (m.dead() || std::string_view(m.species->id) != "warden") continue;
                if (std::abs(m.x - pos[0]) <= 48.0 && std::abs(m.y - pos[1]) <= 48.0 && std::abs(m.z - pos[2]) <= 48.0) return;
            }
        }
        wardenWarning_ = std::min(kMaxWarning, wardenWarning_ + 1);
        wardenCooldownUntil_ = gameTime_ + kWarningCooldown;
        wardenDecayAt_ = gameTime_ + kWarningDecay;
    }
    setBlock(pos[0], pos[1], pos[2], registry_->with(block, "shrieking", "true"));
    shriekers_[pos] = gameTime_ + kShriekTicks;
    const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    playWorldSound("block.sculk_shrieker.shriek", SoundSource::Blocks, 2.0f, 0.6f + randomFloat() * 0.4f, &at);
    levelEventParticles(3007, pos[0], pos[1], pos[2], 0);  // SculkShriekerBlockEntity.tryShriek's levelEvent 3007: the ring of ten
}

// SculkShriekerBlock.tick and SculkShriekerBlockEntity.tryRespond: when the cry ends, the dark falls and something answers.
void GameSession::tickSculk() {
    if (remote_) return;
    tickCatalystSpreaders();
    if (wardenWarning_ > 0 && gameTime_ >= wardenDecayAt_) {
        --wardenWarning_;
        wardenDecayAt_ = gameTime_ + kWarningDecay;
    }
    for (auto it = shriekers_.begin(); it != shriekers_.end();) {
        if (gameTime_ < it->second) {
            ++it;
            continue;
        }
        const std::array<int, 3> pos = it->first;
        it = shriekers_.erase(it);
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(block).name != "sculk_shrieker") continue;
        setBlock(pos[0], pos[1], pos[2], registry_->with(block, "shrieking", "false"));
        if (registry_->get(block, "can_summon") != "true" || difficulty_ == 0 || !gameRuleOn("spawn_wardens") || wardenWarning_ <= 0) continue;
        if (wardenWarning_ < kMaxWarning || !summonWarden(pos)) {
            const char* reply = wardenWarning_ == 1   ? "entity.warden.nearby_close"
                                : wardenWarning_ == 2 ? "entity.warden.nearby_closer"
                                : wardenWarning_ == 3 ? "entity.warden.nearby_closest"
                                                      : "entity.warden.listening_angry";
            const std::array<double, 3> from = {pos[0] + randomInt(21) - 10 + 0.5, pos[1] + randomInt(21) - 10 + 0.5, pos[2] + randomInt(21) - 10 + 0.5};
            playWorldSound(reply, SoundSource::Hostile, 5.0f, 1.0f, &from);
        }
        const double dx = player_.x - pos[0], dy = player_.y - pos[1], dz = player_.z - pos[2];
        if (survivalBars() && dx * dx + dy * dy + dz * dz <= 40.0 * 40.0) addEffect("darkness", 260, 0, false);
    }
}

// SpawnUtil.trySpawnMob: twenty tries within five blocks across and six up or down, on something solid.
bool GameSession::summonWarden(const std::array<int, 3>& pos) {
    if (!mobSim_) return false;
    const Level& level = renderer_.level();
    for (int attempt = 0; attempt < 20; ++attempt) {
        const int x = pos[0] + randomInt(11) - 5, z = pos[2] + randomInt(11) - 5;
        for (int y = pos[1] + 6; y >= pos[1] - 6; --y) {
            if (collisionShapes().shape(level.block(x, y - 1, z)).empty()) continue;
            bool room = true;
            for (int dy = 0; dy < 3 && room; ++dy) room = collisionShapes().shape(level.block(x, y + dy, z)).empty();
            if (!room) continue;
            // Warden.finalizeSpawn (TRIGGERED): not persistent (a persistent one would keep its dig clock held and never dig), and it emerges
            Mob* warden = mobSim_->spawn("warden", x + 0.5, y, z + 0.5, false);
            if (warden == nullptr) return false;
            mobSim_->summonWarden(*warden);
            return true;
        }
    }
    return false;
}

// A sculk shrieker hears a sensor's tendrils click within eight blocks.
void GameSession::sculkClicked(const std::array<double, 3>& at) {
    if (remote_ || !survivalBars()) return;
    const int cx = static_cast<int>(std::floor(at[0])), cy = static_cast<int>(std::floor(at[1])), cz = static_cast<int>(std::floor(at[2]));
    const Level& level = renderer_.level();
    // (found first and cried after: a shriek changes the block, which the redstone may answer)
    std::vector<std::array<int, 3>> heard;
    for (int dy = -8; dy <= 8; ++dy) {
        for (int dz = -8; dz <= 8; ++dz) {
            for (int dx = -8; dx <= 8; ++dx) {
                if (dx * dx + dy * dy + dz * dz > 64) continue;
                const Block block = level.block(cx + dx, cy + dy, cz + dz);
                if (!registry_->isAir(block) && registry_->type(block).name == "sculk_shrieker") heard.push_back({cx + dx, cy + dy, cz + dz});
            }
        }
    }
    for (const std::array<int, 3>& pos : heard) shriek(pos);
}

}  // namespace falcon
