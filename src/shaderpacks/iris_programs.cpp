#include "falcon/util/game_version.hpp"
#include "falcon/shaderpacks/iris_programs.hpp"

#include "falcon/gfx/glsl_preprocessor.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <cstring>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>

namespace falcon {
namespace {

struct ProgramSpec {
    std::string name;
    bool shadow = false;
    bool fullscreen = false;
    bool compute = false;
    bool csh = false;  // read from a .csh file
};

std::vector<ProgramSpec> allPrograms() {
    std::vector<ProgramSpec> programs;
    programs.push_back({"setup", false, true});
    programs.push_back({"begin", false, true});
    programs.push_back({"prepare", false, true});
    for (int i = 1; i <= 24; ++i) programs.push_back({"prepare" + std::to_string(i), false, true});
    for (const char* name : {"shadow", "shadow_solid", "shadow_cutout", "shadow_water", "shadow_entities",
                             "shadow_block", "shadow_lightning", "shadow_glint"}) {
        programs.push_back({name, true, false});
    }
    for (int i = 0; i <= 24; ++i) {
        programs.push_back({i == 0 ? "shadowcomp" : "shadowcomp" + std::to_string(i), true, true, true});
    }
    for (const char* name : {"gbuffers_basic", "gbuffers_line", "gbuffers_textured", "gbuffers_textured_lit",
                             "gbuffers_skybasic", "gbuffers_skytextured", "gbuffers_clouds", "gbuffers_terrain",
                             "gbuffers_terrain_solid", "gbuffers_water", "gbuffers_entities",
                             "gbuffers_entities_glowing", "gbuffers_block", "gbuffers_beaconbeam",
                             "gbuffers_spidereyes", "gbuffers_armor_glint", "gbuffers_hand", "gbuffers_hand_water",
                             "gbuffers_weather", "gbuffers_damagedblock", "gbuffers_lightning"}) {
        programs.push_back({name, false, false});
    }
    programs.push_back({"deferred", false, true});
    for (int i = 1; i <= 24; ++i) programs.push_back({"deferred" + std::to_string(i), false, true});
    programs.push_back({"composite", false, true});
    for (int i = 1; i <= 127; ++i) programs.push_back({"composite" + std::to_string(i), false, true});
    programs.push_back({"final", false, true});
    return programs;
}

std::string upperCase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

// "composite12" is COMPOSITE12, and also COMPOSITE: packs write either, and Iris defines both.
std::string withoutNumber(const std::string& name) {
    std::size_t end = name.size();
    while (end > 0 && std::isdigit(static_cast<unsigned char>(name[end - 1])) != 0) --end;
    return name.substr(0, end);
}

// The macros Iris has already defined when a program is compiled: the game's version, Iris's own,
// the dimension's, the program's name, and which stage is being read.
std::map<std::string, std::string> environment(const ProgramSpec& spec, bool vertex) {
    std::map<std::string, std::string> macros;
    macros["MC_VERSION"] = activeGameVersionName() == "26.3" ? "260300" : "260400";  // (as Iris numbers the game's versions)
    macros["MC_GL_VERSION"] = "330";
    macros["MC_GLSL_VERSION"] = "330";
    macros["IS_IRIS"] = "1";
    macros["IRIS_VERSION"] = "11105";
    macros["IRIS_VERSION_MAJOR"] = "1";
    macros["IRIS_VERSION_MINOR"] = "11";
    macros["IRIS_VERSION_PATCH"] = "5";
    macros["OVERWORLD"] = "1";
    static const std::pair<const char*, const char*> kStages[] = {
        {"MC_RENDER_STAGE_NONE", "0"},
        {"MC_RENDER_STAGE_SKY", "1"},
        {"MC_RENDER_STAGE_SUN", "2"},
        {"MC_RENDER_STAGE_MOON", "3"},
        {"MC_RENDER_STAGE_STARS", "4"},
        {"MC_RENDER_STAGE_VOID", "5"},
        {"MC_RENDER_STAGE_TERRAIN_SOLID", "6"},
        {"MC_RENDER_STAGE_TERRAIN_CUTOUT_MIPPED", "7"},
        {"MC_RENDER_STAGE_TERRAIN_CUTOUT", "8"},
        {"MC_RENDER_STAGE_ENTITIES", "9"},
        {"MC_RENDER_STAGE_BLOCK_ENTITIES", "10"},
        {"MC_RENDER_STAGE_DESTROY", "11"},
        {"MC_RENDER_STAGE_OUTLINE", "12"},
        {"MC_RENDER_STAGE_DEBUG", "13"},
        {"MC_RENDER_STAGE_HAND_SOLID", "14"},
        {"MC_RENDER_STAGE_TERRAIN_TRANSLUCENT", "15"},
        {"MC_RENDER_STAGE_TRIPWIRE", "16"},
        {"MC_RENDER_STAGE_PARTICLES", "17"},
        {"MC_RENDER_STAGE_CLOUDS", "18"},
        {"MC_RENDER_STAGE_RAIN_SNOW", "19"},
        {"MC_RENDER_STAGE_WORLD_BORDER", "20"},
        {"MC_RENDER_STAGE_HAND_TRANSLUCENT", "21"},
        {"MC_RENDER_STAGE_SUNSET", "22"},
        {"MC_RENDER_STAGE_CUSTOM_SKY", "23"},
    };
    for (const auto& [name, value] : kStages) macros[name] = value;
    macros["MC_HAND_DEPTH"] = "0.125";
    macros["MC_NORMAL_MAP"] = "1";  // (Iris always says so; without a resource pack's maps they are flat and dull)
    macros["MC_SPECULAR_MAP"] = "1";
    macros["MC_RENDER_QUALITY"] = "1.0";
    macros["MC_SHADOW_QUALITY"] = "1.0";
#ifdef _WIN32
    macros["MC_OS_WINDOWS"] = "1";
#elif defined(__APPLE__)
    macros["MC_OS_MAC"] = "1";
#else
    macros["MC_OS_LINUX"] = "1";
#endif
    const std::string name = upperCase(spec.name);
    macros[name] = "1";
    const std::string base = upperCase(withoutNumber(spec.name));
    if (base != name) macros[base] = "1";
    if (spec.shadow) macros["SHADOW"] = "1";
    if (spec.csh) {  // (no stage macro, as Iris: a pack's .csh defines CSH or CSH_A itself, and guards gl_FragCoord with FSH)
        macros["MC_GL_VERSION"] = macros["MC_GLSL_VERSION"] = "430";
    } else {
        macros[vertex ? "VERTEX_SHADER" : "FRAGMENT_SHADER"] = "1";
        // (the older spelling of the two: packs like BSL split their program files with #ifdef VSH / FSH)
        macros[vertex ? "VSH" : "FSH"] = "1";
    }
    return macros;
}

// Whether the preprocessed text has a main(): a function of that name, not merely a word with it
// in ("mainClouds").
bool hasMain(const std::string& source) {
    std::size_t pos = 0;
    while ((pos = source.find("main", pos)) != std::string::npos) {
        std::size_t after = pos + 4;
        while (after < source.size() && std::isspace(static_cast<unsigned char>(source[after])) != 0) ++after;
        if (after < source.size() && source[after] == '(') {
            std::size_t before = pos;
            while (before > 0 && std::isspace(static_cast<unsigned char>(source[before - 1])) != 0) --before;
            if (before >= 4 && source.compare(before - 4, 4, "void") == 0) return true;
        }
        pos += 4;
    }
    return false;
}

// The /* DRAWBUFFERS:012 */ (or /* RENDERTARGETS: 0,1 */) a program writes its outputs to.
// When conditional blocks override an earlier default, the last directive in the preprocessed
// source is the active one.
std::vector<int> drawBuffersOf(const std::string& text) {
    std::vector<int> last;
    std::size_t bestPos = 0;
    for (const char* key : {"DRAWBUFFERS:", "RENDERTARGETS:"}) {
        const std::size_t keyLen = std::char_traits<char>::length(key);
        const bool singleDigits = key[0] == 'D';
        std::size_t searchFrom = 0;
        while (true) {
            const std::size_t at = text.find(key, searchFrom);
            if (at == std::string::npos) break;
            std::vector<int> buffers;
            std::size_t pos = at + keyLen;
            while (pos < text.size() && text[pos] != '*' && text[pos] != '\n') {
                if (std::isdigit(static_cast<unsigned char>(text[pos])) != 0) {
                    if (singleDigits) {
                        buffers.push_back(text[pos] - '0');
                        ++pos;
                    } else {
                        int value = 0;
                        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos])) != 0) {
                            value = value * 10 + (text[pos] - '0');
                            if (value > 15) value = 15;
                            ++pos;
                        }
                        buffers.push_back(value);
                    }
                } else {
                    ++pos;
                }
            }
            if (!buffers.empty() && at >= bestPos) {
                bestPos = at;
                last = std::move(buffers);
            }
            searchFrom = pos;
        }
    }
    return last.empty() ? std::vector<int>{0} : last;
}

