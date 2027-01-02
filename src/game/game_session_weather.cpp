#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/legacy_noise.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

// GameSession: the weather of a world of this computer. The cycle the game keeps in its level data (ServerLevel.advanceWeatherCycle) runs
// the rain and thunder counts down and draws a new spell when they run out; the frame draws the rain and thunder levels eased towards it
// (ClientLevel); Level.isRainingAt says where the rain reaches (the biome's precipitation and temperature, the open sky) which is what the
// fire, the farmland and the fishing bobber ask; a thunder spell brings bolts down near the player (ServerLevel.tickThunder, LightningBolt),
// and the rain has a sound of its own.

namespace falcon {

using namespace session;

std::string_view GameSession::biomeNameHere(int x, int y, int z) const {
    if (const worldgen::OverworldGenerator* generator = activeGenerator()) return generator->biomeNameAt(x, y, z);
    const Chunk* chunk = remoteBiomes_ ? renderer_.level().chunk({chunkOf(x), chunkOf(z)}) : nullptr;
    if (chunk == nullptr || !chunk->biomes) return {};
    const auto id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
    return id < remoteBiomes_->size() ? std::string_view(remoteBiomes_->name(id)) : std::string_view{};
}

weather::Precipitation GameSession::precipitationAt(int x, int y, int z) const {
    if (dimension_ != 0) return weather::Precipitation::None;  // (the Nether and the End have no weather: Level.isRainingAt never holds there)
    // Level.getBiome: the generator's own biome table, or the one read for a server's chunks. Where neither knows (the simple terrain, a
    // chunk that is not loaded) it is the game's default biome, plains, which rains.
    const worldgen::OverworldGenerator* generator = activeGenerator();
    const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : remoteBiomes_.get();
    if (biomes == nullptr) return weather::precipitation(0.8f, true);
    worldgen::BiomeId id = worldgen::kNoBiome;
    if (generator != nullptr) {
        id = generator->biomeAt(x, y, z);
    } else if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
        id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
    }
    if (id == worldgen::kNoBiome || id >= biomes->size()) return weather::precipitation(0.8f, true);
    const worldgen::BiomeInfo& info = biomes->info(id);
    // Biome.getTemperature(pos, seaLevel): the frozen modifier (Biome.TemperatureModifier.FROZEN) and the lapse above sea level + 17
    // (Biome.getHeightAdjustedTemperature) both count, so a snowy peak is snow where a plains at the same height still rains.
    constexpr int kOverworldSeaLevel = 63;
    const worldgen::BiomeTemperatureNoise& noise = worldgen::BiomeTemperatureNoise::instance();
    const float base = info.temperatureModifier == worldgen::TemperatureModifier::Frozen ? noise.frozen(x, z, info.temperature) : info.temperature;
    return weather::precipitation(noise.lapse(base, x, y, z, kOverworldSeaLevel), info.hasPrecipitation);
}

bool GameSession::rainsAt(int x, int y, int z) const {
    if (!weather_.raining || y < kMinY || y >= kMaxY) return false;
    int sky = 15, block = 0;
    renderer_.lightAt(x, y, z, sky, block);  // (full sky light is Level.canSeeSky: nothing solid over the block takes the light away)
    return weather::fallsOn(weather_, precipitationAt(x, y, z), sky >= 15);
}

int GameSession::weatherTopAt(int x, int z) const {
    const Level& world = renderer_.level();
    if (!world.isLoaded(x, z)) return kMinY - 1;  // (no column to strike)
    for (int y = kMaxY - 1; y >= kMinY; --y) {
        if (!registry_->isAir(world.block(x, y, z))) return y;
    }
    return kMinY - 1;
}

