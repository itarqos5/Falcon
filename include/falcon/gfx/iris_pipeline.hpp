#pragma once

#include "falcon/gfx/gl.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/shaderpacks/iris_programs.hpp"
#include "falcon/shaderpacks/iris_uniforms.hpp"

#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

// Transparent hashing for uniform names: a lookup by const char* or string_view never builds a
// temporary std::string (the per-pass uniform lookup runs a hundred times a pass, every frame).
struct IrisStringHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const noexcept { return std::hash<std::string_view>{}(text); }
};
struct IrisStringEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};

// One uniform of a pass's program: where it is, and the last value written there. A pass drawn many
// times in one frame (every mob, every LOD tile, every entity layer) sends each uniform once and
// then only what has changed.
struct IrisUniformValue {
    gl::GLint location = -1;
    unsigned char kind = 0;  // 0: never written (a freshly linked program owns 0 in every uniform)
    float last[16] = {};
};

// One program of an Iris/OptiFine pack with the exact GLSL pair the pipeline compiles for it (the
// sources buildPass hands to the shader compiler: the pack's own vertex shader, or the fullscreen
// one for screen passes that have none).
struct IrisProgramSources {
    std::string name;
    std::string vertex;
    std::string fragment;
};

// Every program load() builds, with its GLSL pair: enabled, not compute, not one the game's own
// shaders draw, and not a second split of a gbuffer load() ignores. Used to translate a pack ahead
// of loading it on Direct3D 9.
[[nodiscard]] std::vector<IrisProgramSources> irisProgramSources(const std::vector<IrisProgram>& programs);

// What a frame gives the shaders of an Iris/OptiFine pack.
struct IrisFrame {
    Matrix4f view = Matrix4f::identity();
    Matrix4f projection = Matrix4f::identity();
    std::array<float, 3> camera{};
    std::array<float, 3> fogColor{};
    std::array<float, 3> skyColor{};
    float viewWidth = 0.0f;    // (filled in by the pipeline, for the values packs work out from them)
    float viewHeight = 0.0f;
    float time = 0.0f;         // seconds the world has been open
    float frameTime = 0.02f;   // seconds the last frame took
    float sunAngle = 0.0f;     // radians: 0 at sunrise, pi/2 at noon
    float shadowAngle = 0.0f;
    float rainStrength = 0.0f;
    float wetness = 0.0f;
    float centerDistance = 1.0e9f;  // blocks to what is in the middle of the screen (for depth of field)
    float nearPlane = 0.05f;
    float farPlane = 512.0f;
    int frameCounter = 0;
    int worldTime = 0;   // ticks of the day (0 to 24000)
    int worldDay = 0;
    int eyeSkyLight = 15;
    int eyeBlockLight = 0;
    bool eyeInWater = false;
    // The player, as Iris tells the packs: health, hunger, air and armour are fractions of their most, -1 where the game mode has no bars.
    float health = -1.0f, maxHealth = 20.0f;
    float hunger = -1.0f, air = -1.0f, armor = -1.0f;
    bool sneaking = false;
    bool sprinting = false;
    bool onGround = true;
    bool hideGui = false;
    bool firstPerson = true;
};