bool identStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool identChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The names the program declares itself at the top level: uniforms, stage inputs and outputs, and plain globals ("float aspectRatio =
// viewWidth / viewHeight;"), each with its type. Iris supplies a name only when the pack has not: a second declaration is a compile error.
std::map<std::string, std::string> declaredNames(const std::string& source) {
    static const std::set<std::string> kTypes = {"float", "int", "uint", "bool", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4", "uvec2",
                                                 "uvec3", "uvec4", "bvec2", "bvec3", "bvec4", "mat2", "mat3", "mat4", "mat3x4", "mat4x3",
                                                 "sampler1D", "sampler2D", "sampler3D", "samplerCube", "sampler2DShadow", "isampler2D",
                                                 "usampler2D", "isampler3D", "usampler3D", "sampler2DArray"};
    std::map<std::string, std::string> names;
    int braces = 0;
    int parens = 0;
    std::size_t i = 0;
    const auto skipSpace = [&source](std::size_t at) {
        while (at < source.size() && std::isspace(static_cast<unsigned char>(source[at])) != 0) ++at;
        return at;
    };
    while (i < source.size()) {
        const char c = source[i];
        braces += c == '{' ? 1 : (c == '}' && braces > 0 ? -1 : 0);
        parens += c == '(' ? 1 : (c == ')' && parens > 0 ? -1 : 0);
        if (!identStart(c)) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < source.size() && identChar(source[end])) ++end;
        const std::string type = source.substr(i, end - i);
        i = end;
        if (braces != 0 || parens != 0 || !kTypes.contains(type)) continue;
        // "type name [array] [= value] [, name ...];" (a '(' after the name is a function, not a variable)
        std::size_t at = skipSpace(i);
        while (at < source.size() && identStart(source[at])) {
            std::size_t nameEnd = at;
            while (nameEnd < source.size() && identChar(source[nameEnd])) ++nameEnd;
            const std::string name = source.substr(at, nameEnd - at);
            at = skipSpace(nameEnd);
            if (at < source.size() && source[at] == '(') break;
            names.emplace(name, type);
            int depth = 0;
            while (at < source.size() && (depth > 0 || (source[at] != ',' && source[at] != ';'))) {
                depth += source[at] == '(' || source[at] == '[' ? 1 : (source[at] == ')' || source[at] == ']' ? -1 : 0);
                ++at;
            }
            if (at >= source.size() || source[at] == ';') break;
            at = skipSpace(at + 1);
        }
        i = at;
    }
    return names;
}

bool mentions(const std::string& source, const std::string& name) {
    for (std::size_t at = source.find(name); at != std::string::npos; at = source.find(name, at + 1)) {
        if ((at == 0 || !identChar(source[at - 1])) && (at + name.size() >= source.size() || !identChar(source[at + name.size()]))) return true;
    }
    return false;
}

// Names a pack uses without writing them: the fixed-function words the environment turns into these.
bool usedByEnvironment(const std::string& body, const std::string& name) {
    if (name == "gbufferModelView") return mentions(body, "gl_NormalMatrix");
    if (name == "modelViewMatrix" || name == "projectionMatrix") {
        return mentions(body, "ftransform") || mentions(body, "gl_ModelViewMatrix") || mentions(body, "gl_ModelViewProjectionMatrix") ||
               mentions(body, "gl_ProjectionMatrix");
    }
    if (name == "chunkOffset") return mentions(body, "gl_Vertex") || mentions(body, "ftransform");
    return false;
}

struct Declaration {
    const char* name;
    const char* text;
};

const Declaration kUniforms[] = {
    {"gbufferModelView", "uniform mat4 gbufferModelView;"},
    {"gbufferModelViewInverse", "uniform mat4 gbufferModelViewInverse;"},
    {"gbufferProjection", "uniform mat4 gbufferProjection;"},
    {"gbufferProjectionInverse", "uniform mat4 gbufferProjectionInverse;"},
    {"gbufferPreviousModelView", "uniform mat4 gbufferPreviousModelView;"},
    {"gbufferPreviousProjection", "uniform mat4 gbufferPreviousProjection;"},
    {"shadowModelView", "uniform mat4 shadowModelView;"},
    {"shadowModelViewInverse", "uniform mat4 shadowModelViewInverse;"},
    {"shadowProjection", "uniform mat4 shadowProjection;"},
    {"shadowProjectionInverse", "uniform mat4 shadowProjectionInverse;"},
    {"modelViewMatrix", "uniform mat4 modelViewMatrix;"},
    {"modelViewMatrixInverse", "uniform mat4 modelViewMatrixInverse;"},
    {"projectionMatrix", "uniform mat4 projectionMatrix;"},
    {"projectionMatrixInverse", "uniform mat4 projectionMatrixInverse;"},
    {"textureMatrix", "uniform mat4 textureMatrix;"},
    {"entityColor", "uniform vec4 entityColor;"},
    {"cameraPosition", "uniform vec3 cameraPosition;"},
    {"previousCameraPosition", "uniform vec3 previousCameraPosition;"},
    {"chunkOffset", "uniform vec3 chunkOffset;"},
    {"shadowLightPosition", "uniform vec3 shadowLightPosition;"},
    {"sunPosition", "uniform vec3 sunPosition;"},
    {"moonPosition", "uniform vec3 moonPosition;"},
    {"upPosition", "uniform vec3 upPosition;"},
    {"fogColor", "uniform vec3 fogColor;"},
    {"skyColor", "uniform vec3 skyColor;"},
    {"eyeBrightness", "uniform ivec2 eyeBrightness;"},
    {"eyeBrightnessSmooth", "uniform ivec2 eyeBrightnessSmooth;"},
    {"frameTimeCounter", "uniform float frameTimeCounter;"},
    {"frameTime", "uniform float frameTime;"},
    {"sunAngle", "uniform float sunAngle;"},
    {"shadowAngle", "uniform float shadowAngle;"},
    {"rainStrength", "uniform float rainStrength;"},
    {"wetness", "uniform float wetness;"},
    {"thunderStrength", "uniform float thunderStrength;"},
    {"aspectRatio", "uniform float aspectRatio;"},
    {"viewWidth", "uniform float viewWidth;"},
    {"viewHeight", "uniform float viewHeight;"},
    {"near", "uniform float near;"},
    {"far", "uniform float far;"},
    {"alphaTestRef", "uniform float alphaTestRef;"},
    {"blindness", "uniform float blindness;"},
    {"nightVision", "uniform float nightVision;"},
    {"screenBrightness", "uniform float screenBrightness;"},
    {"darknessFactor", "uniform float darknessFactor;"},
    {"darknessLightFactor", "uniform float darknessLightFactor;"},
    {"centerDepthSmooth", "uniform float centerDepthSmooth;"},
    {"frameCounter", "uniform int frameCounter;"},
    {"isEyeInWater", "uniform int isEyeInWater;"},
    {"heldItemId", "uniform int heldItemId;"},
    {"heldItemId2", "uniform int heldItemId2;"},
    {"heldBlockLightValue", "uniform int heldBlockLightValue;"},
    {"heldBlockLightValue2", "uniform int heldBlockLightValue2;"},
    {"worldTime", "uniform int worldTime;"},
    {"worldDay", "uniform int worldDay;"},
    {"moonPhase", "uniform int moonPhase;"},
    {"entityId", "uniform int entityId;"},
    {"blockEntityId", "uniform int blockEntityId;"},
    {"currentRenderedItemId", "uniform int currentRenderedItemId;"},
    {"colortex0", "uniform sampler2D colortex0;"},
    {"colortex1", "uniform sampler2D colortex1;"},
    {"colortex2", "uniform sampler2D colortex2;"},
    {"colortex3", "uniform sampler2D colortex3;"},
    {"colortex4", "uniform sampler2D colortex4;"},
    {"colortex5", "uniform sampler2D colortex5;"},
    {"colortex6", "uniform sampler2D colortex6;"},
    {"colortex7", "uniform sampler2D colortex7;"},
    {"colortex8", "uniform sampler2D colortex8;"},
    {"colortex9", "uniform sampler2D colortex9;"},
    {"colortex10", "uniform sampler2D colortex10;"},
    {"colortex11", "uniform sampler2D colortex11;"},
    {"colortex12", "uniform sampler2D colortex12;"},
    {"colortex13", "uniform sampler2D colortex13;"},
    {"colortex14", "uniform sampler2D colortex14;"},
    {"colortex15", "uniform sampler2D colortex15;"},
    {"depthtex0", "uniform sampler2D depthtex0;"},
    {"depthtex1", "uniform sampler2D depthtex1;"},
    {"depthtex2", "uniform sampler2D depthtex2;"},
    {"shadowtex0", "uniform sampler2D shadowtex0;"},
    {"shadowtex1", "uniform sampler2D shadowtex1;"},
    {"shadowcolor0", "uniform sampler2D shadowcolor0;"},
    {"shadowcolor1", "uniform sampler2D shadowcolor1;"},
    {"noisetex", "uniform sampler2D noisetex;"},
    // (Not `texture`: a uniform of that name would shadow GLSL's own texture() function, which the
    // packs call. Iris/vanilla packs reach the block atlas by these two names.)
    {"textureAtlas", "uniform sampler2D textureAtlas;"},
    {"gtexture", "uniform sampler2D gtexture;"},
    {"lightmap", "uniform sampler2D lightmap;"},
    {"normals", "uniform sampler2D normals;"},
    {"specular", "uniform sampler2D specular;"},
    {"gaux1", "uniform sampler2D gaux1;"},
    {"gaux2", "uniform sampler2D gaux2;"},
    {"gaux3", "uniform sampler2D gaux3;"},
    {"gaux4", "uniform sampler2D gaux4;"},
    {"gcolor", "uniform sampler2D gcolor;"},
    {"gdepth", "uniform sampler2D gdepth;"},
    {"gnormal", "uniform sampler2D gnormal;"},
};

const char* const kIntroduce = R"GLSL(#version 330 core
// (what packs written for a newer GLSL use; a card without one of these only warns)
#extension GL_ARB_gpu_shader5 : enable
#extension GL_ARB_arrays_of_arrays : enable
#extension GL_ARB_shading_language_420pack : enable
#extension GL_ARB_shader_image_load_store : enable
#extension GL_ARB_shader_storage_buffer_object : enable

