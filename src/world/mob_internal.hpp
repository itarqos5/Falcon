#pragma once

// What the files of the mobs share among themselves (mob.cpp, mob_species.cpp, mob_tick.cpp, mob_shots.cpp, mob_save.cpp) and nothing else needs.

#include "falcon/world/mob.hpp"

#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace falcon::mobimpl {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr float kDegrees = 57.29577951308232f;

inline int fl(double v) { return static_cast<int>(std::floor(v)); }

// mob_species.cpp: what a species is like
float meleeKnockbackResistance(std::string_view species);
int ambientSoundInterval(std::string_view species, bool ridden = false);
float soundVolume(std::string_view species, int size, bool baby = false);
float voicePitch(std::string_view species, bool baby, float jitter);
float mobEyeHeight(std::string_view species);
std::string mobSoundEvent(const Mob& m, std::string_view event);
float scaleForDifficulty(float damage, int difficulty);
float wrapDegrees(float d);
float yawTo(double dx, double dz);
bool isDay(long long dayTime);
bool shotMeets(const Mob& m, const Aabb& point);
bool lineClear(const Level& level, double x0, double y0, double z0, double x1, double y1, double z1);
void moveBody(const Level& level, Mob& m, double dx, double dy, double dz, bool step);
bool mobLogEnabled();
int kitDifficultyOverride();
std::vector<std::string> effectIdsOf(const std::vector<Mob::Effect>& effects);
bool hasEffectId(const std::vector<std::string>& effects, std::string_view id);
bool hasEffectId(const std::vector<Mob::Effect>& effects, std::string_view id);

// mob.cpp: a panda's genes (also the cubs the brain raises and the save's)
int pandaGeneFromRoll(int roll);
void pandaAttributes(Mob& m);

// mob_tick.cpp: an enderman gets out of the way of a shot
void dodgeShot(Mobs& mobs, Mob& m, const MobTick& in);

}  // namespace falcon::mobimpl
