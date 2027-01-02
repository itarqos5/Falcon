// The music a world asks for, every tick (Minecraft.getSituationalMusic), and the cave mood of the dark (BiomeAmbientSoundsHandler). The
// dragon's fight has its own music (Musics.END_BOSS); otherwise the biome's track (worldgen biome JSON), and the dimension's when the biome
// has none (dimension_type JSON).

#include "game_session_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <string>
#include <string_view>

namespace falcon {

namespace {

// Music.sound of a biome's track: the event with its delays and replaceCurrentMusic. An empty event is silence.
MusicTrack trackOf(const worldgen::BiomeMusic& m) { return MusicTrack{m.sound, m.minDelay, m.maxDelay, m.replaceCurrent}; }

// The falloff of a sound heard from `distance` blocks away (playWorldSound): linear from one block out, and gone at 16 blocks (more for a louder one).
float heardAt(float volume, double distance) {
    const double range = 16.0 * std::max(1.0f, volume);
    if (distance >= range) return 0.0f;
    return volume * static_cast<float>(1.0 - std::max(0.0, distance - 1.0) / (range - 1.0));
}

}  // namespace

const worldgen::BiomeInfo* GameSession::biomeInfoAt(int x, int y, int z) {
    // The biome cell of the block's chunk, as biomeParticle reads it.
    const worldgen::OverworldGenerator* generator = activeGenerator();
    const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : remoteBiomes_.get();
    if (biomes == nullptr) return nullptr;
    worldgen::BiomeId id = worldgen::kNoBiome;
    if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
        id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
    }
    if (id == worldgen::kNoBiome || id >= biomes->size()) return nullptr;
    return &biomes->info(id);
}

MusicTrack GameSession::musicTrack() {
    // Minecraft.getSituationalMusic: a boss bar with the music flag takes the music over first (BossHealthOverlay.shouldPlayMusic, Musics.END_BOSS).
    if (overlays_.bossBars().anyPlayMusic()) return MusicTrack{"music.dragon", 0, 0, true};
    // Minecraft.getSituationalMusic: the End's fight has its own music while the dragon is in it (Musics.END_BOSS, which replaces the track playing).
    if (dimension_ == 2 && mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (std::string_view(m.species->id) == "ender_dragon") return MusicTrack{"music.dragon", 0, 0, true};
        }
    }
    // BackgroundMusic.select(creativeFlying, underwater): creative music is for a player who may fly in creative mode (Abilities.instabuild
    // and mayfly), not for every creative player. Spectators may fly but are not creative, so they do not get it.
    const bool creativeFlying = creative() && player_.canFly;
    // The biome at the eyes (the camera). Its background_music attribute replaces the dimension's whole value (BackgroundMusic.select).
    const auto eye = player_.eye();
    const worldgen::BiomeInfo* biome = biomeInfoAt(static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2])));
    if (biome != nullptr && biome->hasBackgroundMusic) {  // the eyes in water pick the underwater track first, then creative mode the creative one
        if (player_.isUnderWater() && !biome->underwaterMusic.sound.empty()) return trackOf(biome->underwaterMusic);
        if (creativeFlying && !biome->creativeMusic.sound.empty()) return trackOf(biome->creativeMusic);
        return trackOf(biome->defaultMusic);
    }
    // No biome track: the dimension's (dimension_type JSON). The overworld plays game and creative music, the End its own, and the Nether
    // has none (its biomes all bring theirs).
    if (dimension_ == 2) return MusicTrack{"music.end", 6000, 24000, true};  // the_end.json: background_music default, replace_current_music
    if (dimension_ == 1) return MusicTrack{"", 0, 0, false};
    return creativeFlying ? MusicTrack{"music.creative", 12000, 24000, false} : MusicTrack{"music.game", 12000, 24000, false};
}

// Minecraft.getMusicVolume: the music attribute (audio/music_volume) of the biome at the camera, 1 when the biome has none. The pale garden
// sets 0, so its music fades out and the track stops.
float GameSession::musicVolume() {
    const auto eye = player_.eye();
    const worldgen::BiomeInfo* biome = biomeInfoAt(static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2])));
    return biome != nullptr ? biome->musicVolume : 1.0f;
}