// What Iris publishes about the player and the level that a pack reads by name (in its programs and in the expressions of shaders.properties).
// One that is left out reads as 0, which some packs take for "about to die" or "under bedrock", so each one whose rest value is not 0 is here.
struct IrisStateValue {
    const char* name;
    int size;      // 1 or 3 numbers
    bool integer;  // an int or a bool in the program
    float value[3];
};
inline std::vector<IrisStateValue> irisStateValues(const IrisFrame& f, const std::array<float, 3>& previousCamera) {
    const auto number = [](const char* name, float v) { return IrisStateValue{name, 1, false, {v, 0.0f, 0.0f}}; };
    const auto whole = [](const char* name, int v) { return IrisStateValue{name, 1, true, {static_cast<float>(v), 0.0f, 0.0f}}; };
    const auto three = [](const char* name, float x, float y, float z) { return IrisStateValue{name, 3, false, {x, y, z}}; };
    const auto fract = [](float v) { return v - std::floor(v); };
    const float* m = f.view.m.data();  // (the view matrix's third row is the way back from the eye)
    return {number("currentPlayerHealth", f.health),
            number("maxPlayerHealth", f.maxHealth),
            number("currentPlayerHunger", f.hunger),
            number("maxPlayerHunger", 20.0f),
            number("currentPlayerAir", f.air),
            number("maxPlayerAir", 300.0f),
            number("currentPlayerArmor", f.armor),
            number("maxPlayerArmor", 50.0f),
            whole("is_sneaking", f.sneaking ? 1 : 0),
            whole("is_sprinting", f.sprinting ? 1 : 0),
            whole("is_on_ground", f.onGround ? 1 : 0),
            whole("hideGUI", f.hideGui ? 1 : 0),
            whole("isRightHanded", 1),
            whole("firstPersonCamera", f.firstPerson ? 1 : 0),
            whole("hasSkylight", 1),
            whole("bedrockLevel", -64),
            whole("heightLimit", 384),
            whole("logicalHeightLimit", 384),
            number("cloudHeight", 192.33f),
            number("eyeAltitude", f.camera[1]),
            three("eyePosition", f.camera[0], f.camera[1], f.camera[2]),
            three("cameraPositionFract", fract(f.camera[0]), fract(f.camera[1]), fract(f.camera[2])),
            three("previousCameraPositionFract", fract(previousCamera[0]), fract(previousCamera[1]), fract(previousCamera[2])),
            three("playerLookVector", -m[2], -m[6], -m[10])};
}

// One quad vertex of a pack's non-chunk geometry (the clouds, the weather, the entities, the hand):
// camera-relative, with the pack's standard attribute stream. (The hand is drawn with the hand's own
// projection, so its positions are in that projection's view space: see setObjectView.)
struct IrisCloudVertex {
    float position[3];
    float uv[2];
    float normal[3];
    float color[4];
    float light[2];
};

// The geometry a pack can draw itself that the game otherwise draws with its own shaders: the
// entities (mobs, items lying about, the player's body), the first-person hand, the weather, block
// entities, the beacon beam, the selection lines and the crack overlay. Each is drawn through the
// pack's program when the pack has one, and through the game's own shader when it does not.
enum class IrisObject {
    Entities,      // gbuffers_entities: mobs, the player's body seen from outside, dropped items, the item in such a hand
    Hand,          // gbuffers_hand: the first-person arm and what it holds
    HandWater,     // gbuffers_hand_water: the same, when the eyes are under water
    Weather,       // gbuffers_weather: the rain and the snow
    Block,         // gbuffers_block: the blocks that fall and the TNT that burns (block entities)
    BeaconBeam,    // gbuffers_beaconbeam
    Line,          // gbuffers_line: the selection outline and the debug lines
    DamagedBlock,  // gbuffers_damagedblock: the cracks of a block being broken
    Lightning,     // gbuffers_lightning: a bolt of lightning
    Basic,         // gbuffers_basic: (nothing of the game's geometry is drawn with it)
    Textured,      // gbuffers_textured: (likewise: the particles are the game's own sprite pass)
    TexturedLit,   // gbuffers_textured_lit: (likewise)
};

// Runs an Iris/OptiFine pack: the colortex/depth/shadow/noise buffers it declares, the chunks
// through its gbuffers_terrain/water programs, the other gbuffers over the world, then its
// deferred*, composite* and final programs in order, each writing the buffers it names with
// /* DRAWBUFFERS:... */ and reading the ones it samples.
class BlockModels;

// The block atlas a pack samples as `texture`, handed in rather than reached for: this pipeline lives in falcon_base and the models live above it.
// `image` is only called when the atlas is rebuilt (the count or the tile size changed), never per frame.
struct BlockAtlasLayers {
    int tile = 0;
    int count = 0;
    std::function<Image(int)> image;
};

class IrisPipeline {
public:
    IrisPipeline() = default;
    ~IrisPipeline();
    IrisPipeline(const IrisPipeline&) = delete;
    IrisPipeline& operator=(const IrisPipeline&) = delete;

