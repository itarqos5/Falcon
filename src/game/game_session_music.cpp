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
    // The mood of the biome at the feet (AmbientSounds.mood). A biome that sets its own ambient sounds has what it says; the overworld and
    // the End without one take the dimension's cave mood (ambient.cave, the_end.json and overworld.json), the Nether none.
    const int fx = static_cast<int>(std::floor(player_.x)), fy = static_cast<int>(std::floor(player_.y)), fz = static_cast<int>(std::floor(player_.z));
    worldgen::BiomeMood mood;
    if (const worldgen::BiomeInfo* biome = biomeInfoAt(fx, fy, fz); biome != nullptr && biome->hasAmbientSounds) {
        mood = biome->mood;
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

}  // namespace falcon