void GameSession::tickWeather() {
    bool strikeDue = weather::tick(weather_, rng_, gameRuleOn("advance_weather"), dimension_ == 0);
    // ServerLevel.tickThunder rolls nextInt(100000) once for every chunk it ticks, each tick: so the bolts that come down in the seven by
    // seven chunks round the player (kStrikeRadius) are forty-nine rolls a tick, not one. weather::tick made the first of them; the other
    // forty-eight are made here. (Two bolts in one tick is rare enough that it is one bolt.)
    if (weather_.raining && weather_.thundering) {
        for (int chunk = 1; chunk < 49 && !strikeDue; ++chunk) strikeDue = randomInt(weather::kStrikeOdds) == 0;
    }
    // FALCON_TEST_LIGHTNING=<seconds>: a bolt near the player that often, for a screenshot of one (the real roll is one tick in a hundred
    // thousand, which no scripted run would ever see).
    static const char* const testStrike = std::getenv("FALCON_TEST_LIGHTNING");
    bool forced = false;
    if (testStrike != nullptr) {
        if (lightningTestTicks_ > 0) --lightningTestTicks_;
        if (lightningTestTicks_ <= 0) {
            lightningTestTicks_ = std::max(1, static_cast<int>(std::atof(testStrike) * 20.0));
            forced = true;
        }
    }
    if ((strikeDue || forced) && weather_.raining && weather_.thundering) {
        const auto target = weather::lightningTarget(player_.x, player_.z, weather::kStrikeRadius, rng_, [this](int x, int z) { return weatherTopAt(x, z); }, kMinY, kMaxY);
        if (target) {
            // ServerLevel.findLightningTargetAround: a rod that is the highest thing in its column draws the bolt to itself first; with none, a
            // living thing under the open sky within three blocks of the column is picked at random; with none, the column.
            std::array<int, 3> at = {target->x, target->y, target->z};
            bool rod = false;
            if (redstone_) {
                if (const auto found = redstone_->lightningRodNear(at[0], at[2], [this](int x, int y, int z) { return weatherTopAt(x, z) == y; })) {
                    at = *found;
                    rod = true;
                }
            }
            if (!rod) {
                // (the search box is the column inflated by three, from the column's feet up to the top of the world)
                const double minX = at[0] - 3.0, maxX = at[0] + 4.0, minY = at[1] - 3.0, maxY = kMaxY + 5.0, minZ = at[2] - 3.0, maxZ = at[2] + 4.0;
                const auto openSky = [this](int x, int y, int z) {
                    int sky = 15, block = 0;
                    renderer_.lightAt(x, y, z, sky, block);
                    return sky >= 15;
                };
                std::vector<std::array<int, 3>> living;
                const Aabb box = player_.boundingBox();
                if (!dead_ && box.maxX > minX && box.minX < maxX && box.maxY > minY && box.minY < maxY && box.maxZ > minZ && box.minZ < maxZ) {
                    const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
                    if (openSky(px, py, pz)) living.push_back({px, py, pz});
                }
                if (mobSim_) {
                    for (const Mob& mob : mobSim_->mobs()) {
                        const double half = mob.width / 2.0;
                        if (mob.dead() || mob.x + half <= minX || mob.x - half >= maxX || mob.y + mob.height <= minY || mob.y >= maxY || mob.z + half <= minZ ||
                            mob.z - half >= maxZ) {
                            continue;
                        }
                        const int mx = static_cast<int>(std::floor(mob.x)), my = static_cast<int>(std::floor(mob.y)), mz = static_cast<int>(std::floor(mob.z));
                        if (openSky(mx, my, mz)) living.push_back({mx, my, mz});
                    }
                }
                if (!living.empty()) at = living[static_cast<std::size_t>(randomInt(static_cast<int>(living.size())))];
            }
            // ServerLevel.tickThunder: a strike is a trap at the difficulty's chance (0.01 times its effective difficulty), with spawn_mobs on and no
            // lightning rod below it (a rod's bolt is never a trap). A trap sets a skeleton horse where it lands and the bolt is for show. Falcon has
            // no regional difficulty, so the world's difficulty (0 to 3) stands in for the effective one.
            // ServerLevel.tickThunder: a bolt comes down only where it is raining on the air over its block (Level.isRainingAt: rain, not snow,
            // with the sky open). The struck block is one below that air, so the check is made on the cell above it.
            int skyAbove = 15, blockAbove = 0;
            renderer_.lightAt(at[0], at[1] + 1, at[2], skyAbove, blockAbove);
            if (skyAbove >= 15 && precipitationAt(at[0], at[1] + 1, at[2]) == weather::Precipitation::Rain) {
                const bool rodBelow = registry_->type(renderer_.level().block(at[0], at[1] - 1, at[2])).name.ends_with("lightning_rod");
                const bool trap = mobSim_ && gameRuleOn("spawn_mobs") && randomFloat() < static_cast<float>(difficulty_) * 0.01f && !rodBelow;
                if (trap) mobSim_->spawnTrapHorse(at[0], at[1], at[2]);
                strikeLightning(at[0], at[1], at[2], false, trap);
            }
        }
    }
    tickRainSplashes();
    static const bool log = std::getenv("FALCON_WEATHER_LOG") != nullptr;  // (a test aid: the weather, once a second)
    if (log && gameTime_ % 20 == 0) {
        falcon::log::line("weather: %s%s, rain in %d ticks, thunder in %d, clear for %d, levels %.2f/%.2f\n", weather_.raining ? "rain" : "clear",
                          weather_.thundering ? " and thunder" : "", weather_.rainTime, weather_.thunderTime, weather_.clearWeatherTime,
                          static_cast<double>(weather_.rainLevel), static_cast<double>(weather_.thunderLevel));
    }
}

