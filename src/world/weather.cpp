#include "falcon/world/weather.hpp"

#include <algorithm>
#include <cmath>

namespace falcon::weather {

namespace {

// Mth.nextInt(random, bound): 0 up to bound, not including it. The lengths of the spells the cycle draws use it directly, as
// advanceWeatherCycle does.
int nextInt(std::mt19937& random, int bound) { return bound <= 1 ? 0 : static_cast<int>(random() % static_cast<unsigned>(bound)); }

// The length of a new rain or thunder spell (advanceWeatherCycle's own constants): ten to twenty minutes of rain, and between
// twenty minutes and two hours of clear sky before it comes back; three to ten minutes of thunder, and up to two hours between
// spells. Ticks, at twenty a second.
// The bounds are ServerLevel's UniformInt ranges, both ends included (RAIN_DURATION 12000..24000, RAIN_DELAY and THUNDER_DELAY
// 12000..180000, THUNDER_DURATION 3600..15600): Mth.randomBetweenInclusive, so each bound is the span plus one.
int rainSpell(std::mt19937& random, bool raining) { return raining ? nextInt(random, 12001) + 12000 : nextInt(random, 168001) + 12000; }
int thunderSpell(std::mt19937& random, bool thundering) { return thundering ? nextInt(random, 12001) + 3600 : nextInt(random, 168001) + 12000; }

float towards(float value, bool on) {
    const float next = value + (on ? kLevelStep : -kLevelStep);
    return std::clamp(next, 0.0f, 1.0f);
}

// ColorModifier.BlendToGray on an ARGB colour, at the weather's level: the colour's light as grey (0.3 red, 0.59 green, 0.11 blue) dimmed to
// `brightness`, mixed in by `factor` at full strength. The alpha stays.
std::array<float, 4> blendToGray(std::array<float, 4> c, float level, float factor, float brightness) {
    const float grey = (0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]) * brightness;
    const float t = factor * std::clamp(level, 0.0f, 1.0f);
    for (std::size_t i = 0; i < 3; ++i) c[i] += (grey - c[i]) * t;
    return c;
}

void towardsWhite(std::array<float, 3>& color, float amount) {
    for (float& c : color) c = std::clamp(c + (1.0f - c) * amount, 0.0f, 1.0f);
}

}  // namespace

Precipitation precipitation(float temperature, bool hasPrecipitation) {
    if (!hasPrecipitation) return Precipitation::None;
    return temperature < kSnowLine ? Precipitation::Snow : Precipitation::Rain;
}

bool tick(Weather& w, std::mt19937& random, bool cycle, bool skyLight) {
    if (skyLight && cycle) {
        if (w.clearWeatherTime > 0) {  // /weather clear asked for these ticks of clear sky: the cycle stands still for them
            --w.clearWeatherTime;
            // ServerLevel.advanceWeatherCycle: the counters of a spell that is cut short are set to one tick left, so the cycle
            // turns over as soon as the clear sky ends.
            w.thunderTime = w.thundering ? 0 : 1;
            w.rainTime = w.raining ? 0 : 1;
            w.raining = false;
            w.thundering = false;
        } else {
            if (w.thunderTime > 0) {
                --w.thunderTime;
                if (w.thunderTime == 0) w.thundering = !w.thundering;  // the spell turned over: the next tick draws its length
            } else {
                w.thunderTime = thunderSpell(random, w.thundering);
            }
            if (w.rainTime > 0) {
                --w.rainTime;
                if (w.rainTime == 0) w.raining = !w.raining;
            } else {
                w.rainTime = rainSpell(random, w.raining);
            }
        }
    }
    // The client's levels ease towards the state rather than jump to it (ClientLevel.setRainLevel/setThunderLevel): a rain that starts
    // is a drizzle for the first second, and one that stops leaves the ground wet for another.
    w.rainLevel = towards(w.rainLevel, w.raining);
    w.thunderLevel = towards(w.thunderLevel, w.thundering);
    if (w.flashTicks > 0) --w.flashTicks;
    return w.raining && w.thundering && nextInt(random, kStrikeOdds) == 0;
}

void setWeather(Weather& w, Kind kind, int durationTicks, std::mt19937& random) {
    const bool rain = kind != Kind::Clear;
    const bool thunder = kind == Kind::Thunder;
    w.raining = rain;
    w.thundering = thunder;
    // WeatherCommand.getDuration: with no duration given, one is drawn from the game's range for the weather asked for (ServerLevel.RAIN_DELAY
    // for clear, RAIN_DURATION for rain, THUNDER_DURATION for a storm), once.
    const int duration = durationTicks > 0 ? durationTicks : kind == Kind::Clear ? rainSpell(random, false) : thunder ? thunderSpell(random, true) : rainSpell(random, true);
    // MinecraftServer.setWeatherParameters: the rain count and the thunder count are both set to that one duration, whatever the weather
    // (so /weather rain N leaves the thunder count at N as well, and the cycle turns the storm over when the rain ends).
    w.rainTime = rain ? duration : 0;
    w.thunderTime = rain ? duration : 0;
    // A clear spell asks the cycle to stand still for its length (ServerLevelData.clearWeatherTime); anything else clears that.
    w.clearWeatherTime = kind == Kind::Clear ? duration : 0;
}

