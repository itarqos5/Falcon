// The music a world asks for, every tick (Minecraft.getSituationalMusic). The dragon's fight has its own music (Musics.END_BOSS); otherwise the
// dimension's track (dimension_type JSON: the overworld's game and creative music, the End's own).

#include "game_session_internal.hpp"

#include <string>
#include <string_view>

namespace falcon {

MusicTrack GameSession::musicTrack() {
    // Minecraft.getSituationalMusic: the End's fight has its own music while the dragon is in it (Musics.END_BOSS, which replaces the track playing).
    if (dimension_ == 2 && mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (std::string_view(m.species->id) == "ender_dragon") return MusicTrack{"music.dragon", 0, 0, true};
        }
    }
    if (dimension_ == 2) return MusicTrack{"music.end", 6000, 24000, true};  // the_end.json: background_music default, replace_current_music
    return creative() ? MusicTrack{"music.creative", 12000, 24000, false} : MusicTrack{"music.game", 12000, 24000, false};
}

}  // namespace falcon