// BiomeAmbientSoundsHandler.tick, the mood part: the light at a random block near the player's head charges the mood. In the dark
// (no sky light) it charges by one over the tick delay; in the sky it drains. At one, the sound plays from the direction of that block,
// `offset` blocks beyond it, and the mood starts again from nothing.
void GameSession::tickAmbientMood() {
    // The ambient sounds of the biome at the feet (AmbientSounds). A biome that sets its own ambient sounds has what it says; the overworld and
    // the End without one take the dimension's cave mood (ambient.cave, the_end.json and overworld.json), the Nether none.
    const int fx = static_cast<int>(std::floor(player_.x)), fy = static_cast<int>(std::floor(player_.y)), fz = static_cast<int>(std::floor(player_.z));
    worldgen::BiomeMood mood;
    if (const worldgen::BiomeInfo* biome = biomeInfoAt(fx, fy, fz); biome != nullptr && biome->hasAmbientSounds) {
        mood = biome->mood;
        // BiomeAmbientSoundsHandler.tick, the additions: each addition rolls its chance every tick and plays its sound (forAmbientAddition: local, full volume).
        if (!biome->additionsSound.empty() && randomFloat() < biome->additionsTickChance) {
            playWorldSound(biome->additionsSound, SoundSource::Ambient, 1.0f, 1.0f);
        }
    } else if (dimension_ == 0 || dimension_ == 2) {
        mood = worldgen::BiomeMood{"ambient.cave", 6000, 8, 2.0};
    }
    if (mood.sound.empty() || mood.tickDelay <= 0) return;

    // The sampled block: x, then y from the eyes, then z, each within blockSearchExtent (BlockPos.containing of the offsets).
    const double eyeY = player_.eyeY();
    const int span = mood.blockSearchExtent * 2 + 1;
    const int sx = static_cast<int>(std::floor(player_.x + randomInt(span) - mood.blockSearchExtent));
    const int sy = static_cast<int>(std::floor(eyeY + randomInt(span) - mood.blockSearchExtent));
    const int sz = static_cast<int>(std::floor(player_.z + randomInt(span) - mood.blockSearchExtent));
    int sky = 0, block = 0;  // (a chunk not loaded has no light: the game reads 0 too)
    if (const Chunk* chunk = renderer_.level().chunk({chunkOf(sx), chunkOf(sz)}); chunk != nullptr && chunk->light) {
        sky = chunk->light->skyAt(sx & 15, sy, sz & 15);
        block = chunk->light->blockAt(sx & 15, sy, sz & 15);
    }

    if (sky > 0) {
        moodiness_ -= static_cast<float>(sky) / 15.0f * 0.001f;
    } else {
        moodiness_ = moodiness_ - static_cast<float>(block - 1) / static_cast<float>(mood.tickDelay);
    }
    if (moodiness_ < 1.0f) {
        moodiness_ = std::max(moodiness_, 0.0f);
        return;
    }
    // SimpleSoundInstance.forAmbientMood: full volume and pitch, placed beyond the sampled block.
    const double bx = sx + 0.5, by = sy + 0.5, bz = sz + 0.5;
    const double dx = bx - player_.x, dy = by - eyeY, dz = bz - player_.z;
    const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist > 0.0) {
        const double reach = dist + mood.offset;
        const std::array<double, 3> at{player_.x + dx / dist * reach, eyeY + dy / dist * reach, player_.z + dz / dist * reach};
        playWorldSound(mood.sound, SoundSource::Ambient, 1.0f, 1.0f, &at);
    }
    moodiness_ = 0.0f;
}