// ---- Falcon's Iris/OptiFine environment ----
// The shims for what GLSL 3.30 core took away from old shaders. The texture functions are the
// pack's own replaced by wrappers of another name, not by `texture` itself: a pack like BSL
// declares `uniform sampler2D texture;`, and that variable would hide the function of the name.
vec4 irisTexture2D(sampler2D s, vec2 c) { return texture(s, c); }
vec4 irisTexture2D(sampler2DShadow s, vec3 c) { return vec4(texture(s, c)); }
vec4 irisTexture3D(sampler3D s, vec3 c) { return texture(s, c); }
vec4 irisTextureCube(samplerCube s, vec3 c) { return texture(s, c); }
vec4 irisTexture2DProj(sampler2D s, vec3 c) { return textureProj(s, c); }
vec4 irisTexture2DProj(sampler2D s, vec4 c) { return textureProj(s, c); }
vec4 irisTexture2DLod(sampler2D s, vec2 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTexture2DLodARB(sampler2D s, vec2 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTexture2DGradARB(sampler2D s, vec2 c, vec2 dx, vec2 dy) { return textureGrad(s, c, dx, dy); }
vec4 irisTexture2DProjLodARB(sampler2D s, vec4 c, float lod) { return textureProjLod(s, c, lod); }
vec4 irisTexture2DProjGradARB(sampler2D s, vec4 c, vec2 dx, vec2 dy) { return textureProjGrad(s, c, dx, dy); }
vec4 irisTexture3DLodARB(sampler3D s, vec3 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTexture3DGradARB(sampler3D s, vec3 c, vec3 dx, vec3 dy) { return textureGrad(s, c, dx, dy); }
vec4 irisTextureCubeLodARB(samplerCube s, vec3 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTextureCubeGradARB(samplerCube s, vec3 c, vec3 dx, vec3 dy) { return textureGrad(s, c, dx, dy); }
vec4 irisShadow2D(sampler2DShadow s, vec3 c) { return vec4(texture(s, c)); }
vec4 irisShadow2D(sampler2D s, vec3 c) { return texture(s, c.xy); }
vec4 irisShadow2DProj(sampler2DShadow s, vec4 c) { return vec4(textureProj(s, c)); }
vec4 irisShadow2DProj(sampler2D s, vec4 c) { return textureProj(s, c); }
#define attribute in
#define texelFetch2D texelFetch
#define texelFetch3D texelFetch
#define textureSize2D textureSize
#define gl_FogFragCoord irisFogFragCoord
#define texture2D irisTexture2D
#define texture3D irisTexture3D
#define textureCube irisTextureCube
#define texture2DLod irisTexture2DLod
#define texture2DProj irisTexture2DProj
#define texture2DLodARB irisTexture2DLodARB
#define texture2DGradARB irisTexture2DGradARB
#define texture2DProjLodARB irisTexture2DProjLodARB
#define texture2DProjGradARB irisTexture2DProjGradARB
#define texture3DLodARB irisTexture3DLodARB
#define texture3DGradARB irisTexture3DGradARB
#define textureCubeLodARB irisTextureCubeLodARB
#define textureCubeGradARB irisTextureCubeGradARB
#define shadow2D(s, c) irisShadow2D(s, c)
#define shadow2DProj(s, c) irisShadow2DProj(s, c)

// What renderStage is: the game's own list, which packs compare against by name.
#define MC_RENDER_STAGE_NONE 0
#define MC_RENDER_STAGE_SKY 1
#define MC_RENDER_STAGE_SUN 2
#define MC_RENDER_STAGE_MOON 3
#define MC_RENDER_STAGE_STARS 4
#define MC_RENDER_STAGE_VOID 5
#define MC_RENDER_STAGE_TERRAIN_SOLID 6
#define MC_RENDER_STAGE_TERRAIN_CUTOUT_MIPPED 7
#define MC_RENDER_STAGE_TERRAIN_CUTOUT 8
#define MC_RENDER_STAGE_ENTITIES 9
#define MC_RENDER_STAGE_BLOCK_ENTITIES 10
#define MC_RENDER_STAGE_DESTROY 11
#define MC_RENDER_STAGE_OUTLINE 12
#define MC_RENDER_STAGE_DEBUG 13
#define MC_RENDER_STAGE_HAND_SOLID 14
#define MC_RENDER_STAGE_TERRAIN_TRANSLUCENT 15
#define MC_RENDER_STAGE_TRIPWIRE 16
#define MC_RENDER_STAGE_PARTICLES 17
#define MC_RENDER_STAGE_CLOUDS 18
#define MC_RENDER_STAGE_RAIN_SNOW 19
#define MC_RENDER_STAGE_WORLD_BORDER 20
#define MC_RENDER_STAGE_HAND_TRANSLUCENT 21
#define MC_RENDER_STAGE_SUNSET 22
#define MC_RENDER_STAGE_CUSTOM_SKY 23

// gl_Fog of the fixed pipeline: a struct a pack reads start/end/scale/density from.
struct IrisFogParameters {
    vec4 color;
    float start;
    float end;
    float scale;
    float density;
};
uniform IrisFogParameters irisFog;
#define gl_Fog irisFog

// The formats a pack names in its colortex and shadowcolor declarations.
#define R8 33321
#define RG8 33323
#define RGB8 32849
#define RGBA8 32856
#define R16 33322
#define RG16 33324
#define RGB16 32852
#define RGBA16 32859
#define R16F 33325
#define RG16F 33327
#define RGB16F 34843
#define RGBA16F 34842
#define R32F 33326
#define RG32F 33328
#define RGB32F 34837
#define RGBA32F 34836
#define R8_SNORM 36756
#define RG8_SNORM 36757
#define RGB8_SNORM 36758
#define RGBA8_SNORM 36759
#define R16_SNORM 36760
#define RG16_SNORM 36761
#define RGB16_SNORM 36762
#define RGBA16_SNORM 36763
#define RGB10_A2 32857
#define R11F_G11F_B10F 35898
#define RGB565 36194
#define RGBA32UI 36220
#define RGBA16UI 36214
#define RGBA8UI 36220
#define RGBA32I 36226
#define RGBA16I 36232
#define RGBA8I 36238

)GLSL";

// The world's own vertex stream, as the game's mesher makes it: positions in 1/1024 of a block
// inside the section, the texture layer, the per-face tint and shade, the two light levels and
// the face the quad lies square to (see MeshVertex). The fixed-function names a pack writes are
// built from those in the vertex shader, so a pack runs over the game's own chunks.
const char* const kVertexDeclarations = R"GLSL(
#define varying out
// The game's vertex stream, at the locations its own layout uses: the position inside the section
// (1/1024 of a block), the texture coordinates (likewise), the tint and shade, the light levels.
layout(location = 0) in vec4 falconPosition;
layout(location = 1) in vec2 falconUv;
layout(location = 2) in vec4 falconColor;
layout(location = 3) in vec2 falconLight;
layout(location = 5) in float falconFace;   // 1 + the face, as the light attribute's third byte
layout(location = 6) in float falconMat;    // 1 for a quad of a block model, 2..5 for a cube face's corner (MeshVertex::unused1)
layout(location = 7) in float falconBlockId;  // the block's mc_Entity id, from block.properties

// gl_TextureMatrix is an array of four in the fixed pipeline: the atlas is already in the
// coordinates the quads carry, so each of them is the identity.
const mat4 irisTextureMatrices[4] = mat4[4](mat4(1.0), mat4(1.0), mat4(1.0), mat4(1.0));

// Layers are laid out in a 32-wide grid of the block atlas (see IrisPipeline::ensureAtlas).
// Full-block faces carry section-local UVs in 0..16 blocks (for GL_REPEAT on a 2D texture array);
// wrap each quad back into 0..1 of its tile in the 2D atlas.
uniform float falconAtlasRows;
vec2 falconAtlasUv() {
    vec2 tile = vec2(mod(falconPosition.w, 32.0), floor(falconPosition.w * (1.0 / 32.0)));
    float rows = max(falconAtlasRows, 32.0);
    // A block model's quad (falconMat 1) covers at most one tile, turned or mirrored as the model says: taken as it is.
    if (falconMat > 0.5 && falconMat < 1.5) {
        vec2 own = clamp(falconUv * (1.0 / 1024.0), 0.0, 1.0);
        return vec2((own.x + tile.x) * (1.0 / 32.0), (own.y + tile.y) / rows);
    }
    vec2 uv = fract(falconUv * (1.0 / 1024.0));
    int corner = gl_VertexID & 3;
    if (uv.x == 0.0 && corner >= 2) uv.x = 1.0;
    if (uv.y == 0.0 && (corner == 1 || corner == 2)) uv.y = 1.0;
    return vec2((uv.x + tile.x) * (1.0 / 32.0),
                (uv.y + tile.y) / rows);
}
vec2 falconMidUv() {
    vec2 tile = vec2(mod(falconPosition.w, 32.0), floor(falconPosition.w * (1.0 / 32.0)));
    float rows = max(falconAtlasRows, 32.0);
    return vec2((tile.x + 0.5) * (1.0 / 32.0), (tile.y + 0.5) / rows);
}
vec3 falconFaceNormal() {
    int f = int(falconFace * 255.0 + 0.5) - 1;
    if (f < 0) return vec3(0.0, 1.0, 0.0);
    float s = (f & 1) == 0 ? 1.0 : -1.0;
    return f < 2 ? vec3(s, 0.0, 0.0) : (f < 4 ? vec3(0.0, s, 0.0) : vec3(0.0, 0.0, s));
}
vec4 falconFaceTangent() {
    int f = int(falconFace * 255.0 + 0.5) - 1;
    return (f >= 0 && f < 2) ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
}
// at_midBlock: from the vertex to the middle of its block, in 64ths. The block is the one just inside the face, a little way from
// this corner towards the others (a pack that voxelizes the world in its shadow program writes the block there). A merged face
// spans several blocks and gives the one at each corner.
vec4 falconBlockMiddle() {
    const vec3 kCorner[24] = vec3[24](
        vec3(1, 1, 1), vec3(1, 0, 1), vec3(1, 0, 0), vec3(1, 1, 0),  vec3(0, 1, 0), vec3(0, 0, 0), vec3(0, 0, 1), vec3(0, 1, 1),
        vec3(0, 1, 0), vec3(0, 1, 1), vec3(1, 1, 1), vec3(1, 1, 0),  vec3(0, 0, 1), vec3(0, 0, 0), vec3(1, 0, 0), vec3(1, 0, 1),
        vec3(0, 1, 1), vec3(0, 0, 1), vec3(1, 0, 1), vec3(1, 1, 1),  vec3(1, 1, 0), vec3(1, 0, 0), vec3(0, 0, 0), vec3(0, 1, 0));
    int face = int(falconFace * 255.0 + 0.5) - 1;
    int corner = falconMat > 1.5 ? int(falconMat + 0.5) - 2 : gl_VertexID & 3;
    vec3 towards = face < 0 ? vec3(0.0) : (vec3(0.5) - kCorner[face * 4 + corner]) * 0.02;
    vec3 normal = face < 0 ? vec3(0.0) : falconFaceNormal();
    vec3 at = falconPosition.xyz * (1.0 / 1024.0);
    return vec4((floor(at + towards - normal * 0.01) + 0.5 - at) * 64.0, 0.0);
}
// The id the pack gives this block in its block.properties: what its shaders test to wave leaves,
// to know water and glass and to pick a material of their own (0: the pack names no id for it).
float falconEntityId() { return falconBlockId; }

#define gl_Vertex vec4(falconPosition.xyz * (1.0 / 1024.0) + chunkOffset, 1.0)
#define gl_Color falconColor
#define vaColor falconColor
#define vaPosition (falconPosition.xyz * (1.0 / 1024.0))
#define vaUV0 falconAtlasUv()
#define vaUV2 ivec2(falconLight.yx * 240.0)
#define vaNormal falconFaceNormal()
out float irisFogFragCoord;
#define gl_Normal falconFaceNormal()
#define gl_MultiTexCoord0 vec4(falconAtlasUv(), 0.0, 1.0)
#define gl_MultiTexCoord1 vec4(falconLight.y * 0.9375 + 0.03125, falconLight.x * 0.9375 + 0.03125, 0.0, 1.0)
#define falconMcEntity vec4(falconEntityId(), 0.0, 0.0, 0.0)
#define falconMcMidUv vec4(falconMidUv(), 0.0, 1.0)
#define falconTangent falconFaceTangent()
#define falconMidBlock falconBlockMiddle()
#define gl_ModelViewMatrix modelViewMatrix
#define gl_ModelViewMatrixInverse modelViewMatrixInverse
#define gl_ProjectionMatrix projectionMatrix
#define gl_ProjectionMatrixInverse projectionMatrixInverse
#define gl_ModelViewProjectionMatrix (projectionMatrix * modelViewMatrix)
#define gl_TextureMatrix irisTextureMatrices
#define gl_NormalMatrix mat3(gbufferModelView)
#define ftransform() (projectionMatrix * modelViewMatrix * gl_Vertex)

)GLSL";

// The far terrain's vertex stream (LodRenderer::Vertex), so that a pack's own terrain and water programs draw the LODs too: its lighting, fog
// and post effects then treat them as ground. A face there is many blocks wide, so it shows one colour, the average of its block's picture
// (IrisPipeline::ensureAtlas makes an atlas of those). falconLodPass: 0 the ground, with the sea as a floor under the water pass; 1 the sea
// alone; 2 everything (a pack with no water program).
const char* const kLodVertexDeclarations = R"GLSL(
#define varying out
layout(location = 0) in vec4 falconLodPos;    // x and z in cells, y in blocks, inside the tile; w: the layer of the picture
layout(location = 1) in vec4 falconLodColor;  // the tint with the face's shade; a: face, corner, the sea bit, ambient occlusion
layout(location = 2) in vec2 falconLodLight;  // sky, block (level / 15)
uniform float falconLodCell;
uniform int falconLodPass;
uniform float falconLodFloor;   // the layer the floor under the sea shows
uniform float falconLodWaterId; // the pack's mc_Entity for water
uniform float falconAtlasRows;
const mat4 irisTextureMatrices[4] = mat4[4](mat4(1.0), mat4(1.0), mat4(1.0), mat4(1.0));
int falconBits() { return int(falconLodColor.a * 255.0 + 0.5); }
bool falconSea() { return (falconBits() & 32) != 0; }
bool falconFloor() { return falconLodPass == 0 && falconSea(); }
vec3 falconLodLocal() {
    float drop = falconFloor() ? 6.0 : (falconSea() ? 1.0 / 9.0 : 0.0);
    return vec3(falconLodPos.x * falconLodCell, falconLodPos.y - drop, falconLodPos.z * falconLodCell);
}
vec2 falconLodUv() {
    float layer = falconFloor() ? falconLodFloor : falconLodPos.w;
    return vec2((mod(layer, 32.0) + 0.5) / 32.0, (floor(layer / 32.0) + 0.5) / max(falconAtlasRows, 32.0));
}
vec4 falconLodTint() {
    float ao = 0.4 + 0.2 * float((falconBits() >> 6) & 3);
    return vec4((falconFloor() ? vec3(0.8) : falconLodColor.rgb) * ao, 1.0);
}
vec3 falconFaceNormal() {
    int f = falconBits() & 7;
    return f == 0 ? vec3(0.0, 1.0, 0.0) : (f < 3 ? vec3(0.0, 0.0, f == 1 ? -1.0 : 1.0) : vec3(f == 3 ? -1.0 : 1.0, 0.0, 0.0));
}
vec4 falconFaceTangent() { return (falconBits() & 7) < 3 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0); }
#define gl_Vertex vec4(falconLodLocal() + chunkOffset, 1.0)
#define gl_Color falconLodTint()
#define vaColor falconLodTint()
#define vaPosition falconLodLocal()
#define vaUV0 falconLodUv()
#define vaUV2 ivec2(falconLodLight.yx * 240.0)
#define vaNormal falconFaceNormal()
out float irisFogFragCoord;
#define gl_Normal falconFaceNormal()
#define gl_MultiTexCoord0 vec4(falconLodUv(), 0.0, 1.0)
#define gl_MultiTexCoord1 vec4(falconLodLight.y * 0.9375 + 0.03125, falconLodLight.x * 0.9375 + 0.03125, 0.0, 1.0)
#define falconMcEntity vec4(falconSea() && !falconFloor() ? falconLodWaterId : 0.0, 0.0, 0.0, 0.0)
#define falconMcMidUv vec4(falconLodUv(), 0.0, 1.0)
#define falconTangent falconFaceTangent()
#define falconMidBlock vec4(0.0)
#define gl_ModelViewMatrix modelViewMatrix
#define gl_ModelViewMatrixInverse modelViewMatrixInverse
#define gl_ProjectionMatrix projectionMatrix
#define gl_ProjectionMatrixInverse projectionMatrixInverse
#define gl_ModelViewProjectionMatrix (projectionMatrix * modelViewMatrix)
#define gl_TextureMatrix irisTextureMatrices
#define gl_NormalMatrix mat3(gbufferModelView)
#define ftransform() (projectionMatrix * modelViewMatrix * gl_Vertex)

)GLSL";

