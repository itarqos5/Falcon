#include "falcon/world/copper_golem.hpp"

#include "falcon/world/mob.hpp"

namespace falcon {

namespace {

constexpr long long kWeatherTickFrom = 504000;  // CopperGolem.WEATHERING_TICK_FROM
constexpr int kWeatherTickSpan = 48001;         // WEATHERING_TICK_TO - WEATHERING_TICK_FROM + 1 (nextIntBetweenInclusive)
constexpr int kOxidized = 3;                    // WeatheringCopper.WeatherState.OXIDIZED
constexpr long long kWaxed = -2;                // CopperGolem.IGNORE_WEATHERING_TICK
constexpr long long kUnset = -1;                // CopperGolem.UNSET_WEATHERING_TICK

}  // namespace

void copperGolemWeather(Mob& m, long long gameTime, const std::function<int(int)>& below) {
    if (m.copperWeatherTick == kWaxed) return;  // (updateWeathering does nothing to a waxed golem)
    if (m.copperWeatherTick == kUnset) {  // (the first tick only sets when it will weather)
        m.copperWeatherTick = gameTime + kWeatherTickFrom + below(kWeatherTickSpan);
        return;
    }
    if (m.copperStage >= kOxidized || gameTime < m.copperWeatherTick) return;
    ++m.copperStage;
    // (an oxidized golem's tick becomes 0 and is not set again)
    m.copperWeatherTick = m.copperStage == kOxidized ? 0 : gameTime + kWeatherTickFrom + below(kWeatherTickSpan);
}

bool copperGolemWax(Mob& m) {
    if (m.copperWeatherTick == kWaxed) return false;
    m.copperWeatherTick = kWaxed;
    return true;
}

bool copperGolemAxe(Mob& m) {
    if (m.copperWeatherTick == kWaxed) {  // (HoneycombItem.WAX_OFF: the next weathering is set again from the next tick)
        m.copperWeatherTick = kUnset;
        return true;
    }
    if (m.copperStage <= 0) return false;  // (already a copper block: nothing to scrape)
    --m.copperStage;
    m.copperWeatherTick = kUnset;
    return true;
}

}  // namespace falcon