// ClientLevel.tickWeatherEffects: drops splash on whatever the rain reaches within ten blocks, steam comes off what is hot, and the rain is heard from
// where one of them landed. A short sound is started every few ticks and they overlap, so the rain never breaks off.
void GameSession::tickRainSplashes() {
    const float level = weather_.rainLevel;
    if (level <= 0.05f) return;
    const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
    std::optional<std::array<int, 3>> heard;  // the last place a drop landed
    for (int i = static_cast<int>(100.0f * level * level); i > 0; --i) {
        const int x = px + randomInt(21) - 10, z = pz + randomInt(21) - 10;
        const int y = weatherTopAt(x, z);
        if (y < kMinY || y > py + 10 || y < py - 10 || precipitationAt(x, y + 1, z) != weather::Precipitation::Rain) continue;
        const Block block = renderer_.level().block(x, y, z);
        const std::string& name = registry_->type(block).name;
        const bool hot = name == "lava" || name == "magma_block" || (name.ends_with("campfire") && registry_->get(block, "lit") == "true");
        const double top = y + (name == "water" ? 0.9 : hot ? 0.6 : 1.0);
        particles_.spawnNamed(hot ? "smoke" : "rain", x + randomFloat(), top, z + randomFloat(), 0.0, 0.0, 0.0);
        heard = std::array<int, 3>{x, y + 1, z};
    }
    if (!heard || randomInt(3) >= rainSoundTime_++) return;
    rainSoundTime_ = 0;
    const std::array<double, 3> at = {(*heard)[0] + 0.5, (*heard)[1] + 0.5, (*heard)[2] + 0.5};
    // Under a roof with the rain falling on it from above: the muffled one.
    if ((*heard)[1] > py + 1 && weatherTopAt(px, pz) > py) playWorldSound("weather.rain.above", SoundSource::Weather, 0.1f, 0.5f, &at);
    else playWorldSound("weather.rain", SoundSource::Weather, 0.2f, 1.0f, &at);
}

