#include "falcon/render/particle_emitters.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;

std::array<double, 3> crossProduct(const std::array<double, 3>& a, const std::array<double, 3>& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

std::array<double, 3> normalized(const std::array<double, 3>& v) {
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (length < 1.0e-9) return {0.0, 0.0, 0.0};
    return {v[0] / length, v[1] / length, v[2] / length};
}

// Two axes square to one, so a ring or a cone can be laid round it: any helper that is not parallel to it will do (the game does the same when it builds a
// plane from a normal).
void basisFor(const std::array<double, 3>& axis, std::array<double, 3>& u, std::array<double, 3>& v) {
    const std::array<double, 3> helper = std::abs(axis[1]) < 0.9 ? std::array<double, 3>{0.0, 1.0, 0.0} : std::array<double, 3>{1.0, 0.0, 0.0};
    u = normalized(crossProduct(axis, helper));
    v = crossProduct(axis, u);
}

// A direction on the unit sphere, evenly spread over it (the usual z = 2u - 1, the ring round it of radius sqrt(1 - z^2)).
std::array<double, 3> randomDirection(float a, float b) {
    const double z = static_cast<double>(a) * 2.0 - 1.0;
    const double phi = static_cast<double>(b) * 2.0 * kPi;
    const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
    return {r * std::cos(phi), r * std::sin(phi), z};
}

// Where one particle of the emitter goes, relative to the emitter itself: the shape's own sampling, `a`..`d` being four numbers in [0, 1) from the emitter's
// generator (so a test can hand it fixed ones).
std::array<double, 3> sampleShape(const EmitterSpec& spec, const std::array<double, 3>& axis, const std::array<double, 3>& u, const std::array<double, 3>& v,
                                  const std::array<float, 4>& random) {
    const auto& a = random;
    switch (spec.shape) {
        case EmitterShape::Sphere: {  // the surface of the sphere, not its middle: a shell of particles
            const std::array<double, 3> dir = randomDirection(a[0], a[1]);
            return {dir[0] * spec.radius, dir[1] * spec.radius, dir[2] * spec.radius};
        }
        case EmitterShape::Box: {  // one of the six faces, picked evenly, the other two axes spread over it
            const int which = std::min(2, static_cast<int>(a[0] * 3.0f));
            const double sign = a[1] < 0.5f ? -1.0 : 1.0;
            std::array<double, 3> at = {0.0, 0.0, 0.0};
            const double across = static_cast<double>(a[2]) * 2.0 - 1.0, along = static_cast<double>(a[3]) * 2.0 - 1.0;
            at[static_cast<std::size_t>(which)] = sign * spec.halfExtents[static_cast<std::size_t>(which)];
            at[static_cast<std::size_t>((which + 1) % 3)] = across * spec.halfExtents[static_cast<std::size_t>((which + 1) % 3)];
            at[static_cast<std::size_t>((which + 2) % 3)] = along * spec.halfExtents[static_cast<std::size_t>((which + 2) % 3)];
            return at;
        }
        case EmitterShape::Line: {  // along the axis, its two ends `length` either side of the emitter
            const double t = static_cast<double>(a[0]) * 2.0 - 1.0;
            return {axis[0] * t * spec.length, axis[1] * t * spec.length, axis[2] * t * spec.length};
        }
        case EmitterShape::Ring: {  // the circle of the radius round the axis
            const double phi = static_cast<double>(a[0]) * 2.0 * kPi;
            const double c = std::cos(phi) * spec.radius, s = std::sin(phi) * spec.radius;
            return {u[0] * c + v[0] * s, u[1] * c + v[1] * s, u[2] * c + v[2] * s};
        }
        case EmitterShape::Cone: {  // inside the cone: its apex is the emitter, its mouth `radius` wide at `length`
            const double t = static_cast<double>(a[0]);
            const double phi = static_cast<double>(a[1]) * 2.0 * kPi;
            const double r = std::sqrt(static_cast<double>(a[2])) * spec.radius * t;
            const double c = std::cos(phi) * r, s = std::sin(phi) * r;
            return {axis[0] * t * spec.length + u[0] * c + v[0] * s, axis[1] * t * spec.length + u[1] * c + v[1] * s, axis[2] * t * spec.length + u[2] * c + v[2] * s};
        }
        case EmitterShape::Point: break;
    }
    return {0.0, 0.0, 0.0};
}

}  // namespace

float ParticleEmitters::random() {  // (the same small linear congruential generator the particle system keeps for its bursts)
    seed_ = seed_ * 1664525u + 1013904223u;
    return static_cast<float>((seed_ >> 8) & 0xFFFFu) / 65535.0f;
}