// BubbleColumnAmbientSoundHandler.tick: the moment the player's body (its box, 0.2 short at each end) goes into a bubble column, its inside
// sound plays once: the whirlpool one where the column drags down, the upwards one where it pushes up. Not on the first tick, and not for a spectator.
void GameSession::tickBubbleColumnSound() {
    const double minX = player_.x - 0.3, maxX = player_.x + 0.3, minZ = player_.z - 0.3, maxZ = player_.z + 0.3;
    const double minY = player_.y + 0.2, maxY = player_.y + Player::kHeight - 0.2;
    // 1 if a bubble column that drags down is in the box, 0 if one that pushes up, -1 if none (the game's first such state).
    const int column = [&] {
        for (int by = static_cast<int>(std::floor(minY)); by < maxY; ++by) {
            for (int bx = static_cast<int>(std::floor(minX)); bx < maxX; ++bx) {
                for (int bz = static_cast<int>(std::floor(minZ)); bz < maxZ; ++bz) {
                    const Block b = renderer_.level().block(bx, by, bz);
                    if (registry_->type(b).name == "bubble_column") return registry_->get(b, "drag") == "true" ? 1 : 0;
                }
            }
        }
        return -1;
    }();
    if (column >= 0 && !inBubbleColumn_ && !bubbleFirstTick_ && !player_.spectator) {
        playWorldSound(column == 1 ? "block.bubble_column.whirlpool_inside" : "block.bubble_column.upwards_inside", SoundSource::Players, 1.0f, 1.0f);
    }
    inBubbleColumn_ = column >= 0;
    bubbleFirstTick_ = false;
}

// LocalPlayer.updateIsUnderwater: the eyes going under water play the enter sound, and coming up the exit one, both at the player, in the
// ambient category. A spectator keeps the state it had (the game returns before it is set again).
void GameSession::tickUnderwaterSounds() {
    const bool now = player_.isUnderWater();
    // UnderwaterAmbientSoundHandler.tick (no spectator check there): under water each tick rolls once for an addition, a common one at 1 in
    // 100, a rare one at 1 in 1000 and an ultra rare one at 1 in 10000 (the rarer ones are the same roll, lower).
    if (now) {
        const float roll = randomFloat();
        if (roll < 1.0e-4f) {
            playWorldSound("ambient.underwater.loop.additions.ultra_rare", SoundSource::Ambient, 1.0f, 1.0f);
        } else if (roll < 1.0e-3f) {
            playWorldSound("ambient.underwater.loop.additions.rare", SoundSource::Ambient, 1.0f, 1.0f);
        } else if (roll < 1.0e-2f) {
            playWorldSound("ambient.underwater.loop.additions", SoundSource::Ambient, 1.0f, 1.0f);
        }
    } else {
        stopUnderwaterAdditions();
    }
    // UnderLiquidAmbientSoundInstance.tick: when the loop's count is below zero it stops; otherwise the count goes up by one under water and down
    // by two out of it (capped at 40), and the volume is the count over 40.
    std::erase_if(underwaterLoops_, [&](UnderwaterLoop& loop) {
        if (loop.fade < 0) {
            services_.sounds.fadeOutLoop(loop.voice, 0.0f);
            return true;
        }
        loop.fade = std::min(loop.fade + (now ? 1 : -2), 40);
        services_.sounds.setLoop(loop.voice, std::clamp(static_cast<float>(loop.fade) / 40.0f, 0.0f, 1.0f), 1.0f);
        return false;
    });
    if (player_.spectator) return;
    // LocalPlayer.updateIsUnderwater: the eyes going under water play the enter sound and start the loop (at full volume, until its first tick
    // sets the fade); coming up, the exit sound. The loop is not stopped here: it fades out and ends itself above.
    if (now && !eyesWereInWater_) {
        playWorldSound("ambient.underwater.enter", SoundSource::Ambient, 1.0f, 1.0f);
        if (const std::uint64_t voice = services_.sounds.startLoop("ambient.underwater.loop", SoundSource::Ambient, 1.0f, 1.0f, 0.0f); voice != 0) {
            underwaterLoops_.push_back({voice, 0});
        }
    }
    if (!now && eyesWereInWater_) playWorldSound("ambient.underwater.exit", SoundSource::Ambient, 1.0f, 1.0f);
    eyesWereInWater_ = now;
}

