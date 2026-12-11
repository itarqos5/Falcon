#pragma once

// The emitters: a place that keeps putting particles out, one tick after another, instead of one burst that is gone in a second. A vortex, a beam, a column of
// smoke off a chimney and the ring that runs round a portal are all the same object here: where it is, the shape it puts its particles in, the way it sends
// them off, how many a tick, how long, and how each of those particles then moves (the same physics any other particle has - see render/particle_system.hpp).
//
// An emitter is a small record of numbers with an id, owned by the session and handed to a mod (or written by the game itself): a mod makes one, moves it and
// removes it, and never sees a particle. One tick of an emitter of 20 particles is one pass of arithmetic and 20 pushes into the pool - no host call per
// particle - so a hundred screens' worth of them costs what a hundred bursts would.
//
// The two things a mod is told: how many of its particles the pool had no room for (ParticleSystem's cap, which drops the oldest), so it can turn itself down
// politely, and whether the name it asked for exists in this game's assets at all (ParticleSystem::hasSprites, which it should ask once before making one).

#include "falcon/render/particle_system.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace falcon {

// The shape its particles are put in, round the emitter: one point, the surface of a sphere, the surface of a box, a line, a ring (a circle), or the inside of a
// cone (a fountain: its apex at the emitter, its mouth `radius` wide at `length` from it).
enum class EmitterShape : std::uint8_t { Point, Sphere, Box, Line, Ring, Cone };
// The way they are sent off from where the shape put them.
enum class EmitterMotion : std::uint8_t {
    Outward,  // straight away from the emitter (a puff, a splash)
    Inward,   // straight at it (a vortex that feeds on itself)
    Upward,   // along `axis` (a column of smoke, a beam)
    Orbit,    // round `axis`, across the radius (a ring of flame that spins)
    Fixed,    // exactly the `velocity` the spec gives, whatever the shape put it (a wind that carries them all the same way)
};
// Where the emitter's place comes from: `x`, `y`, `z` in the world, or an offset from the thing the session anchors it to (the player's eyes).
enum class EmitterAnchor : std::uint8_t { World, Player };

// Everything an emitter is: what it makes and how, and how long for. The defaults are a small puff of flame that falls and goes out in under a second.
struct EmitterSpec {
    std::string name = "flame";          // particles/<name>.json in this game's assets; nothing is put out while it has no sprites here
    int layer = -1;                      // a block picture to draw them out of instead (a broken block's bits); -1: the name's own sprites
    EmitterShape shape = EmitterShape::Point;
    EmitterMotion motion = EmitterMotion::Outward;
    EmitterAnchor anchor = EmitterAnchor::World;
    double x = 0.0, y = 0.0, z = 0.0;    // where it is in the world, or (Player) the offset from the eyes of the player it follows
    std::array<double, 3> axis{0.0, 1.0, 0.0};  // the line's own direction, the ring's normal, the cone's way out, Upward's and Orbit's axis
    double radius = 0.5;                 // Sphere and Ring: the radius round the emitter; Cone: the radius of its mouth; Line: (unused: see `length`)
    double length = 1.0;                 // Line: its half length; Cone: how far the mouth is from the emitter
    std::array<double, 3> halfExtents{0.5, 0.5, 0.5};  // Box: how far it reaches on each axis (its faces are where the particles go)
    std::array<double, 3> velocity{0.0, 0.0, 0.0};    // Fixed: the speed every particle gets, blocks a tick
    float rate = 10.0f;                  // particles a tick (a fraction is carried over to the next tick: 0.5 is one every other tick)
    float speedMin = 0.05f, speedMax = 0.1f;  // blocks a tick, picked at random for each particle (Fixed ignores both)
    float spread = 0.0f;                 // +/- blocks of scatter round the place the shape gave it (0: exactly the shape)
    float lifetimeMin = 0.5f, lifetimeMax = 1.0f;  // seconds a particle lives
    float sizeMin = 0.1f, sizeMax = 0.1f;          // half the width of a particle's picture, in blocks (the game's own is 0.1)
    std::array<float, 3> colour{1.0f, 1.0f, 1.0f};     // the tint at the moment the emitter is made
    std::array<float, 3> colourEnd{1.0f, 1.0f, 1.0f};  // ... and the one at the end of its life (the ramp between the two is over the emitter's life)
    float alpha = 1.0f;                  // how opaque each of them is before its curve takes its share (a smoke column goes out with FadeInOut)
    bool fullBright = false;             // drawn at its own brightness, whatever light is there (flame, a spark, lava)
    // The physics of each particle it puts out (ParticleSystem::ParticleBurst says what each of these does).
    float gravity = 0.04f;
    float drag = 0.98f;
    float groundDrag = 0.7f;
    float bounce = 0.0f;
    float pull = 0.0f;                   // blocks a tick squared towards the emitter: turns the flight into an orbit round it (a vortex)
    bool collide = false;                // its particles land on the blocks below them instead of falling through
    Particle::Curve sizeCurve = Particle::Curve::Constant;
    Particle::Curve alphaCurve = Particle::Curve::Constant;
    Particle::Blend blend = Particle::Blend::Alpha;
    Particle::Facing facing = Particle::Facing::Billboard;
    double duration = 10.0;              // seconds it runs for (0: until it is removed)
};

