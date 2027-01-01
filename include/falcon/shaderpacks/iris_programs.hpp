#pragma once

#include "falcon/shaderpacks/shader_packs.hpp"

#include <map>
#include <string>
#include <vector>

namespace falcon {

// The four factors of glBlendFuncSeparate, kept as OpenGL enum numbers so the shader-pack
// reader does not depend on the GL header.
struct IrisBlendFactors {
    unsigned srcRgb = 0x0302;    // SRC_ALPHA
    unsigned dstRgb = 0x0303;    // ONE_MINUS_SRC_ALPHA
    unsigned srcAlpha = 0x0001;  // ONE
    unsigned dstAlpha = 0x0303;  // ONE_MINUS_SRC_ALPHA
};

// One program of an Iris/OptiFine pack with its #includes resolved and its #if branches chosen, as
// the pack's preprocessor leaves it. `vertexFile` is empty for a full-screen program (setup,
// begin, deferred*, composite*, final): Iris draws those over the whole screen with its own vertex
// shader, `irisFullscreenVertexSource`.
struct IrisProgram {
    std::string name;          // "gbuffers_terrain", "shadow", "composite2", "final"
    std::string vertexFile;    // path inside the pack, "" when the program has no vertex stage
    std::string fragmentFile;
    std::string vertexSource;    // preprocessed; without the declarations irisProgramSource adds
    std::string fragmentSource;
    bool shadow = false;     // drawn into the shadow map (the shadow* programs)
    bool fullscreen = false;
    bool compute = false;    // a compute program (shadowcomp): needs OpenGL 4.3
    bool enabled = true;     // shaders.properties' program.<name>.enabled=false for this world
    // The geometry a non-chunk gbuffer is drawn with: the standard Iris vertex stream
    // (at_pos/at_uv/at_color/at_normal/at_light), not the game's packed chunk stream. The chunks
    // (gbuffers_terrain*, gbuffers_water) and the shadow programs read the chunk stream.
    bool sprite = false;
    // The program's own `//sRGB` line, read from the file the pack ships (the preprocessor turns
    // comments into spaces, so it is gone from the sources above): the buffer this program writes is
    // sRGB (Iris creates it as SRGB8_ALPHA8), so GL encodes what it writes and decodes what is
    // sampled from it.
    bool srgb = false;
    // The colortex each fragment output writes, from the program's /* DRAWBUFFERS:012 */ comment.
    std::vector<int> drawBuffers;
    // shaders.properties' blend.<name>[.<buffer>]=on/off: whether that output is blended. Key -1 is
    // the whole program (blend.gbuffers_water=on), otherwise the colortex index. A program with no
    // entry uses the renderer's default (on for water, clouds and the other translucent stages).
    std::map<int, bool> blend;
    // blend.<name>[.<buffer>]=<srcRGB> <dstRGB> [<srcA> <dstA>]: the actual GL blend factors
    // (SEUS writes ONE ZERO ONE ZERO for overwrite, ONE ONE ONE ONE for additive weather).
    std::map<int, IrisBlendFactors> blendFactors;
    // alphaTest.<name>=(off|<0..1>): the alpha below which a fragment is thrown away, as the pack's
    // shaders test it. 0.1 is the game's cutout threshold.
    float alphaTest = 0.1f;
    bool alphaTestOff = false;
    std::vector<std::string> errors;  // what the preprocessor reported, as "file:line: ..."
};

// A compute program (<name>.csh, or <name>_a.csh and on): run just before the pass `base`. `source` is whole GLSL 4.30.
struct IrisCompute {
    std::string name, base, source;
};

struct IrisTexture {
    std::string stage;    // "", "gbuffers", "deferred", "composite", "shadow", ...
    std::string sampler;  // "noise", "gaux4", "colortex3", ...
    Image image;          // a PNG, decoded
    // Or one of these. A picture of the game's own ("minecraft:textures/..."; "dynamic/lightmap_1" is the light map):
    std::string resource;
    // ... or raw numbers ("file.bin TEXTURE_3D R8 64 64 64 RED UNSIGNED_BYTE"), which an "image." line also makes (all zero: nothing writes it).
    std::vector<unsigned char> raw;
    std::string internalFormat, pixelFormat, pixelType;
    int width = 0, height = 0, depth = 0;  // depth 0: a flat picture
    // An "image." line as it is written (the fields above are then one blank texel, for renderers that cannot write images).
    std::string imageName, imageFormat;
    int imageWidth = 0, imageHeight = 0, imageDepth = 0;
    bool imageClear = false, imageRelative = false;
    float imageScaleX = 1.0f, imageScaleY = 1.0f;
};

// The lines of shaders.properties this renderer acts on: which programs run, which outputs blend,
// the alpha test of each, the geometry switches (sun, moon, clouds, rain, beacon), the pack's own
// constants, and the sizes it asks its buffers to be. (The pack's options, screen layout and
// profile lines are its own settings UI and are not needed to draw.)
//
// A number in size.buffer.<name> is the buffer's size as a fraction of the window's; "WxH" is an
// absolute size.
// bufferObject.<index>=<bytes> [<relative> <scaleX> <scaleY>]
struct IrisStorageBuffer {
    std::size_t size = 0;
    bool relative = false;
    float scaleX = 1.0f, scaleY = 1.0f;
};

struct IrisBufferSize {
    bool absolute = false;
    int width = 0;
    int height = 0;
    float scale = 1.0f;
};

struct IrisProperties {
    struct AlphaTest {
        float value = 0.1f;
        bool off = false;
    };
    // A const the pack declares (const.int.name=1, const.float.name=0.5, const.bool.name=true): a
    // program reads it as a uniform of that type.
    struct Constant {
        bool integer = false;
        double value = 0.0;
    };
    std::map<std::string, bool> enabled;               // program.<name>.enabled=...
    std::map<std::string, std::map<int, bool>> blend;  // blend.<name>[.<buffer>]=on|off (-1: all)
    std::map<std::string, std::map<int, IrisBlendFactors>> blendFactors;  // the factors of that blend line
    std::map<std::string, std::map<int, bool>> flips;  // flip.<name>.<buffer>=on|off (also *_pre stages)
    std::map<std::string, AlphaTest> alphaTest;        // alphaTest.<name>=off|0..1
    std::map<std::string, bool> switches;              // sun/moon/clouds/rain/beacon/stars=on|off
    std::map<std::string, Constant> constants;         // const.<type>.<name>=<value>
    std::map<std::string, IrisBufferSize> sizes;       // size.buffer.<name>=<scale>|WxH
    std::map<int, IrisStorageBuffer> buffers;          // bufferObject.<index>
    std::map<std::string, std::string> conditions;     // program.<name>.enabled=<options with && || !>
};

[[nodiscard]] IrisProperties readIrisProperties(const ShaderPacks& packs, const ShaderPackInfo& pack);

// Every program the pack has, in the order Iris runs them: setup, begin, the shadow programs, the
// gbuffers, the deferred ones, the composite ones and final. Both layouts are read: the current
// one (shaders/program/<name>.glsl, each file holding its stages under VERTEX_SHADER and
// FRAGMENT_SHADER) and the older one (shaders/<name>.vsh and .fsh).
[[nodiscard]] std::vector<IrisProgram> readIrisPrograms(const ShaderPacks& packs, const ShaderPackInfo& pack);

// Custom textures declared in shaders/shaders.properties (texture.<sampler> or texture.<stage>.<sampler>).
// A properties file of the pack's shaders folder with its #if/#ifdef sections resolved against the pack's options.
[[nodiscard]] std::optional<std::string> preprocessedProperties(const ShaderPacks& packs, const ShaderPackInfo& pack, const char* file);
// The .csh programs of the pack's Overworld.
[[nodiscard]] std::vector<IrisCompute> readIrisComputes(const ShaderPacks& packs, const ShaderPackInfo& pack);
[[nodiscard]] std::vector<IrisTexture> readIrisTextures(const ShaderPacks& packs, const ShaderPackInfo& pack);

// The source to hand to the compiler for one stage of a program: Iris's declarations of the
// attributes, uniforms and samplers a pack uses without declaring them, the shims for the
// fixed-function names old packs write (gl_Vertex, ftransform, texture2D, ...), then the pack.
// `sprite` selects the standard Iris vertex stream (at_pos/at_uv/at_color/at_normal/at_light)
// instead of the game's packed chunk stream: the clouds, weather and every non-chunk gbuffer.
[[nodiscard]] std::string irisProgramSource(const IrisProgram& program, bool vertex, bool sprite = false, bool lod = false);

// The vertex shader Iris gives a full-screen program: the quad covering the screen, with the
// texture coordinates and flat values (`upVec`, `sunVec`, ...) the pack's fragment shader reads.
// Built per program: the interpolation qualifiers must match the fragment's own declarations.
[[nodiscard]] std::string irisFullscreenVertexSource(const std::string& fragmentSource);

}  // namespace falcon
