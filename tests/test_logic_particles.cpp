// The particle engine's tick maths (render/particle_system.hpp): gravity and drag, the lifetime, where a particle lands, the animation frames, the light, and the hard cap
// that keeps a runaway burst from taking the client down. No world, no assets and no graphics card: the engine is given particles made by hand and asked what became of them.
#include "falcon/render/particle_system.hpp"
#include "falcon/world/chunk.hpp"
#include "test_logic.hpp"

#include <cmath>
#include <memory>

namespace {

bool near(double a, double b, double tolerance = 1.0e-9) { return std::fabs(a - b) <= tolerance; }

// A particle with no picture of its own: the tick maths does not care, but the pool refuses one with nothing to draw (sheet -1 and layer -1), so these carry a
// block layer they never use here.
falcon::Particle makeParticle(double x, double y, double z) {
    falcon::Particle p;
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    p.layer = 0;
    return p;
}

}  // namespace

void testParticles() {
    using namespace falcon;

    // Particle.tick over one tick: gravity comes off the fall, the position moves by the speed it has, then friction comes off all three. (The game's own numbers:
    // 0.04 a tick down, 0.98 of the speed left each tick.)
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 10.0, 0.0);
        p.vx = 0.5;
        p.vy = 0.0;
        p.vz = -0.25;
        engine.add(p);
        LCHECK(engine.count() == 1);
        engine.tick(nullptr);
        const Particle& after = engine.particles().front();
        LCHECK(near(after.x, 0.5) && near(after.z, -0.25));
        LCHECK(near(after.y, 10.0 - 0.04, 1.0e-9));  // (it had no speed down, and gravity gave it one before the move)
        LCHECK(near(after.vx, 0.5 * 0.98, 1.0e-6));
        LCHECK(near(after.vy, -0.04 * 0.98, 1.0e-6));  // (gravity, then the friction on what it left)
        LCHECK(near(after.age, 1.0));
        LCHECK(near(after.px, 0.0) && near(after.py, 10.0) && near(after.pz, 0.0));  // ("where it was", for the frame drawn between the ticks)
    }

    // A second tick: the fall is faster by another 0.04, and the speed keeps 0.98 of itself.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 10.0, 0.0);
        engine.add(p);
        for (int i = 0; i < 2; ++i) engine.tick(nullptr);
        LCHECK(near(engine.particles().front().vy, (-0.04 * 0.98 - 0.04) * 0.98, 1.0e-9));
    }

    // The lifetime: a particle lives its ticks and then is gone, and the pool does not grow when they die.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 3.0;
        p.gravity = 0.0f;
        engine.add(p);
        engine.tick(nullptr);
        engine.tick(nullptr);
        LCHECK(engine.count() == 1);
        engine.tick(nullptr);
        LCHECK(engine.count() == 0);  // (the tick that takes it to its lifetime takes it out of the pool)
    }

    // The animation: the frames of the set in order, one a tick (SingleQuadParticle.setSpriteFromAge), round and round while it lives.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 100.0;
        p.gravity = 0.0f;
        p.frameCount = 4;  // (what a set of four sprites, or a picture of four frames, would give it)
        engine.add(p);
        LCHECK(engine.particles().front().frame == 0);
        engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 1);
        engine.tick(nullptr);
        engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 3);
        engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 0);  // (round again)
    }
    // ... and a set of one frame, or none at all, never moves.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 100.0;
        p.gravity = 0.0f;
        engine.add(p);
        for (int i = 0; i < 5; ++i) engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 0 && engine.particles().front().frameCount == 1);
    }

    // The hard cap: a burst larger than the engine may hold is cut down as it is added, oldest first, so the memory and the drawing stay bounded.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 1000.0;
        p.gravity = 0.0f;
        const std::size_t over = ParticleSystem::kMaxParticles + 250;
        for (std::size_t i = 0; i < over; ++i) {
            p.x = p.px = static_cast<double>(i);
            engine.add(p);
        }
        LCHECK(engine.count() == ParticleSystem::kMaxParticles);
        LCHECK(engine.dropped() == over - ParticleSystem::kMaxParticles);
        // (the ones that were kept are the newest: the first of them is the one that was added 250 from the end)
        LCHECK(near(engine.particles().front().x, 250.0));
    }

    // Where it lands: over a block it is put back on top of it and stops falling, and the rest of its flight is slowed to 70% (Particle.tick's onGround damping).
    {
        Level level;
        auto chunk = std::make_shared<Chunk>();
        SectionBuilder builder;                                        // (section 7 of a chunk is the world's y 48..63)
        builder.set(0, 15, 0, static_cast<Block>(1));                  // (the block at world (0, 63, 0): any block that is not air)
        chunk->sections[7] = builder.build();
        level.putChunk(ChunkPos{0, 0}, chunk);
        ParticleSystem engine;
        Particle p = makeParticle(0.5, 63.9, 0.5);
        p.vx = 0.1;
        p.vy = -0.5;
        p.gravity = 0.04f;
        p.collide = true;
        engine.add(p);
        engine.tick(&level);
        const Particle& landed = engine.particles().front();
        LCHECK(near(landed.y, 64.02, 1.0e-6));  // (just over the top of the block at y 63)
        LCHECK(near(landed.vy, 0.0));
        LCHECK(landed.onGround);
        LCHECK(near(landed.vx, 0.1 * 0.7, 1.0e-6));  // (the two flat axes are slowed to the rest drag, not to the flight drag)
        LCHECK(level.block(0, 63, 0) != Block::Air);  // (the world is really there)
    }

    // And over nothing it keeps falling: no block under it means nothing to land on.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.5, 63.9, 0.5);
        p.vy = -0.5;
        p.collide = true;
        engine.add(p);
        engine.tick(nullptr);
        LCHECK(!engine.particles().front().onGround);
        LCHECK(engine.particles().front().y < 63.9);
    }

    // The bits of a broken block (the session's breakBlockAt asks for these): one for every quarter cell of the block, out of the block's own picture (`layer`), dimmed
    // to the tint, thrown away from the middle, falling onto what is below them, and gone in between a fifth of a second and two (TerrainParticle).
    {
        ParticleSystem engine;
        const std::array<float, 3> dim{0.6f, 0.6f, 0.6f};
        LCHECK(engine.spawnBlockBits(10, 20, 30, 7, dim, 21) == 21);  // (Decreased keeps a fifth of the 64 cells, spread over the block)
        LCHECK(engine.count() == 21);
        bool inside = true, falling = true, tinted = true, lived = true;
        for (const Particle& p : engine.particles()) {
            if (p.x < 10.0 || p.x >= 11.0 || p.y < 20.0 || p.y >= 21.0 || p.z < 30.0 || p.z >= 31.0) inside = false;
            if (!p.collide || p.gravity != 0.04f) falling = false;
            if (p.color[0] != 0.6f || p.color[1] != 0.6f || p.color[2] != 0.6f) tinted = false;
            if (p.layer != 7 || p.sheet >= 0) tinted = false;
            if (p.lifetime < 4.0 || p.lifetime > 40.0) lived = false;
        }
        LCHECK(inside && falling && tinted && lived);
        LCHECK(engine.spawnBlockBits(0, 0, 0, 0, dim, 0) == 0);  // (Particles: Minimal throws none)
    }

    // particles/<name>.json: the sprite ids, in the order the file lists them (an animation is a list of them), and nothing for a file that is not one.
    {
        const std::vector<std::string> flame = parseParticleTextureList(R"({"textures": ["minecraft:flame"]})");
        LCHECK(flame.size() == 1 && flame[0] == "minecraft:flame");
        const std::vector<std::string> smoke = parseParticleTextureList(R"({"textures": ["minecraft:generic_7", "minecraft:generic_6"]})");
        LCHECK(smoke.size() == 2 && smoke[0] == "minecraft:generic_7" && smoke[1] == "minecraft:generic_6");
        LCHECK(parseParticleTextureList("").empty());
        LCHECK(parseParticleTextureList("{}").empty());
        LCHECK(parseParticleTextureList("[1, 2]").empty());
        LCHECK(parseParticleTextureList(R"({"textures": [1, 2]})").empty());
    }

    // A burst of a name this build has no assets for is nothing at all, not a crash: the engine is asked for sprites it cannot have.
    {
        ParticleSystem engine;
        LCHECK(engine.spawn("no_such_particle", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 10, 0.0f, 0.0f, 1.0f, 0.1f, {1.0f, 1.0f, 1.0f}, true) == 0);
        LCHECK(engine.count() == 0);
        LCHECK(!engine.hasSprites("no_such_particle"));
    }
}
