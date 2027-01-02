// The game's particles that behave in their own way, ported from the 26.3 client (net/minecraft/client/particle): what each provider's constructor sets
// and what its tick does. Everything a particle does not say here is SingleQuadParticle's.

#include "falcon/render/particle_system.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/fluids.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {
constexpr double kHalfTurn = 3.14159265358979323846;
}

bool ParticleSystem::makeKind(std::string_view name, Particle& p, double xs, double ys, double zs, const ParticleOptions& options) {
    using Motion = Particle::Motion;
    using Curve = Particle::Curve;
    const auto r = [this] { return random(); };
    const auto signedR = [this] { return random() * 2.0f - 1.0f; };
    // "(int)(n / (nextFloat * 0.8 + 0.2))", the lifetime most of them have.
    const auto lifeOf = [&](double n) { return static_cast<double>(static_cast<int>(n / (static_cast<double>(r()) * 0.8 + 0.2))); };
    const auto randomFrame = [&] { p.frame = p.frameCount > 1 ? randomInt(p.frameCount) : 0; };
    const auto scattered = [&](double scale) {  // Particle(level, x, y, z, 0, 0, 0)'s own scatter, scaled
        scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
        p.vx *= scale;
        p.vy *= scale;
        p.vz *= scale;
    };
    p.size = 0.1f * (r() * 0.5f + 0.5f) * 2.0f;  // SingleQuadParticle.quadSize
    p.lifetime = static_cast<double>(static_cast<int>(4.0f / (r() * 0.9f + 0.1f)));
    p.gameGravity = 0.0f;
    p.drag = 0.98f;
    p.collide = true;

    if (name == "flame" || name == "soul_fire_flame" || name == "copper_fire_flame" || name == "small_flame") {  // FlameParticle, a RisingParticle
        scatterVelocity(xs, ys, zs, p.vx, p.vy, p.vz);
        p.vx = p.vx * 0.01 + xs;
        p.vy = p.vy * 0.01 + ys;
        p.vz = p.vz * 0.01 + zs;
        p.x = p.px = p.x + static_cast<double>((r() - r()) * 0.05f);
        p.y = p.py = p.y + static_cast<double>((r() - r()) * 0.05f);
        p.z = p.pz = p.z + static_cast<double>((r() - r()) * 0.05f);
        p.lifetime = lifeOf(8.0) + 4.0;
        p.drag = 0.96f;
        p.collide = false;
        p.sizeCurve = Curve::HalfEase;
        p.glow = Particle::Glow::Flame;
        if (name == "small_flame") p.size *= 0.5f;
        return true;
    }
    if (name == "dragon_breath") {  // DragonBreathParticle: a purple puff that drifts where it was thrown, through anything
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        const float red = 0.7176471f + r() * (0.8745098f - 0.7176471f);
        p.color = {red, 0.0f, 0.8235294f + r() * (0.9764706f - 0.8235294f)};
        p.size *= 0.75f;
        if (options.power != 1.0f) {  // Particle.setPower, which the 2006 fireball burst's power (its distance out) goes through: the speed times it, the fall too
            const double power = static_cast<double>(options.power);
            p.vx *= power;
            p.vy = (p.vy - 0.1) * power + 0.1;
            p.vz *= power;
        }
        p.lifetime = lifeOf(20.0);
        p.drag = 0.96f;
        p.collide = false;
        p.sizeCurve = Curve::Snap;
        p.lifeFrames = true;
        p.motion = Motion::Breath;
        return true;
    }
    if (name == "sulfur_cube_goo") {  // SulfurCubeProvider: a BreakingItemParticle of the goo's own picture, with no speed of its own, falling (gravity 1) at half size
        scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
        p.size *= 0.5f;
        p.gameGravity = 1.0f;
        return true;
    }
    if (name == "falling_dust") {  // FallingDustParticle: sinks at 0.003 a tick, stepping through its frames
        p.vx = p.vy = p.vz = 0.0;
        p.size *= 0.675f;
        p.lifetime = std::max(1.0, lifeOf(32.0) * 0.9);
        p.gameGravity = 0.075f;
        p.lifeFrames = true;
        return true;
    }
    if (name == "smoke" || name == "large_smoke" || name == "white_smoke") {  // BaseAshSmokeParticle (WhiteSmokeParticle is the pale one)
        const float scale = name == "large_smoke" ? 2.5f : 1.0f;
        scattered(0.1);
        p.vx += xs;
        p.vy += ys;
        p.vz += zs;
        const float grey = r() * 0.3f;
        p.color = name == "white_smoke" ? std::array<float, 3>{0.73f, 0.69f, 0.65f} : std::array<float, 3>{grey, grey, grey};
        p.size *= 0.75f * scale;
        p.lifetime = std::max(1.0, static_cast<double>(static_cast<int>(8.0 / (static_cast<double>(r()) * 0.8 + 0.2) * scale)));
        p.gameGravity = -0.1f;
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.sizeCurve = Curve::Snap;
        p.lifeFrames = true;
        return true;
    }
    if (name == "lava") {  // LavaParticle
        scattered(static_cast<double>(0.8f));
        p.vy = static_cast<double>(r() * 0.4f + 0.05f);
        p.size *= r() * 2.0f + 0.2f;
        p.lifetime = lifeOf(16.0);
        p.gameGravity = 0.75f;
        p.drag = 0.999f;
        p.sizeCurve = Curve::Ease;
        p.glow = Particle::Glow::Lava;
        p.motion = Motion::Lava;
        randomFrame();
        return true;
    }
    if (name == "campfire_cosy_smoke" || name == "campfire_signal_smoke") {  // CampfireSmokeParticle
        const bool signal = name == "campfire_signal_smoke";
        p.size *= 3.0f;
        p.lifetime = static_cast<double>(randomInt(50) + (signal ? 280 : 80));
        p.vx = xs;
        p.vy = ys + static_cast<double>(r() / 500.0f);
        p.vz = zs;
        p.alpha = signal ? 0.95f : 0.9f;
        p.motion = Motion::Campfire;
        randomFrame();
        return true;
    }
    if (name == "portal" || name == "reverse_portal") {  // PortalParticle: (ox, oy, oz) is where it ends, the speed is how far off it starts
        p.ox = p.x;
        p.oy = p.y;
        p.oz = p.z;
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.size = 0.1f * (r() * 0.2f + 0.5f);
        const float shade = r() * 0.6f + 0.4f;
        p.color = {shade * 0.9f, shade * 0.3f, shade};
        p.lifetime = static_cast<double>(static_cast<int>(r() * 10.0f) + 40);
        p.sizeCurve = Curve::Rise;
        p.glow = Particle::Glow::Portal;
        p.motion = Motion::Portal;
        p.collide = false;
        randomFrame();
        return true;
    }
    if (name == "trial_spawner_detection" || name == "trial_spawner_detection_ominous") {  // TrialSpawnerDetectionProvider: a 1.5-scale puff that rises (gravity -0.1), slows in the air, grows to full size over its first 1/32 of life, lit
        scattered(1.0);
        p.vx = xs;  // (the game zeroes the scatter on x and z, and keeps 0.9 of it up, then adds the given velocity)
        p.vy = p.vy * 0.9 + ys;
        p.vz = zs;
        p.size *= 0.75f * 1.5f;
        p.lifetime = static_cast<double>(std::max(1, static_cast<int>(8.0f / (0.5f + r() * 0.5f) * 1.5f)));
        p.gameGravity = -0.1f;
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.sizeCurve = Curve::Snap;
        p.blockLit = true;
        p.block = 15;
        randomFrame();  // (its sprite follows its age in the game; the frame count of that sprite set is not in the data here)
        return true;
    }
    if (name == "ominous_spawning") {  // FlyStraightTowardsParticle.OminousSpawnProvider: the velocity is the offset it starts from, and it flies in a straight line back to its spawn point (no arc), 25 to 29 ticks, 3 to 5 times the size, lit, from a blue (0xFF45AEFE) to white
        p.ox = p.x;
        p.oy = p.y;
        p.oz = p.z;
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.x = p.px = p.x + xs;
        p.y = p.py = p.y + ys;
        p.z = p.pz = p.z + zs;
        p.size = 0.1f * (r() * 0.5f + 0.2f) * (3.0f + r() * 2.0f);  // quadSize, then scale(randomBetween(3, 5))
        p.lifetime = static_cast<double>(static_cast<int>(r() * 5.0f) + 25);
        p.color = {69.0f / 255.0f, 174.0f / 255.0f, 254.0f / 255.0f};
        p.tintLerp = true;
        p.tintStart = p.color;
        p.tintEnd = {1.0f, 1.0f, 1.0f};
        p.blockLit = true;
        p.block = 15;
        p.motion = Motion::Straight;
        p.collide = false;
        randomFrame();
        return true;
    }
    if (name == "enchant" || name == "nautilus" || name == "vault_connection") {  // FlyTowardsPositionParticle (EnchantProvider, NautilusProvider, and the vault's link, which is lit and scaled 1.5)
        p.ox = p.x;
        p.oy = p.y;
        p.oz = p.z;
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.x = p.px = p.x + xs;
        p.y = p.py = p.y + ys;
        p.z = p.pz = p.z + zs;
        p.size = 0.1f * (r() * 0.5f + 0.2f);
        const float shade = r() * 0.6f + 0.4f;
        p.color = {0.9f * shade, 0.9f * shade, shade};
        p.lifetime = static_cast<double>(static_cast<int>(r() * 10.0f) + 30);
        p.motion = Motion::ToTarget;
        p.collide = false;
        if (name == "vault_connection") {  // VaultConnectionProvider: glowing, fading in over the last three quarters, at 1.5 size
            p.size *= 1.5f;
            p.blockLit = true;
            p.block = 15;
            p.alphaCurve = Curve::Ramp;
        }
        randomFrame();
        return true;
    }
    if (name == "heart" || name == "angry_villager" || name == "note") {  // HeartParticle, NoteParticle
        const bool note = name == "note";
        scattered(static_cast<double>(0.01f));
        p.vy += note ? 0.2 : 0.1;
        p.size *= 1.5f;
        p.lifetime = note ? 6.0 : 16.0;
        p.drag = note ? 0.66f : 0.86f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.collide = note;
        p.sizeCurve = Curve::Snap;
        if (note) {  // (the speed's x is the note, a twenty-fourth of the way through the colours)
            const auto channel = [xs](float phase) {
                return std::max(0.0f, std::sin((static_cast<float>(xs) + phase) * 6.2831855f) * 0.65f + 0.35f);
            };
            p.color = {channel(0.0f), channel(0.33333334f), channel(0.6666667f)};
        }
        randomFrame();
        return true;
    }
    if (name == "poof" || name == "spit") {  // ExplodeParticle; SpitParticle is the same burst, falling (gravity 0.5)
        p.vx = xs + static_cast<double>(signedR() * 0.05f);
        p.vy = ys + static_cast<double>(signedR() * 0.05f);
        p.vz = zs + static_cast<double>(signedR() * 0.05f);
        const float grey = r() * 0.3f + 0.7f;
        p.color = {grey, grey, grey};
        p.size = 0.1f * (r() * r() * 6.0f + 1.0f);
        p.lifetime = lifeOf(16.0) + 2.0;
        p.gameGravity = name == "spit" ? 0.5f : -0.1f;  // SpitParticle sets gravity = 0.5 after ExplodeParticle's -0.1
        p.drag = 0.9f;
        p.lifeFrames = true;
        return true;
    }
    if (name == "splash") {  // SplashParticle, a WaterDropParticle
        scattered(static_cast<double>(0.3f));
        p.vy = static_cast<double>(r() * 0.2f + 0.1f);
        if (ys == 0.0 && (xs != 0.0 || zs != 0.0)) {
            p.vx = xs;
            p.vy = 0.1;
            p.vz = zs;
        }
        p.gameGravity = 1.0f;  // (0.04 a tick)
        p.lifetime = lifeOf(8.0);
        p.motion = Motion::Drop;
        randomFrame();
        return true;
    }
    if (name == "bubble") {  // BubbleParticle
        p.size *= r() * 0.6f + 0.2f;
        p.vx = xs * 0.2 + static_cast<double>(signedR() * 0.02f);
        p.vy = ys * 0.2 + static_cast<double>(signedR() * 0.02f);
        p.vz = zs * 0.2 + static_cast<double>(signedR() * 0.02f);
        p.lifetime = lifeOf(8.0);
        p.motion = Motion::Bubble;
        randomFrame();
        return true;
    }
    if (name == "end_rod") {  // EndRodParticle, a SimpleAnimatedParticle
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.size *= 0.75f;
        p.lifetime = static_cast<double>(60 + randomInt(12));
        p.gameGravity = 0.0125f;
        p.drag = 0.91f;
        p.fullBright = true;
        p.lifeFrames = true;
        p.motion = Motion::EndRod;
        return true;
    }
    if (name == "dust" || name == "dust_color_transition") {  // DustParticle, and DustColorTransitionParticle: the same, with a second colour it fades to
        scatterVelocity(xs, ys, zs, p.vx, p.vy, p.vz);
        p.vx *= 0.1;
        p.vy *= 0.1;
        p.vz *= 0.1;
        // DustParticleBase.randomizeColor: one base factor for the particle, then a fresh random for each channel (times the colour it is given: the
        // dust's own colour is multiplied in by spawnWithOptions, a transition carries its two colours here).
        const float shade = r() * 0.4f + 0.6f;
        const auto shaded = [&](const std::array<float, 3>& c) {
            return std::array<float, 3>{(r() * 0.2f + 0.8f) * c[0] * shade, (r() * 0.2f + 0.8f) * c[1] * shade, (r() * 0.2f + 0.8f) * c[2] * shade};
        };
        if (name == "dust_color_transition") {
            p.tintStart = shaded(options.colour);
            p.tintEnd = shaded(options.toColour);
            p.tintLerp = true;
            p.color = p.tintStart;
        } else {
            p.color = shaded({1.0f, 1.0f, 1.0f});
        }
        // DustParticleBase: the quad is 0.75 of its size times the scale, and the life is the base life times the scale, at least one tick.
        p.size *= 0.75f * options.scale;
        p.lifetime = std::floor(std::max(1.0, lifeOf(8.0) * static_cast<double>(options.scale)));
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.sizeCurve = Curve::Snap;
        p.lifeFrames = true;
        return true;
    }
    if (name == "effect" || name == "instant_effect" || name == "entity_effect" || name == "witch" || name == "infested" || name == "raid_omen" || name == "trial_omen") {  // SpellParticle
        scatterVelocity(0.5 - static_cast<double>(r()), ys, 0.5 - static_cast<double>(r()), p.vx, p.vy, p.vz);
        p.vy *= 0.2;
        if (xs == 0.0 && zs == 0.0) {
            p.vx *= 0.1;
            p.vz *= 0.1;
        }
        p.size *= 0.75f;
        p.lifetime = lifeOf(8.0);
        p.gameGravity = -0.1f;
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.collide = false;
        p.lifeFrames = true;
        if (name == "witch") {  // SpellParticle.WitchProvider: a purple, at a random brightness of 0.35 to 0.85
            const float bright = r() * 0.5f + 0.35f;
            p.color = {bright, 0.0f, bright};
        }
        return true;
    }
    const bool water = name == "dripping_water" || name == "falling_water" || name == "dripping_dripstone_water" || name == "falling_dripstone_water";
    const bool lava = name == "dripping_lava" || name == "falling_lava" || name == "landing_lava" || name == "dripping_dripstone_lava" || name == "falling_dripstone_lava";
    if (name == "dripping_obsidian_tear" || name == "falling_obsidian_tear" || name == "landing_obsidian_tear") {  // DripParticle.ObsidianTear*Provider: glowing purple, gravity 0.01 a tick
        p.tear = true;
        p.lifeFrames = false;
        p.fullBright = true;
        p.color = {0.51171875f, 0.03125f, 0.890625f};
        if (name.starts_with("dripping")) {  // DripHangParticle: lasts 100 ticks, then falls
            p.motion = Motion::DripHang;
            p.gameGravity = 0.0003f;  // (DripHangParticle's gravity 0.06 * 0.02, then the provider's * 0.01: 0.000012 a tick, 0.0003 of 0.04)
            p.lifetime = 100.0;
        } else if (name.starts_with("falling")) {  // FallAndLandParticle: 64 ticks at most, then lands
            p.motion = Motion::DripFall;
            p.gameGravity = 0.25f;  // (0.01 a tick)
            p.lifetime = lifeOf(64.0);
        } else {  // DripLandParticle: 28 ticks at most
            p.motion = Motion::DripLand;
            p.gameGravity = 1.5f;
            p.lifetime = lifeOf(28.0);
        }
        return true;
    }
    if (water || lava) {  // DripParticle: hanging under a block, then falling, then (lava) lying where it landed
        p.lava = lava;
        p.dripstone = name.find("dripstone") != std::string_view::npos;  // (DripstoneFallAndLandParticle: its landing has a sound)
        p.lifeFrames = false;
        p.color = lava ? std::array<float, 3>{1.0f, 0.2857143f, 0.083333336f} : std::array<float, 3>{0.2f, 0.3f, 1.0f};
        if (lava) p.glow = Particle::Glow::Lava;
        if (name.starts_with("dripping")) {
            p.motion = Motion::DripHang;
            p.gameGravity = 1.5f * 0.02f;  // (0.06, a fiftieth of it)
            p.lifetime = 40.0;
        } else if (name.starts_with("falling")) {
            p.motion = Motion::DripFall;
            p.gameGravity = 1.5f;
            p.lifetime = lifeOf(64.0);
        } else {
            p.motion = Motion::DripLand;
            p.gameGravity = 1.5f;
            p.lifetime = lifeOf(16.0);
        }
        return true;
    }
    if (name == "cherry_leaves" || name == "pale_oak_leaves" || name == "tinted_leaves" || name == "red_poplar_leaves" || name == "orange_poplar_leaves" || name == "yellow_poplar_leaves") {  // FallingLeavesParticle (PoplarProvider: the pale oak's numbers)
        const bool cherry = name == "cherry_leaves";
        const float fall = cherry ? 0.25f : 0.07f;
        p.wind = cherry ? 2.0f : 10.0f;
        p.swirl = !cherry;
        p.flowAway = cherry;
        p.size = (cherry ? 1.0f : 2.0f) * (random() < 0.5f ? 0.05f : 0.075f);
        p.rollSpeed = static_cast<float>((r() < 0.5f ? -30.0 : 30.0) * kHalfTurn / 180.0);
        p.rollAcceleration = static_cast<float>((r() < 0.5f ? -5.0 : 5.0) * kHalfTurn / 180.0);
        p.windAngle = r();
        p.lifetime = 300.0;
        p.gameGravity = fall * 1.2f * 0.0025f / 0.04f;
        p.vx = p.vz = 0.0;
        p.vy = cherry ? 0.0 : -0.021;
        p.motion = Motion::Leaf;
        randomFrame();
        return true;
    }
    if (name == "underwater") {  // SuspendedParticle.UnderwaterProvider: hangs where it is
        p.y = p.py = p.y - 0.125;
        p.size *= r() * 0.6f + 0.6f;
        p.lifetime = lifeOf(16.0);
        p.drag = 1.0f;
        p.collide = false;
        p.color = {0.4f, 0.4f, 0.7f};
        randomFrame();
        return true;
    }
    if (name == "spore_blossom_air") {  // SuspendedParticle.SporeBlossomAirProvider
        scatterVelocity(0.0, -0.8, 0.0, p.vx, p.vy, p.vz);
        p.y = p.py = p.y - 0.125;
        p.size *= r() * 0.6f + 0.6f;
        p.lifetime = static_cast<double>(500 + randomInt(501));
        p.gameGravity = 0.01f;
        p.drag = 1.0f;
        p.collide = false;
        p.color = {0.32f, 0.5f, 0.22f};
        p.sporeLimited = true;
        randomFrame();
        return true;
    }
    if (name == "falling_spore_blossom") {  // DripParticle.SporeBlossomFallProvider: a FallingParticle (gravity 0.005 a tick), gone when it lands
        p.lifetime = static_cast<double>(static_cast<int>(64.0 / (0.1 + static_cast<double>(r()) * 0.8)));  // (64 / randomBetween(0.1, 0.9))
        p.gameGravity = 0.125f;
        p.motion = Motion::DripFall;
        p.lifeFrames = false;
        p.color = {0.32f, 0.5f, 0.22f};
        p.vx = p.vy = p.vz = 0.0;
        return true;
    }
    if (name == "firefly") {  // FireflyParticle: drifts, turns now and then, and fades in and out
        scatterVelocity(0.5 - static_cast<double>(r()), r() < 0.5f ? ys : -ys, 0.5 - static_cast<double>(r()), p.vx, p.vy, p.vz);
        p.vx *= static_cast<double>(0.8f);
        p.vy *= static_cast<double>(0.8f);
        p.vz *= static_cast<double>(0.8f);
        p.size *= 0.75f;
        p.lifetime = static_cast<double>(200 + randomInt(101));
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.collide = false;
        p.fullBright = true;
        p.alpha = 0.0f;
        p.motion = Motion::Firefly;
        randomFrame();
        return true;
    }
    if (name == "dripping_honey" || name == "falling_honey") {
        p.honey = true;
        p.vx = p.vy = p.vz = 0.0;
        if (name == "dripping_honey") {  // DripHangParticle with HoneyHangProvider: hangs 100 ticks at 0.000012 a tick, then falls as honey
            p.color = {0.622f, 0.508f, 0.082f};
            p.motion = Motion::DripHang;
            p.gameGravity = 0.0003f;
            p.lifetime = 100.0;
            return true;
        }
        p.color = {0.582f, 0.448f, 0.082f};  // HoneyFallAndLandParticle: gravity 0.01 a tick, 64 ticks at most, then it lands as landing_honey
        p.motion = Motion::DripFall;
        p.gameGravity = 0.25f;
        p.lifetime = lifeOf(64.0);
        return true;
    }
    if (name == "noxious_gas") {  // NoxiousGasParticle: a BaseAshSmokeParticle, white, 3 times the size and life, rising slowly, fading after half its life
        scattered(0.1);
        p.vx += xs;
        p.vy += ys;
        p.vz += zs;
        p.color = {1.0f, 1.0f, 1.0f};
        p.size *= 0.75f * 3.0f;
        p.lifetime = static_cast<double>(static_cast<int>(6.0 / (static_cast<double>(r()) * 0.5 + 0.5) * 3.0));
        p.gameGravity = -0.02f;
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.sizeCurve = Curve::Snap;
        p.alphaCurve = Curve::LateFade;
        p.lifeFrames = true;
        return true;
    }
    if (name == "pause_mob_growth" || name == "reset_mob_growth") {  // SimpleVerticalParticle: a still mote that drifts at its speed, drops (pause) or rises (reset) 0.03 a tick, for 8 ticks
        p.vx = xs;
        p.vz = zs;
        p.vy = ys + (name == "reset_mob_growth" ? 0.03 : -0.03);
        p.size *= r() * 0.6f + 0.5f;
        p.gameGravity = 0.0f;
        p.lifetime = 8.0;
        return true;
    }
    if (name == "sulfur_bubbles") {  // SulfurBubbleParticle: rises (gravity -0.04), wiggles, grows from 0.02-0.04 to 0.15, and lasts until it is 3 blocks up or out of water
        p.vx = xs * 0.2 + static_cast<double>(signedR() * 0.02f);
        p.vy = 0.0;
        p.vz = zs * 0.2 + static_cast<double>(signedR() * 0.02f);
        p.riseSize = 0.02f + 0.02f * r();
        p.size = p.riseSize;
        p.riseStart = p.y;
        p.riseEnd = p.y + 3.0;
        p.gameGravity = -0.04f;
        p.drag = 0.85f;
        p.lifetime = 1.0e9;  // (Integer.MAX_VALUE: it is removed by the rise, not by age)
        p.lifeFrames = false;
        return true;
    }
    if (name == "dust_plume") {  // DustPlumeParticle: a BaseAshSmokeParticle pushed out (0.7, 0.6, 0.7) and up 0.15, lit grey-violet, no physics
        scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
        p.vx = p.vx * 0.7 + xs;
        p.vy = p.vy * 0.6 + ys + 0.15;
        p.vz = p.vz * 0.7 + zs;
        const float shift = r() * 0.2f;  // (colour 12235202, 186/177/194 of 255, less a random shift)
        p.color = {0.7294118f - shift, 0.6941176f - shift, 0.7607843f - shift};
        p.size *= 0.75f;
        p.lifetime = std::max(1.0, lifeOf(7.0));
        p.gameGravity = 0.5f;
        p.drag = 0.96f;
        p.collide = false;
        p.speedUpWhenYMotionIsBlocked = true;
        p.sizeCurve = Curve::Snap;
        p.lifeFrames = true;
        p.motion = Motion::Plume;
        return true;
    }
    if (name == "glow") {  // GlowParticle.GlowSquidProvider: a teal or pale-green mote that drifts as a spell does, for 8 to 16 ticks
        scatterVelocity(0.5 - static_cast<double>(r()), ys, 0.5 - static_cast<double>(r()), p.vx, p.vy, p.vz);
        p.vy *= 0.2;
        if (xs == 0.0 && zs == 0.0) {
            p.vx *= 0.1;
            p.vz *= 0.1;
        }
        p.color = randomInt(2) != 0 ? std::array<float, 3>{0.6f, 1.0f, 0.8f} : std::array<float, 3>{0.08f, 0.4f, 0.4f};  // (random.nextBoolean)
        p.size *= 0.75f;
        p.lifetime = lifeOf(8.0);
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.collide = false;
        p.lifeFrames = true;
        return true;
    }
    if (name == "falling_nectar") {  // DripParticle.NectarFallProvider: a FallingParticle of 16 ticks at most (gravity 0.007 a tick), gone when it lands
        p.color = {0.92f, 0.782f, 0.72f};
        p.vx = p.vy = p.vz = 0.0;
        p.gameGravity = 0.175f;
        p.lifetime = lifeOf(16.0);
        p.motion = Motion::DripFall;
        return true;
    }
    if (name == "landing_honey") {  // DripParticle.HoneyLandProvider: a DripLandParticle that lies 128 ticks at most
        p.color = {0.522f, 0.408f, 0.082f};
        p.vx = p.vy = p.vz = 0.0;
        p.gameGravity = 1.5f;  // (the drip's own gravity, 0.06 a tick)
        p.lifetime = lifeOf(128.0);
        p.motion = Motion::DripLand;
        return true;
    }
    if (name == "bubble_column_up" || name == "current_down") {  // BubbleColumnUpParticle, WaterCurrentDownParticle
        const bool up = name == "bubble_column_up";
        p.size *= r() * 0.6f + 0.2f;
        if (up) {
            p.vx = xs * 0.2 + static_cast<double>(signedR() * 0.02f);
            p.vy = ys * 0.2 + static_cast<double>(signedR() * 0.02f);
            p.vz = zs * 0.2 + static_cast<double>(signedR() * 0.02f);
            p.gameGravity = -0.125f / 0.04f * 0.04f;
            p.drag = 0.85f;
            p.lifetime = lifeOf(40.0);
        } else {
            p.vx = p.vz = 0.0;
            p.vy = -0.05;
            p.gameGravity = 0.002f;
            p.lifetime = static_cast<double>(static_cast<int>(r() * 60.0f) + 30);
        }
        p.collide = false;
        p.motion = Motion::Column;
        randomFrame();
        return true;
    }
    if (name == "wax_on" || name == "wax_off" || name == "scrape" || name == "electric_spark") {  // GlowParticle
        p.size *= 0.75f;
        p.drag = 0.96f;
        p.speedUpWhenYMotionIsBlocked = true;
        p.collide = false;
        p.lifeFrames = true;
        p.fullBright = true;
        if (name == "electric_spark") {
            p.color = {1.0f, 0.9f, 1.0f};
            p.vx = xs * 0.25;
            p.vy = ys * 0.25;
            p.vz = zs * 0.25;
            p.lifetime = static_cast<double>(2 + randomInt(2));
        } else {
            p.color = name == "wax_on" ? std::array<float, 3>{0.91f, 0.55f, 0.08f} : name == "scrape" ? std::array<float, 3>{0.29f, 0.58f, 0.53f} : std::array<float, 3>{1.0f, 0.9f, 1.0f};
            p.vx = xs * 0.01 / 2.0;
            p.vy = ys * 0.01;
            p.vz = zs * 0.01 / 2.0;
            p.lifetime = static_cast<double>(10 + randomInt(30));
        }
        return true;
    }
    if (name == "happy_villager" || name == "mycelium" || name == "composter" || name == "egg_crack" || name == "dolphin") {  // SuspendedTownParticle
        scatterVelocity(xs, ys, zs, p.vx, p.vy, p.vz);
        p.vx *= static_cast<double>(0.02f);
        p.vy *= static_cast<double>(0.02f);
        p.vz *= static_cast<double>(0.02f);
        const float grey = name == "mycelium" ? r() * 0.1f + 0.2f : 1.0f;
        p.color = {grey, grey, grey};
        p.size *= r() * 0.6f + 0.5f;
        p.lifetime = lifeOf(20.0);
        p.drag = 0.99f;
        p.collide = false;
        if (name == "dolphin") {  // DolphinSpeedProvider: a blue, at 30% to 100% opacity
            p.color = {0.3f, 0.5f, 1.0f};
            p.alpha = 1.0f - r() * 0.7f;
        }
        randomFrame();
        return true;
    }
    if (name == "warped_spore" || name == "crimson_spore" || name == "ash" || name == "white_ash") {  // SuspendedParticle, AshParticle, WhiteAshParticle
        if (name == "ash" || name == "white_ash") {
            const bool white = name == "white_ash";
            scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
            p.vx *= 0.1;
            p.vy *= -0.1;
            p.vz *= 0.1;
            p.vx += xs;
            p.vy += ys;
            p.vz += zs;
            const float grey = r() * 0.5f;
            p.color = white ? std::array<float, 3>{0.729f, 0.694f, 0.761f} : std::array<float, 3>{grey, grey, grey};
            p.size *= 0.75f;
            p.lifetime = std::max(1.0, lifeOf(20.0));
            p.gameGravity = white ? 0.0125f : 0.1f;
            p.drag = 0.96f;
            p.collide = false;
            p.lifeFrames = true;
            p.sizeCurve = Curve::Snap;
            return true;
        }
        const bool warped = name == "warped_spore";
        scatterVelocity(xs, ys, zs, p.vx, p.vy, p.vz);
        p.y = p.py = p.y - 0.125;
        p.size *= r() * 0.6f + 0.6f;
        p.lifetime = lifeOf(16.0);
        p.drag = 1.0f;
        p.collide = false;
        p.color = warped ? std::array<float, 3>{0.1f, 0.1f, 0.3f} : std::array<float, 3>{0.9f, 0.4f, 0.5f};
        randomFrame();
        return true;
    }
    if (name == "explosion" || name == "sweep_attack") {  // HugeExplosionParticle and AttackSweepParticle: still, grey, full bright
        const bool sweep = name == "sweep_attack";
        const float grey = r() * 0.6f + 0.4f;
        p.color = {grey, grey, grey};
        p.size = (sweep ? 1.0f : 2.0f) * (1.0f - static_cast<float>(xs) * 0.5f);
        p.lifetime = sweep ? 4.0 : static_cast<double>(6 + randomInt(4));
        p.vx = p.vy = p.vz = 0.0;
        p.collide = false;
        p.fullBright = true;
        p.lifeFrames = true;
        return true;
    }
    if (name == "damage_indicator") {  // CritParticle.DamageIndicatorProvider: dark hearts that hop and fall
        scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
        p.vx = p.vx * 0.1 + xs * 0.4;
        p.vy = p.vy * 0.1 + (ys + 1.0) * 0.4;
        p.vz = p.vz * 0.1 + zs * 0.4;
        const float grey = r() * 0.3f + 0.6f;
        p.color = {grey, grey, grey};
        p.size *= 0.75f;
        p.lifetime = 20.0;
        p.gameGravity = 0.5f;
        p.drag = 0.7f;
        p.collide = false;
        p.critTint = true;
        p.sizeCurve = Curve::Snap;
        return true;
    }
    if (name == "crit" || name == "enchanted_hit") {  // CritParticle: a star thrown along its speed, turning golden (MagicProvider: a blue-violet one)
        scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
        p.vx = p.vx * 0.1 + xs * 0.4;
        p.vy = p.vy * 0.1 + ys * 0.4;
        p.vz = p.vz * 0.1 + zs * 0.4;
        const float grey = r() * 0.3f + 0.6f;
        p.color = {grey, grey, grey};
        if (name == "enchanted_hit") {  // CritParticle.MagicProvider: red to 30%, green to 80%
            p.color[0] *= 0.3f;
            p.color[1] *= 0.8f;
        }
        p.size *= 0.75f;
        p.lifetime = std::max(1.0, std::floor(6.0 / (static_cast<double>(r()) * 0.8 + 0.6)));
        p.gameGravity = 0.5f;
        p.drag = 0.7f;
        p.collide = false;
        p.critTint = true;
        p.sizeCurve = Curve::Snap;
        return true;
    }
    if (name == "rain") {  // WaterDropParticle
        scattered(static_cast<double>(0.3f));
        p.vy = static_cast<double>(r() * 0.2f + 0.1f);
        p.gameGravity = 1.5f;  // (0.06 a tick)
        p.lifetime = lifeOf(8.0);
        p.motion = Motion::Drop;
        randomFrame();
        return true;
    }
    if (name == "gust" || name == "small_gust") {  // GustParticle: still, full bright, 12 + nextInt(4) ticks through its sprites (SmallProvider scales it to 0.15)
        const bool small = name == "small_gust";
        p.vx = p.vy = p.vz = 0.0;
        p.size = small ? 0.15f : 1.0f;
        p.lifetime = static_cast<double>(12 + randomInt(4));
        p.gameGravity = 0.0f;
        p.collide = false;
        p.fullBright = true;
        p.lifeFrames = true;
        p.frameCount = small ? 7 : 12;  // gust_0..11 / small_gust_0..6
        p.frame = 0;
        p.motion = Motion::Gust;
        return true;
    }
    if (name == "cloud" || name == "sneeze") {  // PlayerCloudParticle: a near-white puff that grows over its first 1/32 of life, with no physics
        scattered(0.1);
        p.vx += xs;
        p.vy += ys;
        p.vz += zs;
        const float shade = 1.0f - r() * 0.3f;
        p.color = {shade, shade, shade};
        if (name == "sneeze") {  // PlayerCloudParticle.SneezeProvider: a green tint at 40% opacity
            p.color = {0.22f, 1.0f, 0.53f};
            p.alpha = 0.4f;
        }
        p.size *= 1.875f;
        const int base = static_cast<int>(8.0 / (static_cast<double>(r()) * 0.8 + 0.3));  // baseLifetime
        p.lifetime = static_cast<double>(static_cast<int>(std::max(static_cast<float>(base) * 2.5f, 1.0f)));
        p.drag = 0.96f;
        p.collide = false;
        p.sizeCurve = Curve::Snap;
        p.lifeFrames = true;
        return true;
    }
    if (name == "squid_ink" || name == "glow_squid_ink") {  // SquidInkParticle: a 0.5 blot, black or (glow) teal, flying on its speed exactly
        p.size = 0.5f;
        p.drag = 0.92f;
        p.alpha = 1.0f;
        p.color = name == "glow_squid_ink" ? std::array<float, 3>{0.2f, 0.8f, 0.6f} : std::array<float, 3>{0.0f, 0.0f, 0.0f};
        p.lifetime = static_cast<double>(static_cast<int>(0.5f * 12.0f / (r() * 0.8f + 0.2f)));
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.collide = false;
        p.lifeFrames = true;
        p.motion = Motion::Ink;
        return true;
    }
    if (name == "snowflake") {  // SnowflakeParticle: a pale flake, falling at 0.225 a tick squared, in a 0.1 to 0.2 size
        p.vx = xs + static_cast<double>(signedR() * 0.05f);
        p.vy = ys + static_cast<double>(signedR() * 0.05f);
        p.vz = zs + static_cast<double>(signedR() * 0.05f);
        p.color = {0.923f, 0.964f, 0.999f};
        p.size = 0.1f * (r() * r() * 1.0f + 1.0f);
        p.lifetime = lifeOf(16.0) + 2.0;
        p.gameGravity = 0.225f;
        p.drag = 1.0f;
        p.lifeFrames = true;
        p.motion = Motion::Snow;
        return true;
    }
    if (name == "soul" || name == "sculk_soul") {  // EmissiveRisingParticle: RisingParticle's drift, scaled 1.5; the sculk soul is lit from within
        scatterVelocity(xs, ys, zs, p.vx, p.vy, p.vz);
        p.vx = p.vx * 0.01 + xs;
        p.vy = p.vy * 0.01 + ys;
        p.vz = p.vz * 0.01 + zs;
        p.x = p.px = p.x + static_cast<double>((r() - r()) * 0.05f);
        p.y = p.py = p.y + static_cast<double>((r() - r()) * 0.05f);
        p.z = p.pz = p.z + static_cast<double>((r() - r()) * 0.05f);
        p.lifetime = lifeOf(8.0) + 4.0;
        p.size *= 1.5f;
        p.drag = 0.96f;
        p.lifeFrames = true;
        if (name == "sculk_soul") {
            p.blockLit = true;
            p.block = 15;
        }
        return true;
    }
    if (name == "sculk_charge" || name == "sculk_charge_pop") {  // SculkChargeParticle (1.5 size) and its pop (1.0): still, flying on the speed it was given, lit from within
        const bool pop = name == "sculk_charge_pop";
        p.vx = xs;  // (setParticleSpeed)
        p.vy = ys;
        p.vz = zs;
        p.size *= pop ? 1.0f : 1.5f;
        p.lifetime = static_cast<double>(pop ? randomInt(4) + 6 : randomInt(12) + 8);
        p.drag = 0.96f;
        p.collide = false;
        p.lifeFrames = true;
        p.blockLit = true;
        p.block = 15;
        return true;
    }
    if (name == "sonic_boom") {  // SonicBoomParticle: a HugeExplosionParticle puff, still and full bright, but 16 ticks at 1.5 size
        const float grey = r() * 0.6f + 0.4f;
        p.color = {grey, grey, grey};
        p.size = 1.5f;
        p.lifetime = 16.0;
        p.vx = p.vy = p.vz = 0.0;
        p.collide = false;
        p.fullBright = true;
        p.lifeFrames = true;
        return true;
    }
    if (name == "bubble_pop") {  // BubblePopParticle: four ticks of the fall at 0.008 a tick squared, with no friction
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.lifetime = 4.0;
        p.gameGravity = 0.2f;  // (gravity 0.008 is 0.2 of the 0.04 a tick)
        p.drag = 1.0f;         // (its tick has no friction, and no ground damping either)
        p.restDrag = 1.0f;
        p.lifeFrames = true;
        return true;
    }
    if (name == "fishing") {  // WakeParticle: a fishing line's ripple, falling at its speed, slowed 2% a tick, for 8 to 20 ticks
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.lifetime = lifeOf(8.0);
        p.gameGravity = 0.0f;
        p.drag = 0.98f;
        p.lifeFrames = false;
        return true;
    }
    if (name == "totem_of_undying") {  // TotemParticle: flung at its speed, heavy (gravity 1.25), slowed by friction 0.6; a quarter are brighter gold
        p.vx = xs;
        p.vy = ys;
        p.vz = zs;
        p.drag = 0.6f;
        p.size *= 0.75f;
        p.gameGravity = 1.25f;
        p.lifetime = static_cast<double>(60 + randomInt(12));
        p.lifeFrames = true;
        if (randomInt(4) == 0) {
            p.color = {0.6f + r() * 0.2f, 0.6f + r() * 0.3f, r() * 0.2f};
        } else {
            p.color = {0.1f + r() * 0.2f, 0.4f + r() * 0.3f, r() * 0.2f};
        }
        return true;
    }
    if (name == "shriek") {  // ShriekParticle: a 0.85 ring rising at 0.1 a tick for 30 ticks, growing to three quarters and fading, lit from within
        p.vx = 0.0;
        p.vy = 0.1;
        p.vz = 0.0;
        p.size = 0.85f;
        p.lifetime = 30.0;
        p.gameGravity = 0.0f;
        p.sizeCurve = Curve::Grow;
        p.alphaCurve = Curve::Linear;
        p.blockLit = true;
        p.block = 15;
        p.lifeFrames = true;
        return true;
    }
    if (name == "trail" || name == "vibration") {  // TrailParticle, and VibrationSignalParticle (which is the same flight, with its picture turned to the way it goes)
        // Both glide from where they are to their target, so that each tick they are 1 / (ticks left) of the way to it (lerp). The trail is a 0.26 quad of
        // its colour, shaded by 0.875 to 1.125 a channel, and full bright; the vibration is a 0.3 quad lit from within (block light 15), and it has no
        // speed of its own.
        const bool trail = name == "trail";
        p.ox = options.target[0];
        p.oy = options.target[1];
        p.oz = options.target[2];
        p.vx = p.vy = p.vz = 0.0;
        p.lifetime = static_cast<double>(std::max(1, options.duration));  // (TrailParticle.setLifetime(duration), VibrationSignalParticle's lifetime is the arrival)
        p.size = trail ? 0.26f : 0.3f;
        p.gameGravity = 0.0f;
        p.collide = false;
        p.motion = Motion::Trail;
        p.lifeFrames = false;
        if (trail) {
            // TrailParticle: ARGB.scaleRGB of the colour by three factors of 0.875 to 1.125, which spawnWithOptions then multiplies in.
            p.color = {0.875f + r() * 0.25f, 0.875f + r() * 0.25f, 0.875f + r() * 0.25f};
            p.fullBright = true;
        } else {
            p.blockLit = true;
            p.block = 15;
        }
        return true;
    }
    if (name == "flash") {  // FireworkParticles.OverlayParticle: a still flash of the star's colour, four ticks, lit by the world, drawn translucent
        p.vx = p.vy = p.vz = 0.0;
        p.lifetime = 4.0;
        p.gameGravity = 0.0f;
        p.drag = 1.0f;
        p.restDrag = 1.0f;
        p.collide = false;
        p.size = 5.0205f;  // (7.1 * |sin(-pi / 4)|, the size at its first tick: getQuadSize's sine is negative there, which draws the same quad)
        p.alpha = 0.725f;  // (0.6 - (0 - 1) * 0.25 * 0.5)
        p.motion = Motion::Flash;
        p.lifeFrames = false;
        return true;
    }
    return false;
}