void GameSession::applyWeatherCommand(const std::string& kind, int durationTicks) {
    const weather::Kind what = kind == "rain" ? weather::Kind::Rain : kind == "thunder" ? weather::Kind::Thunder : weather::Kind::Clear;
    weather::setWeather(weather_, what, durationTicks, rng_);
    // The state a command puts the world in is the one it is drawn in at once: the levels a client eases (a drizzle, then the storm) are for a
    // weather that changes by itself, not for one that was asked for.
    weather_.rainLevel = weather_.raining ? 1.0f : 0.0f;
    weather_.thunderLevel = weather_.thundering ? 1.0f : 0.0f;
    falcon::log::line("/weather %s: rainTime %d, thunderTime %d, clear for %d ticks\n", kind.c_str(), weather_.rainTime, weather_.thunderTime,
                      weather_.clearWeatherTime);
}

// LightningBolt: the bolt itself (drawn for weather::kFlashTicks), the two sounds, the fire it starts, and what it does to the living things
// within three blocks of it.
void GameSession::strikeLightning(int x, int y, int z, bool channeled, bool visualOnly) {
    weather_.flashTicks = weather::kFlashTicks;
    renderer_.setLightning(x + 0.5, y + 1.0, z + 0.5, weather_.flashTicks);
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("entity.lightning_bolt.impact", SoundSource::Weather, 2.0f, 1.0f, &at);
    playWorldSound("entity.lightning_bolt.thunder", SoundSource::Weather, 10.0f, 1.0f);  // (it carries: the game makes it a global sound)
    falcon::log::line("lightning struck %d %d %d\n", x, y, z);
    // A trap's bolt is for show only (LightningBolt.setVisualOnly): it flashes and sounds, and starts no fire, hurts nothing and changes nothing.
    if (visualOnly) return;
    // A rod that was the highest thing in the struck column takes the bolt's charge for eight ticks (LightningBolt.powerLightningRod: the
    // block the bolt hit, if it is one), and the strike itself is a vibration a sculk sensor near it hears.
    if (redstone_) {
        redstone_->lightningStrike(x, y, z);
        redstone_->vibrate(x, y, z, vibration::lightningStrike);
    }
    if (mobSim_) mobSim_->hearVibration(x + 0.5, y + 0.5, z + 0.5, false, false, false);  // (the bolt is no one's doing)
    if (registry_->type(renderer_.level().block(x, y, z)).name.ends_with("lightning_rod")) levelEventParticles(3002, x, y, z, 0);
    if (physics_) physics_->lightningCleansCopper(x, y, z);
    // The fire: the block the bolt hit and a third of the eight round it, where the ground can hold a flame.
    int firesSet = 0;
    if (physics_ && difficulty_ >= 2 && gameRuleValue("fire_spread_radius_around_player") != "0") {  // (LightningBolt: fire on normal and hard only)
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                if ((dx != 0 || dz != 0) && randomFloat() >= 1.0f / 3.0f) continue;
                const int fx = x + dx, fz = z + dz;
                const int ground = dx == 0 && dz == 0 ? y : weatherTopAt(fx, fz);
                if (ground < kMinY || ground + 1 >= kMaxY) continue;
                if (physics_->canPlaceFireAt(fx, ground + 1, fz)) {
                    setBlock(fx, ground + 1, fz, physics_->fireStateAt(fx, ground + 1, fz));
                    ++firesSet;
                }
            }
        }
    }
    // Everything within three blocks of the bolt: five points of damage (two and a half hearts, LightningBolt's own) and eight seconds of
    // fire. A pig becomes a zombified piglin and a villager a witch (LightningBolt.snapTo the entity's own transformation).
    // LightningBolt.snapTo(Vec3.atBottomCenterOf(pos)) where pos is the air block above the struck one (ServerLevel.tickThunder), and its
    // entity search box is three blocks out, three down and six plus three up from the bolt (LightningBolt.tick).
    const double boltX = x + 0.5, boltY = y + 1.0, boltZ = z + 0.5;
    const Aabb reach{boltX - 3.0, boltY - 3.0, boltZ - 3.0, boltX + 3.0, boltY + 9.0, boltZ + 3.0};
    if (ready_ && !dead_ && info_.gameType != 3 && player_.boundingBox().intersects(reach)) {
        hurt(5.0f, false, false, DamageKind::Generic, "lightningBolt");
        burnTicks_ = std::max(burnTicks_, 160);
    }
    if (!mobSim_) return;
    bool struckVillager = false;
    for (Mob& mob : mobSim_->mobs()) {
        if (mob.dead() || !mob.box().intersects(reach)) continue;
        const std::string type = mob.species != nullptr ? mob.species->id : std::string();
        if (type == "villager") struckVillager = true;
        // Each mob overrides Entity.thunderHit (the blow of 5 and eight seconds of fire) in its own way.
        // MushroomCow.thunderHit: neither blow nor fire; the red and the brown swap, once for each bolt, with the MOOSHROOM_CONVERT sound.
        if (type == "mooshroom") {
            mob.variant = mob.variant == 1 ? 0 : 1;
            const std::array<double, 3> spot = {mob.x, mob.y + 0.5, mob.z};
            playWorldSound("entity.mooshroom.convert", SoundSource::Neutral, 2.0f, 1.0f, &spot);
            continue;
        }
        // Turtle.thunderHit: hurtServer with Float.MAX_VALUE, which kills it outright; it leaves a bowl (killedByLightning), and no fire.
        if (type == "turtle") {
            mob.killedByLightning = true;
            mobSim_->hurt(mob.id, std::numeric_limits<float>::max(), x + 0.5, z + 0.5, 0.0f, false);
            mob.killedByLightning = false;
            continue;
        }
        // Pig.thunderHit and Villager.thunderHit: off Peaceful the mob is converted and takes nothing more (no blow, no fire); on Peaceful
        // the ordinary bolt hits it.
        if ((type == "pig" || type == "villager") && difficulty_ != 0) {
            mobSim_->lightningConvert(mob, type == "pig" ? "zombified_piglin" : "witch");
            falcon::log::line("lightning turned a %s into a %s at %.1f %.1f %.1f\n", type.c_str(), mob.species->id, mob.x, mob.y, mob.z);
            continue;
        }
        mob.burn = std::max(mob.burn, 160);
        mob.killedByLightning = true;  // (the bolt's damage source is tagged is_lightning, which turtle.json's bowl asks for)
        mobSim_->hurt(mob.id, 5.0f, x + 0.5, z + 0.5, 0.0f, false);
        mob.killedByLightning = false;
        if (type == "creeper") mob.charged = true;  // (Creeper.thunderHit, after the ordinary bolt)
        // CopperGolem.thunderHit: after the ordinary bolt, a copper golem that is not bare goes back one weathering stage, and its weathering clock
        // starts again (nextWeatheringTick -1), which takes off any wax too.
        if (type == "copper_golem" && mob.copperStage > 0) {
            mob.copperStage -= 1;
            mob.copperWeatherTick = -1;
        }
    }
    if (channeled && struckVillager) advancementEvent("channeled_lightning", "villager");  // (LightningBolt: the victims of a channelled bolt)
    // LightningStrikeTrigger (Surge Protector): a villager the bolt missed, within 15 blocks of it, and a bolt that started no fire.
    if (const double pdx = player_.x - (x + 0.5), pdy = player_.y - y, pdz = player_.z - (z + 0.5); pdx * pdx + pdy * pdy + pdz * pdz <= 900.0) {
        // (LightningBolt.tick's viewers box: fifteen blocks out and down, six plus fifteen up, from the bolt)
        const Aabb around{boltX - 15.0, boltY - 15.0, boltZ - 15.0, boltX + 15.0, boltY + 21.0, boltZ + 15.0};
        for (const Mob& mob : mobSim_->mobs()) {
            if (mob.dead() || mob.species == nullptr || std::string_view(mob.species->id) != "villager") continue;
            if (!mob.box().intersects(around) || mob.box().intersects(reach)) continue;
            advancementEvent("lightning_strike", "villager", "", "", "", "", "", firesSet);
            break;
        }
    }
}

}  // namespace falcon
