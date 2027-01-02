#pragma once

// The game's keyframe animations (net.minecraft.client.animation in 26.3): AnimationDefinition, KeyframeAnimation (the part that plays one),
// AnimationChannel, Keyframe and KeyframeAnimations' vector helpers. The tables of the definitions themselves are generated from the game's
// jar (mob_animation_tables.hpp); this file only plays them.

#include "falcon/render/entity_model.hpp"

#include <array>
#include <cstdint>
#include <climits>
#include <string>
#include <vector>

namespace falcon::anim {

// AnimationChannel.Target: where a channel's vector goes on its part. Position adds to the part's pixel offset, rotation to its angles (radians),
// scale to its scale (ModelPart.offsetScale adds to xScale, which starts at 1).
enum class Target { Position, Rotation, Scale };

// AnimationChannel.Interpolation: LINEAR blends the two keyframes around the time; CATMULLROM runs a curve through four.
enum class Interpolation { Linear, CatmullRom };

struct Keyframe {
    float timestamp = 0.0f;  // seconds into the animation
    std::array<float, 3> pre{}, post{};
    Interpolation interpolation = Interpolation::Linear;
};

struct Channel {
    Target target = Target::Position;
    std::vector<Keyframe> keyframes;
};

// One part's channels, in the order the definition gives them (the game keeps them in a list per part name).
struct Bone {
    std::string name;
    std::vector<Channel> channels;
};

// AnimationDefinition: its length, whether it loops, and its bones.
struct Definition {
    float lengthInSeconds = 0.0f;
    bool looping = false;
    std::vector<Bone> bones;
};

// KeyframeAnimations.posVec: y is negated (the definitions are in a y-up space, the model's parts are y down).
[[nodiscard]] std::array<float, 3> posVec(float x, float y, float z);
// KeyframeAnimations.degreeVec: degrees to radians, with the game's float constant.
[[nodiscard]] std::array<float, 3> degreeVec(float x, float y, float z);
// KeyframeAnimations.scaleVec: the definition's scale is a factor, the channel adds its change, so each component is x - 1.
[[nodiscard]] std::array<float, 3> scaleVec(double x, double y, double z);

// KeyframeAnimation.apply(long, float): plays `definition` at `millis` into it, blended by `scale`, onto the part of `root` of each bone's name
// (a bone with no part in the model is skipped). A looping definition wraps at its length.
void apply(const Definition& definition, std::int64_t millis, float scale, EntityPart& root);

// KeyframeAnimation.applyStatic: the definition at its start, at full strength.
void applyStatic(const Definition& definition, EntityPart& root);

// KeyframeAnimation.applyWalk: the walk cycle of a definition. `position` is the limb swing, `amount` how far the mob is moving, `speedFactor` how
// fast the cycle runs, and `scale` how much of the animation shows (capped at 1 for the amount).
void applyWalk(const Definition& definition, float position, float amount, float speedFactor, float scale, EntityPart& root);

// AnimationState: an animation the mob has started, by the tick it started on. Not started is the game's Integer.MIN_VALUE.
struct State {
    static constexpr int kNotStarted = INT_MIN;
    int startTick = kNotStarted;
    [[nodiscard]] bool started() const { return startTick != kNotStarted; }
    void start(int tick) { startTick = tick; }
    void stop() { startTick = kNotStarted; }
};

// KeyframeAnimation.apply(AnimationState, ageInTicks, speed): a started state plays from its start tick (AnimationState.getTimeInMillis: 50 ms a
// tick), at `speed`. Nothing happens while the state is not started.
void apply(const Definition& definition, const State& state, float ageInTicks, float speed, EntityPart& root);

// Mth.catmullrom: the curve through p1 and p2 (t from 0 to 1) with p0 and p3 as the slopes' ends.
[[nodiscard]] float catmullrom(float t, float p0, float p1, float p2, float p3);

}  // namespace falcon::anim
