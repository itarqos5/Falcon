// The Vulkan shader twins (src/vulkan/shaders/, compiled into spirv_data.cpp): every program the game has must be there, with the uniforms, samplers and vertex inputs the GLSL 330
// shader of the game declares, and with the two stages' uniform blocks laid out alike. No graphics card is needed: the SPIR-V is only read.
#include "../src/vulkan/glsl_compiler.hpp"
#include "../src/vulkan/shader_registry.hpp"
#include "../src/vulkan/spirv_data.hpp"
#include "../src/vulkan/spirv_reflect.hpp"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
#define CHECK(expr)                                                                      \
    do {                                                                                 \
        if (!(expr)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures;                                                                \
        }                                                                                \
    } while (false)

using falcon::vulkan::SpirvBlob;
using falcon::vulkan::SpirvInfo;

struct Sampler {
    const char* name;
    int kind;
    std::uint32_t binding;
};
struct Input {
    std::uint32_t location;
    std::uint32_t components;
};
struct Expected {
    const char* program;
    std::vector<const char*> uniforms;
    std::vector<Sampler> samplers;
    std::vector<Input> inputs;
};

const SpirvBlob* find(const std::string& name) {
    for (std::size_t i = 0; i < falcon::vulkan::kSpirvBlobCount; ++i) {
        if (name == falcon::vulkan::kSpirvBlobs[i].name) return &falcon::vulkan::kSpirvBlobs[i];
    }
    return nullptr;
}

// The programs of the game, as their GLSL 330 shaders declare them (kinds: 0 2D, 1 2D array, 2 3D, 3 cube).
const std::vector<Expected>& programs() {
    static const std::vector<Expected> list = {
        {"gui", {"uProjection", "uCutoff"}, {{"uTexture", 0, 0}}, {{0, 2}, {1, 2}, {2, 4}}},
        {"sky", {"uForward", "uRight", "uUp", "uTan", "uHorizon", "uZenith", "uSunDir", "uAngle", "uStars", "uGlow", "uMoon"}, {{"uCelestial", 0, 0}}, {}},
        {"lines", {"uViewProj"}, {}, {{0, 3}, {1, 4}}},
        {"lod", {"uViewProj", "uOffset", "uCell", "uFogColor", "uFogRange", "uEnvFog", "uHoleOrigin", "uHoleRadius2", "uTileFade", "uGrain"}, {{"uTex", 1, 0}, {"uLightmap", 0, 2}}, {{0, 4}, {1, 4}, {2, 4}}},
        {"cracks", {"uViewProj"}, {{"uTex", 0, 0}}, {{0, 3}, {1, 2}}},
        {"world",
         {"uViewProj", "uOffset", "uInstanced", "uFogColor", "uFogRange", "uEnvFog", "uAlphaCut", "uGamma", "uHeldOrigin", "uHeldOn", "uFade",
          "uEndTime", "uEndPortalLayer", "uEndGatewayLayer"},
         {{"uTex", 1, 0}, {"uHeldLight", 2, 1}, {"uLightmap", 0, 2}, {"uEndSky", 0, 3}, {"uEndPortal", 0, 4}},
         {{0, 4}, {1, 2}, {2, 4}, {3, 4}, {4, 4}, {5, 1}}},
        {"entity", {"uProj", "uLight", "uTint", "uHurt", "uFogColor", "uFogRange", "uEnvFog"}, {{"uSkin", 0, 0}}, {{0, 3}, {1, 2}, {2, 1}}},
        {"arm", {"uProj", "uLight", "uFogColor", "uFogRange", "uEnvFog"}, {{"uSkin", 0, 0}}, {{0, 3}, {1, 2}, {2, 1}}},
        {"panorama", {"uProjection", "uView"}, {{"uSky", 3, 0}}, {{0, 3}}},
        {"blur", {"uInSize", "uBlurDir", "uRadius"}, {{"uInput", 0, 0}}, {}},
        {"sprite",
         {"uViewProj", "uFogColor", "uFogRange", "uFullbright"},
         {{"uPicture", 0, 0}, {"uPictures", 1, 1}, {"uLightmap", 0, 2}},
         {{0, 3}, {1, 2}, {2, 4}, {3, 2}}},
    };
    return list;
}