// UnderLiquidSubSound.tick: an addition stops once the player is no longer under water. The additions are played as ambient sounds of their
// names (playWorldSound), so they are stopped by name.
void GameSession::stopUnderwaterAdditions() {
    for (const char* event : {"ambient.underwater.loop.additions", "ambient.underwater.loop.additions.rare", "ambient.underwater.loop.additions.ultra_rare"}) {
        services_.sounds.stopWhere(event, "ambient");
    }
}

// LocalPlayer.onSyncedDataUpdated starts ElytraOnPlayerSoundInstance the tick the wings open (fall flying turns on). Its tick: it stops once the
// glide is over and a second has gone by; its volume is the square of the speed over four (clamped), silent for the first second, then fading
// in over the second after; above 0.8 the pitch rises with the volume.
void GameSession::tickElytraWind() {
    // LivingEntity.updateFallFlying: a glide emits GameEvent.ELYTRA_GLIDE every ten ticks in the air (frequency 4), which a sculk sensor in range hears.
    // The server makes the event, so a player on a remote server is not heard here.
    if (player_.fallFlying && player_.fallFlyTicks > 0 && player_.fallFlyTicks % 10 == 0 && !remote_ && redstone_) {
        redstone_->vibrate(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)),
                           vibration::elytraGlide);
        // (and a warden hears the glide: its listener tag has elytra_glide)
        if (mobSim_) mobSim_->hearVibration(player_.x, player_.y, player_.z, true, survivalBars(), false);
    }
    if (player_.fallFlying && !elytraWasFlying_) {
        elytraWind_ = ElytraWind{};
        elytraWind_.active = true;
        if (const std::uint64_t voice = services_.sounds.startLoop("item.elytra.flying", SoundSource::Players, 0.1f, 1.0f, 0.0f); voice != 0) {
            elytraWind_.voice = voice;
        }
    }
    elytraWasFlying_ = player_.fallFlying;
    if (!elytraWind_.active) return;

    ++elytraWind_.time;
    if (elytraWind_.time > 20 && !player_.fallFlying) {
        if (elytraWind_.voice != 0) services_.sounds.fadeOutLoop(elytraWind_.voice, 0.0f);
        elytraWind_ = ElytraWind{};
        return;
    }
    if (elytraWind_.voice == 0) return;  // (the sound was silent when it started: nothing to set)

    const double speedSq = player_.vx * player_.vx + player_.vy * player_.vy + player_.vz * player_.vz;
    float volume = speedSq >= 1.0e-7 ? std::clamp(static_cast<float>(speedSq) / 4.0f, 0.0f, 1.0f) : 0.0f;
    if (elytraWind_.time < 20) {
        volume = 0.0f;
    } else if (elytraWind_.time < 40) {
        volume *= static_cast<float>(elytraWind_.time - 20) / 20.0f;
    }
    const float pitch = volume > 0.8f ? 1.0f + (volume - 0.8f) : 1.0f;
    services_.sounds.setLoop(elytraWind_.voice, volume, pitch);
}

