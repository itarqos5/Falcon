#pragma once

// The weather of a world (26.3): the cycle a server keeps in its level data, the levels a client eases towards it, where rain reaches,
// and where a thunder spell strikes. Nothing here touches a world: the timers, the ramp and the rules are worked out from numbers and
// flags, so each can be tested on its own (tests/test_logic_weather.cpp).
//
// The game's own names, which the comments below follow:
//   ServerLevel.advanceWeatherCycle / ServerLevelData (rainTime, thunderTime, clearWeatherTime, raining, thundering)
//   ClientLevel.setRainLevel / setThunderLevel (rainLevel, thunderLevel, eased a tick at a time)
//   Level.isRainingAt / Biome.getPrecipitationAt (where precipitation reaches, and whether it is rain or snow)
//   ServerLevel.tickThunder (a bolt near a player), LightningBolt (what a bolt does), WeatherCommand.setWeather (/weather)

#include "falcon/world/day_cycle.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <random>

namespace falcon::weather {

// Biome.getPrecipitationAt: a biome without precipitation has none; otherwise its temperature decides - below the line the sky drops
// snow, and at or above it rain (so a desert and the badlands never rain, and a snowy taiga only snows).
enum class Precipitation : std::uint8_t { None, Rain, Snow };

inline constexpr float kSnowLine = 0.15f;   // the temperature Biome.getPrecipitationAt splits rain from snow at
inline constexpr float kLevelStep = 0.01f;  // ClientLevel: how far a tick moves rainLevel or thunderLevel towards its target
// How many ticks a bolt lights the sky. ClientLevel.skyFlashTime holds it for two, which is a tenth of a second: too short to see, and
// the LightningBolt entity itself is drawn for longer, so this is the length of the bolt's own life.
inline constexpr int kFlashTicks = 8;
inline constexpr int kStrikeOdds = 100000;  // ServerLevel.tickThunder rolls nextInt(100000) == 0, a strike every fifty minutes or so
inline constexpr int kStrikeRadius = 48;    // how far from the player a bolt may come down (three chunks)

[[nodiscard]] Precipitation precipitation(float temperature, bool hasPrecipitation);

// One world's weather: the state the save keeps (the first five fields, ServerLevelData) and what a frame draws (the last three, the
// client's own).
struct Weather {
    bool raining = false;
    bool thundering = false;
    int rainTime = 0;         // ticks until the rain turns over: rain stops, or starts
    int thunderTime = 0;      // ticks until the thunder turns over
    int clearWeatherTime = 0;  // ticks of clear sky /weather asked for: the cycle stands still for them
    float rainLevel = 0.0f;    // 0..1, what the frame draws: eased towards raining, a step a tick
    float thunderLevel = 0.0f; // 0..1, the same for the thunder
    int flashTicks = 0;        // ticks of the flash a bolt leaves behind
    mutable bool showFlash = true;  // false with the Hide Lightning Flashes option: the bolt still strikes, but the sky does not flash (applyToSky)
};

// A tick of the weather: ServerLevel.advanceWeatherCycle's counts, then the client's eased levels, then the flash running out. `cycle`
// is the game rule advance_weather (doWeatherCycle in older data): off, nothing is counted and the sky keeps what it has. A dimension
// without a sky of its own (`skyLight` false: the Nether and the End) never rains. True when this tick rolls for a lightning strike
// (ServerLevel.tickThunder: one tick in a hundred thousand, while it rains and thunders), which the caller turns into a bolt.
bool tick(Weather& w, std::mt19937& random, bool cycle, bool skyLight);

// What /weather sets (WeatherCommand.setWeather). `durationTicks` 0 draws the duration the command draws when none is given (the game's
// RAIN_DELAY for clear, RAIN_DURATION for rain, THUNDER_DURATION for a storm).
enum class Kind : std::uint8_t { Clear, Rain, Thunder };
void setWeather(Weather& w, Kind kind, int durationTicks, std::mt19937& random);

// Level.isRainingAt: something falls out of the sky on a block, or nothing does. `seeSky` is Level.canSeeSky (in Falcon: the sky light
// of the block is full, so nothing solid is over it).
[[nodiscard]] bool fallsOn(const Weather& w, Precipitation falls, bool seeSky);
// ClientLevel.getSkyDarken: the rain and then the thunder each take five sixteenths of the sky's light away, so a storm darkens the
// world enough to spawn monsters.
[[nodiscard]] float skyLightFactor(float daylight, float rainLevel, float thunderLevel);
// The sky of a frame with the weather over it: dimmer while it rains or thunders, and white on the ticks a bolt flashes.
void applyToSky(daycycle::Sky& sky, const Weather& w);
// How bright the flash is this tick (0..1).
[[nodiscard]] float flash(const Weather& w);

// ---- the snow that falls ----
// A snow layer is SnowLayerBlock: the `layers` property counts eighths of a block, 1 to 8 (8 is a whole block of snow).
inline constexpr int kMaxSnowLayers = 8;
// SnowLayerBlock.randomTick melts a layer where the block light is 12 or more (the game asks getBrightness(BLOCK) > 11).
inline constexpr int kSnowMeltLight = 12;
[[nodiscard]] bool snowMeltsInLight(int blockLight);

// What one tick of the precipitation leaves of the snow at the top of a column (Level.handlePrecipitation, and
// SnowLayerBlock.handlePrecipitation through it): while the sky over it gives snow the snow grows a layer, up to
// `maxAccumulation` (the game rule max_snow_accumulation_height), and where the biome's precipitation is rain instead it
// melts a layer. `layers` is what stands there now (0: bare ground, which takes the first layer; never more than
// kMaxSnowLayers). A change of None leaves the snow as it was.
enum class SnowChange : std::uint8_t { None, Added, Removed };
struct SnowStep {
    SnowChange change = SnowChange::None;
    int layers = 0;  // the snow there afterwards
};
[[nodiscard]] SnowStep precipitationStep(Precipitation falls, int layers, int maxAccumulation);

// FishingHook.catchingFish: how far the wait for a fish moves this tick. One; one more when the rain reaches the bobber (a quarter
// of the ticks: `rainRoll` under 0.25) and one less when the sky is out of sight over it (half of them: `skyRoll` under 0.5).
[[nodiscard]] int fishingStep(float rainRoll, bool rainingHere, float skyRoll, bool seeSky);

// Where a bolt comes down: a random column within `radius` blocks of the player, the surface block of it (the game's
// findLightningTargetAround, without its lightning-rod search). `topAt(x, z)` is the highest block of a column that is not air.
struct Strike {
    int x = 0, y = 0, z = 0;
};
[[nodiscard]] std::optional<Strike> lightningTarget(double playerX, double playerZ, int radius, std::mt19937& random, const std::function<int(int, int)>& topAt,
                                                   int minY, int maxY);

}  // namespace falcon::weather
