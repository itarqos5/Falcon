#pragma once

// The particle engine (the game's ParticleEngine, and the SingleQuadParticle/TextureSheetParticle that every burst of the game is made of): the data of one particle,
// the pool it lives in with a hard cap, the tick maths, and the batch of quads one frame draws.
//
// A particle is a camera-facing (or flat) quad with a rectangle of a picture on it, a position and a velocity in blocks and ticks, a gravity and a drag, a lifetime, a
// size, a colour, an animated frame and whether it is lit by the world or drawn at full brightness. The engine ticks them with the world - twenty times a second, not
// once a frame - and draws them as one buffer sorted back to front, one pass per blend mode, tested against the world's depth so a particle behind a wall is hidden.
//
// The pictures come from the game's own assets: particles/<name>.json lists the sprites of a burst (`{"textures": ["minecraft:flame"]}`, or the frames of an
// animation in order) and textures/particle/<sprite>.png are the sprites themselves, all packed into one atlas as their names are first used (ParticleEngine's
// texture sheet). A burst whose name the game does not have, or a sprite that does not fit, is simply not drawn - nothing here is required for the world to run.
//
// This is also the mods' entry point (spawn() below): a mod asks for a named burst at a place with a velocity, and gets back how many particles it was given.

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/sprite_renderer.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

class Level;
class ResourceManager;
class TextureArray2D;

// One particle, in the shape the game's Particle has: where it is, how it moves, how long it lives, what it looks like and how it is lit.
struct Particle {
    // Where its corners come from: square to the camera (almost all of them), or lying flat in the world's horizontal plane (a scorch mark, a ripple).
    enum class Facing : std::uint8_t { Billboard, Flat };
    // How it is blended over the world: alpha (the crumbs of a broken block, smoke) or added to it (flame, a spark, anything that glows).
    enum class Blend : std::uint8_t { Alpha, Additive };

    double x = 0.0, y = 0.0, z = 0.0;       // where it is now, in blocks
    double px = 0.0, py = 0.0, pz = 0.0;    // where it was at the last tick: the frame is drawn between the two (Particle.xo/yo/zo)
    double vx = 0.0, vy = 0.0, vz = 0.0;    // blocks a tick
    double age = 0.0;                       // ticks it has lived
    double lifetime = 20.0;                 // ticks it lives (a second)
    float gravity = 0.04f;                  // blocks a tick squared, taken off vy (Particle.tick's 0.04 times the type's own gravity)
    float drag = 0.98f;                     // what is left of its speed after a tick (Particle.friction)
    float restDrag = 0.7f;                  // ... for the two flat axes while it lies on the ground (Particle.tick's onGround damping)
    float size = 0.1f;                      // half the width of its picture, in blocks (SingleQuadParticle.getQuadSize)
    std::array<float, 3> color{1.0f, 1.0f, 1.0f};  // multiplied into the picture (TerrainParticle dims its block's picture to 0.6 grey)
    float alpha = 1.0f;
    // The picture: a rectangle of the particle atlas (`sheet` picks the set its frames are in, `frame` which of them), or `layer` of the block pictures when
    // that is not negative - a broken block's bits are made of the block's own "particle" texture, not of a particle picture.
    int sheet = -1;
    int frame = 0;
    int frameCount = 1;
    int frameTicks = 1;    // ticks one frame of the set is shown (the game's animation frametime, one tick unless the data says otherwise)
    int layer = -1;
    std::uint8_t sky = 15, block = 0;  // the light of the block it is in (Particle.getLightColor)
    bool fullBright = false;           // drawn at its own brightness, whatever light is there (flame, lava, a spark)
    bool collide = false;              // falls onto the blocks below it instead of through them (Particle.move, and a block's bits)
    bool onGround = false;             // resting on a block: it is slowed to restDrag and stops falling
    Facing facing = Facing::Billboard;
    Blend blend = Blend::Alpha;

    [[nodiscard]] bool alive() const { return age < lifetime; }
};

// The sprite list of one particle name: the frames of its animation, in order (particles/<name>.json's "textures", one rect of the atlas each).
struct ParticleSprite {
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
};
struct ParticleSprites {
    std::vector<ParticleSprite> frames;
};

// The sprite ids a particles/<name>.json lists ("minecraft:flame", ...), in the order it lists them; empty for a file that is not a particle definition. Free so a
// test can read one without any assets or OpenGL.
[[nodiscard]] std::vector<std::string> parseParticleTextureList(std::string_view json);

class ParticleSystem {
public:
    // The engine's hard cap (ParticleEngine's own limit): past it the oldest particle is dropped, so a runaway burst - a mod that asks for a hundred thousand of
    // them every tick - costs a bounded amount of memory and time instead of taking the client down with it.
    static constexpr std::size_t kMaxParticles = 16384;

    ParticleSystem() = default;
    ~ParticleSystem();
    ParticleSystem(const ParticleSystem&) = delete;
    ParticleSystem& operator=(const ParticleSystem&) = delete;