std::uint32_t ParticleEmitters::add(const EmitterSpec& spec) {
    Emitter emitter;
    emitter.id = nextId_++;
    emitter.spec = spec;
    emitter.spec.rate = std::max(0.0f, spec.rate);  // (a negative rate would only run the budget backwards)
    emitters_.push_back(std::move(emitter));
    return emitters_.back().id;
}

Emitter* ParticleEmitters::writable(std::uint32_t id) {
    for (Emitter& emitter : emitters_) {
        if (emitter.id == id) return &emitter;
    }
    return nullptr;
}

bool ParticleEmitters::update(std::uint32_t id, const EmitterSpec& spec) {
    Emitter* emitter = writable(id);
    if (emitter == nullptr) return false;
    emitter->spec = spec;
    emitter->spec.rate = std::max(0.0f, spec.rate);
    return true;
}

bool ParticleEmitters::move(std::uint32_t id, double x, double y, double z) {
    Emitter* emitter = writable(id);
    if (emitter == nullptr) return false;
    emitter->spec.x = x;
    emitter->spec.y = y;
    emitter->spec.z = z;
    return true;
}

bool ParticleEmitters::remove(std::uint32_t id) {
    const auto found = std::find_if(emitters_.begin(), emitters_.end(), [id](const Emitter& emitter) { return emitter.id == id; });
    if (found == emitters_.end()) return false;
    emitters_.erase(found);
    return true;
}

const Emitter* ParticleEmitters::find(std::uint32_t id) const {
    for (const Emitter& emitter : emitters_) {
        if (emitter.id == id) return &emitter;
    }
    return nullptr;
}

void ParticleEmitters::tick(ParticleSystem& particles) {
    if (emitters_.empty()) return;
    // Where an anchored emitter is this tick (asked once, whatever the number of them).
    const std::array<double, 3> anchor = anchor_ ? anchor_() : std::array<double, 3>{0.0, 0.0, 0.0};
    for (Emitter& emitter : emitters_) {
        if (!emitter.alive) continue;
        emitter.age += 1.0;
        // Its whole life: an emitter with a duration runs that many ticks and then goes, without a call from its owner.
        if (emitter.spec.duration > 0.0 && emitter.age > emitter.spec.duration * 20.0) {
            emitter.alive = false;
            continue;
        }
        emit(emitter, particles, anchor);
    }
    std::erase_if(emitters_, [](const Emitter& emitter) { return !emitter.alive; });
}