    // Compiles the pack's programs. False, with `error`, when none of them could be built.
    bool load(const std::vector<IrisProgram>& programs, const std::string& packName, std::string& error);
    // The pack's shaders.properties as read by readIrisProperties: the geometry switches, the const
    // values its programs read as uniforms, and the sizes it asks its buffers to be. Call before or
    // after load(), before the first frame.
    void setProperties(const IrisProperties& properties);
    void setCustomTextures(const std::vector<IrisTexture>& textures);
    // The pack's .csh programs (after load); needs computeAvailable().
    void setComputes(const std::vector<IrisCompute>& computes);
    [[nodiscard]] static bool computeAvailable();
    void clear();

    [[nodiscard]] bool active() const {
        return !passes_.empty() || geometryActive() || skyBasicActive() || skyTexturedActive() || cloudsActive() || anyObjectActive();
    }
    [[nodiscard]] bool anyObjectActive() const;
    [[nodiscard]] const std::string& error() const { return error_; }
    [[nodiscard]] const std::string& packName() const { return packName_; }

    // Makes the pack's colortex0 and depthtex0 the place the frame is drawn (and clears them).
    void beginScene(int width, int height);
    // Runs the pack's programs in order over the frame, ending on the window.
    void finishScene(int width, int height, const IrisFrame& frame);

    // The camera and time the next frame's programs are given (the world renderer draws the chunks
    // through the pack's geometry programs between beginGeometry and finishScene).
    void setFrame(const IrisFrame& frame);
    // The pack's own computed uniforms: shaders.properties' variable./uniform. lines, worked out for
    // this frame (BSL's timeAngle and timeBrightness are what its sky and lighting are built on).
    void setComputedValues(const std::vector<IrisComputedValue>& values);

    // ---- the world's geometry, drawn through the pack's own programs ----
    // Whether the pack draws the chunks itself (it has a gbuffers_terrain program).
    [[nodiscard]] bool geometryActive() const { return terrain_.program != 0; }
    // Whether the pack draws the clouds itself (it has a gbuffers_clouds program). Then the game
    // hands it the cloud quads instead of drawing its own flat cloud sprites.
    [[nodiscard]] bool cloudsActive() const { return clouds_.program != 0; }
    // Whether the pack draws the sky itself (gbuffers_skybasic), and the sun and moon
    // (gbuffers_skytextured: two quads, drawn through the pack's program).
    [[nodiscard]] bool skyBasicActive() const { return skybasic_.program != 0; }
    [[nodiscard]] bool skyTexturedActive() const { return skytextured_.program != 0; }

    // The block pictures changed (another resource pack): the atlas made from them is made again at the next frame.
    void forgetBlockAtlas() { atlasLayers_ = 0; }