    // The program and the buffers of the batch (needs the GL context: call it once the window exists). The atlas of pictures is made the first time a burst asks
    // for a sprite that has not been loaded yet, so a run that never spawns a particle costs nothing.
    void init();
    // Where particles/*.json and textures/particle/*.png are read from (the resource packs in use included). Not owned.
    void setResources(const ResourceManager* resources) { resources_ = resources; }
    // What lights a particle that is not full bright: the sky and block light (0..15) of a block. The session gives the world's own (lightAtWithCarried, so a torch
    // in the hand lights the particles round the player too). Without one, sky 15 and no block light.
    void setLightSource(std::function<void(int x, int y, int z, int& sky, int& block)> light) { light_ = std::move(light); }
    // How much the Brightness option lifts the dark end of the light, as the entities use it (entityLightColor).
    void setBrightness(float gamma) { gamma_ = gamma; }

    // A burst of a named particle, the game's ParticleEngine.add and a mod's one call: `count` particles round (x, y, z) within +/- `spread` blocks of it, each
    // going at (vx, vy, vz) blocks a tick plus up to +/- `speed` of it per axis, living `lifetime` seconds (0: one), `size` blocks across (0: 0.2, the game's usual
    // particle), tinted `colour` (multiplied into the picture), and either lit by the world or drawn at `fullBright`. Returns how many were given a place: none if the
    // name has no sprites in this game's assets.
    std::size_t spawn(std::string_view name, double x, double y, double z, double vx, double vy, double vz, int count, float spread, float speed, float lifetime,
                      float size, const std::array<float, 3>& colour, bool fullBright);
    // A particle the caller made itself, added as it is (ParticleEngine.add's Particle): what the bits of a broken block and a mod with a picture of its own use.
    void add(const Particle& particle);
    // The bits a broken block throws, out of the block's own "particle" picture (`layer` of the block texture array) dimmed to `tint`: one for every quarter
    // cell of the block's shape, thrown away from the middle and living a fifth of a second to two (TerrainParticle).
    std::size_t spawnBlockBits(int x, int y, int z, int layer, const std::array<float, 3>& tint, int count);

    // One game tick (a twentieth of a second): age, gravity, drag, the move and what it lands on, the animation frame, and the light of the block it is in. `level`
    // is what a colliding particle lands on (null: it falls through everything).
    void tick(const Level* level);
    // Draws the batch as the camera sees it, `partialTick` of the way into the next tick (the frame is drawn between this tick and that one). Sorted back to front,
    // blended over the world (which must already be drawn), tested against its depth, one pass per blend mode. `blockPictures` is the world's block texture array
    // (a broken block's bits) and `lightmap` the world's light map (a full bright particle never samples it, but the program binds it either way).
    void render(const Matrix4f& viewProj, const std::array<double, 3>& cameraPosition, const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange,
                const TextureArray2D& blockPictures, gl::GLuint lightmap, float partialTick);

    void clear() { particles_.clear(); }
    [[nodiscard]] std::size_t count() const { return particles_.size(); }
    // How many the cap has thrown away since the run started (a runaway mod's particles, or a very busy fight).
    [[nodiscard]] std::size_t dropped() const { return dropped_; }
    // The live particles, for a test to look at what the tick maths did. Not to be held on to.
    [[nodiscard]] const std::vector<Particle>& particles() const { return particles_; }
    // Whether this game's assets have the sprites of a particle name (it is read on the first ask, and remembered).
    [[nodiscard]] bool hasSprites(std::string_view name);

private:
    // A small generator of its own, so one particle's flight does not disturb the world's randomness (WorldRenderer::bitRandom does the same for its bits).
    [[nodiscard]] float random();
    // The frames of a particle name, read from the assets the first time it is asked for (null when this game has none).
    const ParticleSprites* spritesFor(std::string_view name);
    bool loadSprites(const std::string& name);
    // Packs one decoded sprite into the atlas (a tall picture - frames one under another - is split into its frames first, as the stitcher does).
    void packSprite(const Image& image, std::vector<ParticleSprite>& frames);
    void dropOldest(std::size_t room);
    void push(Particle particle);
    void refreshLight(Particle& particle) const;

    SpriteRenderer sprites_;                      // the batch itself: one buffer, one draw call a frame for each blend mode
    Texture2D atlas_;                             // the pictures of every particle name used so far, side by side
    int atlasX_ = 0, atlasY_ = 0, atlasRowHeight_ = 0;
    const ResourceManager* resources_ = nullptr;
    std::vector<Particle> particles_;
    std::vector<std::uint32_t> order_;            // their place in the batch, back to front
    std::vector<float> distances_;                // squared distance from the camera, for that sort
    std::vector<std::unique_ptr<ParticleSprites>> sheets_;  // (unique: a particle keeps the index of its set, not an address that could move)
    std::unordered_map<std::string, std::uint32_t> sheetIndex_;
    std::unordered_map<std::string, std::uint32_t> missing_;  // names with no sprites here, so a bad name is not read again every tick
    std::function<void(int, int, int, int&, int&)> light_;
    std::size_t dropped_ = 0;
    unsigned seed_ = 12345u;
    float gamma_ = 0.0f;
};

}  // namespace falcon