// MinecartSoundInstance (the rolling of a cart, from the tick it shows up): it is heard only while the cart is on its rail and moving at a hundredth
// of a block a tick or faster (the new minecart behaviour, the only one Falcon has: off the rail a cart is silent). Its pitch climbs by a quarter
// of a step a tick while it rolls and is back at nothing when it stops; its volume is 0.7 at half a block a tick. It is heard from the cart, with
// the linear falloff over 16 blocks that the world's sounds have (playWorldSound).
// RidingMinecartSoundInstance (the two riding sounds of the cart the player sits in, one for each of the player being under water or not):
// its volume is 0.75 at a block a tick, on the rail only, and it is relative to the player, so it does not fall off with distance.
void GameSession::tickMinecartSounds() {
    // A cart that is gone has its rolling stopped.
    for (auto it = minecartRolls_.begin(); it != minecartRolls_.end();) {
        const bool alive = std::any_of(localMinecarts_.begin(), localMinecarts_.end(), [&](const LocalMinecart& cart) { return cart.id == it->first; });
        if (alive) {
            ++it;
        } else {
            services_.sounds.fadeOutLoop(it->second.voice, 0.0f);
            it = minecartRolls_.erase(it);
        }
    }
    const auto eye = player_.eye();
    for (const LocalMinecart& cart : localMinecarts_) {
        MinecartRoll& roll = minecartRolls_[cart.id];
        if (roll.voice == 0) roll.voice = services_.sounds.startLoop("entity.minecart.riding", SoundSource::Neutral, 1.0f, 1.0f, 0.0f);
        const MinecartBody& body = cart.body;
        const double speed = std::hypot(body.vx, body.vz);  // Vec3.horizontalDistance of the cart's movement
        float volume = 0.0f;
        if (body.onRails && speed >= 0.01) {
            roll.pitch = std::min(roll.pitch + 0.0025f, 1.0f);
            volume = 0.7f * static_cast<float>(std::clamp(speed, 0.0, 0.5));
        } else {
            roll.pitch = 0.0f;
        }
        const double dx = body.x - eye[0], dy = body.y - eye[1], dz = body.z - eye[2];
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (roll.voice != 0) services_.sounds.setLoop(roll.voice, heardAt(volume, distance), roll.pitch);
    }

    // LocalPlayer.startRiding starts the two riding sounds; the player getting off (or the cart going) ends them.
    const LocalMinecart* ridden = ridingLocalMinecart() ? localMinecart(ridingMinecartId_) : nullptr;
    if (ridden == nullptr) {
        if (minecartRide_.cart != -1) {
            services_.sounds.fadeOutLoop(minecartRide_.dry, 0.0f);
            services_.sounds.fadeOutLoop(minecartRide_.underwater, 0.0f);
            minecartRide_ = MinecartRide{};
        }
        return;
    }
    if (minecartRide_.cart != ridden->id) {
        if (minecartRide_.cart != -1) {
            services_.sounds.fadeOutLoop(minecartRide_.dry, 0.0f);
            services_.sounds.fadeOutLoop(minecartRide_.underwater, 0.0f);
        }
        minecartRide_.cart = ridden->id;
        minecartRide_.dry = services_.sounds.startLoop("entity.minecart.inside", SoundSource::Neutral, 1.0f, 1.0f, 0.0f);
        minecartRide_.underwater = services_.sounds.startLoop("entity.minecart.inside.underwater", SoundSource::Neutral, 1.0f, 1.0f, 0.0f);
    }
    // RidingEntitySoundInstance.tick: the silent one is the one for the other medium.
    const double speed = std::hypot(ridden->body.vx, ridden->body.vz);
    const float volume = ridden->body.onRails && speed >= 0.01 ? 0.75f * static_cast<float>(std::clamp(speed, 0.0, 1.0)) : 0.0f;
    const bool underwater = player_.isUnderWater();
    if (minecartRide_.dry != 0) services_.sounds.setLoop(minecartRide_.dry, underwater ? 0.0f : volume, 1.0f);
    if (minecartRide_.underwater != 0) services_.sounds.setLoop(minecartRide_.underwater, underwater ? volume : 0.0f, 1.0f);
}

// The world is left: every minecart sound ends with it.
void GameSession::stopMinecartSounds() {
    for (const auto& entry : minecartRolls_) services_.sounds.fadeOutLoop(entry.second.voice, 0.0f);
    minecartRolls_.clear();
    services_.sounds.fadeOutLoop(minecartRide_.dry, 0.0f);
    services_.sounds.fadeOutLoop(minecartRide_.underwater, 0.0f);
    minecartRide_ = MinecartRide{};
}

