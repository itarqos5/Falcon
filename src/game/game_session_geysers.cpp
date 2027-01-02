// Potent sulfur: the nausea of its gas and the geyser it makes over water (PotentSulfurBlock, PotentSulfurBlockEntity).
// The countdown to the next eruption is not saved with the world.
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/fluids.hpp"
#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {

constexpr int kReachAcross = 16, kReachUpDown = 24;  // where sulfur is looked for round the player
constexpr int kWaterAbove = 4;                       // PotentSulfurBlock.ALLOWED_WATER_BLOCKS_ABOVE

}  // namespace

void GameSession::tickGeysers() {
    if (remote_ || !registry_) return;
    const Level& level = renderer_.level();
    const Block sulfur = registry_->parse("potent_sulfur").value_or(Block::Air);
    if (registry_->isAir(sulfur)) return;
    const auto isSulfur = [&](Block b) { return registry_->state(b).block == registry_->state(sulfur).block; };

    if (gameTime_ % 40 == 0) {
        const int cx = static_cast<int>(std::floor(player_.x)), cy = static_cast<int>(std::floor(player_.y)), cz = static_cast<int>(std::floor(player_.z));
        for (int y = cy - kReachUpDown; y <= cy + kReachUpDown; ++y) {
            for (int z = cz - kReachAcross; z <= cz + kReachAcross; ++z) {
                for (int x = cx - kReachAcross; x <= cx + kReachAcross; ++x) {
                    if (const Block b = level.block(x, y, z); !registry_->isAir(b) && isSulfur(b)) geysers_.try_emplace({x, y, z});
                }
            }
        }
    }

    // A cell gas and the jet pass through: air, water, or anything with nothing to stand on.
    const auto passable = [&](int x, int y, int z) { return collisionShapes().shape(level.block(x, y, z)).empty(); };
    const auto isSource = [&](int x, int y, int z) { return FluidSimulator::waterAt(level.block(x, y, z)).source; };

    for (auto it = geysers_.begin(); it != geysers_.end();) {
        const std::array<int, 3> pos = it->first;
        const auto [x, y, z] = pos;
        Block block = level.block(x, y, z);
        const bool far = std::abs(x - player_.x) > kReachAcross * 2 || std::abs(z - player_.z) > kReachAcross * 2;
        if (far || !isSulfur(block)) {
            it = geysers_.erase(it);
            continue;
        }
        Geyser& geyser = it->second;
        ++it;

        // PotentSulfurBlock.validBlockState: what is over it and under it says what it does.
        const std::string_view now = registry_->get(block, "potent_sulfur_state");
        std::string_view next = "dry";
        if (isSource(x, y + 1, z)) {
            const Block below = level.block(x, y - 1, z);
            const std::string& under = registry_->type(below).name;
            if (under == "lava" && registry_->get(below, "level") == "0") {
                next = "continuous";
            } else if (under == "magma_block") {
                next = now == "erupting" ? "erupting" : "dormant";
                if (now != "erupting" && now != "dormant") geyser.countdown = -1;
            } else {
                next = "wet";
            }
        }
        if (next == "dry") {
            if (now != "dry") setBlock(x, y, z, registry_->with(block, "potent_sulfur_state", "dry"));
            continue;
        }

        // findNoxiousGasSourceBlock: the first open cell over the water, if there are no more than four blocks of it.
        int top = y + 1;
        while (top <= y + kWaterAbove + 1 && isSource(x, top, z)) ++top;
        const bool open = top <= y + kWaterAbove + 1 && passable(x, top, z);
        const int water = top - y - 1;

        // SERVER_WAITING_COUNTDOWN_TICKER, in seconds.
        if (open && (next == "dormant" || next == "erupting") && gameTime_ % 20 == 0) {
            if (geyser.countdown <= 0) geyser.countdown = next == "dormant" ? 10 * (water - 1) + 15 + randomInt(16) : water - 1 + 1 + randomInt(2);
            if (geyser.countdown > 0) --geyser.countdown;
            if (geyser.countdown == 0) next = next == "dormant" ? "erupting" : "dormant";
        }
        if (next != now) {
            setBlock(x, y, z, registry_->with(block, "potent_sulfur_state", std::string(next)));
            if (next == "erupting" || next == "continuous") {  // PotentSulfurBlock.onPlace
                geyser.eruption = gameTime_;
                const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
                playWorldSound(next == "continuous" ? "block.potent_sulfur.geyser_continuous_eruption" : "block.potent_sulfur.geyser_eruption", SoundSource::Blocks, 1.0f, 1.0f, &at);
            }
        }
        if (!open) continue;

        const double mx = x + 0.5, my = top + 0.5, mz = z + 0.5;  // the middle of the open cell
        // canBeReachedByNoxiousGas: within three blocks of the middle, an open cell with water under it.
        const auto reached = [&](double px, double py, double pz) {
            const int bx = static_cast<int>(std::floor(px)), by = static_cast<int>(std::floor(py)), bz = static_cast<int>(std::floor(pz));
            const double dx = px - mx, dy = py - my, dz = pz - mz;
            return dx * dx + dy * dy + dz * dz <= 9.0 && passable(bx, by, bz) && isSource(bx, static_cast<int>(std::floor(py - 1.0)), bz);
        };

        if (next == "wet" || next == "dormant") {
            // SERVER_NAUSEA_EFFECT_TICKER and NoxiousGasCloudParticle.
            if (gameTime_ % 10 == 0 && survivalBars()) {
                const double eyeY = player_.eyeY();
                if (std::abs(player_.x - mx) <= 3.3 && std::abs(player_.z - mz) <= 3.3 && reached(player_.x, eyeY, player_.z)) addEffect("nausea", 80, 0, true, true);
            }
            if (gameTime_ % 2 == 0) {
                const double turn = static_cast<double>(randomFloat()) * 6.283185307179586, out = static_cast<double>(randomFloat()) * 3.0;
                const double px = mx + std::cos(turn) * out, pz = mz + std::sin(turn) * out;
                if (reached(px, my - 0.25, pz)) particles_.spawnNamed("noxious_gas", px, my - 0.25, pz, 0.0, 0.0, 0.0, true);
            }
            continue;
        }

        // CLIENT_GEYSER_PLUME_TICKER and GeyserEruptionParticle.
        const std::int64_t since = gameTime_ - geyser.eruption;
        particles_.spawnGeyser(mx, top, mz, water, static_cast<int>(since % 20));
        if (since % 40 == 0) {
            const std::array<double, 3> at = {mx, my, mz};
            playWorldSound(next == "continuous" ? "block.potent_sulfur.geyser_continuous_eruption_active" : "block.potent_sulfur.geyser_eruption_active", SoundSource::Blocks, 1.0f, 1.0f, &at);
        }

        // LAUNCH_ENTITY_TICKER: whatever stands in the jet is thrown up, as far as nothing is in its way.
        int height = 0;
        while (height < 6 * water && passable(x, y + 1 + height, z)) ++height;
        const double limit = 0.3 + water * 0.1, ceiling = y + 1 + std::max(1, height);
        const auto inJet = [&](double ex, double ey, double ez, double half, double tall) {
            return std::abs(ex - mx) < 0.5 + half && std::abs(ez - mz) < 0.5 + half && ey < ceiling && ey + tall > y + 1;
        };
        if (!player_.flying && !riding() && gameType() != 3 && inJet(player_.x, player_.y, player_.z, 0.3, 1.8) && player_.vy < limit) {
            player_.vy += 0.2;
            player_.resetFallDistance();
        }
        if (mobSim_) {
            for (Mob& m : mobSim_->mobs()) {
                if (!m.dead() && inJet(m.x, m.y, m.z, 0.3, 1.0) && m.vy < limit) m.vy += 0.2;
            }
        }
        for (ItemEntity& item : itemEntities_.items()) {
            if (inJet(item.x, item.y, item.z, 0.125, 0.25) && item.vy < limit) item.vy += 0.2;
        }
    }
}

}  // namespace falcon