// After the pack's own vertex main: where the vertex is, for the cut below, and the quads that are not this pass's thrown away.
const char* const kLodVertexMain = R"GLSL(
#undef main
out vec3 falconLodAt;
void main() {
    falconLodInner();
    falconLodAt = falconLodLocal() + chunkOffset;
    if (falconLodPass == 1 && !falconSea()) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
}
)GLSL";

// The chunks are drawn where the LODs are not (as LodRenderer's own fragment shader cuts them out, with the same pixel or two of overlap).
const char* const kLodFragmentMain = R"GLSL(
#undef main
in vec3 falconLodAt;
uniform vec3 falconLodHole;  // the player's chunk corner from the camera (x, z), and the circle's radius in chunks, squared (-1: none)
void main() {
    vec2 inChunk = (falconLodAt.xz - falconLodHole.xy) * (1.0 / 16.0);
    vec2 chunk = floor(inChunk);
    if (dot(chunk, chunk) <= falconLodHole.z) {
        vec2 edge = (inChunk - chunk) * 16.0;
        float margin = 1.5 * max(fwidth(falconLodAt.x), fwidth(falconLodAt.z));
        vec2 side = vec2(edge.x < margin ? -1.0 : (edge.x > 16.0 - margin ? 1.0 : 0.0), edge.y < margin ? -1.0 : (edge.y > 16.0 - margin ? 1.0 : 0.0));
        vec2 nextX = chunk + vec2(side.x, 0.0), nextZ = chunk + vec2(0.0, side.y);
        if (!((side.x != 0.0 && dot(nextX, nextX) > falconLodHole.z) || (side.y != 0.0 && dot(nextZ, nextZ) > falconLodHole.z))) discard;
    }
    falconLodInner();
}
)GLSL";

// The standard Iris vertex stream for the geometry that is not the game's chunks: the clouds, the
// weather and the other gbuffers a pack can draw over the world. Positions are camera-relative, as
// the game's sprites are, and the colours, normals and light map are the pack's own.
const char* const kSpriteVertexDeclarations = R"GLSL(
#define varying out
layout(location = 0) in vec3 at_pos;
layout(location = 1) in vec2 at_uv;
layout(location = 2) in vec4 at_color;
layout(location = 3) in vec3 at_normal;
layout(location = 4) in vec2 at_light;

const mat4 irisTextureMatrices[4] = mat4[4](mat4(1.0), mat4(1.0), mat4(1.0), mat4(1.0));