    // ---- the geometry of the entities, the hand, the weather and the rest ----
    // Whether the pack has a program for it (and has not switched it off): the renderer draws that
    // geometry through drawObjects instead of its own shader.
    [[nodiscard]] bool objectActive(IrisObject which) const;
    // Draws `count` standard-stream vertices through the pack's program for `which`, into the
    // buffers its /* DRAWBUFFERS */ comment names and the scene's depth, sampling `texture` as the
    // pack's `texture` (0: the block atlas). The depth test and the culling are the caller's; which
    // of the outputs blend comes from the pack (blend.<program>, else the stage's own default).
    // `mode` is GL_TRIANGLES, or GL_LINES for gbuffers_line. False when the pack has no program for
    // it (the caller then draws through the game's shader). `hurt` sets the pack's entityColor to the red of a blow just taken.
    bool drawObjects(IrisObject which, gl::GLuint texture, const IrisCloudVertex* vertices, std::size_t count, int entityId = -1,
                     gl::GLenum mode = gl::TRIANGLES, bool hurt = false);
    // The matrices a gbuffers_hand program reads: Iris gives the hand pass the hand's own projection
    // (the game draws the first-person hand with a 70-degree lens of its own), not the world's.
    // Cleared by setFrame and by beginScene.
    void setObjectView(const Matrix4f& modelView, const Matrix4f& projection);
    // A geometry switch of the pack (true unless it wrote "<name>=off"): "sun", "moon", "clouds",
    // "rain", "beacon", "stars". A pack that turns one off must not have it drawn.
    [[nodiscard]] bool packSwitch(const char* name) const;
    // Whether any pack is loaded at all (the game's renderer reads this to leave its own switches alone).
    [[nodiscard]] bool hasPack() const { return !packName_.empty(); }
    // The atlas coordinate of a block texel, in the layout the pack's `texture` has: the block atlas,
    // 32 layers across (the same arithmetic the chunk vertex prelude does in GLSL). `layer` is the
    // texture array layer, `u`/`v` are in 1/1024 of a texel-unit as the mesher writes them, and
    // `corner` is the quad corner (0..3) whose 0 .. 1 edge is snapped.
    [[nodiscard]] std::array<float, 2> atlasUv(float layer, float u, float v, int corner) const;
    // Draws `count` cloud vertices (IrisCloudVertex) through the pack's gbuffers_clouds program,
    // sampling `texture` as the pack's `texture` (the game's cloud picture).
    void drawClouds(gl::GLuint texture, const IrisCloudVertex* vertices, std::size_t count);
    // Binds what the pack's gbuffers programs draw into (its colortex and scene depth), clears it,
    // and makes the pack's block atlas from `models`. `lightmap` is the game's light map picture.
    bool drawSky(int width, int height);
    // The sun and the moon, through gbuffers_skytextured: a camera-facing square each, 100 blocks
    // off, the sun 60 wide and the moon 40, as the game draws them. `sunDir` is the world direction
    // towards the sun; `moonSlot` is the picture of the moon's phase (0 full ... 7 waxing gibbous).
    void drawSkyTextured(gl::GLuint sunTexture, gl::GLuint moonTexture, const std::array<float, 3>& sunDir, int moonSlot);
    void beginGeometry(int width, int height, const BlockAtlasLayers& atlas, gl::GLuint lightmap);
    // The shadow map pass: the pack's shadow program over shadowtex0 and shadowcolor0.
    void beginShadow();
    // Whether a section (its corner relative to the camera) can land in the shadow map at all: the
    // renderer leaves out the casters the sun's box does not hold (a big frame-time saving at a
    // large render distance: they used to be drawn into a 160-block map from anywhere).
    [[nodiscard]] bool shadowCasterVisible(float x, float y, float z) const;
    // Binds the program the chunks are drawn with next (gbuffers_terrain, or gbuffers_water for the
    // translucent layer; the shadow program in the shadow pass).
    bool useTerrain(bool translucent);
    // The far terrain through the pack's own terrain and water programs (LodRenderer::render hands each tile over). useLod: the ground (with a
    // floor under the sea) or the sea; holeX/holeZ/holeRadius2: the circle of chunks to leave out, as LodRenderer::render takes it.
    [[nodiscard]] bool lodActive() const { return terrain_.program != 0 && lodTerrain_.program != 0; }
    bool useLod(bool water, float floorLayer, float holeX, float holeZ, float holeRadius2);
    void setLodTile(float x, float y, float z, float cell);
    bool useShadow(bool translucent);
    // Where the section being drawn is, relative to the camera (the pack's chunkOffset).
    void setChunkOffset(float x, float y, float z);
    // Ends the shadow pass or the geometry pass (unbinds the pack's framebuffer and programs).
    void copyShadowOpaqueDepth();
    void endShadow();
    // Snapshots the scene depth as it is before the hand is drawn, for depthtex2 (the samples that
    // exclude the hand: a pack tells the first-person hand by depthtex0 being nearer than depthtex2).
    void snapshotDepthBeforeHand();
    // Copies opaque depth (hand included) to depthtex1 and runs deferred* passes before translucent terrain.
    void runDeferred();
    void endGeometry();

private:
    // FALCON_IRIS_PROFILE: the cost of one stage or screen pass, averaged over the frames since it
    // was last logged.
    struct Timing {
        gl::GLuint query = 0;
        double totalMs = 0.0;
        int samples = 0;
        bool running = false;
        bool pending = false;
    };