void testProgram(const Expected& e) {
    const SpirvBlob* vs = find(std::string(e.program) + ".vert");
    const SpirvBlob* fs = find(std::string(e.program) + ".frag");
    CHECK(vs != nullptr && fs != nullptr);
    if (vs == nullptr || fs == nullptr) return;
    SpirvInfo v, f;
    std::string error;
    CHECK(falcon::vulkan::reflectSpirv(vs->words, vs->wordCount, v, error));
    CHECK(falcon::vulkan::reflectSpirv(fs->words, fs->wordCount, f, error));

    // The block: the members of the two stages together (a stage that does not use the block may leave it out), at the same places where both have a member.
    std::map<std::string, std::uint32_t> offsets;
    for (const auto* info : {&v, &f}) {
        for (const SpirvInfo::Member& m : info->block) {
            const auto it = offsets.find(m.name);
            if (it != offsets.end()) CHECK(it->second == m.offset);
            offsets[m.name] = m.offset;
        }
    }
    std::set<std::string> want(e.uniforms.begin(), e.uniforms.end()), have;
    for (const auto& [name, offset] : offsets) have.insert(name);
    if (want != have) {
        std::string missing, extra;
        for (const auto& n : want) if (!have.count(n)) missing += n + " ";
        for (const auto& n : have) if (!want.count(n)) extra += n + " ";
        std::fprintf(stderr, "  %s: missing [%s] extra [%s]\n", e.program, missing.c_str(), extra.c_str());
    }
    CHECK(want == have);
    CHECK(v.blockSize <= 1024u && f.blockSize <= 1024u);

    // The samplers are the fragment shader's, at the bindings the program's texture units are mapped through.
    CHECK(f.samplers.size() == e.samplers.size());
    for (const Sampler& s : e.samplers) {
        bool found = false;
        for (const SpirvInfo::Sampler& g : f.samplers) {
            if (s.name == g.name) {
                found = true;
                CHECK(g.kind == s.kind && g.binding == s.binding);
            }
        }
        CHECK(found);
    }
    CHECK(v.samplers.empty());

    // The vertex inputs: the locations and sizes the vertex arrays of the renderers set up.
    CHECK(v.inputs.size() == e.inputs.size());
    for (const Input& in : e.inputs) {
        bool found = false;
        for (const SpirvInfo::Input& g : v.inputs) {
            if (g.location == in.location) {
                found = true;
                CHECK(g.components == in.components);
            }
        }
        CHECK(found);
    }
}