#define gl_Vertex vec4(at_pos, 1.0)
#define gl_Color at_color
#define vaPosition at_pos
#define vaUV0 at_uv
#define vaColor at_color
#define vaNormal at_normal
#define vaUV2 ivec2(at_light * 240.0)
out float irisFogFragCoord;
#define gl_Normal at_normal
#define gl_MultiTexCoord0 vec4(at_uv, 0.0, 1.0)
#define gl_MultiTexCoord1 vec4(at_light * 0.9375 + 0.03125, 0.0, 1.0)
#define falconMcEntity vec4(0.0)
#define falconMcMidUv vec4(at_uv, 0.0, 1.0)
#define falconTangent vec4(1.0, 0.0, 0.0, 1.0)
#define falconMidBlock vec4(0.0)
#define gl_ModelViewMatrix modelViewMatrix
#define gl_ModelViewMatrixInverse modelViewMatrixInverse
#define gl_ProjectionMatrix projectionMatrix
#define gl_ProjectionMatrixInverse projectionMatrixInverse
#define gl_ModelViewProjectionMatrix (projectionMatrix * modelViewMatrix)
#define gl_TextureMatrix irisTextureMatrices
#define gl_NormalMatrix mat3(gbufferModelView)
#define ftransform() (projectionMatrix * modelViewMatrix * gl_Vertex)

)GLSL";

// (declared only for a program that writes through them: one with outputs of its own at those places would not compile beside this array)
// The stream of a screen pass's own vertex shader: one triangle that covers the screen, its corners in 0..1 as Iris's quad gives them.
// The pipeline hands these passes the matrices that take 0..1 to the screen.
const char* const kScreenVertexDeclarations = R"GLSL(
#define varying out
const mat4 irisTextureMatrices[4] = mat4[4](mat4(1.0), mat4(1.0), mat4(1.0), mat4(1.0));
#define falconCorner vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2))
#define gl_Vertex vec4(falconCorner, 0.0, 1.0)
#define vaPosition vec3(falconCorner, 0.0)
#define vaUV0 falconCorner
#define gl_MultiTexCoord0 vec4(falconCorner, 0.0, 1.0)
#define gl_MultiTexCoord1 vec4(falconCorner, 0.0, 1.0)
#define gl_Color vec4(1.0)
#define vaColor vec4(1.0)
#define gl_Normal vec3(0.0, 0.0, 1.0)
#define gl_ModelViewMatrix modelViewMatrix
#define gl_ModelViewMatrixInverse modelViewMatrixInverse
#define gl_ProjectionMatrix projectionMatrix
#define gl_ProjectionMatrixInverse projectionMatrixInverse
#define gl_ModelViewProjectionMatrix (projectionMatrix * modelViewMatrix)
#define gl_TextureMatrix irisTextureMatrices
#define gl_NormalMatrix mat3(gbufferModelView)
#define ftransform() (projectionMatrix * modelViewMatrix * gl_Vertex)
out float irisFogFragCoord;

)GLSL";

const char* const kFragmentOutputs = R"GLSL(
#define gl_FragData irisFragData
#define gl_FragColor irisFragData[0]
layout(location = 0) out vec4 irisFragData[8];
)GLSL";

const char* const kFragmentDeclarations = R"GLSL(
#define varying in
in float irisFogFragCoord;
vec4 irisTexture2D(sampler2D s, vec2 c, float bias) { return texture(s, c, bias); }

)GLSL";

// "colortex3", "gcolor", "gaux1": the colortex index a blend line names, or -1 when it names none.
int bufferIndexOf(const std::string& name) {
    if (name.rfind("colortex", 0) == 0) {
        const int index = std::atoi(name.c_str() + 8);
        return index >= 0 && index < 16 ? index : -1;
    }
    if (name == "gcolor") return 0;
    if (name == "gdepth") return 1;
    if (name == "gnormal") return 2;
    if (name == "composite") return 3;
    if (name == "gaux1") return 4;
    if (name == "gaux2") return 5;
    if (name == "gaux3") return 6;
    if (name == "gaux4") return 7;
    return -1;
}

std::string trimText(std::string text) {
    const std::size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

bool readOnOff(const std::string& value, bool& out) {
    if (value == "on" || value == "true" || value == "1") {
        out = true;
        return true;
    }
    if (value == "off" || value == "false" || value == "0") {
        out = false;
        return true;
    }
    return false;
}

// "ONE ZERO ONE ZERO" (Iris's blend.<program> line): the GL blend factors as OpenGL enum values.
bool parseBlendFactor(const std::string& token, unsigned& out) {
    static const std::pair<const char*, unsigned> kFactors[] = {
        {"ZERO", 0x0000}, {"ONE", 0x0001},
        {"SRC_COLOR", 0x0300}, {"ONE_MINUS_SRC_COLOR", 0x0301},
        {"SRC_ALPHA", 0x0302}, {"ONE_MINUS_SRC_ALPHA", 0x0303},
        {"DST_ALPHA", 0x0304}, {"ONE_MINUS_DST_ALPHA", 0x0305},
        {"DST_COLOR", 0x0306}, {"ONE_MINUS_DST_COLOR", 0x0307},
        {"SRC_ALPHA_SATURATE", 0x0308},
    };
    for (const auto& [name, value] : kFactors) {
        if (token == name) {
            out = value;
            return true;
        }
    }
    return false;
}

bool parseBlendFactors(const std::string& value, IrisBlendFactors& out) {
    std::vector<std::string> tokens;
    std::size_t at = 0;
    while (at < value.size()) {
        while (at < value.size() && std::isspace(static_cast<unsigned char>(value[at])) != 0) ++at;
        const std::size_t start = at;
        while (at < value.size() && std::isspace(static_cast<unsigned char>(value[at])) == 0) ++at;
        if (at > start) tokens.push_back(value.substr(start, at - start));
    }
    if (tokens.size() != 2 && tokens.size() != 4) return false;
    unsigned srcRgb = 0, dstRgb = 0, srcA = 0, dstA = 0;
    if (!parseBlendFactor(tokens[0], srcRgb) || !parseBlendFactor(tokens[1], dstRgb)) return false;
    if (tokens.size() == 4) {
        if (!parseBlendFactor(tokens[2], srcA) || !parseBlendFactor(tokens[3], dstA)) return false;
    } else {
        srcA = srcRgb;
        dstA = dstRgb;
    }
    out.srcRgb = srcRgb;
    out.dstRgb = dstRgb;
    out.srcAlpha = srcA;
    out.dstAlpha = dstA;
    return true;
}

// A pack's `//sRGB` line: the buffer that program writes is sRGB. Read from the file as the pack
// wrote it — the preprocessor blanks every comment it does not keep (DRAWBUFFERS, RENDERTARGETS), so
// this cannot be asked of the source that comes out of it.
bool wantsSrgb(const std::string& source) {
    std::size_t pos = 0;
    while ((pos = source.find("//", pos)) != std::string::npos) {
        std::size_t end = source.find('\n', pos);
        if (end == std::string::npos) end = source.size();
        const std::string comment = trimText(source.substr(pos + 2, end - pos - 2));
        // (case-insensitive, as Iris reads it: `//sRGB` and `//srgb`)
        if (comment.size() == 4 && (comment[0] == 's' || comment[0] == 'S') && (comment[1] == 'r' || comment[1] == 'R') &&
            (comment[2] == 'g' || comment[2] == 'G') && (comment[3] == 'b' || comment[3] == 'B')) {
            return true;
        }
        pos = end;
    }
    return false;
}

}  // namespace

namespace {

// shaders.properties as Iris reads it: the #if blocks chosen and the pack's own options (the #defines its
// sources offer, at their defaults) put in. Every other "#" line is a comment.
}  // namespace

std::optional<std::string> preprocessedProperties(const ShaderPacks& packs, const ShaderPackInfo& pack, const char* file) {
    const std::optional<std::string> raw = packs.readShaderFile(pack, std::string("shaders/") + file);
    if (!raw) return std::nullopt;
    std::map<std::string, std::string> defines = environment(ProgramSpec{}, false);
    // An option is a "#define NAME value // [choices]", or a bare "#define NAME" that #ifdef asks for.
    for (const std::string& path : packs.shaderFiles(pack)) {
        if (!path.ends_with(".glsl") && !path.ends_with(".fsh") && !path.ends_with(".vsh")) continue;
        const auto text = packs.readShaderFile(pack, path);
        if (!text) continue;
        std::istringstream lines(*text);
        for (std::string line; std::getline(lines, line);) {
            std::istringstream words(line);
            std::string directive, name, value;
            words >> directive >> name;
            if (directive != "#define" || name.empty() || name.find('(') != std::string::npos) continue;
            words >> value;
            const bool bare = value.empty() || value.starts_with("//");
            if (bare) {
                defines.try_emplace(name, "1");
            } else if (line.find('[') != std::string::npos && line.find("//") != std::string::npos) {
                defines.try_emplace(name, value.substr(0, value.find("//")));
            }
        }
    }
    static constexpr std::string_view kDirectives[] = {"if", "ifdef", "ifndef", "elif", "else", "endif", "define", "undef"};
    std::string kept;
    std::istringstream lines(*raw);
    for (std::string line; std::getline(lines, line);) {
        const std::string trimmed = trimText(line);
        if (trimmed.starts_with("#")) {
            std::istringstream words(trimmed.substr(1));
            std::string word;
            words >> word;
            if (std::find(std::begin(kDirectives), std::end(kDirectives), word) == std::end(kDirectives)) line.clear();
        }
        // A wrapped entry's '\' is marked, not left to the preprocessor: it would join a following "#else" or "#endif" to the
        // line and lose it (Bliss wraps a line right before one). The reader of the file joins the marked lines.
        if (std::strcmp(file, "block.properties") == 0 && !trimmed.starts_with("#")) {
            if (const std::size_t last = line.find_last_not_of(" \t\r"); last != std::string::npos && line[last] == '\\') line.replace(last, std::string::npos, " FALCON_WRAP");
        }
        kept += line;
        kept += '\n';
    }
    GlslPreprocessor preprocessor([&kept](const std::string&) { return std::optional<std::string>(kept); }, defines);
    return preprocessor.run(file).source;
}

