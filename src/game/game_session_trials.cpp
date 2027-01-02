// The trial chambers' two blocks: the trial spawner (TrialSpawner, TrialSpawnerState, TrialSpawnerStateData) and the vault
// (VaultBlockEntity, VaultState). Their state lives in the block storages, so it is saved with the world.
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/mob.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/raycast.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>

namespace falcon {

namespace {

constexpr int kTrialCooldown = 36000;   // TrialSpawner.FullConfig.targetCooldownLength
constexpr double kTrialPlayerRange = 14.0;
constexpr double kTrialTrackRange = 47.0;  // TrialSpawner.MAX_MOB_TRACKING_DISTANCE
constexpr int kTrialEjectGap = 30;
constexpr int kOminousItemGap = 160;    // ticks_between_item_spawners

struct TrialPotential {
    std::string mob, equipment;
    int size = 0;
    bool baby = false;
    int weight = 1;
};

// TrialSpawnerConfig, with its builder's defaults.
struct TrialConfig {
    int spawnRange = 4;
    float total = 6.0f, simultaneous = 2.0f;
    int between = 40;
    std::vector<TrialPotential> potentials;
    std::vector<std::pair<std::string, int>> eject{{"spawners/trial_chamber/consumables", 1}, {"spawners/trial_chamber/key", 1}};
    std::string ominousItems = "spawners/trial_chamber/items_to_drop_when_ominous";
};

std::string withoutNamespace(std::string id) {
    if (const std::size_t colon = id.find(':'); colon != std::string::npos) id.erase(0, colon + 1);
    return id;
}

const TrialConfig& trialConfig(const std::filesystem::path& dataRoot, const std::string& config, bool ominous) {
    static std::map<std::filesystem::path, TrialConfig> cache;
    const std::filesystem::path path =
        config.empty() ? std::filesystem::path() : dataRoot / "data/minecraft/trial_spawner" / config / (ominous ? "ominous.json" : "normal.json");
    const auto found = cache.find(path);
    if (found != cache.end()) return found->second;
    TrialConfig out;
    std::ifstream in(path, std::ios::binary);
    const nlohmann::json doc = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
    if (doc.is_object()) {
        out.spawnRange = doc.value("spawn_range", out.spawnRange);
        out.total = doc.value("total_mobs", out.total);
        out.simultaneous = doc.value("simultaneous_mobs", out.simultaneous);
        out.between = doc.value("ticks_between_spawn", out.between);
        for (const auto& entry : doc.value("spawn_potentials", nlohmann::json::array())) {
            const nlohmann::json data = entry.value("data", nlohmann::json::object());
            const nlohmann::json entity = data.value("entity", nlohmann::json::object());
            TrialPotential p;
            p.mob = withoutNamespace(entity.value("id", std::string()));
            p.size = entity.value("Size", 0);
            p.baby = entity.value("IsBaby", 0) != 0;
            p.equipment = withoutNamespace(data.value("equipment", nlohmann::json::object()).value("loot_table", std::string()));
            p.weight = std::max(1, entry.value("weight", 1));
            if (!p.mob.empty()) out.potentials.push_back(std::move(p));
        }
        if (const auto eject = doc.find("loot_tables_to_eject"); eject != doc.end() && eject->is_array()) {
            out.eject.clear();
            for (const auto& entry : *eject) out.eject.emplace_back(withoutNamespace(entry.value("data", std::string())), std::max(1, entry.value("weight", 1)));
        }
        if (const std::string items = doc.value("items_to_drop_when_ominous", std::string()); !items.empty()) out.ominousItems = withoutNamespace(items);
    }
    return cache.emplace(path, std::move(out)).first->second;
}

}  // namespace

// TrialSpawner.addDetectPlayerParticles, addSpawnParticles, addEjectItemParticles and addBecomeOminousParticles.
void GameSession::trialBurst(const std::array<int, 3>& pos, const char* first, const char* second, int count, double spread) {
    for (int i = 0; i < count; ++i) {
        const double x = pos[0] + 0.5 + (randomFloat() - 0.5) * spread;
        const double y = pos[1] + 0.5 + (randomFloat() - 0.5) * spread;
        const double z = pos[2] + 0.5 + (randomFloat() - 0.5) * spread;
        particles_.spawnNamed(first, x, y, z, 0.0, 0.0, 0.0);
        if (second != nullptr) particles_.spawnNamed(second, x, y, z, 0.0, 0.0, 0.0);
    }
}

// DefaultDispenseItemBehavior.spawnItem, thrown upward from 1.2 above the block's floor with an accuracy of 2.
void GameSession::tossUpward(const std::array<int, 3>& pos, ItemStack stack) {
    const auto triangle = [this](double middle, double spread) { return middle + spread * (static_cast<double>(randomFloat()) - randomFloat()); };
    itemEntities_.spawn(std::move(stack), pos[0] + 0.5, pos[1] + 1.2 - 0.125, pos[2] + 0.5, triangle(0.0, 0.034455), triangle(0.2, 0.034455), triangle(0.0, 0.034455), 10,
                        randomFloat() * 6.2831855f);
}

// PlayerDetector: a survival or adventure player within the range, with no block between (the spawner's and the vault's).
bool GameSession::trialSeesPlayer(const std::array<int, 3>& pos, double range) const {
    if (!survivalBars() || vitals_.health <= 0.0f) return false;
    const std::array<double, 3> eye{player_.x, player_.eyeY(), player_.z};
    std::array<double, 3> to{pos[0] + 0.5 - eye[0], pos[1] + 0.5 - eye[1], pos[2] + 0.5 - eye[2]};
    const double distance = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
    if (distance > range) return false;
    if (distance < 1.0e-6) return true;
    for (double& v : to) v /= distance;
    const auto hit = raycastBlocks(renderer_.level(), eye, to, distance);
    return !hit || (hit->x == pos[0] && hit->y == pos[1] && hit->z == pos[2]);
}

void GameSession::tickTrials() {
    if (remote_ || !registry_ || !loot_) return;
    tickOminousDrops();
    // A change of state goes back into the block after the loop: putting a block down may touch the storages being walked.
    std::vector<std::pair<std::array<int, 3>, Block>> changed;
    for (auto& [pos, allocation] : storages_.all()) {
        BlockStorage& storage = *allocation;
        if (storage.kind != StorageKind::TrialSpawner && storage.kind != StorageKind::Vault) continue;
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (storageKindOf(registry_->type(block).name) != storage.kind) continue;
        const Block next = storage.kind == StorageKind::Vault ? tickVault(storage.vault, pos, block) : tickTrialSpawner(storage.trial, pos, block);
        if (next != block) changed.emplace_back(pos, next);
    }
    for (const auto& [pos, block] : changed) setBlock(pos[0], pos[1], pos[2], block);
}

Block GameSession::tickTrialSpawner(TrialState& trial, const std::array<int, 3>& pos, Block block) {
    const std::string state(registry_->get(block, "trial_spawner_state"));
    bool ominous = registry_->get(block, "ominous") == "true";
    const TrialConfig* config = &trialConfig(dataRoot_, trial.config, ominous);
    const bool hasMob = !trial.mob.empty() || !config->potentials.empty();
    const std::array<double, 3> at{pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    const auto sound = [&](const char* event, float volume, float pitch) { playWorldSound(event, SoundSource::Blocks, volume, pitch, &at); };
    const auto varied = [&](const char* event) { sound(event, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f); };
    const auto to = [&](const char* next) { return registry_->with(registry_->with(block, "trial_spawner_state", next), "ominous", ominous ? "true" : "false"); };

    // TrialSpawnerState's particles, and the hum of one that can still spawn.
    const bool spawning = state == "waiting_for_players" || state == "active";
    // TrialSpawner.tickClient: a spawner with a spinning mob (TrialSpawnerState.hasSpinningMob: waiting for players at 200, active at 1000) turns it
    // by that speed over the ticks until the next spawn plus 200.
    if (spawning) {
        const double speed = state == "active" ? 1000.0 : 200.0;
        const double untilSpawn = std::max(0.0, static_cast<double>(trial.nextSpawnAt - gameTime_));
        trial.oSpin = trial.spin;
        trial.spin = std::fmod(trial.spin + speed / (untilSpawn + 200.0), 360.0);
    }
    const char* flame = ominous ? "soul_fire_flame" : "small_flame";
    const auto about = [&](const char* name, double reach) {
        particles_.spawnNamed(name, at[0] + (randomFloat() - 0.5) * reach, at[1] + (randomFloat() - 0.5) * reach, at[2] + (randomFloat() - 0.5) * reach, 0.0, 0.0, 0.0);
    };
    if (state == "active") {
        about("smoke", 1.0);
        about(ominous ? "soul_fire_flame" : "flame", 1.0);
    } else if (state == "cooldown") {
        if (randomFloat() < 1.0f / 3.0f) about("smoke", 0.9);
        if (gameTime_ % 20 == 0) {
            for (int i = 20 + static_cast<int>(randomFloat() * 4.0f); i > 0; --i) particles_.spawnNamed("smoke", at[0], at[1] + 0.5, at[2], 0.0, 0.0, 0.0);
        }
    } else if (state != "inactive" && randomFloat() < 0.5f) {
        about(flame, 0.9);
    }
    if (spawning && randomFloat() <= 0.02f) {
        sound(ominous ? "block.trial_spawner.ambient_ominous" : "block.trial_spawner.ambient", randomFloat() * 0.25f + 0.75f, randomFloat() + 0.5f);
    }

    // current_mobs: one that died or wandered off is forgotten, and the next waits its turn again.
    if (mobSim_) {
        const auto gone = [&](int id) {
            const Mob* m = mobSim_->find(id);
            if (m == nullptr || m->dead()) return true;
            const double dx = m->x - at[0], dy = m->y - at[1], dz = m->z - at[2];
            return dx * dx + dy * dy + dz * dz > kTrialTrackRange * kTrialTrackRange;
        };
        const std::size_t before = trial.mobs.size();
        trial.mobs.erase(std::remove_if(trial.mobs.begin(), trial.mobs.end(), gone), trial.mobs.end());
        if (trial.mobs.size() != before) trial.nextSpawnAt = gameTime_ + config->between;
    }

    const bool allowed = gameRuleOn("spawner_blocks_work") && gameRuleOn("spawn_mobs") && difficulty_ != 0;
    if (state == "inactive") return hasMob ? to("waiting_for_players") : block;

    // tryDetectPlayers, every twenty ticks. An ominous effect on the one it finds makes the trial an ominous one.
    const bool cooling = state == "cooldown";
    if (state != "waiting_for_reward_ejection" && state != "ejecting_reward" && (gameTime_ + pos[0] + pos[2]) % 20 == 0 && allowed && !(cooling && ominous) &&
        trialSeesPlayer(pos, kTrialPlayerRange)) {
        bool turned = false;
        if (!ominous && (hasEffect("trial_omen") || hasEffect("bad_omen"))) {
            if (hasEffect("bad_omen") && !hasEffect("trial_omen")) {
                const int level = effectAmplifier("bad_omen") + 1;
                removeEffect("bad_omen");
                addEffect("trial_omen", 18000 * level, 0, true);
            }
            ominous = turned = true;
            config = &trialConfig(dataRoot_, trial.config, true);
            // resetAfterBecomingOminous: what is out is taken away and the trial starts over.
            for (const int id : trial.mobs) {
                if (Mob* m = mobSim_ ? mobSim_->find(id) : nullptr; m != nullptr) {
                    for (int i = 0; i < 20; ++i) particles_.spawnNamed("smoke", m->x, m->y + randomFloat() * m->height, m->z, 0.0, 0.0, 0.0);
                    m->health = 0.0f;
                    m->deathTime = 100;
                }
            }
            trial.mobs.clear();
            trial.spawned = 0;
            trial.nextSpawnAt = gameTime_ + config->between;
            trial.cooldownEndsAt = gameTime_ + kOminousItemGap;
            trial.detected = false;
            sound("block.trial_spawner.ominous_activate", 1.0f, 1.0f);
            trialBurst(pos, "trial_omen", "soul_fire_flame", 20, 2.0);
        }
        if ((!cooling || turned) && !trial.detected) {
            trial.detected = true;
            trial.nextSpawnAt = std::max<std::int64_t>(gameTime_ + 40, trial.nextSpawnAt);
            if (!turned) {
                varied("block.trial_spawner.detect_player");
                for (int i = 0; i < 35; ++i) {
                    particles_.spawnNamed(ominous ? "trial_spawner_detection_ominous" : "trial_spawner_detection", at[0] + (randomFloat() * 2.0 - 1.0) * 0.65,
                                          pos[1] + 0.1 + randomFloat() * 0.8, at[2] + (randomFloat() * 2.0 - 1.0) * 0.65, 0.0, 0.0, 0.0);
                }
            }
        }
        if (cooling && turned) return to("active");
    }

    if (state == "waiting_for_players") {
        if (!allowed) return block;
        if (!hasMob) return to("inactive");
        return trial.detected ? to("active") : block;
    }
    if (state == "active") {
        if (!allowed) {
            trial.spawned = 0;
            trial.detected = false;
            return to("waiting_for_players");
        }
        if (!hasMob) return to("inactive");
        if (ominous && gameTime_ >= trial.cooldownEndsAt) startOminousDrop(trial, pos, config->ominousItems);
        if (trial.spawned >= static_cast<int>(config->total)) {
            if (!trial.mobs.empty()) return to("active");
            trial.cooldownEndsAt = gameTime_ + kTrialCooldown;
            trial.spawned = 0;
            trial.nextSpawnAt = 0;
            return to("waiting_for_reward_ejection");
        }
        if (gameTime_ >= trial.nextSpawnAt && static_cast<int>(trial.mobs.size()) < static_cast<int>(config->simultaneous)) {
            if (const int id = spawnTrialMob(trial, pos, ominous); id != 0) {
                trial.mobs.push_back(id);
                ++trial.spawned;
                trial.nextSpawnAt = gameTime_ + config->between;
            }
        }
        return to("active");
    }
    const std::int64_t since = gameTime_ - (trial.cooldownEndsAt - kTrialCooldown);
    if (state == "waiting_for_reward_ejection") {
        if (since < 40) return block;
        sound("block.trial_spawner.open_shutter", 1.0f, 1.0f);
        return to("ejecting_reward");
    }
    if (state == "ejecting_reward") {
        if (since % kTrialEjectGap != 0) return block;
        if (!trial.detected) {
            sound("block.trial_spawner.close_shutter", 1.0f, 1.0f);
            trial.ejecting.clear();
            return to("cooldown");
        }
        if (trial.ejecting.empty()) {
            int sum = 0;
            for (const auto& entry : config->eject) sum += entry.second;
            int pick = static_cast<int>(randomFloat() * static_cast<float>(sum));
            for (const auto& entry : config->eject) {
                if ((pick -= entry.second) < 0) {
                    trial.ejecting = entry.first;
                    break;
                }
            }
        }
        std::vector<ItemStack> drops = loot_->roll(trial.ejecting, rng_);
        if (!drops.empty()) {
            for (ItemStack& stack : drops) {
                if (!stack.isEmpty()) tossUpward(pos, std::move(stack));
            }
            varied("block.trial_spawner.eject_item");
            trialBurst(pos, "small_flame", "smoke", 20, 0.2);
        }
        trial.detected = false;  // (one player is registered: one reward)
        return block;
    }
    // cooldown
    if (gameTime_ < trial.cooldownEndsAt) return to("cooldown");
    ominous = false;
    trial.mobs.clear();
    trial.spawned = 0;
    trial.detected = false;
    trial.nextSpawnAt = trial.cooldownEndsAt = 0;
    return to("waiting_for_players");
}

// TrialSpawnerStateData.getOrCreateDisplayEntity: the mob the spinning display shows is the one the spawner will spawn next, which a spawn egg set
// or a weighted potential of the config chose. The game picks it once at random; here `seed` (the spawner's place) makes the same pick each frame.
std::string session::trialDisplayMob(const std::filesystem::path& dataRoot, const TrialState& trial, bool ominous, std::uint32_t seed) {
    if (!trial.mob.empty()) return trial.mob;
    const TrialConfig& config = trialConfig(dataRoot, trial.config, ominous);
    int sum = 0;
    for (const TrialPotential& p : config.potentials) sum += p.weight;
    if (sum <= 0) return {};
    int roll = static_cast<int>(seed % static_cast<std::uint32_t>(sum));
    for (const TrialPotential& p : config.potentials) {
        if ((roll -= p.weight) < 0) return p.mob;
    }
    return {};
}

// TrialSpawner.spawnMob: somewhere within reach that has room and can be seen from the spawner; light does not matter.
int GameSession::spawnTrialMob(TrialState& trial, const std::array<int, 3>& pos, bool ominous) {
    if (!mobSim_) return 0;
    const TrialConfig& config = trialConfig(dataRoot_, trial.config, ominous);
    TrialPotential picked;
    if (!trial.mob.empty()) {
        picked.mob = trial.mob;
    } else {
        int sum = 0;
        for (const TrialPotential& p : config.potentials) sum += p.weight;
        int roll = static_cast<int>(randomFloat() * static_cast<float>(sum));
        for (const TrialPotential& p : config.potentials) {
            if ((roll -= p.weight) < 0) {
                picked = p;
                break;
            }
        }
    }
    const double x = pos[0] + (static_cast<double>(randomFloat()) - randomFloat()) * config.spawnRange + 0.5;
    const double y = pos[1] + static_cast<int>(randomFloat() * 3.0f) - 1;
    const double z = pos[2] + (static_cast<double>(randomFloat()) - randomFloat()) * config.spawnRange + 0.5;
    const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
    if (by <= kMinY || by >= kMaxY - 2) return 0;
    for (int dy = 0; dy < 2; ++dy) {
        if (!collisionShapes().shape(renderer_.level().block(bx, by + dy, bz)).empty()) return 0;
    }
    std::array<double, 3> to{x - (pos[0] + 0.5), y - (pos[1] + 0.5), z - (pos[2] + 0.5)};
    const double distance = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
    if (distance > 1.0) {
        for (double& v : to) v /= distance;
        // (from just outside the spawner, which would otherwise stop the look itself)
        const std::array<double, 3> from{pos[0] + 0.5 + to[0], pos[1] + 0.5 + to[1], pos[2] + 0.5 + to[2]};
        if (raycastBlocks(renderer_.level(), from, to, distance - 1.0)) return 0;
    }
    Mob* mob = mobSim_->spawn(picked.mob, x, y, z, true);
    if (mob == nullptr) return 0;
    mob->yaw = mob->yawo = randomFloat() * 360.0f - 180.0f;
    if (picked.size > 0) mobSim_->setCubeSize(*mob, picked.size);
    const int id = mob->id;
    if (picked.baby) mobSim_->setAge(id, -24000);
    if (!picked.equipment.empty()) {
        for (ItemStack& stack : loot_->roll(picked.equipment, rng_)) {
            if (stack.isEmpty()) continue;
            const auto slot = static_cast<std::size_t>(mobSlotFor(stack));
            mob->equipment[slot] = std::move(stack);
            mob->equipmentDropChance[slot] = 0.0f;
        }
    }
    const char* flame = ominous ? "soul_fire_flame" : "flame";
    trialBurst(pos, "smoke", flame, 20, 2.0);
    trialBurst({bx, by, bz}, "smoke", flame, 20, 2.0);
    const std::array<double, 3> where{x, y, z};
    playWorldSound("block.trial_spawner.spawn_mob", SoundSource::Blocks, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f, &where);
    return id;
}

// TrialSpawnerState.spawnOminousOminousItemSpawner: something to be thrown down appears over the player or one of the trial's mobs.
void GameSession::startOminousDrop(TrialState& trial, const std::array<int, 3>& pos, const std::string& table) {
    std::vector<ItemStack> choices = loot_->roll(table, rng_);
    if (choices.empty() || !trialSeesPlayer(pos, kTrialPlayerRange)) return;
    OminousDrop drop;
    drop.item = choices[static_cast<std::size_t>(randomFloat() * static_cast<float>(choices.size())) % choices.size()];
    if (drop.item.isEmpty()) return;
    drop.item.count = 1;
    drop.x = player_.x;
    drop.y = player_.y + 1.8;
    drop.z = player_.z;
    if (mobSim_ && !trial.mobs.empty() && randomFloat() < 0.5f) {
        if (const Mob* m = mobSim_->find(trial.mobs[static_cast<std::size_t>(randomFloat() * static_cast<float>(trial.mobs.size())) % trial.mobs.size()]); m != nullptr) {
            drop.x = m->x;
            drop.y = m->y + m->height;
            drop.z = m->z;
        }
    }
    drop.y += 2.0 + static_cast<int>(randomFloat() * 4.0f);
    drop.delay = 60 + static_cast<int>(randomFloat() * 61.0f);
    drop.dimension = dimension_;
    const std::array<double, 3> where{drop.x, drop.y, drop.z};
    playWorldSound("block.trial_spawner.spawn_item_begin", SoundSource::Blocks, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f, &where);
    ominousDrops_.push_back(std::move(drop));
    trial.cooldownEndsAt = gameTime_ + kOminousItemGap;
}

// OminousItemSpawner.tick: it waits, then a projectile is shot downward and anything else simply falls.
void GameSession::tickOminousDrops() {
    for (OminousDrop& drop : ominousDrops_) {
        if (drop.dimension != dimension_) continue;
        const std::array<double, 3> where{drop.x, drop.y, drop.z};
        if (gameTime_ % 5 == 0) {
            for (int i = 0; i < 3; ++i) {
                particles_.spawnNamed("ominous_spawning", drop.x, drop.y, drop.z, (randomFloat() - 0.5) * 0.8, (randomFloat() - 0.5) * 0.8, (randomFloat() - 0.5) * 0.8);
            }
        }
        if (drop.delay == 36) playWorldSound("block.trial_spawner.about_to_spawn_item", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (--drop.delay > 0) continue;
        const std::string& name = drop.item.type().name;
        if (name.find("potion") != std::string::npos) {
            LocalPotion potion;
            potion.contents = potionOfStack(drop.item);
            potion.item = drop.item.item;
            potion.dimension = drop.dimension;
            potion.x = potion.xo = drop.x;
            potion.y = potion.yo = drop.y;
            potion.z = potion.zo = drop.z;
            potion.vy = -0.5;
            potions_.push_back(std::move(potion));
        } else if (mobSim_ && name.find("arrow") != std::string::npos) {
            mobSim_->shoot(Projectile::Kind::Arrow, drop.x, drop.y, drop.z, 0.0, -1.1, 0.0, 2.0f, 0);
            if (!mobSim_->projectiles().empty()) mobSim_->projectiles().back().effects = arrowHitEffects(drop.item);
        } else if (mobSim_ && name == "fire_charge") {
            mobSim_->shoot(Projectile::Kind::SmallFireball, drop.x, drop.y, drop.z, 0.0, -0.1, 0.0, 5.0f, 0);
        } else if (mobSim_ && name == "wind_charge") {
            mobSim_->shoot(Projectile::Kind::WindCharge, drop.x, drop.y, drop.z, 0.0, -1.0, 0.0, 1.0f, 0);
        } else {
            itemEntities_.spawn(drop.item, drop.x, drop.y, drop.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
        }
        playWorldSound("block.trial_spawner.spawn_item", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
    ominousDrops_.erase(std::remove_if(ominousDrops_.begin(), ominousDrops_.end(), [](const OminousDrop& d) { return d.delay <= 0; }), ominousDrops_.end());
}

Block GameSession::tickVault(VaultData& vault, const std::array<int, 3>& pos, Block block) {
    const std::string state(registry_->get(block, "vault_state"));
    const bool ominous = registry_->get(block, "ominous") == "true";
    const std::array<double, 3> at{pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    const auto sound = [&](const char* event, float volume, float pitch) { playWorldSound(event, SoundSource::Blocks, volume, pitch, &at); };
    const char* flame = ominous ? "soul_fire_flame" : "small_flame";
    // VaultBlockEntity.Server.tick (shouldCycleDisplayItem): while it is active, every 20 ticks the item it shows is one of a fresh roll of the reward
    // table (getRandomDisplayItemFromLootTable: a random one of the results, or none when there are none).
    if (gameTime_ % 20 == 0 && state == "active") {
        std::vector<ItemStack> shown = loot_->roll(ominous ? "chests/trial_chambers/reward_ominous" : "chests/trial_chambers/reward", rng_);
        shown.erase(std::remove_if(shown.begin(), shown.end(), [](const ItemStack& s) { return s.isEmpty(); }), shown.end());
        vault.display = shown.empty() ? ItemStack() : shown[static_cast<std::size_t>(randomInt(static_cast<int>(shown.size())))];
    }
    const bool open = state != "inactive";
    // VaultBlockEntity.Client: smoke in the cage, flames and a hum once it is awake, and the link to the player.
    if (randomFloat() <= 0.5f) {
        const double x = at[0] + (randomFloat() - 0.5) * 0.8, y = at[1] + (randomFloat() - 0.5) * 0.8, z = at[2] + (randomFloat() - 0.5) * 0.8;
        particles_.spawnNamed("smoke", x, y, z, 0.0, 0.0, 0.0);
        if (open) particles_.spawnNamed(flame, x, y, z, 0.0, 0.0, 0.0);
    }
    if (open && randomFloat() <= 0.02f) sound("block.vault.ambient", randomFloat() * 0.25f + 0.75f, randomFloat() + 0.5f);
    if (open && gameTime_ % 20 == 0 && trialSeesPlayer(pos, 4.5)) {
        for (int i = 2 + static_cast<int>(randomFloat() * 4.0f); i > 0; --i) {
            particles_.spawnNamed("vault_connection", at[0], at[1], at[2], player_.x - at[0] + randomFloat() - 0.5, player_.y + 1.4 - at[1], player_.z - at[2] + randomFloat() - 0.5);
        }
    }

    if (gameTime_ < vault.resumeAt) return block;
    const auto to = [&](const char* next) {
        if (state == next) return block;
        if (std::string_view(next) == "active") {
            trialBurst(pos, flame, "smoke", 20, 0.9);
            sound("block.vault.activate", 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
        } else if (std::string_view(next) == "inactive") {
            trialBurst(pos, flame, nullptr, 20, 0.9);
            sound("block.vault.deactivate", 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
        } else if (std::string_view(next) == "ejecting") {
            sound("block.vault.open_shutter", 1.0f, 1.0f);
        }
        return registry_->with(block, "vault_state", next);
    };
    // A rewarded player is not "connected": the vault stays shut to them.
    const auto connected = [&](double range) { return !vault.rewarded && trialSeesPlayer(pos, range) ? "active" : "inactive"; };
    if (state == "unlocking") {
        vault.resumeAt = gameTime_ + 20;
        return to("ejecting");
    }
    if (state == "ejecting") {
        vault.resumeAt = gameTime_ + 20;
        if (vault.eject.empty()) {
            sound("block.vault.close_shutter", 1.0f, 1.0f);
            return to(connected(4.5));
        }
        const float progress = 1.0f - static_cast<float>(vault.eject.size()) / static_cast<float>(std::max(1, vault.total));
        tossUpward(pos, std::move(vault.eject.back()));
        vault.eject.pop_back();
        trialBurst(pos, "small_flame", "smoke", 20, 0.2);
        sound("block.vault.eject_item", 1.0f, 0.8f + 0.4f * progress);
        return block;
    }
    vault.resumeAt = gameTime_ + 20;
    return to(connected(open ? 4.5 : 4.0));
}

// VaultBlock.useItemOn with its key, and a spawn egg on a trial spawner (TrialSpawner.overrideEntityToSpawn).
bool GameSession::useTrialBlock(ItemStack& stack, const BlockHit& hit) {
    if (remote_ || !registry_ || stack.isEmpty()) return false;
    const std::array<int, 3> pos{hit.x, hit.y, hit.z};
    const Block block = renderer_.level().block(hit.x, hit.y, hit.z);
    const std::string& name = registry_->type(block).name;
    const std::array<double, 3> at{hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const auto spend = [&] {
        if (creative()) return;
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    };
    if (name == "trial_spawner") {
        const std::string& egg = stack.type().spawnEntityOrDerived();
        if (egg.empty() || mobSpecies(egg) == nullptr) return false;
        TrialState& trial = storages_.ensure(pos, StorageKind::TrialSpawner).trial;
        trial.mob = egg;
        trial.mobs.clear();
        trial.spawned = 0;
        trial.detected = false;
        playWorldSound("block.spawner.place", SoundSource::Blocks, 1.0f, 1.0f, &at);
        setBlock(hit.x, hit.y, hit.z, registry_->with(block, "trial_spawner_state", "inactive"));
        spend();
        return true;
    }
    if (name != "vault" || !loot_ || registry_->get(block, "vault_state") != "active") return false;
    const bool ominous = registry_->get(block, "ominous") == "true";
    VaultData& vault = storages_.ensure(pos, StorageKind::Vault).vault;
    const auto refuse = [&](const char* event) {
        if (gameTime_ < vault.failSoundAt) return;
        vault.failSoundAt = gameTime_ + 15;
        playWorldSound(event, SoundSource::Blocks, 1.0f, 1.0f, &at);
    };
    if (stack.type().name != (ominous ? "ominous_trial_key" : "trial_key")) {
        refuse("block.vault.insert_item_fail");
        return true;
    }
    if (vault.rewarded) {
        refuse("block.vault.reject_rewarded_player");
        return true;
    }
    std::vector<ItemStack> rolled = loot_->roll(ominous ? "chests/trial_chambers/reward_ominous" : "chests/trial_chambers/reward", rng_);
    rolled.erase(std::remove_if(rolled.begin(), rolled.end(), [](const ItemStack& s) { return s.isEmpty(); }), rolled.end());
    if (rolled.empty()) return true;
    addStat("used/" + stack.type().name);
    spend();
    vault.total = static_cast<int>(rolled.size());
    vault.eject = std::move(rolled);
    vault.display = vault.eject.back();  // (Server.unlock: sharedData.setDisplayItem(serverData.getNextItemToEject()), the one that comes out first)
    vault.rewarded = true;
    vault.resumeAt = gameTime_ + 14;
    playWorldSound("block.vault.insert_item", SoundSource::Blocks, 1.0f, 1.0f, &at);
    setBlock(hit.x, hit.y, hit.z, registry_->with(block, "vault_state", "unlocking"));
    return true;
}

}  // namespace falcon