    struct Pass {
        std::string name;
        gl::GLuint program = 0;
        std::vector<int> targets;  // the colortex each fragment output goes to (DRAWBUFFERS)
        gl::GLuint fbo = 0;
        bool geometry = false;     // drawn over the world's own vertices, with the scene depth attached
        gl::GLuint texture0 = 0;   // the picture bound as `texture` (0: the block atlas)
        std::map<int, bool> blend;  // blend.<name>[.<buffer>] from shaders.properties
        std::map<int, IrisBlendFactors> blendFactors;  // the GL blend factors of that line
        float alphaTest = 0.1f;
        bool alphaTestOff = false;
        bool srgb = false;          // the program's //sRGB (its outputs are sRGB-encoded)
        int entityId = -1;          // what gbuffers_entities' `entityId` is for this run
        int stage = 0;              // the renderStage this pass is drawn with (MC_RENDER_STAGE_*)
        // (flat hash: looked up for every uniform of every pass, every frame, without an allocation)
        std::unordered_map<std::string, IrisUniformValue, IrisStringHash, IrisStringEqual> uniforms;
        unsigned mipmaps = 0;       // colortexNMipmapEnabled: the buffers this pass reads smaller levels of
        unsigned mipmapsOff = 0;    // colortexNMipmapEnabled = false: buffers back to single-level filtering
        std::set<std::string> compared;  // the shadow maps it declares as sampler2DShadow
        std::set<std::string> volumes;   // the samplers it declares as sampler3D or usampler3D
        // (Frequently written uniforms, kept by location so the per-section draw loop does not hash)
        gl::GLint chunkOffsetLocation = -1;
        gl::GLint lodCellLocation = -1;
        gl::GLint lodPassLocation = -1;
        gl::GLint lodFloorLocation = -1;
        gl::GLint lodWaterIdLocation = -1;
        gl::GLint lodHoleLocation = -1;
        unsigned attachedGeneration = 0;  // when fbo's attachments last matched the colortex textures
        Timing timing;              // (FALCON_IRIS_PROFILE)
    };

    struct ComputePass {
        Pass pass;
        std::string stage;  // "deferred" of "deferred4_a"
        int number = 0;     // and its 4
        int groups[3] = {0, 0, 0};              // const ivec3 workGroups; 0 when it is sized by the screen
        std::array<float, 2> render{1.0f, 1.0f};  // const vec2 workGroupsRender
        gl::GLint localSize[3] = {1, 1, 1};
        int ranFrame = -1;
    };
    struct Image3d {  // an image.* of shaders.properties (flat when depth is 0)
        std::string name;
        gl::GLuint texture = 0;
        gl::GLenum internal = 0;
        int width = 0, height = 0, depth = 0, madeWidth = 0, madeHeight = 0;
        bool relative = false, clear = false;
        float scaleX = 1.0f, scaleY = 1.0f;
    };
    struct StorageBuffer {
        gl::GLuint name = 0;
        std::size_t size = 0;
    };
    std::vector<ComputePass> computes_;
    std::vector<Image3d> images_;
    std::array<StorageBuffer, 16> buffers_{};
    std::size_t imageBytes_ = 0;
    static void scanSource(Pass& pass, const std::string& source);
    void lookUpUniforms(Pass& pass) const;
    void releaseComputes();
    void runComputes(const char* stage, int upTo);
    void bindImages(Pass& pass);
    void ensureComputeResources(int width, int height);
    bool addImage(const IrisTexture& texture);
    void clearImages();

    struct Target {
        bool opaque = false;  // (OpenGL ES: a three-channel format held in four, its alpha read as 1 as the pack expects)
        gl::GLuint texture = 0;
        gl::GLuint altTexture = 0;
        gl::GLenum internal = 0;
        gl::GLenum format = 0;
        gl::GLenum type = 0;
        int width = 0;
        int height = 0;
        bool srgb = false;  // the pack's //sRGB made this buffer sRGB (GL encodes writes to it)
    };

    struct CopyPass {
        gl::GLuint program = 0;
        gl::GLint color = -1;
    };