bool fallsOn(const Weather& w, Precipitation falls, bool seeSky) { return w.raining && seeSky && falls != Precipitation::None; }

float skyLightFactor(float daylight, float rainLevel, float thunderLevel) {
    return daylight * (1.0f - std::clamp(rainLevel, 0.0f, 1.0f) * 5.0f / 16.0f) * (1.0f - std::clamp(thunderLevel, 0.0f, 1.0f) * 5.0f / 16.0f);
}

float flash(const Weather& w) { return std::clamp(static_cast<float>(w.flashTicks) / static_cast<float>(kFlashTicks), 0.0f, 1.0f); }

void applyToSky(daycycle::Sky& sky, const Weather& w) {
    // ClientLevel.getSkyDarken: the rain and the thunder each take five sixteenths of the sky's light away, which is the light map's own
    // factor: the whole world goes grey as a storm builds and comes back to itself as it passes.
    const float dim = skyLightFactor(1.0f, w.rainLevel, w.thunderLevel);  // (exactly 1 in clear weather)
    sky.skyLightFactor *= dim;
    // The sky itself is dimmed with it (a storm's horizon is a grey haze, not the summer blue), and the sunrise glow is washed out.
    const float grey = 1.0f - 0.45f * (1.0f - dim);  // 1 in clear weather, about 0.86 in a storm
    for (float& c : sky.horizon) c = std::clamp(c * grey, 0.0f, 1.0f);
    for (float& c : sky.zenith) c = std::clamp(c * grey, 0.0f, 1.0f);
    sky.glow[3] *= grey;
    sky.stars *= dim;  // (no stars through a storm)
    // WeatherAttributes.RAIN and THUNDER on CLOUD_COLOR: the clouds go grey as it rains (24 per cent grey at half its light) and darker in a
    // storm (9.5 per cent at 94 per cent). Each layer takes hold as its level rises.
    sky.cloud = blendToGray(sky.cloud, w.rainLevel, 0.24f, 0.5f);
    sky.cloud = blendToGray(sky.cloud, w.thunderLevel, 0.095f, 0.94f);
    const float bolt = w.showFlash ? flash(w) : 0.0f;  // (Options.hideLightningFlash: the lightning's flash of the sky is left out)
    if (bolt > 0.0f) {  // the world turns white for the ticks of the strike
        towardsWhite(sky.horizon, bolt * 0.8f);
        towardsWhite(sky.zenith, bolt * 0.8f);
        sky.skyLightFactor += (1.0f - sky.skyLightFactor) * bolt;
        sky.glow[3] = std::max(sky.glow[3], bolt);
    }
}

int fishingStep(float rainRoll, bool rainingHere, float skyRoll, bool seeSky) {
    int step = 1;
    if (rainRoll < 0.25f && rainingHere) ++step;
    if (skyRoll < 0.5f && !seeSky) --step;
    return step;
}

bool snowMeltsInLight(int blockLight) { return blockLight >= kSnowMeltLight; }

// Level.handlePrecipitation through SnowLayerBlock: the snow grows a layer while it snows, up to the game rule's own height
// (max_snow_accumulation_height, 1 by default: one layer of snow), and a warm enough biome melts one instead. Snow that has
// piled up to kMaxSnowLayers stays where it is; a height of 0 or less lets none fall at all.
SnowStep precipitationStep(Precipitation falls, int layers, int maxAccumulation) {
    SnowStep out;
    layers = std::clamp(layers, 0, kMaxSnowLayers);
    const int limit = std::clamp(maxAccumulation, 0, kMaxSnowLayers);  // (the rule cannot ask for more than a whole block of it)
    out.layers = layers;
    if (falls == Precipitation::Snow) {
        if (layers < limit) {
            out.change = SnowChange::Added;
            out.layers = layers + 1;
        }
    } else if (falls == Precipitation::Rain && layers > 0) {
        out.change = SnowChange::Removed;
        out.layers = layers - 1;
    }
    return out;
}

std::optional<Strike> lightningTarget(double playerX, double playerZ, int radius, std::mt19937& random, const std::function<int(int, int)>& topAt, int minY, int maxY) {
    const int reach = std::max(1, radius);
    const auto pick = [&](int span) { return nextInt(random, span * 2 + 1) - span; };  // [-span, span], both ends included
    const int x = static_cast<int>(std::floor(playerX)) + pick(reach);
    const int z = static_cast<int>(std::floor(playerZ)) + pick(reach);
    if (topAt == nullptr) return std::nullopt;
    // A column of nothing at all (over the void, or a chunk that is not loaded: topAt answers minY - 1) gets no bolt.
    const int top = topAt(x, z);
    if (top < minY || top >= maxY) return std::nullopt;
    return Strike{x, top, z};
}

}  // namespace falcon::weather