// std140 puts a float in the room a vec3 leaves, which is what lets the world's uniforms stay small, and the world shader's block is the one the CPU side fills in by name.
// The post-processing programs (src/gfx/post_process.cpp) share one full-screen vertex twin and each have their own fragment twin.
void testPostProcessPrograms() {
    const SpirvBlob* vs = find("postfx_fullscreen.vert");
    CHECK(vs != nullptr);
    SpirvInfo v;
    std::string error;
    if (vs != nullptr) {
        CHECK(falcon::vulkan::reflectSpirv(vs->words, vs->wordCount, v, error));
        CHECK(v.samplers.empty());
        CHECK(v.inputs.empty());
    }
    struct PostProcessExpected {
        const char* fragment;
        std::vector<const char*> uniforms;
        std::vector<Sampler> samplers;
    };
    static const std::vector<PostProcessExpected> list = {
        {"postfx_upscale.frag",
         {"uSourceSize", "uHistoryValid", "uHistoryBlend", "uHistoryTransform", "uDepthValid", "uReprojection", "uJitter", "uDepthLinear",
          "uReprojectionValid"},
         {{"uSource", 0, 0}, {"uHistory", 0, 1}, {"uPrevDepth", 0, 2}, {"uCurDepth", 0, 3}}},
        {"postfx_rcas.frag", {"uTargetSize", "uSharpness"}, {{"uSource", 0, 0}}},
        {"postfx_copy.frag", {}, {{"uSource", 0, 0}}},
        {"postfx_framegen.frag",
         {"uDepthValid", "uAlpha", "uUseReproj", "uHistoryTransform", "uFrameSize", "uReprojection", "uJitter", "uDepthLinear",
          "uReprojectionValid"},
         {{"uCur", 0, 0}, {"uPrev", 0, 1}, {"uPrevDepth", 0, 2}, {"uCurDepth", 0, 3}}},
    };
    for (const PostProcessExpected& e : list) {
        const SpirvBlob* fs = find(e.fragment);
        CHECK(fs != nullptr);
        if (fs == nullptr) continue;
        SpirvInfo f;
        CHECK(falcon::vulkan::reflectSpirv(fs->words, fs->wordCount, f, error));
        std::set<std::string> want(e.uniforms.begin(), e.uniforms.end()), have;
        for (const SpirvInfo::Member& m : f.block) have.insert(m.name);
        CHECK(want == have);
        CHECK(f.blockSize <= 1024u);
        CHECK(f.samplers.size() == e.samplers.size());
        for (const Sampler& s : e.samplers) {
            bool found = false;
            for (const SpirvInfo::Sampler& g : f.samplers) {
                if (s.name == g.name) {
                    found = true;
                    CHECK(g.kind == s.kind && g.binding == s.binding);
                }
            }
            CHECK(found);
        }
    }
}

void testWorldBlockLayout() {
    SpirvInfo v;
    std::string error;
    const SpirvBlob* vs = find("world.vert");
    CHECK(vs != nullptr && falcon::vulkan::reflectSpirv(vs->words, vs->wordCount, v, error));
    std::map<std::string, std::uint32_t> at;
    for (const SpirvInfo::Member& m : v.block) at[m.name] = m.offset;
    CHECK(at["uViewProj"] == 0 && at["uOffset"] == 64 && at["uInstanced"] == 76);
    CHECK(at["uHeldOn"] == at["uHeldOrigin"] + 12);
}

void testTwinsAreFound() {
    std::uint32_t spec = 0;
    std::string why;
    CHECK(falcon::vulkan::findTwin(true, "// vk: gui.vert\n#version 330 core\n", spec, why) == find("gui.vert") && spec == 0);
    CHECK(falcon::vulkan::findTwin(false, "// vk: gui.frag\n#version 330 core\n", spec, why) == find("gui.frag"));
    CHECK(falcon::vulkan::findTwin(true, "#version 330 core\n#define LIGHT_LUT\n#define FLAT_NORMAL\n// vk: world.vert\n", spec, why) == find("world.vert") &&
          spec == (falcon::vulkan::kSpecLightLut | falcon::vulkan::kSpecFlatNormal));
    CHECK(falcon::vulkan::findTwin(true, "#version 330 core\n// vk: world.vert\n", spec, why) == find("world.vert") && spec == 0);
    CHECK(falcon::vulkan::findTwin(true, "#version 330 core\nvoid main() {}\n", spec, why) == nullptr && !why.empty());  // no tag
    CHECK(falcon::vulkan::findTwin(false, "// vk: gui.vert\n", spec, why) == nullptr);                                  // a vertex twin asked for as a fragment shader
    CHECK(falcon::vulkan::findTwin(true, "// vk: nonsense.vert\n", spec, why) == nullptr);
    CHECK(falcon::vulkan::findTwin(true, "// vk: postfx_fullscreen.vert\n#version 330 core\n", spec, why) == find("postfx_fullscreen.vert"));
    CHECK(falcon::vulkan::findTwin(false, "// vk: postfx_upscale.frag\n#version 330 core\n", spec, why) == find("postfx_upscale.frag"));
}