// BeeSoundInstance.tick, for every bee that is alive: its buzz is the flying loop, or the aggressive one while it is angry (BeeFlyingSoundInstance and
// BeeAggressiveSoundInstance switch at once as the anger changes). Its pitch is the bee's horizontal speed spread over 0.7..1.1 (1.1..1.5 for a baby),
// its volume 1.2 at half a block a tick; a bee that is not moving is silent. It is heard from the bee (the falloff of the world's sounds).
void GameSession::tickBeeSounds() {
    std::set<int> alive;
    if (mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && std::string_view(m.species->id) == "bee") alive.insert(m.id);
        }
    }
    for (auto it = beeBuzz_.begin(); it != beeBuzz_.end();) {
        if (alive.contains(it->first)) {
            ++it;
        } else {
            services_.sounds.fadeOutLoop(it->second.voice, 0.0f);
            it = beeBuzz_.erase(it);
        }
    }
    if (mobSim_ == nullptr) return;
    const auto eye = player_.eye();
    for (const Mob& m : mobSim_->mobs()) {
        if (!alive.contains(m.id)) continue;
        BeeBuzz& buzz = beeBuzz_[m.id];
        const bool angry = m.angry > 0;  // Bee.isAngry
        if (buzz.voice == 0 || buzz.angry != angry) {
            services_.sounds.fadeOutLoop(buzz.voice, 0.0f);
            buzz.voice = services_.sounds.startLoop(angry ? "entity.bee.loop_aggressive" : "entity.bee.loop", SoundSource::Neutral, 1.0f, 1.0f, 0.0f);
            buzz.angry = angry;
        }
        const float minPitch = m.baby() ? 1.1f : 0.7f, maxPitch = m.baby() ? 1.5f : 1.1f;
        const float speed = static_cast<float>(std::hypot(m.vx, m.vz));  // Vec3.horizontalDistance of the bee's movement
        float volume = 0.0f, pitch = 0.0f;
        if (speed >= 0.01f) {
            pitch = minPitch + std::clamp(speed, minPitch, maxPitch) * (maxPitch - minPitch);  // Mth.lerp(clamped speed, min, max)
            volume = 1.2f * std::clamp(speed, 0.0f, 0.5f);
        }
        const double dx = m.x - eye[0], dy = m.y - eye[1], dz = m.z - eye[2];
        if (buzz.voice != 0) services_.sounds.setLoop(buzz.voice, heardAt(volume, std::sqrt(dx * dx + dy * dy + dz * dz)), pitch);
    }
}

