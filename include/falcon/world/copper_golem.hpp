#pragma once

#include <functional>

namespace falcon {

struct Mob;

// CopperGolem.updateWeathering: an unwaxed copper golem takes one weathering stage every 504000 to 552000 ticks (its copperWeatherTick is the game tick of
// the next one; -2 waxed, -1 not yet set) until it is oxidized. `below(n)` is a random number from 0 to n - 1.
void copperGolemWeather(Mob& m, long long gameTime, const std::function<int(int)>& below);

// CopperGolem.mobInteract with honeycomb: the golem is waxed (it stops weathering). False when it already is.
[[nodiscard]] bool copperGolemWax(Mob& m);

// CopperGolem.mobInteract with an axe: a waxed golem is scraped of its wax first; otherwise it goes back one weathering stage. False when there is
// nothing for the axe to do (it is unwaxed and unweathered).
[[nodiscard]] bool copperGolemAxe(Mob& m);

}  // namespace falcon