// The shader-pack path compiles GLSL 330 while the game runs. The compiler's output is ordinary SPIR-V: its nested uniform block members are flattened to the names
// the pack's passes look up, a sampler2DShadow is marked for depth comparison, and the fragment output array covers every draw-buffer slot a pass may write.
void testRuntimeGlslCompiler() {
    const char* vertexSource = R"GLSL(#version 330 core
layout(location = 0) in vec3 at_pos;
uniform mat4 modelViewMatrix;
out vec3 vPos;
void main() {
    vPos = at_pos;
    gl_Position = modelViewMatrix * vec4(at_pos, 1.0);
}
)GLSL";
    const char* fragmentSource = R"GLSL(#version 330 core
struct Fog {
    vec4 color;
    float start;
    float end;
};
uniform Fog irisFog;
uniform float frameTimeCounter;
uniform sampler2D colortex0;
uniform sampler2DShadow shadowtex0;
in vec3 vPos;
layout(location = 0) out vec4 irisFragData[8];
void main() {
    irisFragData[0] = texture(colortex0, vPos.xy) * irisFog.color;
    irisFragData[1] = vec4(irisFog.start, irisFog.end, frameTimeCounter, 1.0);
    irisFragData[2] = vec4(texture(shadowtex0, vec3(vPos.xy, 0.5)));
}
)GLSL";
    falcon::vulkan::GlslProgramResult compiled;
    std::string error;
    CHECK(falcon::vulkan::compileGlslProgram(vertexSource, fragmentSource, {}, compiled, error));
    CHECK(!compiled.vertex.empty() && !compiled.fragment.empty());
    if (compiled.vertex.empty() || compiled.fragment.empty()) {
        std::fprintf(stderr, "  runtime compile log: %s\n", compiled.log.c_str());
        return;
    }

    SpirvInfo v, f;
    CHECK(falcon::vulkan::reflectSpirv(compiled.vertex.data(), compiled.vertex.size(), v, error));
    CHECK(falcon::vulkan::reflectSpirv(compiled.fragment.data(), compiled.fragment.size(), f, error));
    std::map<std::string, std::uint32_t> offsets;
    for (const auto* info : {&v, &f}) {
        for (const SpirvInfo::Member& m : info->block) offsets[m.name] = m.offset;
    }
    CHECK(offsets.count("modelViewMatrix") != 0);
    CHECK(offsets.count("frameTimeCounter") != 0);
    CHECK(offsets.count("irisFog.color") != 0);
    CHECK(offsets.count("irisFog.start") != 0);
    CHECK(offsets.count("irisFog.end") != 0);
    if (offsets.count("irisFog.color") != 0 && offsets.count("irisFog.start") != 0) CHECK(offsets["irisFog.start"] == offsets["irisFog.color"] + 16);
    CHECK(v.blockSize <= 4096u && f.blockSize <= 4096u);
    CHECK(v.inputs.size() == 1 && v.inputs[0].location == 0 && v.inputs[0].components == 3);
    CHECK(v.samplers.empty());

    bool plainFound = false, shadowFound = false;
    for (const SpirvInfo::Sampler& s : f.samplers) {
        if (s.name == "colortex0") {
            plainFound = true;
            CHECK(s.kind == 0 && s.binding < 32u && !s.shadow);
        } else if (s.name == "shadowtex0") {
            shadowFound = true;
            CHECK(s.kind == 0 && s.binding < 32u && s.shadow);
        }
    }
    CHECK(plainFound && shadowFound);
    CHECK(f.outputLocations >= 8u);

    falcon::vulkan::GlslProgramResult broken;
    std::string brokenError;
    CHECK(!falcon::vulkan::compileGlslProgram("#version 330 core\nvoid main() { this is not glsl; }\n", fragmentSource, {}, broken, brokenError));
    CHECK(!broken.log.empty());
}

}  // namespace

int main() {
    std::printf("vulkan shader tests\n");
    CHECK(falcon::vulkan::kSpirvBlobCount == 2 * programs().size() + 5);  // + the 4 postfx fragment twins and their shared vertex twin
    for (const Expected& e : programs()) testProgram(e);
    testPostProcessPrograms();
    testWorldBlockLayout();
    testTwinsAreFound();
    testRuntimeGlslCompiler();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all vulkan shader tests passed\n");
    return 0;
}