// One emitter that is running, with the numbers the caller can ask about.
struct Emitter {
    std::uint32_t id = 0;    // 0 is never given: it means "no emitter"
    EmitterSpec spec;
    double age = 0.0;        // ticks it has run
    double budget = 0.0;     // the particles it is owed and has not put out yet (a rate below one carries the fraction over)
    std::uint64_t emitted = 0;   // particles it has put into the pool
    std::uint64_t dropped = 0;   // ... of which the pool had no room for this many (the cap drops the oldest, so a busy emitter must be able to tell)
    bool alive = true;
};

class ParticleEmitters {
public:
    // A rate above this many particles a tick is cut to it: the pool holds no more than ParticleSystem::kMaxParticles anyway, so an emitter that asks for
    // more in a tick would only spend the time putting in particles that are dropped again at once. What it could not put out is counted in `dropped`.
    static constexpr int kMaxEmitPerTick = 4096;

    ParticleEmitters() = default;
    ParticleEmitters(const ParticleEmitters&) = delete;
    ParticleEmitters& operator=(const ParticleEmitters&) = delete;

    // A new emitter, and its id (never 0). It runs from the next tick on.
    std::uint32_t add(const EmitterSpec& spec);
    // What it does from now on; the particles it has already put out are not touched. False for an id that is gone.
    bool update(std::uint32_t id, const EmitterSpec& spec);
    bool move(std::uint32_t id, double x, double y, double z);
    bool remove(std::uint32_t id);  // (the particles it made live on; only the emitter goes)
    // The emitter with that id, or null. Not to be held on to: the list moves as emitters are added and removed.
    [[nodiscard]] const Emitter* find(std::uint32_t id) const;
    [[nodiscard]] std::size_t count() const { return emitters_.size(); }
    // Every emitter that is running, in the order they were made.
    [[nodiscard]] const std::vector<Emitter>& emitters() const { return emitters_; }

    // Where an anchored emitter is: asked once a tick, so an emitter anchored to the player goes where the player goes (the session sets the player's eyes).
    void setAnchor(std::function<std::array<double, 3>()> anchor) { anchor_ = std::move(anchor); }

    // One game tick: every emitter puts out what its rate owes it, at its shape, with its motion and its colour of the moment, and the ones whose duration
    // is up are taken out of the list. One pass of arithmetic an emitter and one push a particle; the emitters' own randomness never touches the world's.
    void tick(ParticleSystem& particles);
    void clear() {
        emitters_.clear();
        dropped_ = 0;
    }

    // How many particles every emitter together has had thrown away by the pool's cap since the run started.
    [[nodiscard]] std::uint64_t dropped() const { return dropped_; }

private:
    [[nodiscard]] Emitter* writable(std::uint32_t id);
    // One emitter's tick: what its rate owes the pool, put at its shape.
    void emit(Emitter& emitter, ParticleSystem& particles, const std::array<double, 3>& anchor);
    [[nodiscard]] float random();  // (the emitters' own small generator, as the particle system keeps one for the bursts)

    std::vector<Emitter> emitters_;
    std::function<std::array<double, 3>()> anchor_;
    std::uint32_t nextId_ = 1;
    std::uint64_t dropped_ = 0;
    unsigned seed_ = 87654321u;
};

}  // namespace falcon