namespace {

std::optional<std::string> readPropertiesText(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    return preprocessedProperties(packs, pack, "shaders.properties");
}

}  // namespace

IrisProperties readIrisProperties(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    IrisProperties props;
    const std::optional<std::string> properties = readPropertiesText(packs, pack);
    if (!properties) return props;
    std::size_t start = 0;
    while (start < properties->size()) {
        std::size_t end = properties->find('\n', start);
        if (end == std::string::npos) end = properties->size();
        std::string line = properties->substr(start, end - start);
        start = end + 1;
        if (const std::size_t hash = line.find('#'); hash != std::string::npos) line.erase(hash);
        line = trimText(line);
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        std::string key = trimText(line.substr(0, equals));
        const std::string value = trimText(line.substr(equals + 1));

        // (a "world0/" prefix is this overworld; world-1 and world1 are the other dimensions)
        if (key.rfind("world", 0) == 0) {
            const std::size_t slash = key.find('/');
            if (slash == std::string::npos || key.substr(0, slash) != "world0") continue;
            key = key.substr(slash + 1);
        }

        if (key.rfind("program.", 0) == 0 && key.size() > 16 && key.compare(key.size() - 8, 8, ".enabled") == 0) {
            bool on = true;
            std::string program = key.substr(8, key.size() - 16);
            if (program.rfind("world0/", 0) == 0) program.erase(0, 7);
            if (readOnOff(value, on)) props.enabled[program] = on;
            else props.conditions[program] = std::string(value);
            continue;
        }
        if (key == "shadow.culling") {  // (false: the pack's shadow map must hold what the camera cannot see)
            bool on = true;
            if (readOnOff(value, on)) props.switches[key] = on;
            continue;
        }
        if (key.rfind("blend.", 0) == 0) {
            std::string name = key.substr(6);
            int buffer = -1;
            if (const std::size_t dot = name.find_last_of('.'); dot != std::string::npos) {
                const std::string last = name.substr(dot + 1);
                if (last == "all") {
                    name.erase(dot);
                } else if (const int index = bufferIndexOf(last); index >= 0) {
                    buffer = index;
                    name.erase(dot);
                }
            }
            bool on = false;
            if (!name.empty() && readOnOff(value, on)) {
                props.blend[name][buffer] = on;
            } else if (!name.empty()) {
                IrisBlendFactors factors;
                if (parseBlendFactors(value, factors)) {
                    props.blend[name][buffer] = !(factors.srcRgb == 1 && factors.dstRgb == 0 &&
                                                  factors.srcAlpha == 1 && factors.dstAlpha == 0);
                    props.blendFactors[name][buffer] = factors;
                }
            }
            continue;
        }
        // flip.<program>.<buffer>=true|false: whether that buffer is flipped after the program (and for
        // <stage>_pre, before the stage's first pass). Iris uses it both to pick the ping-pong side
        // and to deactivate a colortexN custom texture override once that buffer has been flipped.
        if (key.rfind("flip.", 0) == 0) {
            const std::size_t dot = key.find_last_of('.');
            if (dot == std::string::npos || dot <= 5) continue;
            const std::string name = key.substr(5, dot - 5);
            const int buffer = bufferIndexOf(key.substr(dot + 1));
            bool on = false;
            if (buffer >= 0 && readOnOff(value, on)) props.flips[name][buffer] = on;
            continue;
        }
        if (key.rfind("alphaTest.", 0) == 0) {
            const std::string name = key.substr(10);
            if (name.empty()) continue;
            IrisProperties::AlphaTest test;
            if (value == "off") {
                test.off = true;
            } else {
                char* stop = nullptr;
                const float number = std::strtof(value.c_str(), &stop);
                if (stop == value.c_str()) continue;
                test.value = std::clamp(number, 0.0f, 1.0f);
            }
            props.alphaTest[name] = test;
            continue;
        }
        // const.<int|float|bool>.<name>=<value>: a number the pack's own shaders read as a uniform
        // (OptiFine and Iris both give it to them that way, so no source is rewritten).
        if (key.rfind("const.", 0) == 0) {
            const std::size_t dot = key.find('.', 6);
            if (dot == std::string::npos) continue;
            const std::string type = key.substr(6, dot - 6);
            const std::string name = key.substr(dot + 1);
            if (name.empty()) continue;
            IrisProperties::Constant constant;
            if (type == "bool") {
                bool on = false;
                if (!readOnOff(value, on)) continue;
                constant.integer = true;
                constant.value = on ? 1.0 : 0.0;
            } else if (type == "int") {
                char* stop = nullptr;
                const long number = std::strtol(value.c_str(), &stop, 10);
                if (stop == value.c_str()) continue;
                constant.integer = true;
                constant.value = static_cast<double>(number);
            } else if (type == "float") {
                char* stop = nullptr;
                const float number = std::strtof(value.c_str(), &stop);
                if (stop == value.c_str()) continue;
                constant.value = static_cast<double>(number);
            } else {
                continue;
            }
            props.constants[name] = constant;
            continue;
        }
        // size.buffer.<name>=<scale> | <width>x<height>
        if (key.rfind("size.buffer.", 0) == 0) {
            const std::string name = key.substr(12);
            if (name.empty()) continue;
            // Two numbers ("256 384", or with an x): whole numbers are pixels, decimals ("0.5 0.5") parts of the window.
            IrisBufferSize size;
            std::string both = value;
            std::replace(both.begin(), both.end(), 'x', ' ');
            std::istringstream words(both);
            std::string first, second;
            words >> first >> second;
            const float x = std::strtof(first.c_str(), nullptr), y = std::strtof(second.c_str(), nullptr);
            if (!(x > 0.0f)) continue;
            if (y > 0.0f && first.find('.') == std::string::npos && second.find('.') == std::string::npos) {
                size.absolute = true;
                size.width = static_cast<int>(x);
                size.height = static_cast<int>(y);
            } else {
                size.scale = std::clamp(x, 0.05f, 8.0f);
            }
            props.sizes[name] = size;
            continue;
        }
        if (key.rfind("bufferObject.", 0) == 0) {
            std::istringstream in{std::string(value)};
            IrisStorageBuffer buffer;
            long long bytes = 0;
            std::string relative;
            if (in >> bytes && bytes > 0) {
                buffer.size = static_cast<std::size_t>(bytes);
                if (in >> relative >> buffer.scaleX >> buffer.scaleY) buffer.relative = relative == "true";
                props.buffers[std::atoi(std::string(key.substr(13)).c_str())] = buffer;
            }
            continue;
        }
        // A geometry switch (sun=false, clouds=off, ...): a bare key. A condition ("clouds=sunAngle > 0")
        // is not a flag and leaves the geometry on, as a value this renderer cannot work out must.
        if (key.find('.') == std::string::npos) {
            bool on = false;
            if (readOnOff(value, on)) props.switches[key] = on;
        }
    }
    return props;
}