void ParticleSystem::tickKind(Particle& p, const Level* level) {
    using Motion = Particle::Motion;
    const double gravity = std::isnan(p.gameGravity) ? static_cast<double>(p.gravity) : 0.04 * static_cast<double>(p.gameGravity);
    const auto slow = [&p](double friction) {
        p.vx *= friction;
        p.vy *= friction;
        p.vz *= friction;
    };
    const double t = std::clamp(p.age / std::max(1.0, p.lifetime), 0.0, 1.0);
    switch (p.motion) {
        case Motion::Portal: {
            const double f = 1.0 + t - 2.0 * t * t;
            p.x = p.ox + p.vx * f;
            p.y = p.oy + p.vy * f + (1.0 - t);
            p.z = p.oz + p.vz * f;
            break;
        }
        case Motion::Trail: {  // TrailParticle.tick and VibrationSignalParticle.tick: each tick it moves 1 / (ticks left) of the way to its target (Mth.lerp)
            const double alpha = 1.0 / std::max(1.0, p.lifetime - p.age);
            p.x += (p.ox - p.x) * alpha;
            p.y += (p.oy - p.y) * alpha;
            p.z += (p.oz - p.z) * alpha;
            break;
        }
        case Motion::Flash: {  // FireworkParticles.OverlayParticle: its width is 7.1 * sin((age - 1) * pi / 4) and it is 0.6 - (age - 1) / 8 opaque (here stepped per tick)
            const double a = p.age - 1.0;
            p.size = static_cast<float>(std::fabs(7.1 * std::sin(a * 0.25 * kHalfTurn)));
            p.alpha = static_cast<float>(0.6 - a * 0.25 * 0.5);
            break;
        }
        case Motion::Straight: {  // FlyStraightTowardsParticle.tick: a straight line from where it starts (offset by its velocity) back to its spawn point, and its colour fades on the way
            const double left = 1.0 - t;
            p.x = p.ox + p.vx * left;
            p.y = p.oy + p.vy * left;
            p.z = p.oz + p.vz * left;
            if (p.tintLerp) {
                for (std::size_t i = 0; i < 3; ++i) p.color[i] = p.tintStart[i] + (p.tintEnd[i] - p.tintStart[i]) * static_cast<float>(t);
            }
            break;
        }
        case Motion::ToTarget: {
            const double left = 1.0 - t, sag = t * t * t * t;
            p.x = p.ox + p.vx * left;
            p.y = p.oy + p.vy * left - sag * 1.2;
            p.z = p.oz + p.vz * left;
            break;
        }
        case Motion::Breath: {  // (its fall and rise are not slowed, only its way across; one that does not rise or fall spreads)
            p.x += p.vx;
            p.y += p.vy;
            p.z += p.vz;
            const double across = static_cast<double>(p.drag) * (p.vy == 0.0 ? 1.1 : 1.0);
            p.vx *= across;
            p.vz *= across;
            if (p.frameCount > 1) p.frame = std::clamp(static_cast<int>(p.age * (p.frameCount - 1) / std::max(1.0, p.lifetime)), 0, p.frameCount - 1);
            break;
        }
        case Motion::Campfire:
            p.vx += static_cast<double>(random() / 5000.0f * (random() < 0.5f ? 1.0f : -1.0f));
            p.vz += static_cast<double>(random() / 5000.0f * (random() < 0.5f ? 1.0f : -1.0f));
            p.vy -= 3.0e-6;
            moveParticle(p, level);
            if (p.age >= p.lifetime - 60.0 && p.alpha > 0.01f) p.alpha -= 0.015f;
            if (p.alpha <= 0.0f) p.age = p.lifetime;
            break;
        case Motion::DripHang:
            p.vy -= gravity;
            moveParticle(p, level);
            slow(static_cast<double>(0.02f) * 0.98);
            // (A drop of lava cools as it hangs.)
            if (p.lava) p.color = {1.0f, 16.0f / static_cast<float>(p.age + 16.0), 4.0f / static_cast<float>(p.age + 8.0)};
            if (p.age + 1.0 >= p.lifetime) {
                children_.push_back({p.tear ? "falling_obsidian_tear" : p.honey ? "falling_honey" : p.dripstone ? (p.lava ? "falling_dripstone_lava" : "falling_dripstone_water") : p.lava ? "falling_lava" : "falling_water", p.x, p.y, p.z, p.vx, p.vy, p.vz});
            }
            break;
        case Motion::DripFall:
            p.vy -= gravity;
            moveParticle(p, level);
            slow(0.98);
            if (p.onGround) {
                p.age = p.lifetime;
                if (p.lava) children_.push_back({"landing_lava", p.x, p.y, p.z, 0.0, 0.0, 0.0});
                // DripstoneFallAndLandParticle.postMoveUpdate: the drip lands with its sound, at a volume of 0.3 to 1.0 and a pitch of 1.
                if (p.dripstone) sounds_.push_back({p.lava ? "block.pointed_dripstone.drip_lava" : "block.pointed_dripstone.drip_water", p.x, p.y, p.z, 0.3f + random() * 0.7f, 1.0f});
                if (p.tear) children_.push_back({"landing_obsidian_tear", p.x, p.y, p.z, 0.0, 0.0, 0.0});
                if (p.honey) children_.push_back({"landing_honey", p.x, p.y, p.z, 0.0, 0.0, 0.0});  // HoneyFallAndLandParticle
            }
            break;
        case Motion::DripLand:
            p.vy -= gravity;
            moveParticle(p, level);
            slow(0.98);
            break;
        case Motion::Leaf: {
            const double age = std::min(p.age / 300.0, 1.0);
            const double angle = static_cast<double>(p.windAngle) * 60.0 * kHalfTurn / 180.0;
            double dx = 0.0, dz = 0.0;
            if (p.flowAway) {
                dx += std::cos(angle) * p.wind * std::pow(age, 1.25);
                dz += std::sin(angle) * p.wind * std::pow(age, 1.25);
            }
            if (p.swirl) {
                const double period = (1000.0 + static_cast<double>(p.windAngle) * 3000.0) * kHalfTurn / 180.0;
                dx += age * std::cos(age * period) * p.wind;
                dz += age * std::sin(age * period) * p.wind;
            }
            p.vx += dx * 0.0025;
            p.vz += dz * 0.0025;
            p.vy -= gravity;
            p.rollSpeed += p.rollAcceleration / 20.0f;
            p.roll += p.rollSpeed / 20.0f;
            moveParticle(p, level);
            if (p.onGround || (p.age > 1.0 && (p.vx == 0.0 || p.vz == 0.0))) p.age = p.lifetime;
            break;
        }
        case Motion::Bubble:
            p.vy += 0.002;
            moveParticle(p, level);
            slow(static_cast<double>(0.85f));
            if (level != nullptr && !FluidSimulator::waterAt(level->block(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z)))).water) {
                p.age = p.lifetime;
            }
            break;
        case Motion::Drop:
            p.vy -= gravity;
            moveParticle(p, level);
            slow(0.98);
            if (p.onGround) {
                if (random() < 0.5f) p.age = p.lifetime;
                p.vx *= 0.7;
                p.vz *= 0.7;
            }
            break;
        case Motion::EndRod:
            p.vy -= gravity;
            moveParticle(p, level);
            slow(static_cast<double>(p.drag));
            if (p.age > p.lifetime / 2.0) {  // SimpleAnimatedParticle: fading away, its colour easing to a warm white
                p.alpha = static_cast<float>(1.0 - (p.age - std::floor(p.lifetime / 2.0)) / p.lifetime);
                const std::array<float, 3> fade = {0.9490196f, 0.87058824f, 0.7882353f};
                for (std::size_t i = 0; i < 3; ++i) p.color[i] += (fade[i] - p.color[i]) * 0.2f;
            }
            break;
        case Motion::Lava:
            if (static_cast<double>(random()) > t) children_.push_back({"smoke", p.x, p.y, p.z, p.vx, p.vy, p.vz});
            return;  // (it flies as any particle does)
        case Motion::Firefly: {
            p.vy -= gravity;
            moveParticle(p, level);
            slow(static_cast<double>(p.drag));
            if (level != nullptr && level->block(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z))) != Block::Air) p.age = p.lifetime;
            p.alpha = static_cast<float>(std::clamp(std::min(t / 0.3, (1.0 - t) / 0.5), 0.0, 1.0));
            if (random() > 0.95f || p.age <= 1.0) {
                p.vx = static_cast<double>(-0.05f + 0.1f * random());
                p.vy = static_cast<double>(-0.05f + 0.1f * random());
                p.vz = static_cast<double>(-0.05f + 0.1f * random());
            }
            break;
        }
        case Motion::Column:
            p.vy -= gravity;
            moveParticle(p, level);
            slow(static_cast<double>(p.drag));
            if (level != nullptr && !FluidSimulator::waterAt(level->block(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z)))).water) {
                p.age = p.lifetime;
            }
            break;
        case Motion::Ink: {  // SquidInkParticle.tick: SingleQuadParticle's move and friction, then it fades from half its life, and in the open it sinks 0.0074 a tick
            moveParticle(p, level);
            slow(static_cast<double>(p.drag));
            const double half = std::floor(p.lifetime / 2.0);  // (lifetime / 2 is an int division in the game)
            if (p.age > half) p.alpha = static_cast<float>(1.0 - (p.age - half) / p.lifetime);
            if (level != nullptr && level->block(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z))) == Block::Air) {
                p.vy -= static_cast<double>(0.0074f);
            }
            break;
        }
        case Motion::Snow:  // SnowflakeParticle.tick: the fall, then its speed eases 5% across and 10% down each tick
            p.vy -= gravity;
            moveParticle(p, level);
            if (p.onGround) {
                p.vx *= static_cast<double>(p.restDrag);
                p.vz *= static_cast<double>(p.restDrag);
            }
            p.vx *= 0.95;
            p.vy *= 0.9;
            p.vz *= 0.95;
            break;
        case Motion::Gust: break;         // (GustParticle.tick only ages and steps the sprite: no move, no gravity, no collision)
        case Motion::GustEmitter: break;  // (handled in ParticleSystem::tick)
        case Motion::Sulfur: {  // SulfurBubbleParticle.tick: its gravity (-0.04, so it rises) and friction, then it wiggles sideways, and it is gone once it
                                // stops rising, leaves the water, or is 3 blocks up; its size grows to 0.15 as it goes
            p.vy -= 0.04 * static_cast<double>(p.gameGravity);  // (gravity -0.04: a rise of 0.0016 a tick)
            moveParticle(p, level);
            slow(static_cast<double>(p.drag));
            if (level != nullptr && !FluidSimulator::waterAt(level->block(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z)))).water) p.age = p.lifetime;
            if (p.y >= p.riseEnd || p.y <= p.py) p.age = p.lifetime;
            p.vx += static_cast<double>(random() * 0.003f * (randomInt(2) != 0 ? 1.0f : -1.0f) * 0.5f);
            p.vz += static_cast<double>(random() * 0.003f * (randomInt(2) != 0 ? 1.0f : -1.0f) * 0.5f);
            const double vy = p.vy;  // (the sideways move is made with no vertical speed: the rise is the move above)
            p.vy = 0.0;
            moveParticle(p, level);
            p.vy = vy;
            const double progress = (p.y - p.riseStart) / (p.riseEnd - p.riseStart);
            p.size = p.riseSize + static_cast<float>(progress) * (0.15f - p.riseSize);
            break;
        }
        case Motion::Geyser: {  // GeyserPlumeParticle.tick: thrown up hard, slowed more the nearer it is to its height, and held there a moment before it goes
            if (p.age <= 1.0) return;  // (its first tick is the throw itself)
            if (p.drag != 0.0f && (p.vy <= 0.0 || p.y > p.riseEnd)) {
                p.lifetime = std::min(p.lifetime, p.age + 5.0);
                p.drag = 0.0f;
            }
            const double progress = std::clamp((p.y - p.riseStart) / (p.riseEnd - p.riseStart), 0.0, 1.0);
            p.gameGravity = static_cast<float>(static_cast<double>(p.wind) * progress * progress * progress * 0.12);
            p.vx = progress * p.ox;
            p.vz = progress * p.oz;
            p.size = p.riseSize + static_cast<float>(progress) * (p.windAngle - p.riseSize);
            return;
        }
        case Motion::Plume:  // DustPlumeParticle.tick: its gravity and its friction are each cut a little more every tick (0.88, 0.92); then it flies on
            p.gameGravity *= 0.88f;
            p.drag *= 0.92f;
            return;
        case Motion::Physics: return;
    }
    if (p.lifeFrames && p.frameCount > 1) {
        p.frame = std::clamp((static_cast<int>(p.age) * (p.frameCount - 1)) / std::max(1, static_cast<int>(p.lifetime)), 0, p.frameCount - 1);
    }
}

