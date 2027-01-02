// The music a world asks for, every tick (Minecraft.getSituationalMusic), and the cave mood of the dark (BiomeAmbientSoundsHandler). The
// dragon's fight has its own music (Musics.END_BOSS); otherwise the biome's track (worldgen biome JSON), and the dimension's when the biome
// has none (dimension_type JSON).

#include "game_session_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>

namespace falcon {

namespace {

// Music.sound of a biome's track: the event with its delays and replaceCurrentMusic. An empty event is silence.
MusicTrack trackOf(const worldgen::BiomeMusic& m) { return MusicTrack{m.sound, m.minDelay, m.maxDelay, m.replaceCurrent}; }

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
    // Minecraft.getSituationalMusic: the End's fight has its own music while the dragon is in it (Musics.END_BOSS, which replaces the track playing).
    if (dimension_ == 2 && mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (std::string_view(m.species->id) == "ender_dragon") return MusicTrack{"music.dragon", 0, 0, true};
        }
    }
    // The biome at the eyes (the camera). Its background_music attribute replaces the dimension's whole value (BackgroundMusic.select).
    const auto eye = player_.eye();
    const worldgen::BiomeInfo* biome = biomeInfoAt(static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2])));
    if (biome != nullptr && biome->hasBackgroundMusic) {  // the eyes in water pick the underwater track first, then creative mode the creative one
        if (player_.isUnderWater() && !biome->underwaterMusic.sound.empty()) return trackOf(biome->underwaterMusic);
        if (creative() && !biome->creativeMusic.sound.empty()) return trackOf(biome->creativeMusic);
        return trackOf(biome->defaultMusic);
    }
    // No biome track: the dimension's (dimension_type JSON). The overworld plays game and creative music, the End its own, and the Nether
    // has none (its biomes all bring theirs).
    if (dimension_ == 2) return MusicTrack{"music.end", 6000, 24000, true};  // the_end.json: background_music default, replace_current_music
    if (dimension_ == 1) return MusicTrack{"", 0, 0, false};
    return creative() ? MusicTrack{"music.creative", 12000, 24000, false} : MusicTrack{"music.game", 12000, 24000, false};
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

}  // namespace falcon
