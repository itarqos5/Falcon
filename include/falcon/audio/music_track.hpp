#pragma once

#include <string>

namespace falcon {

// A piece of music the game may play (net.minecraft.sounds.Music): its sound event ("music.game"), the wait between two plays in ticks
// (min and max, drawn at random) and whether it replaces the track that is playing (replaceCurrentMusic). An empty event is silence: the
// situation has no music at all (a biome whose background_music is empty, such as the pale garden's).
struct MusicTrack {
    std::string event;
    int minDelay = 12000;
    int maxDelay = 24000;
    bool replaceCurrent = false;
};

}  // namespace falcon