void ParticleSystem::spawnItemBit(double x, double y, double z, double xs, double ys, double zs, int layer, bool unscaled) {
    quiesce();
    if (layer < 0 || (spawnPolicy_ && !spawnPolicy_(x, y, z))) return;
    Particle p;
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
    if (!unscaled) {  // (BreakingItemParticle's ITEM constructor: the scatter is a tenth, and the speed it was given is added)
        p.vx = p.vx * static_cast<double>(0.1f) + xs;
        p.vy = p.vy * static_cast<double>(0.1f) + ys;
        p.vz = p.vz * static_cast<double>(0.1f) + zs;
    }
    p.lifetime = static_cast<double>(static_cast<int>(4.0f / (random() * 0.9f + 0.1f)));
    p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f / 2.0f;
    p.gameGravity = 1.0f;
    p.collide = true;
    p.texU = random() * 3.0f;
    p.texV = random() * 3.0f;
    p.layer = layer;
    push(p);
}

void ParticleSystem::spawnTerrainBit(double x, double y, double z, double xs, double ys, double zs, int layer, std::uint32_t blockTint) {
    quiesce();
    if (layer < 0 || (spawnPolicy_ && !spawnPolicy_(x, y, z))) return;
    Particle p;
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    scatterVelocity(xs, ys, zs, p.vx, p.vy, p.vz);
    p.lifetime = static_cast<double>(static_cast<int>(4.0f / (random() * 0.9f + 0.1f)));
    p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f / 2.0f;
    p.gameGravity = 1.0f;
    p.collide = true;
    p.color = {0.6f * static_cast<float>((blockTint >> 16) & 0xFFu) / 255.0f, 0.6f * static_cast<float>((blockTint >> 8) & 0xFFu) / 255.0f,
               0.6f * static_cast<float>(blockTint & 0xFFu) / 255.0f};
    p.texU = random() * 3.0f;
    p.texV = random() * 3.0f;
    p.layer = layer;
    push(p);
}

