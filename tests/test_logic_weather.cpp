// The weather (world/weather.hpp): the cycle's counts and spells, the levels easing towards them, where precipitation reaches, what a storm
// does to the sky and the light, the fishing bobber's clock in the rain, and where a bolt comes down. No world and no graphics card: the
// timers and the rules are given numbers.
#include "falcon/world/weather.hpp"
#include "test_logic.hpp"

#include <cmath>
#include <random>

namespace {
bool near(float a, float b, float tolerance = 1.0e-6f) { return std::fabs(a - b) <= tolerance; }
}  // namespace

void testWeather() {
    using namespace falcon;
    std::mt19937 rng(1234);

    // Biome.getPrecipitationAt: no precipitation is nothing at all, and the temperature alone decides between rain and snow.
    LCHECK(weather::precipitation(0.8f, true) == weather::Precipitation::Rain);
    LCHECK(weather::precipitation(0.0f, true) == weather::Precipitation::Snow);
    LCHECK(weather::precipitation(-0.5f, true) == weather::Precipitation::Snow);
    LCHECK(weather::precipitation(0.8f, false) == weather::Precipitation::None);
    LCHECK(weather::precipitation(1.5f, true) == weather::Precipitation::Rain);
    LCHECK(weather::precipitation(weather::kSnowLine, true) == weather::Precipitation::Rain);  // (the line itself is rain: "below 0.15")
    LCHECK(weather::precipitation(weather::kSnowLine - 0.001f, true) == weather::Precipitation::Snow);

    // A world that has never had weather: the first tick draws a spell of clear sky, ten minutes to two and a half hours long.
    {
        weather::Weather w;
        LCHECK(!weather::tick(w, rng, true, true));  // (nothing rains yet, so no bolt)
        LCHECK(!w.raining && !w.thundering);
        LCHECK(w.rainTime >= 12000 && w.rainTime <= 180000);
        LCHECK(w.thunderTime >= 12000 && w.thunderTime <= 180000);
    }

    // The counts run down; when one runs out the state turns over and the next tick draws a fresh spell for the new state: ten to twenty
    // minutes of rain, three to ten minutes of thunder.
    {
        weather::Weather w;
        w.raining = true;
        w.rainTime = 1;
        w.thunderTime = 100000;
        weather::tick(w, rng, true, true);
        LCHECK(!w.raining && w.rainTime == 0);  // the rain stopped on that tick
        weather::tick(w, rng, true, true);
        LCHECK(!w.raining && w.rainTime >= 12000 && w.rainTime <= 180000);  // a fresh spell of clear sky
        w.raining = true;
        w.rainTime = 0;
        weather::tick(w, rng, true, true);
        LCHECK(w.raining && w.rainTime >= 12000 && w.rainTime <= 24000);  // a fresh spell of rain
        w.thundering = true;
        w.thunderTime = 0;
        weather::tick(w, rng, true, true);
        LCHECK(w.thundering && w.thunderTime >= 3600 && w.thunderTime <= 15600);  // a fresh storm
        w.thundering = false;
        w.thunderTime = 0;
        weather::tick(w, rng, true, true);
        LCHECK(!w.thundering && w.thunderTime >= 12000 && w.thunderTime <= 180000);
    }

    // /weather clear holds the cycle still for the ticks it asked for, and the sky is clear for them however it was before.
    {
        weather::Weather w;
        w.raining = true;
        w.thundering = true;
        w.rainTime = 500;
        w.clearWeatherTime = 3;
        weather::tick(w, rng, true, true);
        LCHECK(!w.raining && !w.thundering && w.clearWeatherTime == 2);
        LCHECK(w.rainTime == 0 && w.thunderTime == 0);  // (a spell that is cut short has its count put to nothing: ServerLevel.advanceWeatherCycle)
        weather::tick(w, rng, true, true);
        weather::tick(w, rng, true, true);
        LCHECK(w.clearWeatherTime == 0);
    }

    // The game rule advance_weather (doWeatherCycle) off: nothing is counted and the sky keeps what it has. A dimension without a sky of its
    // own (the Nether, the End) is the same.
    {
        weather::Weather w;
        w.raining = true;
        w.rainTime = 5;
        w.rainLevel = 1.0f;
        for (int i = 0; i < 20; ++i) weather::tick(w, rng, false, true);
        LCHECK(w.raining && w.rainTime == 5 && w.rainLevel == 1.0f);
        weather::Weather nether;
        nether.raining = true;
        nether.rainTime = 5;
        for (int i = 0; i < 20; ++i) weather::tick(nether, rng, true, false);
        LCHECK(nether.raining && nether.rainTime == 5);
    }

    // The levels ease towards the state rather than jump: a hundredth a tick, and no further than 0 and 1.
    {
        weather::Weather w;
        w.raining = true;
        weather::tick(w, rng, false, false);
        LCHECK(near(w.rainLevel, weather::kLevelStep));
        for (int i = 0; i < 200; ++i) weather::tick(w, rng, false, false);
        LCHECK(w.rainLevel == 1.0f);
        w.raining = false;
        for (int i = 0; i < 200; ++i) weather::tick(w, rng, false, false);
        LCHECK(w.rainLevel == 0.0f);
        LCHECK(w.thunderLevel == 0.0f);
    }

    // Level.isRainingAt: it has to rain, the biome has to have precipitation, and the sky has to be open over the block.
    {
        weather::Weather wet;
        wet.raining = true;
        LCHECK(weather::fallsOn(wet, weather::Precipitation::Rain, true));
        LCHECK(weather::fallsOn(wet, weather::Precipitation::Snow, true));
        LCHECK(!weather::fallsOn(wet, weather::Precipitation::Rain, false));   // (under a roof)
        LCHECK(!weather::fallsOn(wet, weather::Precipitation::None, true));     // (a desert)
        weather::Weather dry;
        LCHECK(!weather::fallsOn(dry, weather::Precipitation::Rain, true));
    }

    // ClientLevel.getSkyDarken: the rain and then the thunder each take five sixteenths of the sky's light away.
    LCHECK(near(weather::skyLightFactor(1.0f, 0.0f, 0.0f), 1.0f));
    LCHECK(near(weather::skyLightFactor(1.0f, 0.5f, 0.0f), 1.0f - 0.5f * 5.0f / 16.0f));
    LCHECK(near(weather::skyLightFactor(1.0f, 1.0f, 0.0f), 11.0f / 16.0f));
    LCHECK(near(weather::skyLightFactor(1.0f, 1.0f, 1.0f), (11.0f / 16.0f) * (11.0f / 16.0f)));
    LCHECK(near(weather::skyLightFactor(0.2f, 1.0f, 1.0f), 0.2f * (11.0f / 16.0f) * (11.0f / 16.0f)));  // (a storm at midnight)

    // The sky of a storm is darker and greyer, and a bolt turns it white for the ticks of its flash and then leaves it as it was.
    {
        const daycycle::Sky noon = daycycle::sky(daycycle::kNoon);
        daycycle::Sky storm = noon;
        weather::Weather raining;
        raining.rainLevel = 1.0f;
        weather::applyToSky(storm, raining);
        LCHECK(storm.skyLightFactor < noon.skyLightFactor);
        LCHECK(storm.horizon[2] < noon.horizon[2] && storm.zenith[2] < noon.zenith[2]);
        LCHECK(storm.stars <= noon.stars && storm.glow[3] <= noon.glow[3]);
        // A bolt at night: the sky light it lets through and the colour of the sky both jump towards white (by day the sky is already full).
        const daycycle::Sky night = daycycle::sky(15000);
        daycycle::Sky lit = night;
        weather::Weather bolt;
        bolt.flashTicks = weather::kFlashTicks;
        LCHECK(near(weather::flash(bolt), 1.0f));
        weather::applyToSky(lit, bolt);
        LCHECK(lit.skyLightFactor > night.skyLightFactor);
        LCHECK(lit.horizon[0] > night.horizon[0] && lit.zenith[0] > night.zenith[0]);
        for (int i = 0; i < weather::kFlashTicks; ++i) weather::tick(bolt, rng, false, false);
        LCHECK(bolt.flashTicks == 0 && near(weather::flash(bolt), 0.0f));
        daycycle::Sky after = noon;
        weather::applyToSky(after, bolt);
        LCHECK(near(after.skyLightFactor, noon.skyLightFactor) && near(after.horizon[2], noon.horizon[2]));
    }

    // WeatherCommand.setWeather: the state and the counts it runs on.
    {
        std::mt19937 commandRng(99);
        weather::Weather rain;
        weather::setWeather(rain, weather::Kind::Rain, 600, commandRng);
        LCHECK(rain.raining && !rain.thundering && rain.rainTime == 600 && rain.thunderTime == 600 && rain.clearWeatherTime == 0);
        weather::Weather storm;
        weather::setWeather(storm, weather::Kind::Thunder, 0, commandRng);
        LCHECK(storm.raining && storm.thundering);
        // (one duration, drawn from ServerLevel.THUNDER_DURATION, sets both counts)
        LCHECK(storm.rainTime == storm.thunderTime && storm.thunderTime >= 3600 && storm.thunderTime <= 15600);
        weather::Weather clear;
        weather::setWeather(clear, weather::Kind::Clear, 1000, commandRng);
        LCHECK(!clear.raining && !clear.thundering && clear.clearWeatherTime == 1000 && clear.rainTime == 0 && clear.thunderTime == 0);
        clear.rainTime = 1;
        weather::tick(clear, commandRng, true, true);
        LCHECK(!clear.raining);  // (the rain count running out does not bring the rain back while /weather clear holds)
    }

    // FishingHook.catchingFish: the wait moves a tick, two when the rain reaches the bobber (a quarter of the ticks) and not at all under a
    // roof (half of them).
    LCHECK(weather::fishingStep(0.9f, false, 0.9f, true) == 1);
    LCHECK(weather::fishingStep(0.1f, true, 0.9f, true) == 2);
    LCHECK(weather::fishingStep(0.9f, true, 0.1f, false) == 0);
    LCHECK(weather::fishingStep(0.1f, true, 0.1f, false) == 1);
    LCHECK(weather::fishingStep(0.1f, false, 0.9f, true) == 1);  // (the roll was under the mark but it does not rain here)

    // ServerLevel.tickThunder's target: a column within the radius of the player, the highest block of it, and none over the void.
    {
        constexpr int kBottom = -64, kTop = 320;  // (the world's own bounds: kMinY and kMaxY of world/chunk.hpp)
        std::mt19937 boltRng(3);
        int columns = 0;
        const auto top = [&columns](int, int) {
            ++columns;
            return 70;
        };
        for (int i = 0; i < 500; ++i) {
            const auto strike = weather::lightningTarget(100.0, -40.0, 48, boltRng, top, kBottom, kTop);
            LCHECK(strike.has_value());
            if (strike) {
                LCHECK(strike->x >= 100 - 48 && strike->x <= 100 + 48 && strike->z >= -40 - 48 && strike->z <= -40 + 48);
                LCHECK(strike->y == 70);
            }
        }
        LCHECK(columns == 500);
        LCHECK(!weather::lightningTarget(0.0, 0.0, 8, boltRng, [](int, int) { return kBottom - 1; }, kBottom, kTop).has_value());
        LCHECK(!weather::lightningTarget(0.0, 0.0, 8, boltRng, nullptr, kBottom, kTop).has_value());
    }
}
