#include "keyframe_animation.hpp"

#include <algorithm>
#include <cmath>

namespace falcon::anim {

namespace {

// Mth.binarySearch(0, n, test): the first index whose test holds, or n when none does (test is monotonic over the keyframes).
template <typename Test>
std::size_t lowerBound(std::size_t n, Test test) {
    std::size_t lo = 0, hi = n;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (test(mid)) hi = mid;
        else lo = mid + 1;
    }
    return lo;
}

// Vector3f.lerp(other, t, dest) as JOML writes it: this + (other - this) * t.
std::array<float, 3> blend(const std::array<float, 3>& a, const std::array<float, 3>& b, float t) {
    return {(b[0] - a[0]) * t + a[0], (b[1] - a[1]) * t + a[1], (b[2] - a[2]) * t + a[2]};
}

// KeyframeAnimation.Entry.apply: the value of one channel at `time` seconds, scaled by `scale`.
std::array<float, 3> sampleChannel(const Channel& channel, float time, float scale) {
    const auto& kf = channel.keyframes;
    const std::size_t n = kf.size();
    if (n == 0) return {0.0f, 0.0f, 0.0f};
    // the keyframe at or before `time`: the game's binarySearch(0, n, t <= timestamp) - 1, not below 0
    const std::size_t found = lowerBound(n, [&](std::size_t i) { return time <= kf[i].timestamp; });
    const std::size_t lo = found == 0 ? 0 : found - 1;
    const std::size_t hi = std::min(n - 1, lo + 1);
    float delta = 0.0f;
    if (hi != lo) delta = std::clamp((time - kf[lo].timestamp) / (kf[hi].timestamp - kf[lo].timestamp), 0.0f, 1.0f);
    // Interpolation.apply(out, delta, keyframes, lo, hi, scale)
    // the interpolation is the one of the later keyframe (Entry.apply reads keyframes[hi].interpolation())
    if (kf[hi].interpolation == Interpolation::Linear) {  // Interpolations.LINEAR: lerp of the post of lo and the pre of hi, times scale
        auto out = blend(kf[lo].post, kf[hi].pre, delta);
        for (float& v : out) v *= scale;
        return out;
    }
    // Interpolations.CATMULLROM: the posts of the keyframes either side, with one more on each end (clamped to the list)
    const auto& p0 = kf[lo == 0 ? 0 : lo - 1].post;
    const auto& p1 = kf[lo].post;
    const auto& p2 = kf[hi].post;
    const auto& p3 = kf[std::min(n - 1, hi + 1)].post;
    std::array<float, 3> out{};
    for (std::size_t axis = 0; axis < 3; ++axis) out[axis] = catmullrom(delta, p0[axis], p1[axis], p2[axis], p3[axis]) * scale;
    return out;
}

}  // namespace

std::array<float, 3> posVec(float x, float y, float z) { return {x, -y, z}; }

std::array<float, 3> degreeVec(float x, float y, float z) {
    constexpr float kDegrees = 0.017453292f;  // the game's float constant, multiplied in float
    return {x * kDegrees, y * kDegrees, z * kDegrees};
}

std::array<float, 3> scaleVec(double x, double y, double z) {
    return {static_cast<float>(x - 1.0), static_cast<float>(y - 1.0), static_cast<float>(z - 1.0)};
}

float catmullrom(float t, float p0, float p1, float p2, float p3) {
    // Mth.catmullrom, in the game's order of operations
    const float linear = 2.0f * p1 + (p2 - p0) * t;
    const float quadratic = (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t;
    const float cubic = (3.0f * p1 - p0 - 3.0f * p2 + p3) * t * t * t;
    return 0.5f * (linear + quadratic + cubic);
}

void apply(const Definition& definition, std::int64_t millis, float scale, EntityPart& root) {
    // KeyframeAnimation.getElapsedSeconds: milliseconds over 1000, wrapped at the length when the animation loops (Java's float %)
    float seconds = static_cast<float>(millis) / 1000.0f;
    if (definition.looping) seconds = std::fmod(seconds, definition.lengthInSeconds);
    for (const Bone& bone : definition.bones) {
        EntityPart* part = root.find(bone.name);
        if (!part) continue;
        for (const Channel& channel : bone.channels) {
            const std::array<float, 3> v = sampleChannel(channel, seconds, scale);
            // AnimationChannel.Targets: offsetPos / offsetRotation / offsetScale add the vector to the part
            std::array<float, 3>* dst = channel.target == Target::Position   ? &part->offset
                                        : channel.target == Target::Rotation ? &part->rotation
                                                                              : &part->scale;
            for (std::size_t axis = 0; axis < 3; ++axis) (*dst)[axis] += v[axis];
        }
    }
}

void applyStatic(const Definition& definition, EntityPart& root) { apply(definition, 0, 1.0f, root); }

void applyWalk(const Definition& definition, float position, float amount, float speedFactor, float scale, EntityPart& root) {
    // KeyframeAnimation.applyWalk: the cycle's time is the swing in 50 ms units times the speed factor; how much shows is the amount times the scale
    const auto millis = static_cast<std::int64_t>(position * 50.0f * speedFactor);
    apply(definition, millis, std::min(amount * scale, 1.0f), root);
}

void apply(const Definition& definition, const State& state, float ageInTicks, float speed, EntityPart& root) {
    if (!state.started()) return;
    // AnimationState.getTimeInMillis: (age - startTick) * 50 as a float, truncated; the speed multiplies that, truncated again
    const auto elapsed = static_cast<std::int64_t>((ageInTicks - static_cast<float>(state.startTick)) * 50.0f);
    const auto millis = static_cast<std::int64_t>(static_cast<float>(elapsed) * speed);
    apply(definition, millis, 1.0f, root);
}

}  // namespace falcon::anim