void ParticleSystem::spawnCrumbleBit(double x, double y, double z, int layer, std::uint32_t blockTint) {
    quiesce();
    if (layer < 0 || (spawnPolicy_ && !spawnPolicy_(x, y, z))) return;
    Particle p;
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    p.vx = p.vy = p.vz = 0.0;  // (CrumblingProvider: setParticleSpeed(0, 0, 0) after the TerrainParticle is made)
    p.lifetime = static_cast<double>(randomInt(10) + 1);  // (setLifetime(random.nextInt(10) + 1))
    p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f / 2.0f;
    p.gameGravity = 1.0f;
    p.collide = true;
    p.color = {0.6f * static_cast<float>((blockTint >> 16) & 0xFFu) / 255.0f, 0.6f * static_cast<float>((blockTint >> 8) & 0xFFu) / 255.0f,
               0.6f * static_cast<float>(blockTint & 0xFFu) / 255.0f};
    p.texU = random() * 3.0f;
    p.texV = random() * 3.0f;
    p.layer = layer;
    push(p);
}

void ParticleSystem::spawnGeyser(double x, double y, double z, int waterBlocks, int age) {
    quiesce();
    if (spawnPolicy_ && !spawnPolicy_(x, y, z)) return;
    const auto between = [&](float spread) { return static_cast<double>((random() - 0.5f) * spread); };
    // GeyserBaseParticle (the base and the poof are the same but for their sprites and push): a BaseAshSmokeParticle thrown outwards and up.
    const auto smoke = [&](const char* name, float impulse, int count) {
        int sheet = -1, frames = 1;
        if (!resolveSheet(name, sheet, frames)) return;
        const double burst = static_cast<double>(impulse + 0.25f * static_cast<float>(waterBlocks));
        const float scale = 3.0f + 0.125f * static_cast<float>(waterBlocks);
        for (int i = 0; i < count; ++i) {
            Particle p;
            p.x = p.px = x + between(0.5f);
            p.y = p.py = y + between(0.5f) + 0.2;
            p.z = p.pz = z + between(0.5f);
            scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
            p.vx *= burst;
            p.vy = std::abs(p.vy * burst);
            p.vz *= burst;
            p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f * 0.75f * scale;
            p.lifetime = static_cast<double>(static_cast<int>(25.0f * (0.8f + 0.2f * random())));
            p.gameGravity = 0.0f;
            p.drag = 0.725f;
            p.speedUpWhenYMotionIsBlocked = true;
            p.collide = true;
            p.sizeCurve = Particle::Curve::Snap;
            p.sheet = sheet;
            p.frameCount = frames;
            p.lifeFrames = true;
            push(p);
        }
    };
    if (age % 2 == 0) smoke("geyser_base", 1.5f, 2);
    if (age % 10 == 0) smoke("geyser_poof", 2.0f, 20);
    int sheet = -1, frames = 1;
    if (!resolveSheet("geyser_plume", sheet, frames)) return;
    const int height = 5 * std::max(1, waterBlocks);
    for (int i = 0; i < waterBlocks + 2; ++i) {  // GeyserPlumeParticle
        Particle p;
        p.x = p.px = x + between(0.2f);
        p.y = p.py = y + static_cast<double>(random());
        p.z = p.pz = z + between(0.2f);
        p.motion = Particle::Motion::Geyser;
        p.riseStart = p.y;
        p.riseEnd = p.y + height - 1.0;
        p.ox = between(0.2f);
        p.oz = between(0.2f);
        p.wind = (waterBlocks == 1 ? 1.5f : 1.0f) * static_cast<float>(height) * 1.45f;  // (the first push)
        p.gameGravity = -p.wind;
        p.drag = 1.0f;
        const float size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f * 0.75f;
        p.riseSize = size * (2.0f + static_cast<float>(height) / 8.0f);
        p.windAngle = size * (3.0f + static_cast<float>(height) / 8.0f);  // (the size at the top)
        p.size = p.riseSize;
        p.lifetime = static_cast<double>(height * 5);
        p.speedUpWhenYMotionIsBlocked = true;
        p.collide = true;
        p.sheet = sheet;
        p.frameCount = frames;
        p.lifeFrames = true;
        push(p);
    }
}

