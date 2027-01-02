#pragma once

#include "falcon/audio/music_track.hpp"
#include "falcon/audio/sound_system.hpp"
#include "falcon/game/game_options.hpp"

#include <cstdint>
#include <functional>
#include <random>
#include <string>

namespace falcon {

// The game's MusicManager for the menus (no world loaded, so the situational music is always
// Musics.MENU): the first track starts 5 s in, then a random 1-30 s gap follows each track.
// Tracks are never looped or restarted, and keep playing across every menu screen.
class MusicManager {
public:
    static constexpr int kStartingDelay = 100;  // ticks (5 s)
    static constexpr int kMenuMinDelay = 20;    // Musics.MENU: 1 s ..
    static constexpr int kMenuMaxDelay = 600;   //             .. 30 s
    static constexpr int kConstantDelay = 100;  // MusicFrequency.CONSTANT

    MusicManager(SoundSystem& sounds, const GameOptions& options, std::uint32_t seed);

    // Advances by real time; runs one tick() per 50 ms.
    void update(float deltaTicks);
    void tick();

    // Called when the Music Frequency option changes (MusicManager.setMinutesBetweenSongs).
    void frequencyChanged();

    [[nodiscard]] int nextSongDelay() const { return nextSongDelay_; }
    [[nodiscard]] bool hasCurrentTrack() const { return currentMusic_; }
    [[nodiscard]] int tracksStarted() const { return tracksStarted_; }

    // What is going on decides which music plays: the menu tracks, or the tracks of a world (creative mode has its own).
    // Changing it only changes the tracks on offer: setTrack decides whether the one playing is replaced.
    enum class Situation { Menu, Survival, Creative };
    void setSituation(Situation situation);
    [[nodiscard]] Situation situation() const { return situation_; }

    // The game's "Loading terrain" screen is up (MusicManager.tick checks for LevelLoadingScreen): the wait for the next track is held, and
    // the track is not started, until the world is ready. The track already playing goes on.
    void setLoadingLevel(bool loading) { loadingLevel_ = loading; }

    // The track the current situation plays (Minecraft.getSituationalMusic). A world asks for its own every tick, from its biome and dimension,
    // and a track that replaces the one playing (replaceCurrentMusic) stops it at once; any other waits for the one playing to end.
    void setTrack(const MusicTrack& track);
    // MusicManager.stopPlaying: the track playing ends and the next one is due after the frequency's delay plus 5 s (a new dimension does this).
    void stopPlaying();
    [[nodiscard]] const MusicTrack& track() const { return track_; }

    // MusicFrequency.getNextSongDelay for the track that is due.
    [[nodiscard]] int nextMenuDelay();

    // Minecraft.getMusicVolume, given every tick: the track playing fades towards it (MusicManager.fadePlaying), and a fade down to nothing stops
    // the track. Menus and credits are 1; in a world it is the biome's music_volume.
    void setVolumeTarget(float volume) { volumeTarget_ = volume; }

    // Called when a track actually starts playing (not when it starts silently), with its sound
    // name like "music/game/ebb" - where the "now playing" toast hooks in.
    std::function<void(const std::string& track)> onTrackStarted;
    // MusicManager.stopPlaying hides the "now playing" toast when a track was playing (a fade to silence stops one the same way).
    std::function<void()> onTrackStopped;

private:
    void startPlaying();
    // MusicManager.fadePlaying: moves the fade gain one step towards `volume`. False once the track has faded to silence and was stopped.
    bool fadePlaying(float volume);
    [[nodiscard]] int maxDelay() const;  // the longest wait before a new song in this situation, in ticks

    SoundSystem& sounds_;
    const GameOptions& options_;
    std::mt19937 rng_;
    float tickAccumulator_ = 0.0f;
    int nextSongDelay_ = kStartingDelay;
    bool currentMusic_ = false;  // a track was started and has not been seen to end yet
    bool loadingLevel_ = false;  // see setLoadingLevel
    int tracksStarted_ = 0;
    float volumeTarget_ = 1.0f;  // see setVolumeTarget
    float fadeGain_ = 1.0f;      // MusicManager.currentGain: the music's gain, following volumeTarget_ (1 at the start)
    Situation situation_ = Situation::Menu;
    MusicTrack track_{"music.menu", 20, 600, true};  // Musics.MENU until a situation says otherwise
};

}  // namespace falcon
