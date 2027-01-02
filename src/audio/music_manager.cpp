#include "falcon/audio/music_manager.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>

namespace falcon {

MusicManager::MusicManager(SoundSystem& sounds, const GameOptions& options, std::uint32_t seed)
    : sounds_(sounds), options_(options), rng_(seed) {}

int MusicManager::nextMenuDelay() {
    if (options_.musicFrequency == MusicFrequency::Constant) return kConstantDelay;
    // MusicFrequency.getNextSongDelay: the track's min and max delays, each capped by the frequency (20 minutes by default, 10 if frequent).
    // Menu: 20..600 ticks, far under either cap. Game and creative: 12000..24000, so FREQUENT is always 12000.
    const int cap = options_.musicFrequency == MusicFrequency::Frequent ? 12000 : 24000;
    const int lo = std::min(track_.minDelay, cap);
    const int hi = std::max(lo, std::min(track_.maxDelay, cap));
    std::uniform_int_distribution<int> dist(lo, hi);
    return dist(rng_);
}

void MusicManager::update(float deltaTicks) {
    tickAccumulator_ += deltaTicks;
    int ticks = 0;
    while (tickAccumulator_ >= 1.0f && ticks < 20) {  // never try to catch up more than a second
        tickAccumulator_ -= 1.0f;
        tick();
        ++ticks;
    }
    if (ticks == 20) tickAccumulator_ = 0.0f;
}

void MusicManager::frequencyChanged() { nextSongDelay_ = nextMenuDelay(); }

int MusicManager::maxDelay() const { return track_.maxDelay; }  // (the track's own max_delay: the frequency only shortens the draw, MusicManager.tick)

void MusicManager::setSituation(Situation situation) {
    if (situation == situation_) return;
    situation_ = situation;
    switch (situation) {  // Musics.MENU, Musics.GAME and Musics.CREATIVE (a world's own track replaces these in setTrack)
        case Situation::Menu: track_ = MusicTrack{"music.menu", 20, 600, true}; break;
        case Situation::Survival: track_ = MusicTrack{"music.game", 12000, 24000, false}; break;
        case Situation::Creative: track_ = MusicTrack{"music.creative", 12000, 24000, false}; break;
    }
    // The track playing is not stopped here and the delay is not reset: the game's MusicManager.tick decides that from the new track (a
    // track that replaces the one playing stops it, the others play on until they end), and a world's Musics.GAME does not replace the menu's.
}

void MusicManager::setTrack(const MusicTrack& track) {
    const bool changed = track.event != track_.event;
    track_ = track;
    if (changed && track.replaceCurrent && currentMusic_) {
        // MusicManager.tick: a track that replaces the one playing stops it, and its own next play comes within half its minimum delay.
        sounds_.stopMusic();
        currentMusic_ = false;
        std::uniform_int_distribution<int> soon(0, track.minDelay / 2);
        nextSongDelay_ = soon(rng_);
    }
}

void MusicManager::stopPlaying() {
    if (currentMusic_) {
        sounds_.stopMusic();
        if (onTrackStopped) onTrackStopped();
    }
    currentMusic_ = false;
    // MusicFrequency.getNextSongDelay with no music is the frequency's cap (MusicManager.stopPlaying then adds 100 ticks).
    const int cap = options_.musicFrequency == MusicFrequency::Frequent ? 12000 : 24000;
    nextSongDelay_ = (track_.event.empty() ? cap : nextMenuDelay()) + 100;
}

bool MusicManager::fadePlaying(float volume) {
    if (!currentMusic_) return false;
    if (fadeGain_ == volume) return true;
    // MusicManager.fadePlaying: up, the gain grows by a step of its own size clamped to 0.0005..0.005 a tick (so it doubles from silence,
    // then moves by 0.005 a tick), never past the volume; down, it closes 3% of the way to the volume a tick, and snaps to it when close.
    if (fadeGain_ < volume) {
        fadeGain_ += std::clamp(fadeGain_, 5.0e-4f, 0.005f);
        if (fadeGain_ > volume) fadeGain_ = volume;
    } else {
        fadeGain_ = 0.03f * volume + 0.97f * fadeGain_;
        if (std::fabs(fadeGain_ - volume) < 1.0e-4f || fadeGain_ < volume) fadeGain_ = volume;
    }
    fadeGain_ = std::clamp(fadeGain_, 0.0f, 1.0f);
    sounds_.setMusicFade(fadeGain_);
    // Faded to silence: the track is stopped and the next one is due after the frequency's delay plus 5 s (stopPlaying).
    if (fadeGain_ <= 1.0e-4f) {
        stopPlaying();
        return false;
    }
    return true;
}

void MusicManager::tick() {
    // MusicManager.tick: a track that is playing fades when the music volume changes. Once it has faded to silence it was stopped, and this
    // tick is over.
    if (currentMusic_ && fadeGain_ != volumeTarget_ && !fadePlaying(volumeTarget_)) return;
    if (track_.event.empty()) {  // no music in this situation (Minecraft.getSituationalMusic returned null): nothing plays, and nothing is counted
        nextSongDelay_ = std::max(nextSongDelay_, 100);
        return;
    }
    if (currentMusic_ && !sounds_.musicActive()) {
        // The track finished (or never started): schedule the next one.
        currentMusic_ = false;
        nextSongDelay_ = std::min(nextSongDelay_, nextMenuDelay());
    }
    nextSongDelay_ = std::min(nextSongDelay_, maxDelay());
    // MusicManager.tick: the count does not run while LevelLoadingScreen is the screen.
    if (!currentMusic_ && !loadingLevel_ && --nextSongDelay_ <= 0) startPlaying();
}

void MusicManager::startPlaying() {
    const auto status = sounds_.startMusic(track_.event);
    currentMusic_ = true;  // the game keeps the instance even if it failed to start
    if (status != SoundSystem::MusicStatus::NotStarted) ++tracksStarted_;
    falcon::log::line("music: %s (%s)\n", sounds_.currentMusicTrack().c_str(),
                status == SoundSystem::MusicStatus::Started
                    ? "started"
                    : (status == SoundSystem::MusicStatus::StartedSilently ? "started silently"
                                                                          : "could not start"));
    std::fflush(stdout);
    if (status == SoundSystem::MusicStatus::Started && onTrackStarted) {
        onTrackStarted(sounds_.currentMusicTrack());
    }
    nextSongDelay_ = INT_MAX;  // no new song while this one lives
}

}  // namespace falcon
