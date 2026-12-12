#pragma once

#include "falcon/shaderpacks/shader_packs.hpp"

#include <map>
#include <string>
#include <vector>

namespace falcon {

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
    // The colortex each fragment output writes, from the program's /* DRAWBUFFERS:012 */ comment.
    std::vector<int> drawBuffers;
    // shaders.properties' blend.<name>[.<buffer>]=on/off: whether that output is blended. Key -1 is
    // the whole program (blend.gbuffers_water=on), otherwise the colortex index. A program with no
    // entry uses the renderer's default (on for water, clouds and the other translucent stages).
    std::map<int, bool> blend;
    // alphaTest.<name>=(off|<0..1>): the alpha below which a fragment is thrown away, as the pack's
    // shaders test it. 0.1 is the game's cutout threshold.
    float alphaTest = 0.1f;
    bool alphaTestOff = false;
    std::vector<std::string> errors;  // what the preprocessor reported, as "file:line: ..."
};

struct IrisTexture {
    std::string stage;    // "", "gbuffers", "deferred", "composite", "shadow", ...
    std::string sampler;  // "noise", "gaux4", "colortex3", ...
    Image image;
};

// Every program the pack has, in the order Iris runs them: setup, begin, the shadow programs, the
// gbuffers, the deferred ones, the composite ones and final. Both layouts are read: the current
// one (shaders/program/<name>.glsl, each file holding its stages under VERTEX_SHADER and
// FRAGMENT_SHADER) and the older one (shaders/<name>.vsh and .fsh).
[[nodiscard]] std::vector<IrisProgram> readIrisPrograms(const ShaderPacks& packs, const ShaderPackInfo& pack);

// Custom textures declared in shaders/shaders.properties (texture.<sampler> or texture.<stage>.<sampler>).
[[nodiscard]] std::vector<IrisTexture> readIrisTextures(const ShaderPacks& packs, const ShaderPackInfo& pack);

// The source to hand to the compiler for one stage of a program: Iris's declarations of the
// attributes, uniforms and samplers a pack uses without declaring them, the shims for the
// fixed-function names old packs write (gl_Vertex, ftransform, texture2D, ...), then the pack.
// `sprite` selects the standard Iris vertex stream (at_pos/at_uv/at_color/at_normal/at_light)
// instead of the game's packed chunk stream: the clouds, weather and every non-chunk gbuffer.
[[nodiscard]] std::string irisProgramSource(const IrisProgram& program, bool vertex, bool sprite = false);

// The vertex shader Iris gives a full-screen program: the quad covering the screen, with the
// texture coordinates and flat values (`upVec`, `sunVec`, ...) the pack's fragment shader reads.
// Built per program: the interpolation qualifiers must match the fragment's own declarations.
[[nodiscard]] std::string irisFullscreenVertexSource(const std::string& fragmentSource);

}  // namespace falcon
