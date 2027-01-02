// The music a world asks for, every tick (Minecraft.getSituationalMusic). The dragon's fight has its own music (Musics.END_BOSS); otherwise the
// biome's track (worldgen biome JSON), and the dimension's when the biome has none (dimension_type JSON).

#include "game_session_internal.hpp"

#include <cmath>
#include <string>
#include <string_view>

namespace falcon {

namespace {

// Music.sound of a biome's track: the event with its delays and replaceCurrentMusic. An empty event is silence.
MusicTrack trackOf(const worldgen::BiomeMusic& m) { return MusicTrack{m.sound, m.minDelay, m.maxDelay, m.replaceCurrent}; }

}  // namespace

MusicTrack GameSession::musicTrack() {
    // Minecraft.getSituationalMusic: the End's fight has its own music while the dragon is in it (Musics.END_BOSS, which replaces the track playing).
    if (dimension_ == 2 && mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (std::string_view(m.species->id) == "ender_dragon") return MusicTrack{"music.dragon", 0, 0, true};
        }
    }
    // The biome at the eyes (the camera), read from the chunk's biome cells as biomeParticle does. Its background_music attribute
    // replaces the dimension's whole value (BackgroundMusic.select).
    const worldgen::OverworldGenerator* generator = activeGenerator();
    const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : remoteBiomes_.get();
    const auto eye = player_.eye();
    const int x = static_cast<int>(std::floor(eye[0])), y = static_cast<int>(std::floor(eye[1])), z = static_cast<int>(std::floor(eye[2]));
    worldgen::BiomeId id = worldgen::kNoBiome;
    if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
        id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
    }
    if (biomes != nullptr && id != worldgen::kNoBiome && id < biomes->size()) {
        const worldgen::BiomeInfo& biome = biomes->info(id);
        if (biome.hasBackgroundMusic) {  // BackgroundMusic.select: the eyes in water pick the underwater track first, then creative mode the creative one
            if (player_.isUnderWater() && !biome.underwaterMusic.sound.empty()) return trackOf(biome.underwaterMusic);
            if (creative() && !biome.creativeMusic.sound.empty()) return trackOf(biome.creativeMusic);
            return trackOf(biome.defaultMusic);
        }
    }
    // No biome track: the dimension's (dimension_type JSON). The overworld plays game and creative music, the End its own, and the Nether
    // has none (its biomes all bring theirs).
    if (dimension_ == 2) return MusicTrack{"music.end", 6000, 24000, true};  // the_end.json: background_music default, replace_current_music
    if (dimension_ == 1) return MusicTrack{"", 0, 0, false};
    return creative() ? MusicTrack{"music.creative", 12000, 24000, false} : MusicTrack{"music.game", 12000, 24000, false};
}

}  // namespace falcon
