// SubtitleOverlay's bookkeeping (see subtitles.hpp): which sounds have a caption, where and when they were heard, and which of them to draw.
#include "falcon/game/subtitles.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <nlohmann/json.hpp>

namespace falcon {
namespace {

double distanceSquared(const std::array<double, 3>& a, const std::array<double, 3>& b) {
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

}  // namespace

SubtitleKeys parseSubtitleKeys(const std::string& soundsJson) {
    SubtitleKeys keys;
    const nlohmann::json doc = nlohmann::json::parse(soundsJson, nullptr, false);
    if (!doc.is_object()) return keys;
    for (auto it = doc.begin(); it != doc.end(); ++it) {
        const nlohmann::json& body = it.value();
        if (!body.is_object()) continue;
        const auto subtitle = body.find("subtitle");
        if (subtitle != body.end() && subtitle->is_string()) keys.emplace(it.key(), subtitle->get<std::string>());
    }
    return keys;
}

void SubtitleList::played(const std::string& text, float range, const std::array<double, 3>& location, double nowMs) {
    // SubtitleOverlay.onPlaySound: the caption already there is refreshed (its old places from this spot go, and this one is added) and keeps its range.
    for (Subtitle& subtitle : subtitles_) {
        if (subtitle.text != text) continue;
        subtitle.playedAt.erase(std::remove_if(subtitle.playedAt.begin(), subtitle.playedAt.end(),
                                               [&location](const SoundPlayedAt& at) { return at.location == location; }),
                                subtitle.playedAt.end());
        subtitle.playedAt.push_back(SoundPlayedAt{location, nowMs});
        return;
    }
    Subtitle subtitle;
    subtitle.text = text;
    subtitle.range = range;
    subtitle.playedAt.push_back(SoundPlayedAt{location, nowMs});
    subtitles_.push_back(std::move(subtitle));
}

void SubtitleList::purge(double nowMs, double maxAgeMs) {
    for (Subtitle& subtitle : subtitles_) {
        subtitle.playedAt.erase(std::remove_if(subtitle.playedAt.begin(), subtitle.playedAt.end(),
                                               [nowMs, maxAgeMs](const SoundPlayedAt& at) { return nowMs - at.timeMs > maxAgeMs; }),
                                subtitle.playedAt.end());
    }
    // (a caption with no place left is not drawn and would be refreshed from scratch, so it is dropped)
    subtitles_.erase(std::remove_if(subtitles_.begin(), subtitles_.end(), [](const Subtitle& s) { return s.playedAt.empty(); }), subtitles_.end());
}

const SoundPlayedAt* SubtitleList::bestCandidate(const Subtitle& subtitle, const std::array<double, 3>& listener) const {
    if (subtitle.playedAt.empty()) return nullptr;
    if (subtitle.playedAt.size() == 1) return &subtitle.playedAt.front();
    // The most recent place in reach of the listener; between two at the same time, the one farther off (Comparator: time, then distance).
    const SoundPlayedAt* best = nullptr;
    const double range = static_cast<double>(subtitle.range);
    for (const SoundPlayedAt& at : subtitle.playedAt) {
        if (!(distanceSquared(at.location, listener) < range * range)) continue;  // (Vec3.closerThan)
        if (best == nullptr || at.timeMs > best->timeMs ||
            (at.timeMs == best->timeMs && distanceSquared(at.location, listener) > distanceSquared(best->location, listener))) {
            best = &at;
        }
    }
    return best;
}

bool SubtitleList::audibleFrom(const Subtitle& subtitle, const std::array<double, 3>& listener) const {
    if (std::isinf(subtitle.range)) return true;  // (the game: an infinite range is heard from anywhere, even with no place left, and isStillActive decides)
    if (subtitle.playedAt.empty()) return false;
    const SoundPlayedAt* closest = bestCandidate(subtitle, listener);
    if (closest == nullptr) return false;
    const double range = static_cast<double>(subtitle.range);
    return distanceSquared(listener, closest->location) < range * range;
}

int SubtitleList::brightness(const SoundPlayedAt& at, double nowMs, double displayTimeMultiplier) {
    // Subtitle.getBrightness (not looping: no time at full brightness): Mth.clampedLerp over three seconds times the option, from 255 down to 75.
    const float t = static_cast<float>(std::max(0.0, nowMs - at.timeMs)) / static_cast<float>(3000.0 * displayTimeMultiplier);
    const float value = t < 0.0f ? 255.0f : t > 1.0f ? 75.0f : 255.0f + (75.0f - 255.0f) * t;
    return static_cast<int>(std::floor(value));
}

}  // namespace falcon