std::vector<IrisProgram> readIrisPrograms(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    const auto readFile = [&packs, &pack](const std::string& path) {
        return packs.readShaderFile(pack, "shaders/" + path);
    };

    // shaders.properties can switch a program off ("program.world0/composite7.enabled=false"),
    // turn blending on or off per output ("blend.gbuffers_water.colortex3=off") and set the alpha
    // test each program draws cutouts with ("alphaTest.gbuffers_terrain=0.5"). Only flags are
    // followed: a condition (BSL's "shadow.enabled=SHADOW") leaves the program on, which is what a
    // pack expects when it asks for a switch this renderer does not implement.
    const IrisProperties properties = readIrisProperties(packs, pack);

    // A pack may keep a dimension's programs in a folder of their own (world0 is the Overworld); Iris then reads that folder and not the root.
    std::string folder;
    for (const ProgramSpec& spec : allPrograms()) {
        if (readFile("world0/" + spec.name + ".fsh") || readFile("world0/" + spec.name + ".vsh")) {
            folder = "world0/";
            break;
        }
    }

    std::vector<IrisProgram> programs;
    for (const ProgramSpec& spec : allPrograms()) {
        IrisProgram program;
        program.name = spec.name;
        program.shadow = spec.shadow;
        program.fullscreen = spec.fullscreen;
        program.compute = spec.compute;
        // The chunks and the shadow map are drawn from the game's packed chunk stream; every other
        // gbuffer (entities, the hand, the weather, the sky, the clouds, ...) from Iris's standard
        // at_pos/at_uv/... stream.
        program.sprite = !spec.shadow && spec.name != "gbuffers_water" && spec.name.rfind("gbuffers_terrain", 0) != 0;
        if (const auto it = properties.enabled.find(spec.name); it != properties.enabled.end()) program.enabled = it->second;
        if (const auto it = properties.blend.find(spec.name); it != properties.blend.end()) program.blend = it->second;
        if (const auto it = properties.blendFactors.find(spec.name); it != properties.blendFactors.end()) program.blendFactors = it->second;
        if (const auto it = properties.alphaTest.find(spec.name); it != properties.alphaTest.end()) {
            program.alphaTest = it->second.value;
            program.alphaTestOff = it->second.off;
        }
        // The current layout: one file for the program, each stage inside its own #ifdef (of
        // VERTEX_SHADER or VSH, and FRAGMENT_SHADER or FSH).
        const std::string programFile = folder.empty() ? "program/" + spec.name + ".glsl" : std::string();
        if (const auto text = programFile.empty() ? std::nullopt : readFile(programFile)) {
            // (the pack's own //sRGB, from the file as it wrote it: the preprocessor turns comments
            // into spaces, so it is not in what comes out of the two runs below)
            program.srgb = wantsSrgb(*text);
            {
                GlslPreprocessor preprocessor(readFile, environment(spec, true));
                auto result = preprocessor.run(programFile);
                program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
                if (hasMain(result.source)) {
                    program.vertexFile = "shaders/" + programFile;
                    program.vertexSource = std::move(result.source);
                }
            }
            GlslPreprocessor preprocessor(readFile, environment(spec, false));
            auto result = preprocessor.run(programFile);
            program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
            if (hasMain(result.source)) {
                program.drawBuffers = drawBuffersOf(result.source);
                program.fragmentFile = "shaders/" + programFile;
                program.fragmentSource = std::move(result.source);
            }
            if (!program.vertexSource.empty() || !program.fragmentSource.empty()) programs.push_back(std::move(program));
            continue;
        }

        // The older layout: shaders/<name>.vsh and shaders/<name>.fsh.
        const std::string vertexFile = folder + spec.name + ".vsh";
        if (readFile(vertexFile)) {
            GlslPreprocessor preprocessor(readFile, environment(spec, true));
            auto result = preprocessor.run(vertexFile);
            program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
            if (hasMain(result.source)) {
                program.vertexFile = "shaders/" + vertexFile;
                program.vertexSource = std::move(result.source);
            }
        }
        const std::string fragmentFile = folder + spec.name + ".fsh";
        if (const auto text = readFile(fragmentFile)) {
            program.srgb = wantsSrgb(*text);  // (from the file, not from the preprocessed source)
            GlslPreprocessor preprocessor(readFile, environment(spec, false));
            auto result = preprocessor.run(fragmentFile);
            program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
            if (hasMain(result.source)) {
                program.drawBuffers = drawBuffersOf(result.source);
                program.fragmentFile = "shaders/" + fragmentFile;
                program.fragmentSource = std::move(result.source);
            }
        }
        if (!program.vertexSource.empty() || !program.fragmentSource.empty()) programs.push_back(std::move(program));
    }

    // Some packs (SoftVoxels) write their shadow program for a geometry shader: the vertex stage only
    // passes the chunk geometry through and never sets gl_Position, the geometry stage emits the
    // voxel texels. On a renderer without geometry shaders the shadow map would stay empty and
    // every surface would read as shadowed. Give such a program a plain depth-only pass over the
    // chunk stream, so the sun's depth map is filled anyway.
    for (IrisProgram& program : programs) {
        if (!program.shadow || program.compute || program.vertexSource.empty()) continue;
        if (program.vertexSource.find("gl_Position") != std::string::npos) continue;
        program.vertexFile.clear();
        program.vertexSource = "void main() {\n    gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n}\n";
        program.fragmentFile.clear();
        program.fragmentSource = "void main() {\n    gl_FragColor = vec4(1.0);\n}\n";
        program.drawBuffers = {0};
    }

    // Iris draws geometry a pack has no program for with a plainer one of its programs, and the pack's later passes count on that: a
    // pack without gbuffers_terrain gets its ground through gbuffers_textured_lit, textured or basic. In the order that lets a
    // stand-in be stood in for in turn.
    static constexpr std::pair<const char*, const char*> kFallbacks[] = {
        {"shadow_solid", "shadow"}, {"gbuffers_textured", "gbuffers_basic"}, {"gbuffers_skybasic", "gbuffers_basic"},
        {"gbuffers_line", "gbuffers_basic"}, {"gbuffers_textured_lit", "gbuffers_textured"}, {"gbuffers_skytextured", "gbuffers_textured"},
        {"gbuffers_clouds", "gbuffers_textured"}, {"gbuffers_beaconbeam", "gbuffers_textured"}, {"gbuffers_terrain", "gbuffers_textured_lit"},
        {"gbuffers_entities", "gbuffers_textured_lit"}, {"gbuffers_hand", "gbuffers_textured_lit"}, {"gbuffers_weather", "gbuffers_textured_lit"},
        {"gbuffers_water", "gbuffers_terrain"}, {"gbuffers_block", "gbuffers_terrain"}, {"gbuffers_damagedblock", "gbuffers_terrain"},
        {"gbuffers_hand_water", "gbuffers_hand"}, {"gbuffers_lightning", "gbuffers_entities"}};
    const auto find = [&programs](const std::string& name) {
        return std::find_if(programs.begin(), programs.end(), [&name](const IrisProgram& p) { return p.name == name; });
    };
    for (const auto& [missing, standIn] : kFallbacks) {
        if (find(missing) != programs.end()) continue;  // (also one the pack switched off: that is its choice)
        const auto from = find(standIn);
        if (from == programs.end() || !from->enabled || from->fragmentSource.empty()) continue;
        IrisProgram copy = *from;
        copy.name = missing;
        copy.shadow = std::string_view(missing).starts_with("shadow");
        copy.sprite = !copy.shadow && copy.name != "gbuffers_water" && !copy.name.starts_with("gbuffers_terrain");
        programs.push_back(std::move(copy));
    }
    return programs;
}

// Takes out the pack's own declaration of one of the attributes the environment builds, so that
// its name can be a macro over the game's vertex stream instead (a second declaration is a compile
// error: `attribute vec4 vec4(0.0);`).
std::string stripAttributeDeclaration(std::string source, const std::string& name) {
    std::size_t start = 0;
    while (start < source.size()) {
        std::size_t end = source.find('\n', start);
        if (end == std::string::npos) end = source.size();
        const std::string line = source.substr(start, end - start);
        const bool declares = line.find(name) != std::string::npos && line.find(';') != std::string::npos &&
                              (line.find("attribute") != std::string::npos || line.find("in ") != std::string::npos) &&
                              line.find('(') == std::string::npos;
        if (declares) {
            source.erase(start, std::min(end + 1, source.size()) - start);
            continue;
        }
        start = end + 1;
    }
    return source;
}

// A compute program's whole source: the environment of the other programs in GLSL 4.30, the pack's extensions kept above it.
std::string computeSource(const std::string& packSource) {
    std::string extensions, body;
    std::istringstream in(packSource);
    for (std::string line; std::getline(in, line);) {
        const std::size_t first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line.compare(first, 8, "#version") == 0) continue;
        if (first != std::string::npos && line.compare(first, 10, "#extension") == 0) extensions += line + "\n";
        else body += line + "\n";
    }
    std::string source = kIntroduce;
    source.replace(0, source.find('\n') + 1, "#version 430 core\n" + extensions);
    const std::map<std::string, std::string> declared = declaredNames(body);
    for (const Declaration& declaration : kUniforms) {
        if (!declared.contains(declaration.name)) source += std::string(declaration.text) + "\n";
    }
    return source + body;
}

std::string irisProgramSource(const IrisProgram& program, bool vertex, bool sprite, bool lod) {
    std::string body = vertex ? program.vertexSource : program.fragmentSource;
    std::map<std::string, std::string> attributeTypes;
    if (vertex) {
        attributeTypes = declaredNames(body);
        for (const char* name : {"vaNormal", "mc_Entity", "mc_midTexCoord", "at_tangent", "vaPosition", "vaUV0", "vaColor", "vaUV2", "falconBlockId",
                                 "at_pos", "at_uv", "at_color", "at_normal", "at_light", "at_midBlock"}) {
            body = stripAttributeDeclaration(body, name);
        }
    }
    const std::map<std::string, std::string> declared = declaredNames(body);
    // Both stages of a program must agree on a uniform's type (BSL declares `sampler2DShadow shadowtex0` in one only), so a name the other
    // stage declares is given to this one with the other's type.
    const std::map<std::string, std::string> otherStage = declaredNames(vertex ? program.fragmentSource : program.vertexSource);

    std::string source = kIntroduce;
    for (const Declaration& declaration : kUniforms) {
        if (declared.contains(declaration.name)) continue;
        const auto other = otherStage.find(declaration.name);
        if (other == otherStage.end()) {
            source += std::string(declaration.text) + "\n";
        } else if (mentions(body, declaration.name) || usedByEnvironment(body, declaration.name)) {
            source += "uniform " + other->second + " " + declaration.name + ";\n";
        }
    }
    if (vertex && program.fullscreen) {
        source += kScreenVertexDeclarations;
    } else if (vertex) {
        source += lod ? kLodVertexDeclarations : sprite ? kSpriteVertexDeclarations : kVertexDeclarations;
        // each attribute in the type the pack declares for it (vec2 mc_midTexCoord, vec3 at_midBlock, ...)
        for (const auto& [name, value] : {std::pair<const char*, const char*>{"mc_Entity", "falconMcEntity"}, {"mc_midTexCoord", "falconMcMidUv"},
                                          {"at_tangent", "falconTangent"}, {"at_midBlock", "falconMidBlock"}}) {
            const auto it = attributeTypes.find(name);
            const std::string type = it == attributeTypes.end() ? std::string("vec4") : it->second;
            source += std::string("#define ") + name + " " + type + "(" + value + ")\n";
        }
    } else {
        if (mentions(body, "gl_FragData") || mentions(body, "gl_FragColor")) source += kFragmentOutputs;
        source += kFragmentDeclarations;
    }
    // The alpha test of the fixed pipeline, which core OpenGL dropped and old packs count on (a sleeve's or a leaf's empty pixels): as Iris
    // does, it is put after the pack's own main for the geometry that has cutouts.
    const bool cutout = !program.fullscreen && (program.shadow || program.name.starts_with("gbuffers_terrain") || program.name.starts_with("gbuffers_entities") ||
                        program.name == "gbuffers_hand" || program.name == "gbuffers_block" || program.name == "gbuffers_textured" ||
                        program.name == "gbuffers_textured_lit" || program.name == "gbuffers_weather" || program.name == "gbuffers_damagedblock");
    const std::size_t mainAt = !vertex && cutout && (mentions(body, "gl_FragData") || mentions(body, "gl_FragColor")) ? body.find("void main") : std::string::npos;
    if (mainAt != std::string::npos) body.replace(mainAt, 9, "void irisPackMain");
    if (lod) source += "#define main falconLodInner\n";
    source += body;
    if (mainAt != std::string::npos) {
        source += "\nuniform float falconAlphaRef;\nvoid main() {\n    irisPackMain();\n    if (!(irisFragData[0].a > falconAlphaRef)) discard;\n}\n";
    }
    if (lod) source += vertex ? kLodVertexMain : kLodFragmentMain;
    return source;
}