// GuardianAttackSoundInstance.tick and SnifferSoundInstance.tick, for every guardian and sniffer that is alive. A guardian's beam loops while it has a
// target (the game starts the loop when the target comes, with entity event 21): its attack time counts up to its attack duration (80, 60 for an elder)
// while it hunts, its volume is a*a and its pitch 0.7 + 0.5a, with a the attack's scale, and it has no falloff (the beam is heard everywhere). A sniffer's
// dig is one play of its sound, started as the dig starts (event 63), which follows the sniffer while it digs or searches (Sniffer.canPlayDiggingSound),
// at volume 1 and pitch 1, heard from the sniffer like the world's sounds.
void GameSession::tickGuardianAndSnifferSounds() {
    std::set<int> guardians, sniffers;
    if (mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead()) continue;
            const std::string_view id = m.species->id;
            if (id == "guardian" || id == "elder_guardian") guardians.insert(m.id);
            else if (id == "sniffer") sniffers.insert(m.id);
        }
    }
    // (a guardian or sniffer that is gone takes its sound with it)
    for (auto it = guardianBeams_.begin(); it != guardianBeams_.end();) {
        if (guardians.contains(it->first)) {
            ++it;
            continue;
        }
        services_.sounds.fadeOutLoop(it->second.voice, 0.0f);
        it = guardianBeams_.erase(it);
    }
    for (auto it = digVoices_.begin(); it != digVoices_.end();) {
        if (sniffers.contains(it->first)) {
            ++it;
            continue;
        }
        services_.sounds.fadeOutLoop(it->second, 0.0f);
        it = digVoices_.erase(it);
    }
    if (mobSim_ == nullptr) return;
    const auto eye = player_.eye();
    for (const Mob& m : mobSim_->mobs()) {
        if (guardians.contains(m.id)) {
            GuardianBeam& beam = guardianBeams_[m.id];
            if (m.target == 0) {  // (no target: the beam's sound stops; the next target starts a new one)
                services_.sounds.fadeOutLoop(beam.voice, 0.0f);
                beam = GuardianBeam{};
                continue;
            }
            if (beam.voice == 0) beam.voice = services_.sounds.startLoop("entity.guardian.attack", SoundSource::Hostile, 1.0f, 1.0f, 0.0f);
            const int duration = std::string_view(m.species->id) == "elder_guardian" ? 60 : 80;  // (Guardian.getAttackDuration; ElderGuardian's is 60)
            beam.attackTime = std::min(beam.attackTime + 1, duration);
            const float scale = static_cast<float>(beam.attackTime) / static_cast<float>(duration);  // (Guardian.getAttackAnimationScale)
            if (beam.voice != 0) services_.sounds.setLoop(beam.voice, scale * scale, 0.7f + 0.5f * scale);
        } else if (sniffers.contains(m.id)) {
            const bool digging = m.sniffer.state == SnifferMind::State::Digging || m.sniffer.state == SnifferMind::State::Searching;
            auto dig = digVoices_.find(m.id);
            if (!digging) {
                if (dig != digVoices_.end()) {
                    services_.sounds.fadeOutLoop(dig->second, 0.0f);
                    digVoices_.erase(dig);
                }
                continue;
            }
            if (dig == digVoices_.end()) dig = digVoices_.emplace(m.id, services_.sounds.startTickable("entity.sniffer.digging", SoundSource::Neutral, 1.0f, 1.0f)).first;
            const double dx = m.x - eye[0], dy = m.y - eye[1], dz = m.z - eye[2];
            if (dig->second != 0) services_.sounds.setLoop(dig->second, heardAt(1.0f, std::sqrt(dx * dx + dy * dy + dz * dz)), 1.0f);
        }
    }
}

// BiomeAmbientSoundsHandler.tick, the loop part. The loop of the biome at the feet repeats while the player stays in it. When the biome's loop
// changes, every loop fades out, and the new one fades in (one that was already there fades back in from where it is). A loop's count moves by one
// a tick, so a fade takes 40 ticks; once a fading-out loop's count is below zero it is stopped (LoopSoundInstance.tick).
void GameSession::tickBiomeLoops() {
    for (auto it = biomeLoops_.begin(); it != biomeLoops_.end();) {
        BiomeLoop& loop = it->second;
        if (loop.fade < 0) {
            services_.sounds.fadeOutLoop(loop.voice, 0.0f);
            it = biomeLoops_.erase(it);
            continue;
        }
        loop.fade += loop.direction;
        services_.sounds.setLoop(loop.voice, std::clamp(static_cast<float>(loop.fade) / 40.0f, 0.0f, 1.0f), 1.0f);
        ++it;
    }

    const int fx = static_cast<int>(std::floor(player_.x)), fy = static_cast<int>(std::floor(player_.y)), fz = static_cast<int>(std::floor(player_.z));
    const worldgen::BiomeInfo* biome = biomeInfoAt(fx, fy, fz);
    const std::string loopSound = biome != nullptr ? biome->loopSound : std::string();
    if (loopSound == biomeLoopSound_) return;
    biomeLoopSound_ = loopSound;
    for (auto& entry : biomeLoops_) {  // LoopSoundInstance.fadeOut
        entry.second.fade = std::min(entry.second.fade, 40);
        entry.second.direction = -1;
    }
    if (loopSound.empty()) return;
    const auto [it, created] = biomeLoops_.try_emplace(loopSound);
    BiomeLoop& loop = it->second;
    if (created) loop.voice = services_.sounds.startLoop(loopSound, SoundSource::Ambient, 1.0f, 1.0f, 0.0f);
    loop.fade = std::max(0, loop.fade);  // LoopSoundInstance.fadeIn
    loop.direction = 1;
}

}  // namespace falcon