    void release();
    void ensureTargets(int width, int height);
    void ensureFbo(Pass& pass);
    void setCompare(const Pass& pass, const char* name) const;
    void ensureAlt(Target& target);
    void clearColortex(const std::array<bool, 16>& mask);
    void flipBuffer(int index);
    void applyPreFlips(const std::string& stage);
    void runFullscreenPass(Pass& pass, const IrisFrame& frame, bool toScreen);
    void printPassStats(const Pass& pass, bool toScreen, int width, int height);
    void printSceneStats(const char* when);
    int statsFrame_ = 0;
    int statsStep_ = 10;
    // FALCON_IRIS_STATS=<frame> dumps that one frame; a negative value dumps every |value| frames.
    [[nodiscard]] bool statsFrame(int frameCounter) const {
        return statsFrame_ > 0 ? frameCounter == statsFrame_ : statsFrame_ < 0 && frameCounter % (-statsFrame_) == 0;
    }
    unsigned int statsFbo_ = 0;
    void runSetupPasses();
    void runBeginPasses();
    bool buildPass(const IrisProgram& program, Pass& pass, std::string& error, bool fullscreen, bool sprite = false, bool lod = false);
    void bindTextures(Pass& pass);
    // The samplers a pack named itself (customTexture.<name>, image.<name>), from texture unit `unit` on.
    void bindNamedTextures(Pass& pass, int unit);
    // The target a texture of the pack's was made for (a few are 3D).
    [[nodiscard]] gl::GLenum targetOf(gl::GLuint texture) const { return volumes_.contains(texture) ? gl::TEXTURE_3D : gl::TEXTURE_2D; }
    std::set<gl::GLuint> volumes_;
    void setUniforms(Pass& pass, const IrisFrame& frame, bool shadow = false);
    void setChunkOffsetOf(const Pass& pass);
    void ensureAtlas(const BlockAtlasLayers& atlas);
    void ensureShadowFbo();
    void ensureCloudVao();
    [[nodiscard]] bool use(Pass& pass, bool shadow);
    // GL_FRAMEBUFFER_SRGB: on only for a pass whose output buffer the pack asked to be sRGB (its
    // //sRGB line), so GL encodes what that program writes and decodes what is sampled from it.
    void setSrgb(bool on) const;
    void drawFullscreen();
    void presentColortex0(int width, int height);
    [[nodiscard]] gl::GLint uniform(const Pass& pass, std::string_view name) const;
    [[nodiscard]] gl::GLuint textureOf(const std::string& sampler) const;
    [[nodiscard]] gl::GLuint customTextureOf(const std::string& passName, const std::string& sampler) const;
    // (FALCON_IRIS_PROFILE: a GPU query around a pass; a query still in flight is not started again)
    void beginTiming(Timing& timing);
    void endTiming(Timing& timing);
    void collectTiming(Timing& timing);
    void collectTimings();

    struct CustomTexture {
        std::string stage;
        std::string sampler;
        gl::GLuint texture = 0;
        int game = 0;  // or a picture of the game's: 1 the light map, 2 the block atlas
    };

    // The per-object programs, in the order of IrisObject.
    static constexpr std::size_t kObjectCount = 12;
    static std::size_t objectIndex(IrisObject which) { return static_cast<std::size_t>(which); }

