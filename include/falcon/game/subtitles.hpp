#pragma once

// SubtitleOverlay (Options > Music & Sounds > Closed Captions): a sound that has a subtitle in sounds.json is written down where it was heard, and the
// words stay on the screen for three seconds (the "notification display time" option stretches that). A caption is drawn bottom right with a "<" or a ">"
// when its sound is behind the player or off to one side.
//
// Nothing here draws: the captions are numbers and words, so the fade, the audibility and the order can be checked without a window. The drawing is
// GameSession::drawSubtitles (overlays.cpp).

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

// Every sound event of sounds.json that has a "subtitle": event name to its translation key ("block.stone.break" to
// "subtitles.block.generic.break"). An event without one has no caption at all.
using SubtitleKeys = std::unordered_map<std::string, std::string>;
[[nodiscard]] SubtitleKeys parseSubtitleKeys(const std::string& soundsJson);

// SubtitleOverlay.SoundPlayedAt: a place a sound with this caption was heard from, and the time (Util.getMillis) it was.
struct SoundPlayedAt {
    std::array<double, 3> location{};
    double timeMs = 0.0;
};

// SubtitleOverlay.Subtitle: the words, how far the sound carries, and where and when it was heard (a sound heard again from the same place refreshes
// that place's time rather than adding another).
struct Subtitle {
    std::string text;
    float range = 16.0f;  // (infinite for a sound that is not placed in the world: it is heard everywhere)
    std::vector<SoundPlayedAt> playedAt;
};

class SubtitleList {
public:
    // SubtitleOverlay.onPlaySound: the caption of a sound played at `location` now. One with the same words is refreshed, as the game does.
    void played(const std::string& text, float range, const std::array<double, 3>& location, double nowMs);
    // SubtitleOverlay.extractRenderState's purgeOldInstances: a place older than `maxAgeMs` is forgotten, and a caption with no place left goes.
    void purge(double nowMs, double maxAgeMs);
    // Subtitle.getBestSubtitleCandidate: the place the caption is read from for this listener (null when there is none in reach).
    [[nodiscard]] const SoundPlayedAt* bestCandidate(const Subtitle& subtitle, const std::array<double, 3>& listener) const;
    // Subtitle.isAudibleFrom together with isStillActive: the caption is drawn this frame.
    [[nodiscard]] bool audibleFrom(const Subtitle& subtitle, const std::array<double, 3>& listener) const;
    // Subtitle.getBrightness: the grey of the words, 255 when the sound has just been heard and 75 once the display time (stretched by the option)
    // has run out.
    [[nodiscard]] static int brightness(const SoundPlayedAt& at, double nowMs, double displayTimeMultiplier);
    [[nodiscard]] const std::vector<Subtitle>& all() const { return subtitles_; }
    void clear() { subtitles_.clear(); }

private:
    std::vector<Subtitle> subtitles_;
};

}  // namespace falcon