void ParticleSystem::spawnBlockMarker(double x, double y, double z, int layer) {
    quiesce();
    if (layer < 0 || (spawnPolicy_ && !spawnPolicy_(x, y, z))) return;
    Particle p;
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    p.lifetime = 80.0;               // BlockMarker.lifetime
    p.size = 0.5f;                   // BlockMarker.getQuadSize
    p.gameGravity = 0.0f;            // BlockMarker.gravity
    p.collide = false;               // BlockMarker.hasPhysics = false
    p.layer = layer;
    push(p);
}

void ParticleSystem::spawnDustPillar(double x, double y, double z, double ySpeed, double gx, double gy, double gz, int layer, std::uint32_t blockTint) {
    quiesce();
    if (layer < 0 || (spawnPolicy_ && !spawnPolicy_(x, y, z))) return;
    // TerrainParticle.DustPillarProvider: createTerrainParticle's TerrainParticle, then its speed is replaced outright by
    // (nextGaussian / 30, ySpeed + nextGaussian / 2, nextGaussian / 30) and its life by 20 + nextInt(20). The constructor's own
    // scatter is never seen.
    Particle p;
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    p.vx = gx / 30.0;
    p.vy = ySpeed + gy / 2.0;
    p.vz = gz / 30.0;
    p.lifetime = static_cast<double>(20 + randomInt(20));
    p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f / 2.0f;
    p.gameGravity = 1.0f;
    p.collide = true;
    p.color = {0.6f * static_cast<float>((blockTint >> 16) & 0xFFu) / 255.0f, 0.6f * static_cast<float>((blockTint >> 8) & 0xFFu) / 255.0f,
               0.6f * static_cast<float>(blockTint & 0xFFu) / 255.0f};
    p.texU = random() * 3.0f;
    p.texV = random() * 3.0f;
    p.layer = layer;
    push(p);
}

}  // namespace falcon