    std::vector<Pass> passes_;
    std::vector<CustomTexture> customTextures_;
    unsigned written_ = 0;  // colortex buffers flipped at least once in the current stage: their custom texture override is off
    std::array<Pass, kObjectCount> objects_{};
    IrisProperties properties_;
    // The hand's own view: modelView and projection for a gbuffers_hand program (see setObjectView).
    Matrix4f objectView_ = Matrix4f::identity();
    Matrix4f objectProjection_ = Matrix4f::identity();
    Matrix4f objectViewInverse_ = Matrix4f::identity();
    Matrix4f objectProjectionInverse_ = Matrix4f::identity();
    bool objectViewSet_ = false;
    // size.buffer.*: a colortex's size as a fraction of the window's (0: the window's own size), or
    // an absolute size in texels, and the shadow map's size in texels.
    std::array<std::array<float, 2>, 16> colortexScale_{};
    std::array<std::array<int, 2>, 16> colortexPixels_{};
    int shadowSize_ = 2048;  // (IrisPipeline::kShadowSize until the pack asks for another)
    bool fboErrorLogged_ = false;  // (a pack whose outputs cannot share one framebuffer: said once)
    std::array<Target, 16> colortex_{};
    std::array<bool, 16> colortexClear_{};
    // Which colortex any of the pack's programs writes (enabled or not): the buffers that hold an
    // old picture and must be cleared before the new frame. A buffer only a disabled program writes
    // is cleared too, so a pass that samples it reads black rather than whatever the driver left.
    std::array<bool, 16> colortexWritten_{};
    unsigned colortexGeneration_ = 1;  // bumped whenever a ping-pong swap moves a colortex texture
    std::map<std::string, Target> targets_;  // depthtex*, shadowtex*, shadowcolor*, noisetex
    std::array<Target, 2> shadowColorFormat_{};  // the formats shadowcolor0/1 were declared with
    gl::GLuint sceneFbo_ = 0;
    gl::GLuint sceneDepth_ = 0;
    gl::GLuint opaqueDepth_ = 0;
    gl::GLuint opaqueDepthFbo_ = 0;
    gl::GLuint handlessDepth_ = 0;      // depthtex2: opaque depth before the hand, no hand, no translucent
    gl::GLuint handlessDepthFbo_ = 0;
    gl::GLuint targetsFbo_ = 0;  // (for clearing a map before it is first read)
    gl::GLuint compositeFbo_ = 0;  // (for ping-ponged fullscreen passes)
    CopyPass copyPass_;
    gl::GLuint emptyVao_ = 0;
    gl::GLuint skyVao_ = 0;
    gl::GLuint skyVbo_ = 0;
    gl::GLuint cloudVao_ = 0;
    gl::GLuint cloudVbo_ = 0;
    gl::GLuint vertexShader_ = 0;
    int width_ = 0;
    int height_ = 0;
    Pass skybasic_;      // gbuffers_skybasic: sky, sun, moon and stars
    Pass skytextured_;   // gbuffers_skytextured: the sun and the moon as two quads
    Pass terrain_;       // gbuffers_terrain: the solid and cutout blocks
    Pass water_;         // gbuffers_water: the translucent blocks
    Pass lodTerrain_;    // the same two programs over the far terrain's vertices
    Pass lodWater_;
    gl::GLuint lodAtlas_ = 0;  // one texel a layer: the picture's average colour
    Pass clouds_;        // gbuffers_clouds: the clouds the game's own cloud quads are drawn through
    Pass shadow_;        // shadow: the shadow map
    Pass shadowWater_;   // shadow_water, when the pack has one
    IrisFrame frame_;
    // irisStateValues(frame_, previousCamera_): the same for every pass of a frame, made once.
    std::vector<IrisStateValue> stateValues_;
    // The frame before this one: gbufferPreviousModelView/Projection and previousCameraPosition,
    // which a pack's temporal effects (TAA, motion blur) and its clouds' drift are built on.
    Matrix4f previousView_ = Matrix4f::identity();
    Matrix4f previousProjection_ = Matrix4f::identity();
    std::array<float, 3> previousCamera_{};
    // The inverses the uniforms are given: made once a frame, not once a pass.
    Matrix4f viewInverse_ = Matrix4f::identity();
    Matrix4f projectionInverse_ = Matrix4f::identity();
    Matrix4f shadowViewInverse_ = Matrix4f::identity();
    Matrix4f shadowProjectionInverse_ = Matrix4f::identity();
    std::vector<IrisComputedValue> computed_;
    std::vector<std::array<double, 4>> computedNow_;
    float centerDepth_ = -1.0f;  // centerDepthSmooth, eased from frame to frame
    Matrix4f shadowView_ = Matrix4f::identity();
    float sunTilt_ = 0.0f;  // sunPathRotation, radians
    Matrix4f shadowProjection_ = Matrix4f::identity();
    // The camera's sides and near plane (x, y, z, d; normalised, inside is positive) that shadows cannot cross back over, this frame.
    std::array<std::array<float, 4>, 5> shadowClip_{};
    int shadowClipCount_ = 0;
    gl::GLuint shadowFbo_ = 0;
    gl::GLuint shadowDepth1Fbo_ = 0;
    gl::GLuint atlas_ = 0;
    gl::GLuint lightmap_ = 0;
    std::size_t atlasLayers_ = 0;
    int atlasTile_ = 0;
    int atlasRows_ = 32;
    float chunkOffset_[3] = {0.0f, 0.0f, 0.0f};
    bool inShadow_ = false;
    Pass* current_ = nullptr;  // the geometry program the chunks are being drawn with
    // FALCON_IRIS_PROFILE
    bool profiling_ = false;
    Timing shadowTiming_;
    Timing opaqueTiming_;
    Timing waterTiming_;
    int timingFrames_ = 0;
    std::string error_;
    std::string packName_;
};

}  // namespace falcon