void ParticleEmitters::emit(Emitter& emitter, ParticleSystem& particles, const std::array<double, 3>& anchor) {
    const EmitterSpec& spec = emitter.spec;
    if (!(spec.rate > 0.0f)) return;  // (an emitter that puts out nothing is still an emitter: its place and its life still count)
    // What its rate owes the pool this tick: a rate of 2.5 puts out 2, then 3, then 2 ... (a rate below one puts out one now and then).
    emitter.budget += static_cast<double>(spec.rate);
    double owed = emitter.budget;
    emitter.budget = 0.0;
    if (owed > static_cast<double>(kMaxEmitPerTick)) {
        // More than a tick may put in: the rest is counted as dropped without the work of putting it in (the pool could not have held it anyway). The
        // excess is clamped before it becomes a count, so that a rate of a million million cannot make the arithmetic undefined.
        const auto tooMany = static_cast<std::uint64_t>(std::min(owed - static_cast<double>(kMaxEmitPerTick), 1.0e12));
        emitter.dropped += tooMany;
        dropped_ += tooMany;
        owed = static_cast<double>(kMaxEmitPerTick);
    }
    const int due = static_cast<int>(owed);
    emitter.budget = owed - static_cast<double>(due);  // (the fraction waits for the next tick)
    if (due <= 0) return;
    // The picture, looked up once for the whole emission (a name this game's assets do not have puts nothing out at all, and nothing is logged per tick).
    const int sheet = spec.layer >= 0 ? -1 : particles.sheetFor(spec.name);
    if (spec.layer < 0 && sheet < 0) return;
    // Where the emitter is: the world, or (anchored to the player) that much away from the eyes it follows.
    std::array<double, 3> origin = {spec.x, spec.y, spec.z};
    if (spec.anchor == EmitterAnchor::Player) {
        origin[0] += anchor[0];
        origin[1] += anchor[1];
        origin[2] += anchor[2];
    }
    const std::array<double, 3> axis = spec.axis == std::array<double, 3>{0.0, 0.0, 0.0} ? std::array<double, 3>{0.0, 1.0, 0.0} : normalized(spec.axis);
    std::array<double, 3> u{}, v{};
    basisFor(axis, u, v);
    // The tint of the moment: the ramp from what the emitter started with to what it ends with, over the ticks it has left to live.
    const float ramp = spec.duration > 0.0 ? std::clamp(static_cast<float>(emitter.age / (spec.duration * 20.0)), 0.0f, 1.0f) : 0.0f;
    const std::array<float, 3> colour = {spec.colour[0] + (spec.colourEnd[0] - spec.colour[0]) * ramp, spec.colour[1] + (spec.colourEnd[1] - spec.colour[1]) * ramp,
                                         spec.colour[2] + (spec.colourEnd[2] - spec.colour[2]) * ramp};
    const std::size_t before = particles.dropped();
    for (int i = 0; i < due; ++i) {
        const std::array<double, 3> at = sampleShape(spec, axis, u, v, {random(), random(), random(), random()});
        Particle p;
        // Where it appears: the shape's own place, then its own small scatter round it.
        p.x = p.px = origin[0] + at[0] + static_cast<double>((random() * 2.0f - 1.0f) * spec.spread);
        p.y = p.py = origin[1] + at[1] + static_cast<double>((random() * 2.0f - 1.0f) * spec.spread);
        p.z = p.pz = origin[2] + at[2] + static_cast<double>((random() * 2.0f - 1.0f) * spec.spread);
        // The way it goes: the emitter's motion, at a speed picked from its range.
        std::array<double, 3> dir{0.0, 0.0, 0.0};
        const double speed = static_cast<double>(spec.speedMin) + static_cast<double>(spec.speedMax - spec.speedMin) * static_cast<double>(random());
        switch (spec.motion) {
            case EmitterMotion::Outward: dir = normalized(at); break;
            case EmitterMotion::Inward: dir = normalized({-at[0], -at[1], -at[2]}); break;
            case EmitterMotion::Upward: dir = axis; break;
            case EmitterMotion::Orbit: {
                dir = normalized(crossProduct(axis, at));
                if (dir[0] == 0.0 && dir[1] == 0.0 && dir[2] == 0.0) dir = u;  // (on the axis itself there is no way round: any way across will do)
                break;
            }
            case EmitterMotion::Fixed: break;
        }
        if (dir[0] == 0.0 && dir[1] == 0.0 && dir[2] == 0.0) {
            // A shape that put it on the emitter itself (a point, or the middle of a sphere that always has a direction): anywhere will do, evenly.
            dir = randomDirection(random(), random());
        }
        if (spec.motion == EmitterMotion::Fixed) {
            p.vx = spec.velocity[0];
            p.vy = spec.velocity[1];
            p.vz = spec.velocity[2];
        } else {
            p.vx = dir[0] * speed;
            p.vy = dir[1] * speed;
            p.vz = dir[2] * speed;
        }
        p.age = 0.0;
        p.lifetime = (static_cast<double>(spec.lifetimeMin) + static_cast<double>(spec.lifetimeMax - spec.lifetimeMin) * static_cast<double>(random())) * 20.0;
        p.size = spec.sizeMin + (spec.sizeMax - spec.sizeMin) * random();
        p.gravity = spec.gravity;
        p.drag = spec.drag;
        p.restDrag = spec.groundDrag;
        p.bounce = spec.bounce;
        p.collide = spec.collide;
        p.sizeCurve = spec.sizeCurve;
        p.alphaCurve = spec.alphaCurve;
        p.blend = spec.blend;
        p.facing = spec.facing;
        // The pull turns its flight round the emitter (what makes a ring a ring instead of a star of straight lines).
        p.pull = spec.pull;
        if (spec.pull != 0.0f) {
            p.ox = origin[0];
            p.oy = origin[1];
            p.oz = origin[2];
        }
        p.color = colour;
        p.alpha = spec.alpha;
        p.sheet = sheet;
        // A block picture is cut into its sixteen quarter cells, as a broken block's bits are: one of them at random, so a column of them is not one tile.
        p.frame = spec.layer >= 0 ? static_cast<int>(random() * 4.0f) * 4 + static_cast<int>(random() * 4.0f) : 0;
        p.frameCount = 1;  // (the pool sets this from the sprite set it finds; 1 keeps a block picture's quarter cells where they were)
        p.layer = spec.layer;
        p.fullBright = spec.fullBright;
        particles.add(p);
    }
    emitter.emitted += static_cast<std::uint64_t>(due);
    // How many of them the pool's cap threw away: the one number a mod needs to turn itself down instead of stealing the world's particles.
    const auto lost = static_cast<std::uint64_t>(particles.dropped() - before);
    emitter.dropped += lost;
    dropped_ += lost;
}

}  // namespace falcon