std::string irisFullscreenVertexSource(const std::string& fragmentSource) {
    const auto qualifierOf = [&fragmentSource](const std::string& declaration) {
        if (fragmentSource.find("noperspective in " + declaration) != std::string::npos) return std::string("noperspective ");
        if (fragmentSource.find("flat in " + declaration) != std::string::npos) return std::string("flat ");
        return std::string();
    };
    std::string source =
        "#version 330 core\n"
        "uniform mat4 gbufferModelView;\n"
        "uniform vec3 sunPosition;\n";
    const auto output = [&](const char* declaration) {
        source += qualifierOf(declaration) + "out " + declaration + ";\n";
    };
    output("vec2 texCoord");
    output("vec2 texcoord");
    output("vec3 upVec");
    output("vec3 sunVec");
    output("vec3 eastVec");
    output("float vlFactor");
    source += R"GLSL(void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    texCoord = p;
    texcoord = p;
    upVec = normalize(mat3(gbufferModelView) * vec3(0.0, 1.0, 0.0));
    sunVec = normalize(sunPosition);
    eastVec = normalize(mat3(gbufferModelView) * vec3(1.0, 0.0, 0.0));
    vlFactor = 1.0;
}
)GLSL";
    return source;
}

// "A && !B" -> "defined(A) && !defined(B)" (true and false stay).
std::string definedOf(const std::string& condition) {
    std::string out;
    for (std::size_t i = 0; i < condition.size();) {
        const auto word = [&](std::size_t at) { return std::isalnum(static_cast<unsigned char>(condition[at])) != 0 || condition[at] == '_'; };
        if (!word(i)) {
            out += condition[i++];
            continue;
        }
        std::size_t end = i;
        while (end < condition.size() && word(end)) ++end;
        const std::string name = condition.substr(i, end - i);
        if (name == "true" || name == "false") out += name == "true" ? "1" : "0";
        else if (std::isdigit(static_cast<unsigned char>(name[0])) != 0) out += name;
        else out += "defined(" + name + ")";
        i = end;
    }
    return out;
}

// A pack that fills its voxel volume in a geometry shader (rethinking-voxels' shadow.gsh): those are not run, and its compute
// programs would light the world from an empty volume, which is black.
bool voxelizesInGeometry(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    return packs.readShaderFile(pack, "shaders/world0/shadow.gsh").has_value() || packs.readShaderFile(pack, "shaders/shadow.gsh").has_value();
}

std::vector<IrisCompute> readIrisComputes(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    const auto readFile = [&packs, &pack](const std::string& path) { return packs.readShaderFile(pack, "shaders/" + path); };
    if (voxelizesInGeometry(packs, pack)) return {};
    const IrisProperties properties = readIrisProperties(packs, pack);
    std::string folder;
    for (const ProgramSpec& spec : allPrograms()) {
        if (readFile("world0/" + spec.name + ".fsh") || readFile("world0/" + spec.name + ".vsh")) {
            folder = "world0/";
            break;
        }
    }
    std::vector<std::string> bases = {"setup", "begin", "shadowcomp", "prepare", "deferred", "composite", "final"};
    for (const char* stage : {"shadowcomp", "prepare", "deferred", "composite"}) {
        for (int i = 1; i <= 99; ++i) bases.push_back(stage + std::to_string(i));
    }
    std::vector<IrisCompute> out;
    for (const std::string& base : bases) {
        for (int letter = -1; letter < 26; ++letter) {
            const std::string name = letter < 0 ? base : base + "_" + static_cast<char>('a' + letter);
            const std::string file = folder + name + ".csh";
            if (!readFile(file)) {
                if (letter < 0) continue;  // (a pass may have only the lettered ones)
                break;
            }
            if (const auto it = properties.enabled.find(name); it != properties.enabled.end() && !it->second) continue;
            // A condition is asked of the program's own source: every option named in it is on when the source ends up defining it.
            std::string probe = file;
            if (const auto it = properties.conditions.find(name); it != properties.conditions.end()) probe = "falcon_probe.glsl";
            const auto withCondition = [&](const std::string& path) -> std::optional<std::string> {
                if (path != "falcon_probe.glsl") return readFile(path);
                return "#include \"/" + file + "\"\n#if " + definedOf(properties.conditions.at(name)) + "\nFALCON_PROGRAM_ON\n#endif\n";
            };
            GlslPreprocessor preprocessor(withCondition, environment(ProgramSpec{base, false, true, true, true}, false));
            auto result = preprocessor.run(probe);
            if (probe != file) {
                const std::size_t on = result.source.rfind("FALCON_PROGRAM_ON");
                if (on == std::string::npos) continue;
                result.source.erase(on, std::strlen("FALCON_PROGRAM_ON"));
            }
            if (hasMain(result.source)) out.push_back(IrisCompute{name, base, computeSource(result.source)});
            else if (!result.errors.empty()) log::line("shaders: '%s': %s: %s\n", pack.name.c_str(), file.c_str(), result.errors.front().c_str());
        }
    }
    return out;
}

std::vector<IrisTexture> readIrisTextures(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    std::vector<IrisTexture> out;
    const auto props = readPropertiesText(packs, pack);
    if (!props) return out;

    const auto trim = [](std::string_view s) {
        const auto a = s.find_first_not_of(" \t\r\n");
        if (a == std::string_view::npos) return std::string_view{};
        const auto b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };

    std::size_t pos = 0;
    while (pos < props->size()) {
        const std::size_t nl = props->find('\n', pos);
        const std::string_view line = trim(std::string_view(*props).substr(pos, nl == std::string::npos ? props->size() - pos : nl - pos));
        pos = nl == std::string::npos ? props->size() : nl + 1;
        if (line.empty() || line[0] == '#') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        std::vector<std::string> words;
        {
            std::istringstream in{std::string(line.substr(eq + 1))};
            for (std::string word; in >> word;) words.push_back(std::move(word));
        }
        if (words.empty()) continue;
        const auto number = [&words](std::size_t i) { return std::atoi(words[i].c_str()); };

        // image.<name> = <sampler> <format> <internal format> <type> <clear> <relative> <width> <height> [<depth>]: an image the pack's
        // programs write and read. Writing them is not supported; the sampler still has to be a texture of the right shape (all zero),
        // or a 3D sampler shares a unit with a flat one and every draw of the program fails.
        if (line.rfind("image.", 0) == 0) {
            if (words.size() < 8 || words[0] == "none") continue;
            IrisTexture t;
            t.sampler = words[0];
            // The image is never written on D3D9 (no image stores), so keep one zero texel of a
            // plain colour format: the pack only needs a bound texture of the matching target.
            t.internalFormat = "RGBA8";
            t.pixelFormat = "RGBA";
            t.pixelType = "UNSIGNED_BYTE";
            t.width = t.height = 1;
            t.depth = words.size() >= 9 ? 1 : 0;
            t.raw.assign(4, 0);
            if (!voxelizesInGeometry(packs, pack)) t.imageName = std::string(trim(line.substr(6, eq - 6)));
            t.imageFormat = words[2];
            t.imageClear = words[4] == "true";
            t.imageRelative = words[5] == "true";
            if (t.imageRelative) {
                t.imageScaleX = static_cast<float>(std::atof(words[6].c_str()));
                t.imageScaleY = static_cast<float>(std::atof(words[7].c_str()));
            } else {
                t.imageWidth = number(6);
                t.imageHeight = number(7);
                t.imageDepth = words.size() >= 9 ? number(8) : 0;
            }
            out.push_back(std::move(t));
            continue;
        }

        IrisTexture t;
        if (line.rfind("customTexture.", 0) == 0) {
            t.sampler = std::string(trim(line.substr(14, eq - 14)));
        } else if (line.rfind("texture.", 0) == 0) {
            const std::string_view key = trim(line.substr(8, eq - 8));  // after "texture."
            const std::size_t dot = key.find('.');
            if (dot == std::string_view::npos) {
                t.sampler = std::string(key);
            } else {
                t.stage = std::string(key.substr(0, dot));
                t.sampler = std::string(key.substr(dot + 1));
            }
            if (t.sampler == "noise") t.sampler = "noisetex";
        } else {
            continue;
        }
        if (t.sampler.empty()) continue;

        const std::string& file = words[0];
        if (file.find(':') != std::string::npos) {
            t.resource = file;
        } else if (words.size() >= 6 && words[1].rfind("TEXTURE_", 0) == 0) {
            const bool volume = words[1] == "TEXTURE_3D";
            const std::size_t sizes = volume ? 3 : words[1] == "TEXTURE_1D" ? 1 : 2;
            if (words.size() < 3 + sizes + 2) continue;
            t.internalFormat = words[2];
            t.width = number(3);
            t.height = sizes >= 2 ? number(4) : 1;
            t.depth = volume ? number(5) : 0;
            t.pixelFormat = words[3 + sizes];
            t.pixelType = words[4 + sizes];
            std::string path = file;
            while (!path.empty() && path.front() == '/') path.erase(path.begin());
            auto bytes = packs.readShaderFile(pack, "shaders/" + path);
            if (!bytes) bytes = packs.readShaderFile(pack, path);
            if (!bytes) continue;
            t.raw.assign(bytes->begin(), bytes->end());
        } else {
            auto img = packs.readShaderImage(pack, file);
            if (!img) continue;
            t.image = std::move(*img);
        }
        out.push_back(std::move(t));
    }
    return out;
}

}  // namespace falcon
