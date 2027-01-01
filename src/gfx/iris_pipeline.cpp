#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/gfx/shader_build.hpp"

#include "falcon/assets/image.hpp"

#include "falcon/render/block_models.hpp"
#include "falcon/shaderpacks/iris_blocks.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/version.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace falcon {
namespace {

// The kinds of value a Pass's uniform cache holds (the GLSL type of the uniform at a location).
constexpr unsigned char kIrisUniformFloat = 1;
constexpr unsigned char kIrisUniformInt = 2;
constexpr unsigned char kIrisUniformVec2 = 3;
constexpr unsigned char kIrisUniformVec3 = 4;
constexpr unsigned char kIrisUniformVec4 = 5;
constexpr unsigned char kIrisUniformIVec2 = 6;
constexpr unsigned char kIrisUniformIVec3 = 7;
constexpr unsigned char kIrisUniformMat4 = 8;

// FALCON_GL_CHECK=1: report the first OpenGL error the pack's pipeline causes, with the stage it was seen at.
void checkGl(const char* where) {
    if (std::getenv("FALCON_GL_CHECK") == nullptr) return;
    const gl::GLenum error = gl::GetError();
    if (error != 0) std::fprintf(stderr, "[iris] OpenGL error 0x%04X entering %s\n", static_cast<unsigned>(error), where);
}

// (GL 3.3 levels gl.hpp does not name, because the game's own renderer never uses them.)
constexpr gl::GLenum kRGB = 0x1907;
constexpr gl::GLenum kRGB8 = 0x8051;
constexpr gl::GLenum kRGB8_SNORM = 0x8F96;
constexpr gl::GLenum kRGBA8_SNORM = 0x8F97;
constexpr gl::GLenum kRGB16 = 0x8054;
constexpr gl::GLenum kRGBA16 = 0x805B;
constexpr gl::GLenum kRGB16F = 0x881B;
constexpr gl::GLenum kRGB32F = 0x8815;
constexpr gl::GLenum kRGBA32F = 0x8814;
constexpr gl::GLenum kRG8 = 0x822B;
constexpr gl::GLenum kR16F = 0x822D;
constexpr gl::GLenum kR32F = 0x822E;
constexpr gl::GLenum kRG32F = 0x8230;
constexpr gl::GLenum kR11F_G11F_B10F = 0x8C3A;
constexpr gl::GLenum kRGB10_A2 = 0x8059;
constexpr gl::GLenum kBYTE = 0x1400;
constexpr gl::GLenum kSHORT = 0x1402;
constexpr gl::GLenum kUNSIGNED_SHORT = 0x1403;
constexpr gl::GLenum kFLOAT = 0x1406;
constexpr gl::GLenum kHALF_FLOAT = 0x140B;
constexpr gl::GLenum kDEPTH_STENCIL = 0x84F9;
constexpr gl::GLenum kUNSIGNED_INT_24_8 = 0x84FA;
constexpr gl::GLenum kDEPTH24_STENCIL8 = 0x88F0;
constexpr gl::GLenum kDEPTH_ATTACHMENT = 0x8D00;
constexpr gl::GLenum kDEPTH_STENCIL_ATTACHMENT = 0x821A;
constexpr gl::GLenum kDEPTH_COMPONENT = 0x1902;
constexpr gl::GLenum kNEAREST = 0x2600;
constexpr gl::GLenum kLINEAR = 0x2601;
constexpr gl::GLenum kREPEAT = 0x2901;
constexpr gl::GLenum kCLAMP = 0x812F;
constexpr gl::GLenum kTEXTURE0 = 0x84C0;
constexpr gl::GLenum kUNSIGNED_INT_10_10_10_2 = 0x8036;
constexpr gl::GLenum kCOLOR_ATTACHMENT0 = 0x8CE0;
constexpr gl::GLenum kTEXTURE_COMPARE_MODE = 0x884C;
constexpr gl::GLenum kTEXTURE_SWIZZLE_A = 0x8E45;
constexpr gl::GLenum kCOMPARE_REF_TO_TEXTURE = 0x884E;
constexpr gl::GLenum kTEXTURE_COMPARE_FUNC = 0x884D;
constexpr gl::GLenum kREAD_FRAMEBUFFER = 0x8CA8;
constexpr gl::GLenum kDRAW_FRAMEBUFFER = 0x8CA9;
constexpr int kShadowSize = 2048;  // (the pack's shadow map: one texel per 1/8 block over 160 blocks)
constexpr gl::GLenum kSRGB8_ALPHA8 = 0x8C43;
constexpr gl::GLenum kFRAMEBUFFER_SRGB = 0x8DB9;

// The per-object program a gbuffers name is drawn with, or -1 for a program that is not one of them
// (the chunks, the shadow map and the screen passes are handled elsewhere).
int objectIndexOf(const std::string& name) {
    if (name == "gbuffers_entities" || name == "gbuffers_entities_glowing") return static_cast<int>(IrisObject::Entities);
    if (name == "gbuffers_hand") return static_cast<int>(IrisObject::Hand);
    if (name == "gbuffers_hand_water") return static_cast<int>(IrisObject::HandWater);
    if (name == "gbuffers_weather") return static_cast<int>(IrisObject::Weather);
    if (name == "gbuffers_block") return static_cast<int>(IrisObject::Block);
    if (name == "gbuffers_beaconbeam") return static_cast<int>(IrisObject::BeaconBeam);
    if (name == "gbuffers_line") return static_cast<int>(IrisObject::Line);
    if (name == "gbuffers_damagedblock") return static_cast<int>(IrisObject::DamagedBlock);
    if (name == "gbuffers_lightning") return static_cast<int>(IrisObject::Lightning);
    if (name == "gbuffers_basic" || name == "gbuffers_textured" || name == "gbuffers_textured_lit") return -1;
    return -1;
}

// What renderStage a program of each object runs with (the game's own list, MC_RENDER_STAGE_*).
int objectStage(IrisObject which) {
    switch (which) {
        case IrisObject::Entities: return 9;       // ENTITIES
        case IrisObject::Hand: return 14;          // HAND_SOLID
        case IrisObject::HandWater: return 21;     // HAND_TRANSLUCENT
        case IrisObject::Weather: return 19;       // RAIN_SNOW
        case IrisObject::Block: return 10;         // BLOCK_ENTITIES
        case IrisObject::BeaconBeam: return 10;    // (the game draws a beam as a block entity)
        case IrisObject::Line: return 12;          // OUTLINE
        case IrisObject::DamagedBlock: return 11;  // DESTROY
        case IrisObject::Lightning: return 19;     // (the weather's stage)
        default: return 0;                         // NONE
    }
}

// Whether such a program's outputs blend by default: the weather, the hand under water, the beam and
// a bolt are see-through; the entities, the hand and the cracks are not.
bool objectBlends(IrisObject which) {
    return which == IrisObject::Weather || which == IrisObject::HandWater || which == IrisObject::BeaconBeam ||
           which == IrisObject::Lightning || which == IrisObject::Line;
}

const IrisBlendFactors* blendFactorsFor(const std::map<int, IrisBlendFactors>& factors, int index) {
    if (const auto it = factors.find(index); it != factors.end()) return &it->second;
    if (const auto it = factors.find(-1); it != factors.end()) return &it->second;
    return nullptr;
}

void applyBlendFactors(const IrisBlendFactors* factors, gl::GLenum srcRgb, gl::GLenum dstRgb, gl::GLenum srcAlpha, gl::GLenum dstAlpha) {
    if (factors != nullptr) {
        gl::BlendFuncSeparate(static_cast<gl::GLenum>(factors->srcRgb), static_cast<gl::GLenum>(factors->dstRgb),
                              static_cast<gl::GLenum>(factors->srcAlpha), static_cast<gl::GLenum>(factors->dstAlpha));
    } else {
        gl::BlendFuncSeparate(srcRgb, dstRgb, srcAlpha, dstAlpha);
    }
}


struct BufferFormat {
    const char* name;
    gl::GLenum internal;
    gl::GLenum format;
    gl::GLenum type;
};

// The formats the packs name in their colortexNFormat declarations.
constexpr BufferFormat kFormats[] = {
    {"RGBA8", gl::RGBA8, gl::RGBA, gl::UNSIGNED_BYTE},
    {"RGB8", kRGB8, kRGB, gl::UNSIGNED_BYTE},
    {"RGB8_SNORM", kRGB8_SNORM, kRGB, kBYTE},
    {"RGBA8_SNORM", kRGBA8_SNORM, gl::RGBA, kBYTE},
    {"RGB16", kRGB16, kRGB, kUNSIGNED_SHORT},
    {"RGBA16", kRGBA16, gl::RGBA, kUNSIGNED_SHORT},
    {"RGB16F", kRGB16F, kRGB, kHALF_FLOAT},
    {"RGBA16F", gl::RGBA16F, gl::RGBA, kHALF_FLOAT},
    {"RGB32F", kRGB32F, kRGB, kFLOAT},
    {"RGBA32F", kRGBA32F, gl::RGBA, kFLOAT},
    // D3D9 has no integer render targets: 32-bit integer buffers are drawn into as 32-bit floats and the
    // translated shaders carry the integer values numerically (the translator turns bit casts and packs into
    // exact small integers, and the writes/reads convert to and from float).
    {"RGBA32UI", kRGBA32F, gl::RGBA, kFLOAT},
    {"RGBA32I", kRGBA32F, gl::RGBA, kFLOAT},
    {"RG32UI", kRG32F, gl::RG, kFLOAT},
    {"RG32I", kRG32F, gl::RG, kFLOAT},
    {"R32UI", kR32F, gl::RED, kFLOAT},
    {"R32I", kR32F, gl::RED, kFLOAT},
    {"R8", gl::R8, gl::RED, gl::UNSIGNED_BYTE},
    {"RG8", kRG8, gl::RG, gl::UNSIGNED_BYTE},
    {"R16F", kR16F, gl::RED, kHALF_FLOAT},
    {"RG16F", gl::RG16F, gl::RG, kHALF_FLOAT},
    {"R32F", kR32F, gl::RED, kFLOAT},
    {"RG32F", kRG32F, gl::RG, kFLOAT},
    {"R11F_G11F_B10F", kR11F_G11F_B10F, kRGB, kFLOAT},
    {"RGB10_A2", kRGB10_A2, gl::RGBA, kUNSIGNED_INT_10_10_10_2},
    {"RGB10", 0x8052, kRGB, kUNSIGNED_SHORT},
    {"R16", 0x822A, gl::RED, kUNSIGNED_SHORT},
    {"RG16", 0x822C, gl::RG, kUNSIGNED_SHORT},
    {"R8_SNORM", 0x8F94, gl::RED, kBYTE},
    {"RG8_SNORM", 0x8F95, gl::RG, kBYTE},
    {"R16_SNORM", 0x8F98, gl::RED, kSHORT},
    {"RG16_SNORM", 0x8F99, gl::RG, kSHORT},
    {"RGB16_SNORM", 0x8F9A, kRGB, kSHORT},
    {"RGBA16_SNORM", 0x8F9B, gl::RGBA, kSHORT},
    {"RGB9_E5", 0x8C3D, kRGB, kFLOAT},
};

// What a phone can draw into. OpenGL ES has no signed-normalised and no three-channel float render targets; the normalised 16-bit ones
// come with an extension nearly every phone has (packs pack numbers into them, which a half float does not hold), and 32-bit floats filter
// only with another. Each of the rest is swapped for the nearest every ES 3.2 card takes.
const char* esStandIn(const std::string& name) {
    const char* listed = reinterpret_cast<const char*>(gl::GetString(0x1F03));  // GL_EXTENSIONS
    const std::string extensions = listed != nullptr ? listed : "";
    const bool norm16 = extensions.find("GL_EXT_texture_norm16") != std::string::npos;
    const bool floatLinear = extensions.find("GL_OES_texture_float_linear") != std::string::npos;
    if (name == "RGB8") return "RGBA8";
    // (without the extension, 32-bit floats hold all sixteen bits where half floats do not)
    if (name == "RGB16" || name == "RGB10") return norm16 ? "RGBA16" : floatLinear ? "RGBA32F" : "RGBA16F";
    if (!norm16) {
        if (name == "RGBA16") return floatLinear ? "RGBA32F" : "RGBA16F";
        if (name == "R16") return floatLinear ? "R32F" : "R16F";
        if (name == "RG16") return floatLinear ? "RG32F" : "RG16F";
    }
    if (name == "RGB16F") return "R11F_G11F_B10F";
    for (const char* wide : {"RGB8_SNORM", "RGBA8_SNORM", "RGB9_E5"}) {
        if (name == wide) return "RGBA16F";
    }
    if (name == "R8_SNORM") return "R16F";
    if (name == "RG8_SNORM") return "RG16F";
    if (name == "RGB32F") return floatLinear ? "RGBA32F" : "RGBA16F";
    if (!floatLinear) {
        if (name == "RGBA32F") return "RGBA16F";
        if (name == "R32F") return "R16F";
        if (name == "RG32F") return "RG16F";
    }
    return nullptr;
}

const BufferFormat* formatNamed(const std::string& asked) {
    const char* other = gl::glesMode() ? esStandIn(asked) : nullptr;
    const std::string name = other != nullptr ? std::string(other) : asked;
    for (const BufferFormat& format : kFormats) {
        if (name == format.name) return &format;
    }
    return nullptr;
}

// "const int colortex3Format = RGBA8;" anywhere in the program (packs keep them in a lib).
constexpr const char* kOldNames[] = {"gcolor", "gdepth", "gnormal", "composite", "gaux1", "gaux2", "gaux3", "gaux4"};

std::string formatOf(const std::string& source, int index) {
    std::size_t pos = source.find("colortex" + std::to_string(index) + "Format");
    if (pos == std::string::npos && index < 8) pos = source.find(std::string(kOldNames[index]) + "Format");
    if (pos == std::string::npos) return {};
    pos = source.find('=', pos);
    if (pos == std::string::npos) return {};
    ++pos;
    while (pos < source.size() && std::isspace(static_cast<unsigned char>(source[pos])) != 0) ++pos;
    const std::size_t start = pos;
    while (pos < source.size() && (std::isalnum(static_cast<unsigned char>(source[pos])) != 0 || source[pos] == '_')) ++pos;
    return source.substr(start, pos - start);
}

// "const bool colortex2Clear = false;" (Iris clears every colortex by default unless told false.)
bool clearOf(const std::string& source, int index) {
    std::size_t pos = source.find("colortex" + std::to_string(index) + "Clear");
    if (pos == std::string::npos && index < 8) pos = source.find(std::string(kOldNames[index]) + "Clear");  // (gaux3Clear is colortex6's)
    if (pos == std::string::npos) return true;
    pos = source.find('=', pos);
    if (pos == std::string::npos) return true;
    ++pos;
    while (pos < source.size() && std::isspace(static_cast<unsigned char>(source[pos])) != 0) ++pos;
    return source.compare(pos, 5, "false") != 0;
}

// "const int shadowcolor0Format = RGBA8;" (the buffer a pack writes its coloured shadows into)
std::string shadowFormatOf(const std::string& source, int index) {
    const std::string key = "shadowcolor" + std::to_string(index) + "Format";
    std::size_t pos = source.find(key);
    if (pos == std::string::npos) return {};
    pos = source.find('=', pos);
    if (pos == std::string::npos) return {};
    ++pos;
    while (pos < source.size() && std::isspace(static_cast<unsigned char>(source[pos])) != 0) ++pos;
    const std::size_t start = pos;
    while (pos < source.size() && (std::isalnum(static_cast<unsigned char>(source[pos])) != 0 || source[pos] == '_')) ++pos;
    return source.substr(start, pos - start);
}

Matrix4f inverse(const Matrix4f& matrix) {
    const float* m = matrix.m.data();
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float determinant = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    Matrix4f result = Matrix4f::identity();
    if (std::fabs(determinant) < 1e-12f) return result;
    determinant = 1.0f / determinant;
    for (int i = 0; i < 16; ++i) result.m[static_cast<std::size_t>(i)] = inv[i] * determinant;
    return result;
}

// The color the shaders read from a sampler: the buffer it names.
gl::GLenum attachmentOf(int index) {
    return static_cast<gl::GLenum>(kCOLOR_ATTACHMENT0 + static_cast<gl::GLenum>(index));
}

const char* const kFullscreenVertex = R"GLSL(#version 330 core
%(body)svoid main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    texCoord = p;
    texcoord = p;
    upVec = uUpVec;
    sunVec = uSunVec;
    eastVec = uEastVec;
    vlFactor = 1.0;
}
)GLSL";

}  // namespace

IrisPipeline::~IrisPipeline() { release(); }

void IrisPipeline::release() {
    for (Pass* geometry : {&terrain_, &water_, &clouds_, &skybasic_, &skytextured_, &shadow_, &shadowWater_, &lodTerrain_, &lodWater_}) {
        if (geometry->fbo != 0) gl::DeleteFramebuffers(1, &geometry->fbo);
        if (geometry->program != 0) gl::DeleteProgram(geometry->program);
        if (geometry->timing.query != 0) gl::DeleteQueries(1, &geometry->timing.query);
        *geometry = {};
    }
    for (Pass& object : objects_) {
        if (object.fbo != 0) gl::DeleteFramebuffers(1, &object.fbo);
        if (object.program != 0) gl::DeleteProgram(object.program);
        if (object.timing.query != 0) gl::DeleteQueries(1, &object.timing.query);
        object = {};
    }
    objectViewSet_ = false;
    if (shadowFbo_ != 0) gl::DeleteFramebuffers(1, &shadowFbo_);
    if (shadowDepth1Fbo_ != 0) gl::DeleteFramebuffers(1, &shadowDepth1Fbo_);
    if (atlas_ != 0) gl::DeleteTextures(1, &atlas_);
    if (lodAtlas_ != 0) gl::DeleteTextures(1, &lodAtlas_);
    lodAtlas_ = 0;
    shadowFbo_ = shadowDepth1Fbo_ = atlas_ = lightmap_ = 0;
    atlasLayers_ = 0;
    atlasTile_ = 0;
    inShadow_ = false;
    for (Pass& pass : passes_) {
        if (pass.fbo != 0) gl::DeleteFramebuffers(1, &pass.fbo);
        if (pass.program != 0) gl::DeleteProgram(pass.program);
        if (pass.timing.query != 0) gl::DeleteQueries(1, &pass.timing.query);
    }
    passes_.clear();
    for (Timing* timing : {&shadowTiming_, &opaqueTiming_, &waterTiming_}) {
        if (timing->query != 0) gl::DeleteQueries(1, &timing->query);
        *timing = {};
    }
    timingFrames_ = 0;
    stateValues_.clear();
    for (Target& target : colortex_) {
        if (target.texture != 0) gl::DeleteTextures(1, &target.texture);
        if (target.altTexture != 0) gl::DeleteTextures(1, &target.altTexture);
        target = {};
    }
    for (auto& [name, target] : targets_) {
        if (target.texture != 0) gl::DeleteTextures(1, &target.texture);
    }
    targets_.clear();
    if (sceneFbo_ != 0) gl::DeleteFramebuffers(1, &sceneFbo_);
    if (sceneDepth_ != 0) gl::DeleteTextures(1, &sceneDepth_);
    if (opaqueDepthFbo_ != 0) gl::DeleteFramebuffers(1, &opaqueDepthFbo_);
    if (opaqueDepth_ != 0) gl::DeleteTextures(1, &opaqueDepth_);
    if (handlessDepthFbo_ != 0) gl::DeleteFramebuffers(1, &handlessDepthFbo_);
    if (handlessDepth_ != 0) gl::DeleteTextures(1, &handlessDepth_);
    if (targetsFbo_ != 0) gl::DeleteFramebuffers(1, &targetsFbo_);
    if (compositeFbo_ != 0) gl::DeleteFramebuffers(1, &compositeFbo_);
    if (copyPass_.program != 0) gl::DeleteProgram(copyPass_.program);
    copyPass_ = {};
    if (vertexShader_ != 0) gl::DeleteShader(vertexShader_);
    if (emptyVao_ != 0) gl::DeleteVertexArrays(1, &emptyVao_);
    if (skyVao_ != 0) gl::DeleteVertexArrays(1, &skyVao_);
    if (skyVbo_ != 0) gl::DeleteBuffers(1, &skyVbo_);
    if (cloudVao_ != 0) gl::DeleteVertexArrays(1, &cloudVao_);
    if (cloudVbo_ != 0) gl::DeleteBuffers(1, &cloudVbo_);
    if (skybasic_.fbo != 0) gl::DeleteFramebuffers(1, &skybasic_.fbo);
    if (skybasic_.program != 0) gl::DeleteProgram(skybasic_.program);
    skybasic_ = {};
    for (const CustomTexture& ct : customTextures_) {
        if (ct.texture != 0) gl::DeleteTextures(1, &ct.texture);
    }
    customTextures_.clear();
    releaseComputes();
    images_.clear();  // (their textures went with the pack's pictures above)
    imageBytes_ = 0;
    for (StorageBuffer& buffer : buffers_) {
        if (buffer.name != 0) gl::DeleteBuffers(1, &buffer.name);
        buffer = {};
    }
    computed_.clear();
    computedNow_.clear();
    sceneFbo_ = sceneDepth_ = opaqueDepthFbo_ = opaqueDepth_ = handlessDepthFbo_ = handlessDepth_ = targetsFbo_ = compositeFbo_ = vertexShader_ = emptyVao_ = skyVao_ = skyVbo_ = 0;
    cloudVao_ = cloudVbo_ = 0;
    width_ = height_ = 0;
    colortexGeneration_ = 1;
    error_.clear();
}

void IrisPipeline::clear() {
    release();
    packName_.clear();
    // (setProperties() is called again after load: a pack's switches, consts and buffer sizes are its own)
    properties_ = {};
    colortexScale_ = {};
    colortexPixels_ = {};
    shadowSize_ = kShadowSize;
}

void IrisPipeline::setFrame(const IrisFrame& frame) {
    // What the frame before this one drew: a pack's temporal effects (its own TAA, motion blur) are
    // built on these being the previous frame's, not this one's.
    previousView_ = frame_.view;
    previousProjection_ = frame_.projection;
    previousCamera_ = frame_.camera;
    frame_ = frame;
    stateValues_ = irisStateValues(frame_, previousCamera_);
    written_ = 0;
    {  // centerDepthSmooth: the depth value the middle of the screen has, eased over about a second as Iris does
        const float d = std::max(frame.centerDistance, frame.nearPlane);
        const float now = std::clamp(0.5f * ((frame.projection.m[14] - frame.projection.m[10] * d) / d) + 0.5f, 0.0f, 1.0f);
        centerDepth_ = centerDepth_ < 0.0f ? now : centerDepth_ + (now - centerDepth_) * std::min(1.0f, frame.frameTime * 3.0f);
    }
    frame_.viewWidth = static_cast<float>(width_ > 0 ? width_ : 1280);
    frame_.viewHeight = static_cast<float>(height_ > 0 ? height_ : 720);
    // (the hand's own view is set by the hand renderer each frame, and forgotten here)
    objectViewSet_ = false;
    // The matrices a pass is given as inverses, made once a frame rather than once a pass.
    viewInverse_ = inverse(frame_.view);
    projectionInverse_ = inverse(frame_.projection);
    computedNow_ = evaluateIrisVectors(computed_, frame_);
}

void IrisPipeline::setComputedValues(const std::vector<IrisComputedValue>& values) {
    computed_ = values;
    computedNow_ = evaluateIrisVectors(computed_, frame_);
}

gl::GLint IrisPipeline::uniform(const Pass& pass, std::string_view name) const {
    const auto it = pass.uniforms.find(name);
    return it == pass.uniforms.end() ? -1 : it->second.location;
}

// What a program says about itself in its source: mipmapped buffers, depth-compared shadow maps, 3D samplers.
void IrisPipeline::scanSource(Pass& pass, const std::string& text) {
    const std::string* source = &text;
    for (int i = 0; i < 16; ++i) {
            std::size_t at = source->find("colortex" + std::to_string(i) + "MipmapEnabled");
            if (at == std::string::npos && i < 8) at = source->find(std::string(kOldNames[i]) + "MipmapEnabled");
            const std::size_t end = at == std::string::npos ? at : source->find(';', at);
            if (end == std::string::npos) continue;
            const std::string directive = source->substr(at, end - at);
            if (directive.find("true") != std::string::npos) {
                pass.mipmaps |= 1u << i;
                pass.mipmapsOff &= ~(1u << i);
            } else if (directive.find("false") != std::string::npos) {
                pass.mipmapsOff |= 1u << i;
                pass.mipmaps &= ~(1u << i);
            }
    }
    {
        for (std::size_t at = source->find("sampler2DShadow"); at != std::string::npos; at = source->find("sampler2DShadow", at + 1)) {
            std::size_t start = at + 15;
            while (start < source->size() && std::isspace(static_cast<unsigned char>((*source)[start])) != 0) ++start;
            std::size_t end = start;
            while (end < source->size() && (std::isalnum(static_cast<unsigned char>((*source)[end])) != 0 || (*source)[end] == '_')) ++end;
            pass.compared.insert(source->substr(start, end - start));
        }
        for (std::size_t at = source->find("sampler3D"); at != std::string::npos; at = source->find("sampler3D", at + 1)) {
            std::size_t start = at + 9;
            while (start < source->size() && std::isspace(static_cast<unsigned char>((*source)[start])) != 0) ++start;
            std::size_t end = start;
            while (end < source->size() && (std::isalnum(static_cast<unsigned char>((*source)[end])) != 0 || (*source)[end] == '_')) ++end;
            pass.volumes.insert(source->substr(start, end - start));
        }
    }

}

void IrisPipeline::lookUpUniforms(Pass& pass) const {
    // Every uniform location the pass can want, looked up once: a lookup per draw (the sampler
    // names alone used to be thirty driver calls a pass, a thousand a frame) is what this removes.
    static const char* const kSamplerNames[] = {
        "colortex0", "colortex1", "colortex2", "colortex3", "colortex4", "colortex5", "colortex6", "colortex7",
        "colortex8", "colortex9", "colortex10", "colortex11", "colortex12", "colortex13", "colortex14", "colortex15",
        "depthtex0", "depthtex1", "depthtex2", "shadowtex0", "shadowtex1", "shadowcolor0", "shadowcolor1", "noisetex",
        "gtexture", "textureAtlas", "texture", "tex", "lightmap", "normals", "specular",
        "gaux1", "gaux2", "gaux3", "gaux4", "gcolor", "gdepth", "gnormal",
        "composite", "gdepthtex", "shadow", "watershadow", "shadowcolor"};
    for (const char* name : kSamplerNames) pass.uniforms[name].location = gl::GetUniformLocation(pass.program, name);
    for (const char* name : {"gbufferModelView", "gbufferModelViewInverse", "gbufferProjection", "gbufferProjectionInverse",
                             "gbufferPreviousModelView", "gbufferPreviousProjection", "shadowModelView", "shadowModelViewInverse",
                             "shadowProjection", "shadowProjectionInverse", "modelViewMatrix", "modelViewMatrixInverse",
                             "projectionMatrix", "projectionMatrixInverse", "textureMatrix", "cameraPosition",
                             "previousCameraPosition", "cameraPositionInt", "cameraPositionFract",
                             "previousCameraPositionInt", "previousCameraPositionFract", "eyePosition", "sunPosition", "moonPosition", "upPosition", "shadowLightPosition",
                             "chunkOffset", "fogColor", "skyColor", "entityColor", "eyeBrightness", "eyeBrightnessSmooth",
                             "frameTimeCounter", "frameTime", "sunAngle", "shadowAngle", "rainStrength", "wetness",
                             "thunderStrength", "aspectRatio", "viewWidth", "viewHeight", "near", "far", "alphaTestRef",
                             "blindness", "nightVision", "screenBrightness", "darknessFactor", "darknessLightFactor",
                             "centerDepthSmooth", "frameCounter", "isEyeInWater", "heldItemId", "heldItemId2",
                             "heldBlockLightValue", "heldBlockLightValue2", "worldTime", "worldDay", "moonPhase",
                             "entityId", "blockEntityId", "currentRenderedItemId", "texelSize", "renderStage",
                             "falconAtlasRows", "atlasSize", "falconAlphaRef", "fogStart", "fogEnd",
                             "irisFog.color", "irisFog.start", "irisFog.end", "irisFog.scale", "irisFog.density",
                             "falconLodCell", "falconLodPass", "falconLodFloor", "falconLodWaterId", "falconLodHole"}) {
        pass.uniforms[name].location = gl::GetUniformLocation(pass.program, name);
    }
    for (const IrisStateValue& state : irisStateValues(IrisFrame{}, {})) pass.uniforms[state.name].location = gl::GetUniformLocation(pass.program, state.name);
    const auto locationOf = [&pass](const char* name) {
        const auto it = pass.uniforms.find(name);
        return it == pass.uniforms.end() ? -1 : it->second.location;
    };
    pass.chunkOffsetLocation = locationOf("chunkOffset");
    pass.lodCellLocation = locationOf("falconLodCell");
    pass.lodPassLocation = locationOf("falconLodPass");
    pass.lodFloorLocation = locationOf("falconLodFloor");
    pass.lodWaterIdLocation = locationOf("falconLodWaterId");
    pass.lodHoleLocation = locationOf("falconLodHole");
}

bool IrisPipeline::buildPass(const IrisProgram& program, Pass& pass, std::string& error, bool fullscreen, bool sprite, bool lod) {
    pass.name = program.name;
    pass.targets = program.drawBuffers.empty() ? std::vector<int>{0} : program.drawBuffers;
    pass.geometry = !fullscreen;
    pass.blend = program.blend;
    pass.blendFactors = program.blendFactors;
    pass.alphaTest = program.alphaTest;
    pass.alphaTestOff = program.alphaTestOff;
    pass.srgb = program.srgb;

    const std::string fragment = irisProgramSource(program, false, false, lod);
    // (a screen pass runs the pack's own vertex shader, which is where packs work out their exposure and light colours)
    const std::string vertex = fullscreen && program.vertexSource.empty() ? irisFullscreenVertexSource(fragment) : irisProgramSource(program, true, sprite, lod);
    if (vertex.find("void main") == std::string::npos) {
        error = program.name + ": the pack has no vertex shader for it";
        return false;
    }

    scanSource(pass, vertex);
    scanSource(pass, fragment);
    std::string why;
    pass.program = shader_build::program(vertex, fragment, why);
    if (pass.program == 0) {
        error = program.name + ": " + why;
        return false;
    }

    lookUpUniforms(pass);
    return true;
}

std::vector<IrisProgramSources> irisProgramSources(const std::vector<IrisProgram>& programs) {
    std::vector<IrisProgramSources> out;
    std::set<std::string> takenSlots;
    for (const IrisProgram& program : programs) {
        if (!program.enabled) continue;
        if (program.compute) continue;
        if (program.fragmentSource.empty()) continue;
        const std::string& name = program.name;
        const bool coreGeometry = name == "gbuffers_terrain" || name == "gbuffers_terrain_solid" ||
                                  name == "gbuffers_terrain_cutout" || name == "gbuffers_water" ||
                                  name == "gbuffers_clouds" || name == "gbuffers_skybasic" ||
                                  name == "gbuffers_skytextured" || name == "shadow" || name == "shadow_solid" ||
                                  name == "shadow_cutout" || name == "shadow_water";
        bool fullscreen = false;
        bool sprite = false;
        if (coreGeometry) {
            std::string slot;
            if (name.rfind("gbuffers_terrain", 0) == 0) slot = "terrain";
            else if (name == "gbuffers_water") slot = "water";
            else if (name == "gbuffers_clouds") slot = "clouds";
            else if (name == "gbuffers_skybasic") slot = "skybasic";
            else if (name == "gbuffers_skytextured") slot = "skytextured";
            else if (name == "shadow_water") slot = "shadow_water";
            else slot = "shadow";
            if (!takenSlots.insert(slot).second) continue;
            sprite = name == "gbuffers_clouds" || name == "gbuffers_skytextured";
        } else if (const int which = objectIndexOf(name); which >= 0) {
            if (!takenSlots.insert("object:" + std::to_string(which)).second) continue;
            sprite = true;
        } else {
            const bool geometry = name.rfind("gbuffers", 0) == 0 || name.rfind("shadow_", 0) == 0 || name.rfind("dh_", 0) == 0;
            if (geometry) continue;
            if (name.rfind("dh_", 0) == 0 || name.rfind("voxy", 0) == 0) continue;
            fullscreen = true;
        }
        const std::string fragment = irisProgramSource(program, false);
        const std::string vertex =
            fullscreen && program.vertexSource.empty() ? irisFullscreenVertexSource(fragment) : irisProgramSource(program, true, sprite);
        if (vertex.find("void main") == std::string::npos) continue;
        out.push_back(IrisProgramSources{name, vertex, fragment});
    }
    return out;
}

bool IrisPipeline::load(const std::vector<IrisProgram>& programs, const std::string& packName, std::string& error) {
    clear();
    error_.clear();
    packName_ = packName;
    // `const float sunPathRotation = -40.0;` in any program: how far the pack tilts the sun's path, in degrees
    sunTilt_ = 0.0f;
    for (const IrisProgram& program : programs) {
        const std::string& source = program.fragmentSource;
        const std::size_t at = source.find("const float sunPathRotation");
        const std::size_t equals = at == std::string::npos ? at : source.find('=', at);
        if (equals == std::string::npos) continue;
        sunTilt_ = std::strtof(source.c_str() + equals + 1, nullptr) * 3.14159265f / 180.0f;
        break;
    }
    const auto loadStarted = std::chrono::steady_clock::now();
    profiling_ = std::getenv("FALCON_IRIS_PROFILE") != nullptr;
    const char* stats = std::getenv("FALCON_IRIS_STATS");
    statsFrame_ = stats != nullptr ? std::atoi(stats) : 0;

    // Which buffers the pack's colortexNFormat and colortexNClear declarations ask for, and which
    // ones any program writes (a disabled one's buffer is cleared too: a pass that samples it must
    // read black, not an undefined picture).
    colortexWritten_.fill(false);
    bool srgbWindowAsked = false;
    for (int i = 0; i < 16; ++i) {
        std::string name;
        bool shouldClear = true;
        bool srgbWanted = false;
        for (const IrisProgram& program : programs) {
            if (name.empty()) name = formatOf(program.fragmentSource, i);
            if (!clearOf(program.fragmentSource, i) || !clearOf(program.vertexSource, i)) shouldClear = false;
            if (std::find(program.drawBuffers.begin(), program.drawBuffers.end(), i) != program.drawBuffers.end()) {
                colortexWritten_[static_cast<std::size_t>(i)] = true;
                if (program.srgb) srgbWanted = true;
            }
        }
        colortexClear_[static_cast<std::size_t>(i)] = shouldClear;
        Target& target = colortex_[static_cast<std::size_t>(i)];
        target.internal = gl::RGBA8;
        target.format = gl::RGBA;
        target.type = gl::UNSIGNED_BYTE;
        target.opaque = false;
        if (const BufferFormat* format = name.empty() ? nullptr : formatNamed(name)) {
            target.internal = format->internal;
            target.opaque = gl::glesMode() && name.rfind("RGB", 0) == 0 && name.rfind("RGBA", 0) != 0 && name != "RGB10_A2";
            target.format = format->format;
            target.type = format->type;
        }
        // The pack's //sRGB: the buffer that program writes is sRGB, so GL encodes what is written
        // and decodes what is sampled. colortex0 keeps a plain format: the sky, the clouds and the
        // LODs are drawn into it by the game's own shaders, which write display-ready colour, and
        // the scene's depth texture is the window's (a framebuffer needs attachments of one size).
        if (srgbWanted && name.empty()) {
            if (i == 0) {
                srgbWindowAsked = true;
            } else {
                target.internal = kSRGB8_ALPHA8;
                target.srgb = true;
            }
        }
    }
    if (srgbWindowAsked) {
        log::line("shaders: '%s' asks for colortex0 to be sRGB: it stays RGBA8 (the game draws the sky and the LODs into it)\n",
                  packName_.c_str());
    }

    std::string firstError;
    int skipped = 0;
    // The shadowcolor buffers a pack's shadow program writes (shadowcolor0Format and up).
    for (int i = 0; i < 2; ++i) {
        Target& target = shadowColorFormat_[static_cast<std::size_t>(i)];
        target.internal = gl::RGBA8;
        target.format = gl::RGBA;
        target.type = gl::UNSIGNED_BYTE;
        target.opaque = false;
        std::string name;
        for (const IrisProgram& program : programs) {
            if (name.empty()) name = shadowFormatOf(program.fragmentSource, i);
        }
        if (const BufferFormat* format = name.empty() ? nullptr : formatNamed(name)) {
            target.internal = format->internal;
            target.opaque = gl::glesMode() && name.rfind("RGB", 0) == 0 && name.rfind("RGBA", 0) != 0 && name != "RGB10_A2";
            target.format = format->format;
            target.type = format->type;
        }
    }
    // Every program the loop below will ask for is handed to the driver first, so one that compiles on several threads does.
    {
        std::vector<std::pair<std::string, std::string>> all;
        for (IrisProgramSources& s : irisProgramSources(programs)) all.emplace_back(std::move(s.vertex), std::move(s.fragment));
        for (const IrisProgram& program : programs) {
            if (!program.enabled || program.compute || program.fragmentSource.empty()) continue;
            if (program.name.rfind("gbuffers_terrain", 0) != 0 && program.name != "gbuffers_water") continue;
            all.emplace_back(irisProgramSource(program, true, false, true), irisProgramSource(program, false, false, true));  // (over the LODs)
        }
        shader_build::prewarm(all);
    }
    std::vector<std::string> byTheGame;  // (the gbuffers drawn by the game's own shaders, listed once)
    for (const IrisProgram& program : programs) {
        if (!program.enabled) continue;
        if (program.compute) continue;
        if (program.fragmentSource.empty()) continue;
        const std::string& name = program.name;
        // The programs the world's own geometry is drawn through (the game's chunks), and the
        // screen-space chain over them. Old OptiFine packs split a gbuffer by its faces
        // (gbuffers_terrain_solid/cutout) and its shadow program (shadow_solid/cutout): the first
        // one the pack has is the one the geometry is drawn with.
        const bool coreGeometry = name == "gbuffers_terrain" || name == "gbuffers_terrain_solid" ||
                                  name == "gbuffers_terrain_cutout" || name == "gbuffers_water" ||
                                  name == "gbuffers_clouds" || name == "gbuffers_skybasic" ||
                                  name == "gbuffers_skytextured" || name == "shadow" || name == "shadow_solid" ||
                                  name == "shadow_cutout" || name == "shadow_water";
        if (coreGeometry) {
            Pass pass;
            std::string why;
            // The clouds, the sun and the moon use the standard Iris sprite stream: their position,
            // colour, normal and light map, not the packed chunk stream the terrain is drawn from.
            const bool sprite = name == "gbuffers_clouds" || name == "gbuffers_skytextured";
            if (!buildPass(program, pass, why, false, sprite)) {
                log::warn("shaders", "'%s' pass %s did not compile: %s", packName_.c_str(), name.c_str(), why.c_str());
                if (name == "gbuffers_terrain") error = why;
                continue;
            }
            const auto keep = [](Pass& slot, Pass& built) {
                if (slot.program != 0) {  // (an old pack splits a gbuffer in two: this renderer draws one)
                    if (built.program != 0) gl::DeleteProgram(built.program);
                    built = {};
                    return;
                }
                slot = std::move(built);
            };
            // The same program over the far terrain. A pack whose program will not build that way keeps the game's own LODs.
            const auto lodPass = [&](Pass& slot) {
                if (slot.program != 0) return;
                Pass far;
                std::string farWhy;
                if (buildPass(program, far, farWhy, false, false, true)) slot = std::move(far);
                else log::warn("shaders", "'%s' pass %s did not compile for the LODs: %s", packName_.c_str(), name.c_str(), farWhy.c_str());
            };
            if (name.rfind("gbuffers_terrain", 0) == 0) {
                lodPass(lodTerrain_);
                keep(terrain_, pass);
            } else if (name == "gbuffers_water") {
                lodPass(lodWater_);
                keep(water_, pass);
            } else if (name == "gbuffers_clouds") {
                clouds_ = std::move(pass);
            } else if (name == "gbuffers_skybasic") {
                skybasic_ = std::move(pass);
            } else if (name == "gbuffers_skytextured") {
                skytextured_ = std::move(pass);
            } else if (name == "shadow_water") {
                shadowWater_ = std::move(pass);
            } else if (shadow_.program == 0) {
                shadow_ = std::move(pass);  // (shadow, else shadow_solid, else shadow_cutout)
            } else if (pass.program != 0) {
                gl::DeleteProgram(pass.program);  // (a second old split of the shadow pass)
                pass.program = 0;
            }
            continue;
        }
        const bool geometry = name.rfind("gbuffers", 0) == 0 || name.rfind("shadow_", 0) == 0 || name.rfind("dh_", 0) == 0;
        // The per-object gbuffers: the geometry the game's own shaders otherwise draw (the mobs, the
        // hand, the weather, the cracks, the selection, a bolt). Each is drawn from Iris's standard
        // vertex stream, so the pack's program is built with it.
        if (const int which = objectIndexOf(name); which >= 0) {
            Pass pass;
            std::string why;
            if (!buildPass(program, pass, why, false, true)) {
                log::warn("shaders", "'%s' pass %s did not compile: %s", packName_.c_str(), name.c_str(), why.c_str());
                continue;
            }
            Pass& slot = objects_[static_cast<std::size_t>(which)];
            if (slot.program != 0) {
                // (gbuffers_entities next to gbuffers_entities_glowing: one pass draws them all)
                gl::DeleteProgram(pass.program);
                continue;
            }
            slot = std::move(pass);
            continue;
        }
        if (geometry) {
            byTheGame.push_back(name);
            continue;
        }
        if (name.rfind("dh_", 0) == 0 || name.rfind("voxy", 0) == 0) continue;

        Pass pass;
        std::string why;
        if (!buildPass(program, pass, why, true)) {
            ++skipped;
            if (firstError.empty()) firstError = why;
            log::warn("shaders", "'%s' pass %s did not compile: %s", packName_.c_str(), name.c_str(), why.c_str());
            continue;
        }
        passes_.push_back(std::move(pass));
    }

    bool anyObject = false;
    for (const Pass& pass : objects_) anyObject = anyObject || pass.program != 0;
    if (passes_.empty() && terrain_.program == 0 && skybasic_.program == 0 && skytextured_.program == 0 &&
        clouds_.program == 0 && !anyObject) {
        error = firstError.empty() ? "the pack has no programs this renderer can run" : firstError;
        error_ = error;
        log::warn("shaders", "'%s': %s", packName_.c_str(), error_.c_str());
        return false;
    }

    // The fullscreen vertex shader is the same for every pass; it is built per pass because the
    // interpolation qualifiers must match the fragment shader's own declarations.
    if (emptyVao_ == 0) gl::GenVertexArrays(1, &emptyVao_);

    if (!byTheGame.empty()) {
        std::string names;
        for (const std::string& name : byTheGame) names += (names.empty() ? "" : ", ") + name;
        log::line("shaders: '%s': %s are drawn by the game's own shaders (no pack program for them)\n",
                  packName_.c_str(), names.c_str());
    }
    if (anyObject) {
        static const char* const kObjectNames[] = {"entities", "hand", "hand_water", "weather", "block",
                                                   "beaconbeam", "line", "damagedblock", "lightning", "basic", "textured", "textured_lit"};
        std::string names;
        for (std::size_t i = 0; i < kObjectCount; ++i) {
            if (objects_[i].program != 0) names += (names.empty() ? "" : ", ") + std::string(kObjectNames[i]);
        }
        log::line("shaders: '%s': draws its own %s\n", packName_.c_str(), names.c_str());
    }

    // A screen pass that did not compile is the pack's own missing piece (Complementary keeps
    // reserved, invalid placeholders); the pack still runs without it, so it is only a warning.
    shader_build::finish();
    log::line("shaders: '%s' loaded in %.2f s (%zu screen passes%s%s)\n", packName_.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - loadStarted).count(), passes_.size(),
              skipped > 0 ? (", " + std::to_string(skipped) + " failed").c_str() : "",
              clouds_.program != 0 ? ", clouds" : "");
    return true;
}

void IrisPipeline::setProperties(const IrisProperties& properties) {
    properties_ = properties;
    // size.buffer.*: what the pack wants its own buffers to be. colortex0 keeps the window's size
    // (the scene's depth texture is the window's, and every attachment of a framebuffer must have
    // the same size), and so does everything a geometry pass draws into.
    bool windowAsked = false;
    for (int i = 0; i < 16; ++i) {
        colortexScale_[static_cast<std::size_t>(i)] = {0.0f, 0.0f};
        colortexPixels_[static_cast<std::size_t>(i)] = {0, 0};
        const auto it = properties_.sizes.find("colortex" + std::to_string(i));
        if (it == properties_.sizes.end()) continue;
        if (i == 0) {
            windowAsked = true;
            continue;
        }
        if (it->second.absolute) {
            colortexPixels_[static_cast<std::size_t>(i)] = {it->second.width, it->second.height};
        } else {
            colortexScale_[static_cast<std::size_t>(i)] = {it->second.scale, it->second.scale};
        }
    }
    if (windowAsked) log::line("shaders: '%s' resizes colortex0: it stays the window's (the scene's depth is)\n", packName_.c_str());
    // The shadow map: size.buffer.shadow (Iris's spelling) or any of its textures, in texels.
    shadowSize_ = kShadowSize;
    for (const char* name : {"shadow", "shadowtex0", "shadowtex1", "shadowcolor0", "shadowcolor1"}) {
        const auto it = properties_.sizes.find(name);
        if (it == properties_.sizes.end()) continue;
        if (it->second.absolute) {
            shadowSize_ = std::clamp(std::max(it->second.width, it->second.height), 256, 8192);
        } else {
            shadowSize_ = std::clamp(static_cast<int>(std::lround(static_cast<float>(kShadowSize) * it->second.scale)), 256, 8192);
        }
        break;
    }
}

bool IrisPipeline::packSwitch(const char* name) const {
    const auto it = properties_.switches.find(name);
    return it == properties_.switches.end() ? true : it->second;
}

void IrisPipeline::setObjectView(const Matrix4f& modelView, const Matrix4f& projection) {
    objectView_ = modelView;
    objectProjection_ = projection;
    objectViewInverse_ = inverse(modelView);
    objectProjectionInverse_ = inverse(projection);
    objectViewSet_ = true;
}

bool IrisPipeline::objectActive(IrisObject which) const { return objects_[objectIndex(which)].program != 0; }

bool IrisPipeline::anyObjectActive() const {
    for (const Pass& pass : objects_) {
        if (pass.program != 0) return true;
    }
    return false;
}

std::array<float, 2> IrisPipeline::atlasUv(float layer, float u, float v, int corner) const {
    const float columns = 32.0f;
    const float tileX = std::fmod(layer, columns);
    const float tileY = std::floor(layer / columns);
    const float rows = static_cast<float>(std::max(32, atlasRows_));
    float x = (u * (1.0f / 1024.0f)) - std::floor(u * (1.0f / 1024.0f));
    float y = (v * (1.0f / 1024.0f)) - std::floor(v * (1.0f / 1024.0f));
    if (x == 0.0f && corner >= 2) x = 1.0f;
    if (y == 0.0f && (corner == 1 || corner == 2)) y = 1.0f;
    return {(x + tileX) * (1.0f / columns), (y + tileY) / rows};
}

void IrisPipeline::setSrgb(bool on) const {
    if (on) {
        gl::Enable(kFRAMEBUFFER_SRGB);
    } else {
        gl::Disable(kFRAMEBUFFER_SRGB);
    }
}

bool IrisPipeline::drawObjects(IrisObject which, gl::GLuint texture, const IrisCloudVertex* vertices, std::size_t count, int entityId,
                               gl::GLenum mode, bool hurt) {
    Pass& pass = objects_[objectIndex(which)];
    if (pass.program == 0 || count == 0 || sceneFbo_ == 0) return false;
    ensureCloudVao();
    pass.texture0 = texture;
    pass.stage = objectStage(which);
    pass.entityId = entityId;
    if (!use(pass, false)) return false;
    // Iris's entityColor is the game's overlay picture as a colour and a strength: red at 30% over what was hit, nothing otherwise. A pack mixes it
    // in itself, so it is set for every draw (a program keeps the last value).
    if (const auto it = pass.uniforms.find("entityColor"); it != pass.uniforms.end() && it->second.location >= 0) {
        gl::Uniform4f(it->second.location, hurt ? 1.0f : 0.0f, 0.0f, 0.0f, hurt ? 0.3f : 0.0f);
    }
    // Which of the pack's outputs blend: what shaders.properties says, else the stage's own default
    // (the weather and a bolt are see-through, a mob is not).
    bool firstBlend = false;
    for (std::size_t slot = 0; slot < pass.targets.size() && slot < 8; ++slot) {
        const int index = pass.targets[slot];
        bool blend = objectBlends(which);
        if (const auto it = pass.blend.find(index); it != pass.blend.end()) blend = it->second;
        else if (const auto all = pass.blend.find(-1); all != pass.blend.end()) blend = all->second;
        if (blend) gl::Enablei(gl::BLEND, static_cast<gl::GLuint>(slot));
        else gl::Disablei(gl::BLEND, static_cast<gl::GLuint>(slot));
        if (slot == 0) firstBlend = blend;
    }
    if (firstBlend) {
        gl::Enable(gl::BLEND);
        applyBlendFactors(blendFactorsFor(pass.blendFactors, pass.targets.empty() ? 0 : pass.targets[0]),
                          gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    } else {
        gl::Disable(gl::BLEND);
    }
    gl::BindVertexArray(cloudVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, cloudVbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(count * sizeof(IrisCloudVertex)), vertices, gl::STREAM_DRAW);
    gl::Viewport(0, 0, width_, height_);
    gl::DrawArrays(mode, 0, static_cast<gl::GLsizei>(count));
    gl::BindVertexArray(0);
    gl::Disable(gl::BLEND);
    current_ = nullptr;
    gl::UseProgram(0);
    setSrgb(false);
    // (the frame goes on into the scene's own buffers, as after the clouds)
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[0].texture, 0);
    return true;
}

void IrisPipeline::ensureTargets(int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (width_ == width && height_ == height && sceneFbo_ != 0) return;
    width_ = width;
    height_ = height;

    // The buffer the game draws into, and the depth a pack reads as depthtex0 / depthtex1.
    if (sceneFbo_ != 0) gl::DeleteFramebuffers(1, &sceneFbo_);
    if (sceneDepth_ != 0) gl::DeleteTextures(1, &sceneDepth_);
    if (opaqueDepthFbo_ != 0) gl::DeleteFramebuffers(1, &opaqueDepthFbo_);
    if (opaqueDepth_ != 0) gl::DeleteTextures(1, &opaqueDepth_);
    if (handlessDepthFbo_ != 0) gl::DeleteFramebuffers(1, &handlessDepthFbo_);
    if (handlessDepth_ != 0) gl::DeleteTextures(1, &handlessDepth_);
    const auto makeDepthTex = [&]() {
        gl::GLuint tex = 0;
        gl::GenTextures(1, &tex);
        gl::BindTexture(gl::TEXTURE_2D, tex);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kDEPTH24_STENCIL8), width, height, 0, kDEPTH_STENCIL,
                       kUNSIGNED_INT_24_8, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kNEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kNEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kCLAMP));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kCLAMP));
        return tex;
    };
    sceneDepth_ = makeDepthTex();
    opaqueDepth_ = makeDepthTex();
    gl::GenFramebuffers(1, &opaqueDepthFbo_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, opaqueDepthFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, opaqueDepth_, 0);
    handlessDepth_ = makeDepthTex();
    gl::GenFramebuffers(1, &handlessDepthFbo_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, handlessDepthFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, handlessDepth_, 0);
    gl::GenFramebuffers(1, &sceneFbo_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, sceneDepth_, 0);

    for (int i = 0; i < 16; ++i) {
        Target& target = colortex_[static_cast<std::size_t>(i)];
        if (target.texture != 0) gl::DeleteTextures(1, &target.texture);
        if (target.altTexture != 0) gl::DeleteTextures(1, &target.altTexture);
        // Both handles are gone: clear them before the live one is remade, or ensureAlt() would
        // see the old (deleted) ping-pong name and skip making the new one, leaving every
        // fullscreen pass after a resize to draw into a dead texture.
        target.texture = 0;
        target.altTexture = 0;
        // size.buffer.colortexN: a fraction of the window, an absolute size, or (0) the window's own.
        const float scaleX = colortexScale_[static_cast<std::size_t>(i)][0];
        const float scaleY = colortexScale_[static_cast<std::size_t>(i)][1];
        const int fixedX = colortexPixels_[static_cast<std::size_t>(i)][0];
        const int fixedY = colortexPixels_[static_cast<std::size_t>(i)][1];
        target.width = fixedX > 0 ? fixedX : scaleX > 0.0f ? std::max(1, static_cast<int>(std::lround(static_cast<float>(width) * scaleX))) : width;
        target.height = fixedY > 0 ? fixedY : scaleY > 0.0f ? std::max(1, static_cast<int>(std::lround(static_cast<float>(height) * scaleY))) : height;
        // Only the live buffer is made here: the second one is the full-screen passes' ping-pong
        // target, and most packs never write most of the sixteen (a float buffer of the screen's
        // size is tens of megabytes, and the screen used to carry two of every one of them).
        gl::GLuint tex = 0;
        gl::GenTextures(1, &tex);
        gl::BindTexture(gl::TEXTURE_2D, tex);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(target.internal), target.width, target.height, 0, target.format, target.type, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kCLAMP));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kCLAMP));
        if (target.opaque) gl::TexParameteri(gl::TEXTURE_2D, kTEXTURE_SWIZZLE_A, static_cast<gl::GLint>(gl::ONE));
        target.texture = tex;
        if (i == 0) gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, target.texture, 0);
    }

    // The shadow maps a pack samples, cleared to "nothing is shadowed" until the shadow pass exists.
    if (targetsFbo_ == 0) gl::GenFramebuffers(1, &targetsFbo_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetsFbo_);
    {
        const gl::GLenum one[1] = {kCOLOR_ATTACHMENT0};
        gl::DrawBuffers(1, one);
        gl::ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        for (const Target& target : colortex_) {
            if (target.texture == 0) continue;
            gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, target.texture, 0);
            gl::Clear(gl::COLOR_BUFFER_BIT);
        }
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, 0, 0);
    }
    for (const char* name : {"shadowtex0", "shadowtex1"}) {
        Target& target = targets_[name];
        if (target.texture == 0) gl::GenTextures(1, &target.texture);
        gl::BindTexture(gl::TEXTURE_2D, target.texture);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kDEPTH24_STENCIL8), shadowSize_, shadowSize_, 0, kDEPTH_STENCIL,
                       kUNSIGNED_INT_24_8, nullptr);
        // Packs declare these as sampler2DShadow and read them with texture(): that is a hardware depth
        // comparison, which a depth texture only does with the comparison mode switched on (without it
        // every lookup reads as 0, so the sun never lights anything).
        gl::TexParameteri(gl::TEXTURE_2D, kTEXTURE_COMPARE_MODE, static_cast<gl::GLint>(kCOMPARE_REF_TO_TEXTURE));
        gl::TexParameteri(gl::TEXTURE_2D, kTEXTURE_COMPARE_FUNC, static_cast<gl::GLint>(gl::LEQUAL));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kCLAMP));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kCLAMP));
        gl::DrawBuffers(0, nullptr);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, target.texture, 0);
        gl::Clear(gl::DEPTH_BUFFER_BIT);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, 0, 0);
    }

    for (int i = 0; i < 2; ++i) {
        Target& target = targets_["shadowcolor" + std::to_string(i)];
        const Target& format = shadowColorFormat_[static_cast<std::size_t>(i)];
        if (target.texture == 0) gl::GenTextures(1, &target.texture);
        gl::BindTexture(gl::TEXTURE_2D, target.texture);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(format.internal), shadowSize_, shadowSize_, 0,
                       format.format, format.type, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kCLAMP));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kCLAMP));
        if (format.opaque) gl::TexParameteri(gl::TEXTURE_2D, kTEXTURE_SWIZZLE_A, static_cast<gl::GLint>(gl::ONE));
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, target.texture, 0);
        const gl::GLenum buffers[] = {kCOLOR_ATTACHMENT0};
        gl::DrawBuffers(1, buffers);
        gl::ClearColor(1.0f, 1.0f, 1.0f, 1.0f);
        gl::Clear(gl::COLOR_BUFFER_BIT);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, 0, 0);
    }

    for (const auto& [name, texel] : {std::pair<const char*, std::array<unsigned char, 4>>{"normals", {128, 128, 255, 255}}, {"specular", {0, 0, 0, 0}}}) {
        Target& target = targets_[name];
        if (target.texture == 0) gl::GenTextures(1, &target.texture);
        gl::BindTexture(gl::TEXTURE_2D, target.texture);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, texel.data());
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kNEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kNEAREST));
    }

    // The noise a pack dithers and samples with: its own, made once.
    {
        Target& target = targets_["noisetex"];
        if (target.texture == 0) gl::GenTextures(1, &target.texture);
        gl::BindTexture(gl::TEXTURE_2D, target.texture);
        std::vector<unsigned char> noise(256 * 256 * 4);
        unsigned int state = 0x9E3779B9u;
        for (std::size_t i = 0; i < noise.size(); ++i) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            noise[i] = static_cast<unsigned char>(state >> 24);
        }
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), 256, 256, 0, gl::RGBA, gl::UNSIGNED_BYTE, noise.data());
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kREPEAT));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kREPEAT));
    }

    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    ++colortexGeneration_;  // (new colortex textures: every cached framebuffer attachment is stale)
    for (Pass* geometry : {&skybasic_, &skytextured_, &terrain_, &water_, &clouds_, &shadow_, &shadowWater_, &lodTerrain_, &lodWater_}) {
        if (geometry->fbo != 0) gl::DeleteFramebuffers(1, &geometry->fbo);
        geometry->fbo = 0;
    }
    for (Pass& pass : passes_) {
        if (pass.fbo != 0) gl::DeleteFramebuffers(1, &pass.fbo);
        pass.fbo = 0;
    }
    for (Pass& pass : objects_) {
        if (pass.fbo != 0) gl::DeleteFramebuffers(1, &pass.fbo);
        pass.fbo = 0;
    }
}

void IrisPipeline::ensureFbo(Pass& pass) {
    if (pass.fbo != 0) return;
    gl::GenFramebuffers(1, &pass.fbo);
    gl::BindFramebuffer(gl::FRAMEBUFFER, pass.fbo);
    std::vector<gl::GLenum> buffers;
    for (std::size_t slot = 0; slot < pass.targets.size(); ++slot) {
        const int index = pass.targets[slot];
        if (index < 0 || index >= 16) continue;
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, attachmentOf(static_cast<int>(slot)), gl::TEXTURE_2D,
                                 colortex_[static_cast<std::size_t>(index)].texture, 0);
        buffers.push_back(attachmentOf(static_cast<int>(slot)));
    }
    gl::DrawBuffers(static_cast<gl::GLsizei>(buffers.size()), buffers.data());
    if (pass.geometry) gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, sceneDepth_, 0);
    pass.attachedGeneration = colortexGeneration_;
    // A pass that writes two buffers of different sizes (size.buffer.colortex0=0.5 next to colortex1)
    // has no complete framebuffer in OpenGL: say so once, the driver would only drop the draw.
    if (!fboErrorLogged_ && gl::CheckFramebufferStatus(gl::FRAMEBUFFER) != 0x8CD5) {  // FRAMEBUFFER_COMPLETE
        fboErrorLogged_ = true;
        log::warn("shaders", "'%s': pass %s writes buffers that cannot share a framebuffer (their size.buffer sizes differ)",
                  packName_.c_str(), pass.name.c_str());
    }
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
}

// The second buffer of a ping-pong pair, made the first time a full-screen pass writes it (and
// cleared once: a shader that discards a pixel must not read the driver's leftovers there).
void IrisPipeline::ensureAlt(Target& target) {
    if (target.altTexture != 0 || target.texture == 0) return;
    gl::GLuint tex = 0;
    gl::GenTextures(1, &tex);
    gl::BindTexture(gl::TEXTURE_2D, tex);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(target.internal), target.width, target.height, 0,
                   target.format, target.type, nullptr);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kCLAMP));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kCLAMP));
    if (target.opaque) gl::TexParameteri(gl::TEXTURE_2D, kTEXTURE_SWIZZLE_A, static_cast<gl::GLint>(gl::ONE));
    target.altTexture = tex;
    if (targetsFbo_ == 0) gl::GenFramebuffers(1, &targetsFbo_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetsFbo_);
    const gl::GLenum one[1] = {kCOLOR_ATTACHMENT0};
    gl::DrawBuffers(1, one);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, tex, 0);
    gl::ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    gl::Clear(gl::COLOR_BUFFER_BIT);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, 0, 0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
}

// Swaps a colortex's ping-pong pair (the other side becomes what samplers read), as Iris's
// BufferFlipper does for a draw buffer, an explicit flip.<pass>.<buffer> and a <stage>_pre flip.
void IrisPipeline::flipBuffer(int index) {
    if (index < 0 || index >= 16) return;
    Target& target = colortex_[static_cast<std::size_t>(index)];
    if (target.texture == 0) return;
    ensureAlt(target);
    std::swap(target.texture, target.altTexture);
}

// flip.<stage>_pre.<buffer>=true: flip before the stage's first pass. Iris applies these to the
// ping-pong state but does not count them as "flipped at least once" for custom texture overrides.
void IrisPipeline::applyPreFlips(const std::string& stage) {
    const auto it = properties_.flips.find(stage);
    if (it == properties_.flips.end()) return;
    for (const auto& [buffer, shouldFlip] : it->second) {
        if (shouldFlip) flipBuffer(buffer);
    }
}

// Clears the pack's buffers before the frame is drawn: one clear for every eight of them (a clear
// per buffer was sixteen full-screen clear passes a frame). colortex0 is the scene's own, cleared
// with its depth in beginScene.
void IrisPipeline::clearColortex(const std::array<bool, 16>& mask) {
    if (targetsFbo_ == 0) return;
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetsFbo_);
    gl::DrawBuffers(0, nullptr);
    gl::GLenum attachments[8] = {};
    int attached = 0;
    const auto flush = [&]() {
        if (attached == 0) return;
        gl::DrawBuffers(attached, attachments);
        gl::ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        gl::Clear(gl::COLOR_BUFFER_BIT);
        for (int slot = 0; slot < attached; ++slot) gl::FramebufferTexture2D(gl::FRAMEBUFFER, attachments[slot], gl::TEXTURE_2D, 0, 0);
        attached = 0;
    };
    for (int i = 1; i < 16; ++i) {  // (colortex0 is cleared with the scene, where the sky goes)
        const std::size_t index = static_cast<std::size_t>(i);
        if (!mask[index] || colortex_[index].texture == 0) continue;
        attachments[attached] = attachmentOf(attached);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, attachments[attached], gl::TEXTURE_2D, colortex_[index].texture, 0);
        ++attached;
        if (attached == 8) flush();
    }
    flush();
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
}

gl::GLuint IrisPipeline::textureOf(const std::string& sampler) const {
    if (sampler.rfind("colortex", 0) == 0) {
        const int index = std::atoi(sampler.c_str() + 8);
        if (index >= 0 && index < 16) return colortex_[static_cast<std::size_t>(index)].texture;
    }
    if (sampler == "depthtex2") return handlessDepth_ != 0 ? handlessDepth_ : (opaqueDepth_ != 0 ? opaqueDepth_ : sceneDepth_);
    if (sampler == "depthtex1") return opaqueDepth_ != 0 ? opaqueDepth_ : sceneDepth_;
    if (sampler.rfind("depthtex", 0) == 0) return sceneDepth_;
    for (std::size_t i = 0; i < 4; ++i) {  // (gcolor, gdepth, gnormal, composite: the old names of colortex0..3)
        if (sampler == kOldNames[i]) return colortex_[i].texture;
    }
    if (sampler == "gdepthtex") return sceneDepth_;
    if (sampler == "shadow" || sampler == "watershadow") return textureOf("shadowtex0");
    if (sampler == "shadowcolor") return textureOf("shadowcolor0");
    if (sampler == "gaux1") return colortex_[4].texture;
    if (sampler == "gaux2") return colortex_[5].texture;
    if (sampler == "gaux3") return colortex_[6].texture;
    if (sampler == "gaux4") return colortex_[7].texture;
    const auto it = targets_.find(sampler);
    if (it != targets_.end()) return it->second.texture;
    return 0;
}

void IrisPipeline::setCustomTextures(const std::vector<IrisTexture>& textures) {
    for (const CustomTexture& ct : customTextures_) {
        if (ct.texture != 0) gl::DeleteTextures(1, &ct.texture);
    }
    customTextures_.clear();
    volumes_.clear();
    images_.clear();
    imageBytes_ = 0;
    constexpr gl::GLint kRepeat = 0x2901, kClampEdge = 0x812F, kWrapR = 0x8072;
    for (const IrisTexture& t : textures) {
        if (addImage(t)) continue;  // (an image.* this card can write; else it falls through to its blank texel)
        if (!t.resource.empty() && t.image.rgba.empty()) {
            const int game = t.resource.find("dynamic/light") != std::string::npos ? 1 : t.resource.find("atlas/blocks") != std::string::npos ? 2 : 0;
            if (game != 0) customTextures_.push_back(CustomTexture{t.stage, t.sampler, 0, game});
            continue;
        }
        const bool picture = !t.image.rgba.empty() && t.image.width > 0 && t.image.height > 0;
        gl::GLint internal = static_cast<gl::GLint>(gl::RGBA8);
        gl::GLenum format = gl::RGBA, type = gl::UNSIGNED_BYTE;
        if (!picture) {
            if (t.raw.empty() || t.width <= 0 || t.height <= 0 || t.width > 4096 || t.height > 4096 || t.depth > 1024) continue;
            const BufferFormat* named = formatNamed(t.internalFormat);
            if (named == nullptr) continue;
            internal = static_cast<gl::GLint>(named->internal);
            std::size_t channels = 4;
            const auto has = [&](const char* word) { return t.pixelFormat.rfind(word, 0) == 0; };
            if (has("RED")) format = gl::RED, channels = 1;
            else if (has("RGB")) format = kRGB, channels = 3;
            else if (has("RG")) format = gl::RG, channels = 2;
            std::size_t size = 1;
            if (t.pixelType == "UNSIGNED_SHORT") type = 0x1403, size = 2;
            else if (t.pixelType == "HALF_FLOAT") type = 0x140B, size = 2;
            else if (t.pixelType == "FLOAT") type = kFLOAT, size = 4;
            else if (t.pixelType == "UNSIGNED_INT") type = gl::UNSIGNED_INT, size = 4;
            else if (t.pixelType == "INT") type = 0x1404, size = 4;
            else if (t.pixelType == "SHORT") type = 0x1402, size = 2;
            else if (t.pixelType != "UNSIGNED_BYTE" && t.pixelType != "BYTE") continue;
            const std::size_t texels = static_cast<std::size_t>(t.width) * static_cast<std::size_t>(t.height) * static_cast<std::size_t>(std::max(1, t.depth));
            if (t.raw.size() < texels * channels * size) continue;  // (a short file would be read past its end)
        }
        const gl::GLenum target = !picture && t.depth > 0 ? gl::TEXTURE_3D : gl::TEXTURE_2D;
        gl::GLuint tex = 0;
        gl::GenTextures(1, &tex);
        gl::BindTexture(target, tex);
        gl::PixelStorei(gl::UNPACK_ALIGNMENT, 1);
        if (picture) {
            gl::TexImage2D(target, 0, internal, t.image.width, t.image.height, 0, format, type, t.image.rgba.data());
        } else if (target == gl::TEXTURE_3D) {
            gl::TexImage3D(target, 0, internal, t.width, t.height, t.depth, 0, format, type, t.raw.data());
            gl::TexParameteri(target, kWrapR, kRepeat);
            volumes_.insert(tex);
        } else {
            gl::TexImage2D(target, 0, internal, t.width, t.height, 0, format, type, t.raw.data());
        }
        gl::PixelStorei(gl::UNPACK_ALIGNMENT, 4);
        gl::TexParameteri(target, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLINEAR));
        gl::TexParameteri(target, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLINEAR));
        const gl::GLint wrap = picture || target == gl::TEXTURE_3D ? kRepeat : kClampEdge;  // (a raw flat one is a look-up table)
        gl::TexParameteri(target, gl::TEXTURE_WRAP_S, wrap);
        gl::TexParameteri(target, gl::TEXTURE_WRAP_T, wrap);
        customTextures_.push_back(CustomTexture{t.stage, t.sampler, tex, 0});
    }
    gl::BindTexture(gl::TEXTURE_2D, 0);
}

gl::GLuint IrisPipeline::customTextureOf(const std::string& passName, const std::string& sampler) const {
    auto stageMatches = [&](const std::string& stage) {
        if (stage.empty()) return true;
        if (stage == "gbuffers") return passName.rfind("gbuffers", 0) == 0;
        if (stage == "deferred") return passName.rfind("deferred", 0) == 0 || passName == "begin" || passName == "setup";
        if (stage == "composite") return passName.rfind("composite", 0) == 0 || passName == "final";
        return passName.rfind(stage, 0) == 0;
    };
    for (const CustomTexture& ct : customTextures_) {
        if (!ct.stage.empty() && ct.sampler == sampler && stageMatches(ct.stage)) return ct.game == 1 ? lightmap_ : ct.game == 2 ? atlas_ : ct.texture;
    }
    for (const CustomTexture& ct : customTextures_) {
        if (ct.stage.empty() && ct.sampler == sampler) return ct.game == 1 ? lightmap_ : ct.game == 2 ? atlas_ : ct.texture;
    }
    return 0;
}

void IrisPipeline::bindNamedTextures(Pass& pass, int unit) {
    static const std::set<std::string> kKnown = {
        "colortex0", "colortex1", "colortex2", "colortex3", "colortex4", "colortex5", "colortex6", "colortex7", "colortex8", "colortex9",
        "colortex10", "colortex11", "colortex12", "colortex13", "colortex14", "colortex15", "depthtex0", "depthtex1", "depthtex2", "shadowtex0",
        "shadowtex1", "shadowcolor0", "shadowcolor1", "noisetex", "gtexture", "lightmap", "normals", "specular", "gaux1", "gaux2", "gaux3",
        "gaux4", "gnormal", "gcolor", "gdepth", "composite", "gdepthtex", "shadow", "watershadow", "shadowcolor", "tex", "texture", "textureAtlas"};
    for (const CustomTexture& ct : customTextures_) {
        if (kKnown.contains(ct.sampler)) continue;
        auto found = pass.uniforms.find(ct.sampler);
        if (found == pass.uniforms.end()) {
            found = pass.uniforms.emplace(ct.sampler, IrisUniformValue{gl::GetUniformLocation(pass.program, ct.sampler.c_str())}).first;
        }
        if (found->second.location < 0) continue;
        const gl::GLuint texture = customTextureOf(pass.name, ct.sampler);
        if (texture == 0) continue;
        gl::Uniform1i(found->second.location, unit);
        gl::ActiveTexture(static_cast<gl::GLenum>(kTEXTURE0 + static_cast<gl::GLenum>(unit)));
        gl::BindTexture(targetOf(texture), texture);
        ++unit;
    }
}

void IrisPipeline::bindTextures(Pass& pass) {
    int unit = 0;
    static const char* const kSamplers[] = {
        "colortex0", "colortex1", "colortex2", "colortex3", "colortex4", "colortex5", "colortex6", "colortex7",
        "colortex8", "colortex9", "colortex10", "colortex11", "colortex12", "colortex13", "colortex14", "colortex15",
        "depthtex0", "depthtex1", "depthtex2", "shadowtex0", "shadowtex1", "shadowcolor0", "shadowcolor1", "noisetex",
        "gtexture", "lightmap", "normals", "specular", "gaux1", "gaux2", "gaux3", "gaux4", "gnormal",
        "gcolor", "gdepth", "composite", "gdepthtex", "shadow", "watershadow", "shadowcolor", "tex", "texture"};
    for (const char* name : kSamplers) {
        const gl::GLint location = uniform(pass, name);  // (looked up once, in buildPass)
        if (location < 0) continue;
        // (a pack picture standing in for colortexN is dropped once a screen pass has written that buffer, as Iris does)
        int buffer = -1;
        if (std::strncmp(name, "colortex", 8) == 0) buffer = std::atoi(name + 8);
        if (std::strncmp(name, "gaux", 4) == 0) buffer = std::atoi(name + 4) + 3;
        const bool rewritten = !pass.geometry && buffer >= 0 && (written_ & (1u << buffer)) != 0;
        // A pack picture goes by name and by kind: Photon gives "colortex0" a volume of noise for its composites, and composite1 reads the scene by
        // that name through a sampler2D. A sampler3D can only mean the volume, written buffer or not.
        gl::GLuint texture = customTextureOf(pass.name, name);
        const bool volume = pass.volumes.contains(name);
        if (texture != 0 && ((targetOf(texture) == gl::TEXTURE_3D) != volume || (!volume && rewritten))) texture = 0;
        if (texture == 0) texture = textureOf(name);
        // gtexture in a screen pass is the block atlas (what it was when the gbuffers sampled it).
        if (texture == 0 && (std::strcmp(name, "gtexture") == 0 || std::strcmp(name, "textureAtlas") == 0 || std::strcmp(name, "tex") == 0 ||
                             std::strcmp(name, "texture") == 0)) texture = atlas_;
        if (texture == 0) texture = colortex_[0].texture;  // (a name this stage never uses)
        gl::Uniform1i(location, unit);
        gl::ActiveTexture(static_cast<gl::GLenum>(kTEXTURE0 + static_cast<gl::GLenum>(unit)));
        gl::BindTexture(targetOf(texture), texture);
        setCompare(pass, name);
        ++unit;
    }
    bindNamedTextures(pass, unit);
}

// A shadow map compares depths for a program that declares it as a sampler2DShadow and hands out the depth itself to one that
// declares a sampler2D; the setting is the texture's, so it is put right each time it is bound.
void IrisPipeline::setCompare(const Pass& pass, const char* name) const {
    if (std::strncmp(name, "shadow", 6) != 0 && std::strcmp(name, "watershadow") != 0) return;
    if (std::strncmp(name, "shadowcolor", 11) == 0) return;
    gl::TexParameteri(gl::TEXTURE_2D, kTEXTURE_COMPARE_MODE, pass.compared.contains(name) ? static_cast<gl::GLint>(kCOMPARE_REF_TO_TEXTURE) : 0);
}

void IrisPipeline::setUniforms(Pass& pass, const IrisFrame& frame, bool shadow) {
    // The hand pass reads the hand's own projection (the game draws the first-person hand with a
    // lens of its own), which setObjectView hands over; every other pass reads the frame's.
    const Matrix4f cameraView = objectViewSet_ ? objectView_ : (shadow ? shadowView_ : frame.view);
    const Matrix4f cameraProjection = objectViewSet_ ? objectProjection_ : (shadow ? shadowProjection_ : frame.projection);
    // Every uniform goes through the pass's cache: a program drawn again in the same frame (the next
    // entity layer, the next LOD tile, the next entity) is only sent what actually changed.
    const auto cached = [&pass](std::string_view name, unsigned char kind, const void* data, std::size_t bytes, const auto& set) {
        const auto it = pass.uniforms.find(name);
        if (it == pass.uniforms.end()) return;
        IrisUniformValue& slot = it->second;
        if (slot.location < 0) return;
        if (slot.kind == kind && std::memcmp(slot.last, data, bytes) == 0) return;
        slot.kind = kind;
        std::memcpy(slot.last, data, bytes);
        set(slot.location);
    };
    const auto matrix = [&](std::string_view name, const Matrix4f& value) {
        cached(name, kIrisUniformMat4, value.m.data(), 16 * sizeof(float), [&value](gl::GLint location) { gl::UniformMatrix4fv(location, 1, 0, value.m.data()); });
    };
    const auto vec3 = [&](std::string_view name, float x, float y, float z) {
        const float value[3] = {x, y, z};
        cached(name, kIrisUniformVec3, value, sizeof value, [&](gl::GLint location) { gl::Uniform3f(location, x, y, z); });
    };
    const auto vec4 = [&](std::string_view name, float x, float y, float z, float w) {
        const float value[4] = {x, y, z, w};
        cached(name, kIrisUniformVec4, value, sizeof value, [&](gl::GLint location) { gl::Uniform4f(location, x, y, z, w); });
    };
    const auto vec2 = [&](std::string_view name, float x, float y) {
        const float value[2] = {x, y};
        cached(name, kIrisUniformVec2, value, sizeof value, [&](gl::GLint location) { gl::Uniform2f(location, x, y); });
    };
    const auto scalar = [&](std::string_view name, float value) {
        cached(name, kIrisUniformFloat, &value, sizeof value, [&](gl::GLint location) { gl::Uniform1f(location, value); });
    };
    const auto integer = [&](std::string_view name, int value) {
        cached(name, kIrisUniformInt, &value, sizeof value, [&](gl::GLint location) { gl::Uniform1i(location, value); });
    };
    const auto ivec2 = [&](std::string_view name, int x, int y) {
        const int value[2] = {x, y};
        cached(name, kIrisUniformIVec2, value, sizeof value, [&](gl::GLint location) { gl::Uniform2i(location, x, y); });
    };
    const auto ivec3 = [&](std::string_view name, int x, int y, int z) {
        const int value[3] = {x, y, z};
        cached(name, kIrisUniformIVec3, value, sizeof value, [&](gl::GLint location) { gl::Uniform3i(location, x, y, z); });
    };

    const Matrix4f viewInverse = objectViewSet_ ? objectViewInverse_ : (shadow ? shadowViewInverse_ : viewInverse_);
    const Matrix4f projectionInverse = objectViewSet_ ? objectProjectionInverse_ : (shadow ? shadowProjectionInverse_ : projectionInverse_);
    matrix("gbufferModelView", cameraView);
    matrix("gbufferModelViewInverse", viewInverse);
    matrix("gbufferProjection", cameraProjection);
    matrix("gbufferProjectionInverse", projectionInverse);
    matrix("gbufferPreviousModelView", previousView_);
    matrix("gbufferPreviousProjection", previousProjection_);
    matrix("shadowModelView", shadowView_);
    matrix("shadowModelViewInverse", shadowViewInverse_);
    matrix("shadowProjection", shadowProjection_);
    matrix("shadowProjectionInverse", shadowProjectionInverse_);
    // A screen pass's "model view" and "projection" are the ones that put its 0..1 quad on the screen.
    Matrix4f screen = Matrix4f::identity();
    screen.m[0] = screen.m[5] = 2.0f;
    screen.m[12] = screen.m[13] = -1.0f;
    matrix("modelViewMatrix", pass.geometry ? cameraView : Matrix4f::identity());
    matrix("modelViewMatrixInverse", pass.geometry ? viewInverse : Matrix4f::identity());
    matrix("projectionMatrix", pass.geometry ? cameraProjection : screen);
    matrix("projectionMatrixInverse", pass.geometry ? projectionInverse : inverse(screen));
    matrix("textureMatrix", Matrix4f::identity());

    vec3("cameraPosition", frame.camera[0], frame.camera[1], frame.camera[2]);
    vec3("previousCameraPosition", previousCamera_[0], previousCamera_[1], previousCamera_[2]);
    // The same in two parts, as newer packs read it (whole blocks and the rest): left unset, everything a pack pins to the world with these
    // came along with the player.
    const auto split = [&](const char* whole, const char* rest, const auto& at) {
        const float x = std::floor(at[0]), y = std::floor(at[1]), z = std::floor(at[2]);
        ivec3(whole, static_cast<int>(x), static_cast<int>(y), static_cast<int>(z));
        vec3(rest, at[0] - x, at[1] - y, at[2] - z);
    };
    split("cameraPositionInt", "cameraPositionFract", frame.camera);
    split("previousCameraPositionInt", "previousCameraPositionFract", previousCamera_);
    vec3("eyePosition", frame.camera[0], frame.camera[1], frame.camera[2]);
    vec3("chunkOffset", chunkOffset_[0], chunkOffset_[1], chunkOffset_[2]);

    // The sun and moon in view space: (cos a, sin a, 0) turned per the camera, as the game's sky does.
    const float cosine = std::cos(frame.sunAngle);
    const float sine = std::sin(frame.sunAngle);
    const auto toView = [&cameraView](float x, float y, float z) {
        const float* v = cameraView.m.data();
        return std::array<float, 3>{v[0] * x + v[4] * y + v[8] * z, v[1] * x + v[5] * y + v[9] * z, v[2] * x + v[6] * y + v[10] * z};
    };
    // (100 long, as the game gives them: many packs write sunPosition * 0.01 for the direction)
    const auto sun = toView(100.0f * cosine, 100.0f * sine * std::cos(sunTilt_), -100.0f * sine * std::sin(sunTilt_));
    const auto up = toView(0.0f, 100.0f, 0.0f);
    const bool day = sine >= 0.0f;
    vec3("sunPosition", sun[0], sun[1], sun[2]);
    vec3("moonPosition", -sun[0], -sun[1], -sun[2]);
    vec3("shadowLightPosition", day ? sun[0] : -sun[0], day ? sun[1] : -sun[1], day ? sun[2] : -sun[2]);
    vec3("upPosition", up[0], up[1], up[2]);
    vec3("fogColor", frame.fogColor[0], frame.fogColor[1], frame.fogColor[2]);
    vec3("skyColor", frame.skyColor[0], frame.skyColor[1], frame.skyColor[2]);

    for (const IrisStateValue& state : stateValues_) {
        if (state.size == 3) vec3(state.name, state.value[0], state.value[1], state.value[2]);
        else if (state.integer) integer(state.name, static_cast<int>(state.value[0]));
        else scalar(state.name, state.value[0]);
    }

    scalar("frameTimeCounter", frame.time);
    scalar("frameTime", frame.frameTime);
    // (Iris's sunAngle is the day as 0..1, not radians: packs read it as the time of day.)
    scalar("sunAngle", frame.sunAngle / 6.2831853f);
    // The light that casts the shadows: the sun by day and the moon by night, so the angle keeps
    // going through 0.5 (sunset) to 1 (sunrise) instead of folding back at dusk (OptiFine's
    // shadowAngle, which a pack turns into the shadow vectors; the moon is half a turn further on).
    scalar("shadowAngle", frame.sunAngle / 6.2831853f);
    scalar("rainStrength", frame.rainStrength);
    scalar("wetness", frame.wetness);
    scalar("thunderStrength", 0.0f);
    scalar("aspectRatio", static_cast<float>(width_) / static_cast<float>(std::max(1, height_)));
    scalar("viewWidth", static_cast<float>(width_));
    scalar("viewHeight", static_cast<float>(height_));
    scalar("near", frame.nearPlane);
    scalar("far", frame.farPlane);
    // (the game's render-distance fog: it starts a tenth of the distance before its end, between 4 and 64 blocks of it)
    scalar("fogStart", frame.farPlane - std::clamp(frame.farPlane / 10.0f, 4.0f, 64.0f));
    scalar("fogEnd", frame.farPlane);
    // The fixed pipeline's gl_Fog, which packs written for it still read: the same fog. Left unset it "ends" at 0, and a pack that compares
    // that with the render distance fogs the whole world out.
    const float fogStartsAt = frame.farPlane - std::clamp(frame.farPlane / 10.0f, 4.0f, 64.0f);
    vec4("irisFog.color", frame.fogColor[0], frame.fogColor[1], frame.fogColor[2], 1.0f);
    scalar("irisFog.start", fogStartsAt);
    scalar("irisFog.end", frame.farPlane);
    scalar("irisFog.scale", 1.0f / std::max(1.0f, frame.farPlane - fogStartsAt));
    scalar("irisFog.density", 1.0f);
    scalar("alphaTestRef", pass.alphaTestOff ? 0.0f : pass.alphaTest);
    scalar("falconAlphaRef", pass.alphaTestOff ? -1.0f : pass.alphaTest);
    scalar("blindness", 0.0f);
    scalar("nightVision", 0.0f);
    scalar("screenBrightness", 1.0f);
    scalar("darknessFactor", 0.0f);
    scalar("darknessLightFactor", 0.0f);
    scalar("centerDepthSmooth", centerDepth_ < 0.0f ? 1.0f : centerDepth_);
    vec2("texelSize", 1.0f / static_cast<float>(std::max(1, width_)), 1.0f / static_cast<float>(std::max(1, height_)));
    integer("frameCounter", frame.frameCounter);
    integer("isEyeInWater", frame.eyeInWater ? 1 : 0);
    const int eyeBlock = std::clamp(frame.eyeBlockLight, 0, 15) * 16;
    const int eyeSky = std::clamp(frame.eyeSkyLight, 0, 15) * 16;
    for (const char* name : {"eyeBrightness", "eyeBrightnessSmooth"}) ivec2(name, eyeBlock, eyeSky);
    integer("worldTime", frame.worldTime);
    integer("worldDay", frame.worldDay);
    integer("moonPhase", 0);
    // What the pack's entity.properties names this draw (entities) or -1: Iris's value for "no id".
    integer("entityId", pass.entityId);
    integer("blockEntityId", -1);
    integer("currentRenderedItemId", -1);
    integer("heldItemId", -1);
    integer("heldItemId2", -1);
    integer("heldBlockLightValue", 0);
    integer("heldBlockLightValue2", 0);
    integer("renderStage", pass.stage);

    // What the pack worked out for itself in shaders.properties. A program that has no name for it
    // is left alone (the location is looked up once and kept with the pass's other uniforms).
    const auto store = [](IrisUniformValue& slot, unsigned char kind, const void* data, std::size_t bytes, const auto& set) {
        if (slot.location < 0) return;
        if (slot.kind == kind && std::memcmp(slot.last, data, bytes) == 0) return;
        slot.kind = kind;
        std::memcpy(slot.last, data, bytes);
        set(slot.location);
    };
    for (std::size_t i = 0; i < computed_.size(); ++i) {
        if (computed_[i].variable || computed_[i].name.empty()) continue;
        auto found = pass.uniforms.find(computed_[i].name);
        if (found == pass.uniforms.end()) {
            found = pass.uniforms.emplace(computed_[i].name, IrisUniformValue{gl::GetUniformLocation(pass.program, computed_[i].name.c_str())}).first;
        }
        IrisUniformValue& slot = found->second;
        if (slot.location < 0) continue;
        const std::array<double, 4> value = i < computedNow_.size() ? computedNow_[i] : std::array<double, 4>{};
        const float f[4] = {static_cast<float>(value[0]), static_cast<float>(value[1]), static_cast<float>(value[2]), static_cast<float>(value[3])};
        switch (computed_[i].type) {
            case IrisComputedValue::Type::Float:
                store(slot, kIrisUniformFloat, f, sizeof(float), [&](gl::GLint location) { gl::Uniform1f(location, f[0]); });
                break;
            case IrisComputedValue::Type::Vec2:
                store(slot, kIrisUniformVec2, f, 2 * sizeof(float), [&](gl::GLint location) { gl::Uniform2f(location, f[0], f[1]); });
                break;
            case IrisComputedValue::Type::Vec3:
                store(slot, kIrisUniformVec3, f, 3 * sizeof(float), [&](gl::GLint location) { gl::Uniform3f(location, f[0], f[1], f[2]); });
                break;
            case IrisComputedValue::Type::Vec4:
                store(slot, kIrisUniformVec4, f, 4 * sizeof(float), [&](gl::GLint location) { gl::Uniform4f(location, f[0], f[1], f[2], f[3]); });
                break;
            default: {
                const int iv = static_cast<int>(value[0]);
                store(slot, kIrisUniformInt, &iv, sizeof iv, [&](gl::GLint location) { gl::Uniform1i(location, iv); });
                break;
            }
        }
    }

    // The const values the pack declares in shaders.properties (const.int/float/bool.name=value):
    // its programs read them as uniforms of that type, with the value the pack wrote.
    for (const auto& [name, constant] : properties_.constants) {
        auto found = pass.uniforms.find(name);
        if (found == pass.uniforms.end()) {
            found = pass.uniforms.emplace(name, IrisUniformValue{gl::GetUniformLocation(pass.program, name.c_str())}).first;
        }
        IrisUniformValue& slot = found->second;
        if (slot.location < 0) continue;
        if (constant.integer) {
            const int value = static_cast<int>(constant.value);
            store(slot, kIrisUniformInt, &value, sizeof value, [&](gl::GLint location) { gl::Uniform1i(location, value); });
        } else {
            const float value = static_cast<float>(constant.value);
            store(slot, kIrisUniformFloat, &value, sizeof value, [&](gl::GLint location) { gl::Uniform1f(location, value); });
        }
    }
}

void IrisPipeline::drawFullscreen() {
    gl::BindVertexArray(emptyVao_);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    gl::BindVertexArray(0);
}

void IrisPipeline::beginTiming(Timing& timing) {
    if (!profiling_) return;
    if (timing.pending) {
        collectTiming(timing);  // (a query of an older frame: never start the next one over it)
        if (timing.pending) return;
    }
    if (timing.query == 0) gl::GenQueries(1, &timing.query);
    if (timing.query == 0) return;
    gl::BeginQuery(gl::TIME_ELAPSED, timing.query);
    timing.running = true;
}

void IrisPipeline::endTiming(Timing& timing) {
    if (!profiling_ || !timing.running) return;
    gl::EndQuery(gl::TIME_ELAPSED);
    timing.running = false;
    timing.pending = true;
}

void IrisPipeline::collectTiming(Timing& timing) {
    if (!timing.pending || timing.query == 0) return;
    gl::GLint available = 0;
    gl::GetQueryObjectiv(timing.query, gl::QUERY_RESULT_AVAILABLE, &available);
    if (available == 0) return;
    gl::GLuint64 nanoseconds = 0;
    gl::GetQueryObjectui64v(timing.query, gl::QUERY_RESULT, &nanoseconds);
    timing.totalMs += static_cast<double>(nanoseconds) / 1.0e6;
    ++timing.samples;
    timing.pending = false;
}

void IrisPipeline::collectTimings() {
    if (!profiling_) return;
    for (Pass& pass : passes_) collectTiming(pass.timing);
    collectTiming(shadowTiming_);
    collectTiming(opaqueTiming_);
    collectTiming(waterTiming_);

    // One line a few seconds, at 60 fps: what each pass of the pack costs, in milliseconds of GPU time.
    if (++timingFrames_ < 240) return;
    std::string report;
    const auto add = [&report](const std::string& name, const Timing& timing) {
        if (timing.samples == 0) return;
        char line[96];
        std::snprintf(line, sizeof(line), "%s%s %.2f ms", report.empty() ? "" : ",", name.c_str(),
                      timing.totalMs / static_cast<double>(timing.samples));
        report += line;
    };
    add("shadow", shadowTiming_);
    add("gbuffers", opaqueTiming_);
    add("water", waterTiming_);
    for (const Pass& pass : passes_) add(pass.name, pass.timing);
    if (!report.empty()) log::line("[iris] '%s' GPU: %s\n", packName_.c_str(), report.c_str());
    for (Pass& pass : passes_) {
        pass.timing.totalMs = 0.0;
        pass.timing.samples = 0;
    }
    for (Timing* timing : {&shadowTiming_, &opaqueTiming_, &waterTiming_}) {
        timing->totalMs = 0.0;
        timing->samples = 0;
    }
    timingFrames_ = 0;
}

void IrisPipeline::beginScene(int width, int height) {
    checkGl("beginScene");
    if (!active()) return;
    ensureTargets(width, height);
    if (sceneFbo_ == 0) return;

    // Every buffer the pack's programs write starts black this frame (colortexClear=false keeps the
    // old picture); colortex0 is cleared with the depth below, where the sky is drawn.
    std::array<bool, 16> wiped{};
    for (std::size_t i = 0; i < wiped.size(); ++i) wiped[i] = colortexWritten_[i] && colortexClear_[i];  // (auto exposure and TAA live in the kept ones)
    clearColortex(wiped);
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[0].texture, 0);
    gl::Viewport(0, 0, width, height);
    gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthMask(gl::TRUE_);

    // setup and begin run before the sky and the shadow pass (Iris runs setup before the shadow pass
    // and begin after it; this renderer draws the sky first, so both run here, before the frame's
    // own colortex0 is drawn over: a begin that fills colortex0 must not wipe the sky).
    ensureComputeResources(width, height);
    clearImages();
    runComputes("setup", 0);
    runSetupPasses();
    runComputes("begin", 99);
    runBeginPasses();
    written_ = 0;
    applyPreFlips("prepare_pre");
    for (Pass& pass : passes_) {  // (prepare: the pack's sky tables and the like; Iris runs it after the shadow pass)
        if (pass.name.rfind("prepare", 0) != 0) continue;
        gl::Disable(gl::DEPTH_TEST);
        gl::Disable(gl::CULL_FACE);
        gl::Disable(gl::BLEND);
        gl::DepthMask(gl::FALSE_);
        runFullscreenPass(pass, frame_, false);
    }
    runComputes("prepare", 99);

    // they drew into the ping-pong framebuffer: the frame goes on into the scene's own.
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[0].texture, 0);
    gl::Viewport(0, 0, width, height);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthMask(gl::TRUE_);
}

void IrisPipeline::runFullscreenPass(Pass& pass, const IrisFrame& frame, bool toScreen) {
    if (pass.program == 0) return;
    if (const auto at = pass.name.find_first_of("0123456789"); at != std::string::npos) {
        runComputes(pass.name.substr(0, at).c_str(), std::atoi(pass.name.c_str() + at));
    } else {
        runComputes(pass.name.c_str(), 0);
    }
    if (!images_.empty() || !computes_.empty()) gl::MemoryBarrier(0xFFFFFFFFu);
    if (compositeFbo_ == 0) gl::GenFramebuffers(1, &compositeFbo_);
    if (toScreen) {
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    } else {
        gl::BindFramebuffer(gl::FRAMEBUFFER, compositeFbo_);
        gl::GLenum buffers[8] = {};
        int bufferCount = 0;
        for (std::size_t slot = 0; slot < pass.targets.size() && slot < 8; ++slot) {
            const int index = pass.targets[slot];
            if (index < 0 || index >= 16) continue;
            Target& target = colortex_[static_cast<std::size_t>(index)];
            ensureAlt(target);
            const gl::GLenum attachment = attachmentOf(static_cast<int>(slot));
            gl::FramebufferTexture2D(gl::FRAMEBUFFER, attachment, gl::TEXTURE_2D,
                                     target.altTexture, 0);
            buffers[bufferCount++] = attachment;
        }
        for (std::size_t slot = pass.targets.size(); slot < 8; ++slot) {
            gl::FramebufferTexture2D(gl::FRAMEBUFFER, attachmentOf(static_cast<int>(slot)), gl::TEXTURE_2D, 0, 0);
        }
        if (bufferCount == 0) return;
        gl::DrawBuffers(bufferCount, buffers);
    }
    // The pass draws over the whole of the buffer it writes, which size.buffer.* may have made
    // smaller than the window.
    int targetWidth = width_;
    int targetHeight = height_;
    if (!toScreen && !pass.targets.empty()) {
        const int first = pass.targets.front();
        if (first >= 0 && first < 16 && colortex_[static_cast<std::size_t>(first)].texture != 0) {
            targetWidth = colortex_[static_cast<std::size_t>(first)].width;
            targetHeight = colortex_[static_cast<std::size_t>(first)].height;
        }
    }
    gl::Viewport(0, 0, targetWidth, targetHeight);
    gl::UseProgram(pass.program);
    setUniforms(pass, frame);
    // (the pack's //sRGB: GL encodes what this program writes; the window is not an sRGB framebuffer,
    // so a final that asks for it writes the display-ready colour it computes either way)
    setSrgb(pass.srgb);
    // colortexNMipmapEnabled = true: build that buffer's mip chain and keep mip filtering on it
    // for the passes that follow (SEUS composite5 declares colortex3 so composite6 can average
    // exposure at LOD log2(min(viewWidth, viewHeight))). Resetting MIN_FILTER to LINEAR right
    // after the declaring pass turned D3DSAMP_MIPFILTER off, so textureLod() fell back to level 0
    // and the exposure tracked one texel instead of the whole picture. = false turns it back off.
    const auto mipmaps = [this, &pass](bool enable) {
        const unsigned mask = enable ? pass.mipmaps : pass.mipmapsOff;
        for (int i = 0; i < 16; ++i) {
            if ((mask & (1u << i)) == 0 || colortex_[static_cast<std::size_t>(i)].texture == 0) continue;
            gl::BindTexture(gl::TEXTURE_2D, colortex_[static_cast<std::size_t>(i)].texture);
            if (enable) gl::GenerateMipmap(gl::TEXTURE_2D);
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER,
                              enable ? 0x2703 /* LINEAR_MIPMAP_LINEAR */ : static_cast<gl::GLint>(kLINEAR));
        }
    };
    mipmaps(true);
    mipmaps(false);
    bindTextures(pass);  // (after the mipmaps: making them binds each buffer to whichever unit is current)
    bindImages(pass);
    beginTiming(pass.timing);
    drawFullscreen();
    endTiming(pass.timing);
    setSrgb(false);
    if (statsFrame(frame.frameCounter)) {  // (before the swap: what was just written is the other texture)
        for (const int index : pass.targets) std::swap(colortex_[static_cast<std::size_t>(index)].texture, colortex_[static_cast<std::size_t>(index)].altTexture);
        printPassStats(pass, toScreen, targetWidth, targetHeight);
        for (const int index : pass.targets) std::swap(colortex_[static_cast<std::size_t>(index)].texture, colortex_[static_cast<std::size_t>(index)].altTexture);
    }
    if (!toScreen) {
        // As Iris's CompositeRenderer: every draw buffer is flipped after the pass unless
        // flip.<pass>.<buffer>=false, and each explicit flip.<pass>.<buffer>=true entry is flipped
        // after that (a buffer named both is flipped twice, which is what Iris does too). A buffer
        // flipped here is "flipped at least once" for the rest of the stage, which turns off its
        // colortexN custom texture override for the later passes of the stage.
        static const std::map<int, bool> kNoFlips;
        const auto flipsIt = properties_.flips.find(pass.name);
        const std::map<int, bool>& explicitFlips = flipsIt != properties_.flips.end() ? flipsIt->second : kNoFlips;
        // A pass that writes the same buffer under two of its outputs swaps it once, not twice (a
        // double swap would leave the pass's own picture in the buffer it just read).
        std::array<bool, 16> swapped{};
        for (const int index : pass.targets) {
            if (index < 0 || index >= 16 || swapped[static_cast<std::size_t>(index)]) continue;
            swapped[static_cast<std::size_t>(index)] = true;
            const auto flipIt = explicitFlips.find(index);
            if (flipIt != explicitFlips.end() && !flipIt->second) continue;
            Target& target = colortex_[static_cast<std::size_t>(index)];
            std::swap(target.texture, target.altTexture);
            written_ |= 1u << index;
        }
        for (const auto& [index, shouldFlip] : explicitFlips) {
            if (!shouldFlip || index < 0 || index >= 16) continue;
            Target& target = colortex_[static_cast<std::size_t>(index)];
            if (target.texture == 0) continue;
            ensureAlt(target);
            std::swap(target.texture, target.altTexture);
            written_ |= 1u << index;
        }
        ++colortexGeneration_;
    }
}

// FALCON_IRIS_STATS=<frame>: what every screen pass of that frame wrote (mean, least, most, and how many numbers are not numbers), to find
// the pass where a pack's picture goes wrong.
void IrisPipeline::printPassStats(const Pass& pass, bool toScreen, int width, int height) {
    if (statsFbo_ == 0) gl::GenFramebuffers(1, &statsFbo_);
    std::vector<float> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    const std::size_t outputs = toScreen ? 1 : pass.targets.size();
    for (std::size_t n = 0; n < outputs; ++n) {
        const int index = toScreen ? -1 : pass.targets[n];
        if (!toScreen && (index < 0 || index >= 16)) continue;
        gl::BindFramebuffer(gl::FRAMEBUFFER, toScreen ? 0 : statsFbo_);
        if (!toScreen) gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[static_cast<std::size_t>(index)].texture, 0);
        gl::ReadPixels(0, 0, width, height, gl::RGBA, kFLOAT, pixels.data());
        double sum[4] = {};
        float low = 1.0e30f, high = -1.0e30f;
        std::size_t broken = 0;
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            const float v = pixels[i];
            if (!std::isfinite(v)) {
                ++broken;
                continue;
            }
            sum[i % 4] += v;
            low = std::min(low, v);
            high = std::max(high, v);
        }
        const double count = static_cast<double>(pixels.size() / 4);
        std::printf("[iris-stats] %s -> %s%d  mean %.4g %.4g %.4g %.4g  range %.4g..%.4g  broken %zu\n", pass.name.c_str(), toScreen ? "screen " : "colortex", index,
                    sum[0] / count, sum[1] / count, sum[2] / count, sum[3] / count, static_cast<double>(low), static_cast<double>(high), broken);
        // FALCON_IRIS_STATS_DIR=<folder>: the pictures too (cut to 0..1).
        if (const char* folder = std::getenv("FALCON_IRIS_STATS_DIR"); folder != nullptr) {
            std::vector<unsigned char> bytes(pixels.size(), 255);
            for (std::size_t y = 0; y < static_cast<std::size_t>(height); ++y) {
                const std::size_t from = (static_cast<std::size_t>(height) - 1 - y) * static_cast<std::size_t>(width) * 4;
                for (std::size_t x = 0; x < static_cast<std::size_t>(width) * 4; ++x) {
                    const float v = pixels[from + x];
                    if (x % 4 != 3) bytes[y * static_cast<std::size_t>(width) * 4 + x] = static_cast<unsigned char>(std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) * 255.0f : 255.0f);
                }
            }
            writePng(std::filesystem::path(folder) / (std::to_string(statsStep_++) + "_" + pass.name + "_" + std::to_string(index) + ".png"), width, height, bytes.data());
        }
    }
    std::fflush(stdout);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
}

// colortex0 as it stands between two parts of the gbuffers, when this is the frame asked for.
void IrisPipeline::printSceneStats(const char* when) {
    if (!statsFrame(frame_.frameCounter)) return;
    Pass seen;
    seen.name = when;
    seen.targets = {0};
    printPassStats(seen, false, width_, height_);
}

void IrisPipeline::snapshotDepthBeforeHand() {
    if (!geometryActive() || width_ <= 0 || height_ <= 0 || handlessDepth_ == 0) return;
    if (std::getenv("FALCON_IRIS_NOCHAIN") != nullptr) return;
    gl::BindFramebuffer(kREAD_FRAMEBUFFER, sceneFbo_);
    gl::BindFramebuffer(kDRAW_FRAMEBUFFER, handlessDepthFbo_);
    gl::BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, gl::DEPTH_BUFFER_BIT, kNEAREST);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
}

void IrisPipeline::runDeferred() {
    checkGl("runDeferred");
    endTiming(opaqueTiming_);
    // The deferred passes see the world's camera: the gbuffers_hand program read the hand's own lens.
    objectViewSet_ = false;
    if (!geometryActive() || width_ <= 0 || height_ <= 0) return;
    if (std::getenv("FALCON_IRIS_NOCHAIN") != nullptr) return;
    // Snapshot opaque-only depth (the hand included) into depthtex1 before translucent water writes to depthtex0.
    gl::BindFramebuffer(kREAD_FRAMEBUFFER, sceneFbo_);
    gl::BindFramebuffer(kDRAW_FRAMEBUFFER, opaqueDepthFbo_);
    gl::BlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, gl::DEPTH_BUFFER_BIT, kNEAREST);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);

    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::DepthMask(gl::FALSE_);

    // deferred runs between the opaque gbuffers and the translucent ones; setup and begin ran
    // before the gbuffers (setup in beginScene, begin in beginGeometry), as Iris runs them.
    written_ = 0;
    applyPreFlips("deferred_pre");
    for (Pass& pass : passes_) {
        if (pass.name.rfind("deferred", 0) == 0) {
            runFullscreenPass(pass, frame_, false);
        }
    }

    runComputes("deferred", 99);
    printSceneStats("after_deferred");
    gl::UseProgram(0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[0].texture, 0);
    gl::Viewport(0, 0, width_, height_);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::TRUE_);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    beginTiming(waterTiming_);
}

// A pack with no final pass, or one whose final did not compile: its colortex0 is the picture. A
// pack must never leave the window black, so this is the fallback the chain always ends with.
void IrisPipeline::presentColortex0(int width, int height) {
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::Viewport(0, 0, width, height);
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::DepthMask(gl::FALSE_);
    gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl::Clear(gl::COLOR_BUFFER_BIT);
    if (copyPass_.program == 0) {
        std::string why;
        copyPass_.program = shader_build::program(
                                          "#version 330 core\n"
                                          "out vec2 uv;\n"
                                          "void main() { vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
                                          "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); uv = p; }\n",
                                            "#version 330 core\nin vec2 uv;\nuniform sampler2D uColor;\nout vec4 color;\n"
                                            "void main() { color = texture(uColor, uv); }\n",
            why);
        copyPass_.color = gl::GetUniformLocation(copyPass_.program, "uColor");
    }
    if (copyPass_.program == 0) return;
    gl::UseProgram(copyPass_.program);
    gl::Uniform1i(copyPass_.color, 0);
    gl::ActiveTexture(kTEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, colortex_[0].texture);
    drawFullscreen();
    gl::UseProgram(0);
}

// setup: once a frame, before the shadow pass (Iris draws it over the buffers the frame starts from).
void IrisPipeline::runSetupPasses() {
    bool any = false;
    for (const Pass& pass : passes_) any = any || pass.name == "setup";
    if (!any) return;
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::DepthMask(gl::FALSE_);
    written_ = 0;
    applyPreFlips("setup_pre");
    for (Pass& pass : passes_) {
        if (pass.name == "setup") runFullscreenPass(pass, frame_, false);
    }
}

// begin: after the shadow pass and before the gbuffers, over the buffers the gbuffers then draw on.
void IrisPipeline::runBeginPasses() {
    bool any = false;
    for (const Pass& pass : passes_) any = any || pass.name == "begin";
    if (!any) return;
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::DepthMask(gl::FALSE_);
    written_ = 0;
    applyPreFlips("begin_pre");
    for (Pass& pass : passes_) {
        if (pass.name == "begin") runFullscreenPass(pass, frame_, false);
    }
}

void IrisPipeline::finishScene(int width, int height, const IrisFrame& frame) {
    checkGl("finishScene");
    if (!active()) return;
    // (a gbuffers_hand program read the hand's own projection during the frame: the screen passes
    // that end it are the world's)
    objectViewSet_ = false;
    // (for finding out which stage is wrong: FALCON_IRIS_NOCHAIN shows the gbuffers' own colortex0)
    if (std::getenv("FALCON_IRIS_NOCHAIN") != nullptr) {
        presentColortex0(width, height);
        gl::DepthMask(gl::TRUE_);
        return;
    }
    ensureTargets(width, height);

    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::DepthMask(gl::FALSE_);

    // setup ran in beginScene and begin in beginGeometry (before the gbuffers, as Iris runs them);
    // deferred ran in runDeferred, before the translucent layer. What is left is composite* and final.
    if (statsFrame(frame.frameCounter)) std::printf("[iris-stats] frame %d, world time %d, sun angle %.3f\n", frame.frameCounter, frame.worldTime, static_cast<double>(frame.sunAngle));
    printSceneStats("gbuffers_end");
    const bool deferredAlreadyRun = geometryActive();
    bool presented = false;
    bool inDeferredStage = false;
    bool inCompositeStage = false;
    for (Pass& pass : passes_) {
        if (pass.program == 0) continue;
        if (pass.name == "setup" || pass.name == "begin" || pass.name.rfind("prepare", 0) == 0) continue;
        const bool isDeferred = pass.name.rfind("deferred", 0) == 0;
        if (deferredAlreadyRun && isDeferred) continue;
        if (isDeferred && !inDeferredStage) {
            inDeferredStage = true;
            written_ = 0;
            applyPreFlips("deferred_pre");
        } else if (!isDeferred && !inCompositeStage) {
            inCompositeStage = true;
            written_ = 0;
            applyPreFlips("composite_pre");
        }
        const bool toScreen = pass.name == "final";
        runFullscreenPass(pass, frame, toScreen);
        presented = presented || toScreen;
    }

    runComputes("composite", 99);  // (any left without a pass of their own)
    if (!presented) presentColortex0(width, height);

    gl::UseProgram(0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::DepthMask(gl::TRUE_);
    collectTimings();
}

namespace {

// Where the sun's shadow map is looked from: orthographic, an eye a little way towards the light and
// looking back at the camera (positions are relative to the camera already).
Matrix4f shadowViewMatrix(const IrisFrame& frame, float tilt) {
    float x = std::cos(frame.sunAngle);
    float y = std::sin(frame.sunAngle);
    if (y < 0.0f) {  // at night, cast shadows from the moon rather than from below the ground
        x = -x;
        y = -y;
    }
    float z = -y * std::sin(tilt);  // the pack's sunPathRotation
    y *= std::cos(tilt);
    const float length = std::sqrt(x * x + y * y + z * z);
    if (length < 1e-4f) {
        x = 0.0f;
        y = 1.0f;
    } else {
        x /= length;
        y /= length;
        z /= length;
    }
    const float eye[3] = {x * 160.0f, y * 160.0f, z * 160.0f};
    float f[3] = {-x, -y, -z};              // forward: back at the world
    const float worldUp[3] = {1.0f, 0.0f, 0.0f};
    float s[3] = {f[1] * worldUp[2] - f[2] * worldUp[1], f[2] * worldUp[0] - f[0] * worldUp[2], f[0] * worldUp[1] - f[1] * worldUp[0]};
    const float sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    if (sl < 1e-4f) {
        s[0] = 1.0f;
        s[1] = 0.0f;
        s[2] = 0.0f;
    } else {
        s[0] /= sl;
        s[1] /= sl;
        s[2] /= sl;
    }
    const float u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0]};
    Matrix4f m = Matrix4f::identity();
    m.m[0] = s[0];
    m.m[4] = s[1];
    m.m[8] = s[2];
    m.m[1] = u[0];
    m.m[5] = u[1];
    m.m[9] = u[2];
    m.m[2] = -f[0];
    m.m[6] = -f[1];
    m.m[10] = -f[2];
    m.m[12] = -(s[0] * eye[0] + s[1] * eye[1] + s[2] * eye[2]);
    m.m[13] = -(u[0] * eye[0] + u[1] * eye[1] + u[2] * eye[2]);
    m.m[14] = f[0] * eye[0] + f[1] * eye[1] + f[2] * eye[2];
    // Held to a grid in the world (Iris's snapModelViewToGrid, shadowIntervalSize 2): the map's texels then stay put as the camera
    // walks, where without this every shadow edge crawled along with the player.
    constexpr float kInterval = 2.0f;
    const float ox = std::fmod(frame.camera[0], kInterval) - kInterval * 0.5f;
    const float oy = std::fmod(frame.camera[1], kInterval) - kInterval * 0.5f;
    const float oz = std::fmod(frame.camera[2], kInterval) - kInterval * 0.5f;
    for (int row = 0; row < 3; ++row) m.m[12 + row] += m.m[row] * ox + m.m[4 + row] * oy + m.m[8 + row] * oz;
    return m;
}

Matrix4f shadowProjectionMatrix() {
    constexpr float kExtent = 160.0f;
    constexpr float kNear = 0.1f;
    constexpr float kFar = 400.0f;
    Matrix4f m = Matrix4f::identity();
    m.m[0] = 1.0f / kExtent;
    m.m[5] = 1.0f / kExtent;
    m.m[10] = -2.0f / (kFar - kNear);
    m.m[14] = -(kFar + kNear) / (kFar - kNear);
    return m;
}

}  // namespace

void IrisPipeline::ensureAtlas(const BlockAtlasLayers& atlas) {
    const std::size_t layers = static_cast<std::size_t>(std::max(0, atlas.count));
    const int tile = std::max(1, atlas.tile);
    if (layers == 0) return;
    if (atlas_ != 0 && layers == atlasLayers_ && tile == atlasTile_) return;

    // The one picture a pack samples as `texture`: the block atlas, its layers laid out 32 across.
    constexpr int kColumns = 32;
    const auto columns = static_cast<std::size_t>(kColumns);
    const std::size_t rows = std::max<std::size_t>(32, (layers + columns - 1) / columns);
    const int width = kColumns * tile;
    const int height = static_cast<int>(rows) * tile;
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, 0);
    for (std::size_t layer = 0; layer < layers; ++layer) {
        const Image image = atlas.image ? atlas.image(static_cast<int>(layer)) : Image{};
        if (image.empty()) continue;
        const int cellX = static_cast<int>(layer % columns) * tile;
        const int cellY = static_cast<int>(layer / columns) * tile;
        for (int y = 0; y < std::min(tile, image.height); ++y) {
            for (int x = 0; x < std::min(tile, image.width); ++x) {
                const std::size_t from = (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4;
                const std::size_t to = (static_cast<std::size_t>(cellY + y) * static_cast<std::size_t>(width) +
                                        static_cast<std::size_t>(cellX + x)) * 4;
                for (int c = 0; c < 4; ++c) pixels[to + static_cast<std::size_t>(c)] = image.rgba[from + static_cast<std::size_t>(c)];
            }
        }
    }

    if (atlas_ == 0) gl::GenTextures(1, &atlas_);
    gl::BindTexture(gl::TEXTURE_2D, atlas_);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, pixels.data());
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kNEAREST));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kNEAREST));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kCLAMP));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kCLAMP));
    atlasLayers_ = layers;
    atlasTile_ = tile;
    atlasRows_ = static_cast<int>(rows);

    // The LODs' atlas: each picture's average colour. A cutout (leaves) is solid there, as a far crown is; a see-through one (water) keeps its alpha.
    std::vector<unsigned char> mean(static_cast<std::size_t>(kColumns) * rows * 4, 0);
    for (std::size_t layer = 0; layer < layers; ++layer) {
        const std::size_t cellX = layer % columns * static_cast<std::size_t>(tile), cellY = layer / columns * static_cast<std::size_t>(tile);
        std::array<std::uint64_t, 4> sum{};
        std::uint64_t solid = 0;
        bool holes = false;
        for (int y = 0; y < tile; ++y) {
            for (int x = 0; x < tile; ++x) {
                const unsigned char* p = &pixels[((cellY + static_cast<std::size_t>(y)) * static_cast<std::size_t>(width) + cellX + static_cast<std::size_t>(x)) * 4];
                if (p[3] < 26) {
                    holes = true;
                    continue;
                }
                for (std::size_t c = 0; c < 4; ++c) sum[c] += p[c];
                ++solid;
            }
        }
        if (solid == 0) continue;
        for (std::size_t c = 0; c < 4; ++c) mean[layer * 4 + c] = static_cast<unsigned char>(sum[c] / solid);
        if (holes) mean[layer * 4 + 3] = 255;
    }
    if (lodAtlas_ == 0) gl::GenTextures(1, &lodAtlas_);
    gl::BindTexture(gl::TEXTURE_2D, lodAtlas_);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), kColumns, static_cast<int>(rows), 0, gl::RGBA, gl::UNSIGNED_BYTE, mean.data());
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kNEAREST));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kNEAREST));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kCLAMP));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kCLAMP));
}


void IrisPipeline::ensureShadowFbo() {
    if (shadowFbo_ != 0) return;
    // (the shadow textures are made by ensureTargets, which may not have run yet on the first frame:
    // an FBO built before them would stay without attachments and every shadow map would stay empty)
    const auto depth = targets_.find("shadowtex0");
    if (depth == targets_.end() || depth->second.texture == 0) return;
    gl::GenFramebuffers(1, &shadowFbo_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, shadowFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, depth->second.texture, 0);
    std::vector<gl::GLenum> buffers;
    for (std::size_t slot = 0; slot < shadow_.targets.size(); ++slot) {
        const std::string name = "shadowcolor" + std::to_string(shadow_.targets[slot]);
        const auto it = targets_.find(name);
        if (it == targets_.end()) continue;
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, attachmentOf(static_cast<int>(slot)), gl::TEXTURE_2D, it->second.texture, 0);
        buffers.push_back(attachmentOf(static_cast<int>(slot)));
    }
    if (buffers.empty()) {
        gl::DrawBuffers(0, nullptr);
    } else {
        gl::DrawBuffers(static_cast<gl::GLsizei>(buffers.size()), buffers.data());
    }
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
}

bool IrisPipeline::drawSky(int width, int height) {
    checkGl("drawSky");
    if (skybasic_.program == 0) return false;
    ensureTargets(width, height);
    if (skyVao_ == 0) {
        constexpr float s = 100.0f * 1024.0f;  // 100 blocks in 1/1024 mesh units
        static constexpr float kCube[] = {
            // -Z, +Z, -X, +X, -Y, +Y (6 faces * 2 triangles * 3 vertices * 4 floats)
            -s,-s,-s,0,  s,-s,-s,0,  s, s,-s,0,  -s,-s,-s,0,  s, s,-s,0, -s, s,-s,0,
            -s,-s, s,0,  s, s, s,0,  s,-s, s,0,  -s,-s, s,0, -s, s, s,0,  s, s, s,0,
            -s,-s,-s,0, -s, s, s,0, -s,-s, s,0,  -s,-s,-s,0, -s, s,-s,0, -s, s, s,0,
             s,-s,-s,0,  s,-s, s,0,  s, s, s,0,   s,-s,-s,0,  s, s, s,0,  s, s,-s,0,
            -s,-s,-s,0,  s,-s, s,0,  s,-s,-s,0,  -s,-s,-s,0, -s,-s, s,0,  s,-s, s,0,
            -s, s,-s,0,  s, s,-s,0,  s, s, s,0,  -s, s,-s,0,  s, s, s,0, -s, s, s,0,
        };
        gl::GenVertexArrays(1, &skyVao_);
        gl::GenBuffers(1, &skyVbo_);
        gl::BindVertexArray(skyVao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, skyVbo_);
        gl::BufferData(gl::ARRAY_BUFFER, sizeof(kCube), kCube, gl::STATIC_DRAW);
        gl::EnableVertexAttribArray(0);
        gl::VertexAttribPointer(0, 4, gl::FLOAT, 0, 0, nullptr);
        gl::BindVertexArray(0);
    }
    chunkOffset_[0] = chunkOffset_[1] = chunkOffset_[2] = 0.0f;
    skybasic_.stage = 1;  // (MC_RENDER_STAGE_SKY)
    if (!use(skybasic_, false)) return false;
    gl::Viewport(0, 0, width, height);
    gl::Disable(gl::DEPTH_TEST);
    gl::DepthMask(gl::FALSE_);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::BindVertexArray(skyVao_);
    gl::DrawArrays(gl::TRIANGLES, 0, 36);
    gl::BindVertexArray(0);
    current_ = nullptr;
    gl::UseProgram(0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[0].texture, 0);
    return true;
}

// gbuffers_skytextured: the sun and the moon, two camera-facing squares as the game draws them
// (100 blocks off, the sun 60 wide and the moon 40), through the pack's own program. The pack tells
// them apart by renderStage (SUN and MOON), exactly as Iris does, and samples its `texture`: the
// game's own picture of the sun and of the moon's phase.
void IrisPipeline::drawSkyTextured(gl::GLuint sunTexture, gl::GLuint moonTexture, const std::array<float, 3>& sunDir, int moonSlot) {
    checkGl("drawSkyTextured");
    if (skytextured_.program == 0) return;
    const float length = std::sqrt(sunDir[0] * sunDir[0] + sunDir[1] * sunDir[1] + sunDir[2] * sunDir[2]);
    if (length < 0.5f) return;  // (no sun or moon in this dimension, or under water)
    ensureCloudVao();
    (void)moonSlot;

    // In world directions about the camera, like the clouds: the program turns them by gbufferModelView itself. (Turned here as well, they
    // were turned twice, and the sun swung about as the camera did.) The square's x axis is the world's +Z, across the sun's east-west path.
    const auto normalize = [](std::array<float, 3> v) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 1e-5f) {
            v[0] /= l;
            v[1] /= l;
            v[2] /= l;
        }
        return v;
    };
    const std::array<float, 3> sun = normalize(std::array<float, 3>{sunDir[0] / length, sunDir[1] / length * std::cos(sunTilt_),
                                                                    sunDir[2] / length - sunDir[1] / length * std::sin(sunTilt_)});
    const std::array<float, 3> across = normalize(std::array<float, 3>{-sun[2], 0.0f, sun[0]});
    const std::array<float, 3> up = normalize(std::array<float, 3>{
        across[1] * sun[2] - across[2] * sun[1], across[2] * sun[0] - across[0] * sun[2],
        across[0] * sun[1] - across[1] * sun[0]});

    std::array<IrisCloudVertex, 12> vertices{};
    std::size_t at = 0;
    const auto square = [&](const std::array<float, 3>& direction, float half, bool flip) {
        const float center[3] = {direction[0] * 100.0f, direction[1] * 100.0f, direction[2] * 100.0f};
        const float u0 = flip ? 1.0f : 0.0f, u1 = 1.0f - u0;
        const float v0 = flip ? 1.0f : 0.0f, v1 = 1.0f - v0;
        const float corners[4][2] = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}};
        const float uv[4][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
        for (const int corner : {0, 1, 2, 0, 2, 3}) {
            IrisCloudVertex& v = vertices[at++];
            v.position[0] = center[0] + across[0] * corners[corner][0] * half + up[0] * corners[corner][1] * half;
            v.position[1] = center[1] + across[1] * corners[corner][0] * half + up[1] * corners[corner][1] * half;
            v.position[2] = center[2] + across[2] * corners[corner][0] * half + up[2] * corners[corner][1] * half;
            v.uv[0] = uv[corner][0];
            v.uv[1] = uv[corner][1];
            v.normal[0] = direction[0];
            v.normal[1] = direction[1];
            v.normal[2] = direction[2];
            v.color[0] = v.color[1] = v.color[2] = v.color[3] = 1.0f;
            v.light[0] = v.light[1] = 1.0f;
        }
    };
    square(sun, 30.0f, false);                                          // the sun: 60 blocks wide
    square(std::array<float, 3>{-sun[0], -sun[1], -sun[2]}, 20.0f, true);  // the moon: 40, its picture half round

    gl::BindVertexArray(cloudVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, cloudVbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(sizeof(vertices)), vertices.data(), gl::STREAM_DRAW);
    gl::Disable(gl::DEPTH_TEST);
    gl::DepthMask(gl::FALSE_);
    gl::Disable(gl::CULL_FACE);

    const auto drawOne = [&](gl::GLuint texture, int stage, int first) {
        skytextured_.texture0 = texture;
        skytextured_.stage = stage;  // (MC_RENDER_STAGE_SUN / MC_RENDER_STAGE_MOON)
        if (!use(skytextured_, false)) return;
        bool blend = true;
        if (const auto it = skytextured_.blend.find(0); it != skytextured_.blend.end()) blend = it->second;
        else if (const auto all = skytextured_.blend.find(-1); all != skytextured_.blend.end()) blend = all->second;
        if (blend) {
            for (gl::GLuint slot = 0; slot < 8; ++slot) gl::Enablei(gl::BLEND, slot);
            applyBlendFactors(blendFactorsFor(skytextured_.blendFactors, 0), gl::SRC_ALPHA, gl::ONE, gl::ZERO, gl::ONE);
        } else {
            gl::Disable(gl::BLEND);
        }
        gl::BindVertexArray(cloudVao_);
        gl::DrawArrays(gl::TRIANGLES, first, 6);
    };
    // (the pack can turn either of them off in shaders.properties: "sun=false", "moon=false")
    if (packSwitch("sun")) drawOne(sunTexture, 2, 0);
    if (packSwitch("moon")) drawOne(moonTexture, 3, 6);

    gl::BindVertexArray(0);
    gl::Disable(gl::BLEND);
    gl::DepthMask(gl::TRUE_);
    current_ = nullptr;
    gl::UseProgram(0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[0].texture, 0);
}

void IrisPipeline::ensureCloudVao() {
    if (cloudVao_ != 0) return;
    gl::GenVertexArrays(1, &cloudVao_);
    gl::GenBuffers(1, &cloudVbo_);
    gl::BindVertexArray(cloudVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, cloudVbo_);
    const auto attribute = [](gl::GLuint index, gl::GLint components, std::size_t offset) {
        gl::EnableVertexAttribArray(index);
        gl::VertexAttribPointer(index, components, gl::FLOAT, 0, static_cast<gl::GLsizei>(sizeof(IrisCloudVertex)),
                                reinterpret_cast<const void*>(offset));
    };
    attribute(0, 3, offsetof(IrisCloudVertex, position));
    attribute(1, 2, offsetof(IrisCloudVertex, uv));
    attribute(2, 4, offsetof(IrisCloudVertex, color));
    attribute(3, 3, offsetof(IrisCloudVertex, normal));
    attribute(4, 2, offsetof(IrisCloudVertex, light));
    gl::BindVertexArray(0);
}

void IrisPipeline::drawClouds(gl::GLuint texture, const IrisCloudVertex* vertices, std::size_t count) {
    checkGl("drawClouds");
    if (clouds_.program == 0 || count == 0) return;
    ensureCloudVao();
    clouds_.texture0 = texture;
    clouds_.stage = 18;  // (MC_RENDER_STAGE_CLOUDS)
    if (!use(clouds_, false)) return;
    gl::BindVertexArray(cloudVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, cloudVbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(count * sizeof(IrisCloudVertex)), vertices, gl::STREAM_DRAW);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::FALSE_);  // (as the game's clouds: they blend over what is behind them)
    // Clouds blend by default; blend.gbuffers_clouds can turn that off per output.
    bool firstBlend = true;
    for (gl::GLuint slot = 0; slot < 8; ++slot) {
        bool blend = true;
        if (const auto it = clouds_.blend.find(static_cast<int>(slot)); it != clouds_.blend.end()) blend = it->second;
        else if (const auto all = clouds_.blend.find(-1); all != clouds_.blend.end()) blend = all->second;
        if (blend) gl::Enablei(gl::BLEND, slot);
        else gl::Disablei(gl::BLEND, slot);
        if (slot == 0) firstBlend = blend;
    }
    if (firstBlend) {
        gl::Enable(gl::BLEND);
        applyBlendFactors(blendFactorsFor(clouds_.blendFactors, 0), gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    } else {
        gl::Disable(gl::BLEND);
    }
    gl::Disable(gl::CULL_FACE);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(count));
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    checkGl("clouds");
}

void IrisPipeline::beginGeometry(int width, int height, const BlockAtlasLayers& atlas, gl::GLuint lightmap) {
    checkGl("beginGeometry");
    if (terrain_.program == 0) return;
    ensureTargets(width, height);
    ensureAtlas(atlas);
    lightmap_ = lightmap;
    chunkOffset_[0] = chunkOffset_[1] = chunkOffset_[2] = 0.0f;
    inShadow_ = false;
    // The matrices a pack's gbuffers read even when it has no shadow program of its own (they
    // sample the shadow maps as "nothing is shadowed" until one exists).
    shadowView_ = shadowViewMatrix(frame_, sunTilt_);
    shadowProjection_ = shadowProjectionMatrix();
    shadowViewInverse_ = inverse(shadowView_);
    shadowProjectionInverse_ = inverse(shadowProjection_);

    // begin ran in beginScene, before the sky (this renderer draws the sky first, Iris after begin).
    // (the buffers the pack writes were cleared once at the start of the frame, in beginScene)
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, colortex_[0].texture, 0);
    gl::Viewport(0, 0, width, height);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    beginTiming(opaqueTiming_);
}

void IrisPipeline::beginShadow() {
    checkGl("beginShadow");
    if (shadow_.program == 0) return;
    ensureShadowFbo();
    if (shadowFbo_ == 0) return;
    shadowView_ = shadowViewMatrix(frame_, sunTilt_);
    shadowProjection_ = shadowProjectionMatrix();
    shadowViewInverse_ = inverse(shadowView_);
    shadowProjectionInverse_ = inverse(shadowProjection_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, shadowFbo_);
    gl::Viewport(0, 0, shadowSize_, shadowSize_);
    gl::ClearColor(1.0f, 1.0f, 1.0f, 1.0f);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::CULL_FACE);  // (a wall casts its shadow on both sides)
    inShadow_ = true;
    // A shadow falls away from the light. A section wholly outside one of the view's planes, with the light such that its shadow only goes
    // further out, shades nothing that is seen (Iris's advanced shadow culling). Not for a pack that says otherwise, or one that builds
    // voxels from what the shadow pass draws (those have compute programs).
    shadowClipCount_ = 0;
    if (packSwitch("shadow.culling") && computes_.empty()) {
        const Matrix4f view = frame_.projection * frame_.view;
        const float toLight[3] = {shadowView_.m[2], shadowView_.m[6], shadowView_.m[10]};
        for (const auto& [row, sign] : {std::pair{0, 1.0f}, std::pair{0, -1.0f}, std::pair{1, 1.0f}, std::pair{1, -1.0f}, std::pair{2, 1.0f}}) {
            std::array<float, 4> plane{};
            for (int i = 0; i < 4; ++i) plane[static_cast<std::size_t>(i)] = view.m[i * 4 + 3] + sign * view.m[i * 4 + row];
            const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
            if (length < 1.0e-6f) continue;
            for (float& value : plane) value /= length;
            if (plane[0] * toLight[0] + plane[1] * toLight[1] + plane[2] * toLight[2] >= 0.0f) shadowClip_[static_cast<std::size_t>(shadowClipCount_++)] = plane;
        }
    }
    beginTiming(shadowTiming_);
}

// Whether a section can reach the shadow map at all. The map is an orthographic box 160 blocks
// around the camera, so a section further out is drawn and clipped away for nothing; at a large
// render distance that was most of the sections, twice a frame (the shadow pass draws every one).
// `x, y, z` are the section's corner relative to the camera; its middle is half a section further.
bool IrisPipeline::shadowCasterVisible(float x, float y, float z) const {
    const Matrix4f m = shadowProjection_ * shadowView_;
    const float cx = x + 8.0f, cy = y + 8.0f, cz = z + 8.0f;
    constexpr float kRadius = 15.0f;  // (half the section's diagonal, a little over)
    for (int i = 0; i < shadowClipCount_; ++i) {
        const auto& p = shadowClip_[static_cast<std::size_t>(i)];
        if (p[0] * cx + p[1] * cy + p[2] * cz + p[3] < -kRadius - 2.0f) return false;  // (a little over: leaves wave, water bobs)
    }
    const auto clip = [&](int row) {
        return m.m[row] * cx + m.m[4 + row] * cy + m.m[8 + row] * cz + m.m[12 + row];
    };
    const float clipW = clip(3);
    const float extent = clipW < 0.0f ? -clipW : clipW;
    for (int row = 0; row < 3; ++row) {
        const float value = clip(row);
        if (value < -extent - kRadius || value > extent + kRadius) return false;
    }
    return true;
}

bool IrisPipeline::use(Pass& pass, bool shadow) {
    if (pass.program == 0) return false;
    if (shadow) {
        if (shadowFbo_ == 0) return false;
        // (a pack that voxelizes the world in its shadow program only takes what says it is terrain)
        pass.stage = &pass == &shadowWater_ ? 15 : 6;  // (MC_RENDER_STAGE_TERRAIN_TRANSLUCENT / TERRAIN_SOLID)
        gl::BindFramebuffer(gl::FRAMEBUFFER, shadowFbo_);
    } else {
        ensureFbo(pass);
        if (pass.fbo == 0) return false;
        gl::BindFramebuffer(gl::FRAMEBUFFER, pass.fbo);
        // The targets only change when a ping-pong screen pass swaps a colortex texture:
        // between those swaps the framebuffer already has the right attachments.
        if (pass.attachedGeneration != colortexGeneration_) {
            for (std::size_t slot = 0; slot < pass.targets.size(); ++slot) {
                const int index = pass.targets[slot];
                if (index >= 0 && index < 16) {
                    gl::FramebufferTexture2D(gl::FRAMEBUFFER, attachmentOf(static_cast<int>(slot)), gl::TEXTURE_2D,
                                             colortex_[static_cast<std::size_t>(index)].texture, 0);
                }
            }
            pass.attachedGeneration = colortexGeneration_;
        }
    }
    current_ = &pass;
    gl::UseProgram(pass.program);
    setUniforms(pass, frame_, shadow);
    // A program whose //sRGB output buffer is one of the ones it writes has GL encode what it writes.
    bool srgb = false;
    if (!shadow) {
        for (const int index : pass.targets) {
            if (index >= 0 && index < 16) srgb = srgb || colortex_[static_cast<std::size_t>(index)].srgb;
        }
    }
    setSrgb(srgb);
    // The two pictures every geometry stage samples: the pack's `texture` (the block atlas, or the
    // clouds' own picture) and the game's light map. (The uniform locations were looked up once.)
    gl::ActiveTexture(kTEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, pass.texture0 != 0 ? pass.texture0 : atlas_);
    for (const char* name : {"tex", "textureAtlas", "gtexture", "texture"}) {
        const gl::GLint location = uniform(pass, name);
        if (location >= 0) gl::Uniform1i(location, 0);
    }
    gl::ActiveTexture(kTEXTURE0 + 1);
    {
        // (a pack may bring its own light map: texture.<stage>.lightmap=...)
        const gl::GLuint custom = customTextureOf(pass.name, "lightmap");
        gl::BindTexture(gl::TEXTURE_2D, custom != 0 ? custom : lightmap_);
    }
    const gl::GLint lightmap = uniform(pass, "lightmap");
    if (lightmap >= 0) gl::Uniform1i(lightmap, 1);
    const gl::GLint atlasRowsLoc = uniform(pass, "falconAtlasRows");
    if (atlasRowsLoc >= 0) gl::Uniform1f(atlasRowsLoc, static_cast<float>(atlasRows_));
    const gl::GLint atlasSizeLoc = uniform(pass, "atlasSize");
    if (atlasSizeLoc >= 0) gl::Uniform2i(atlasSizeLoc, 32 * atlasTile_, atlasRows_ * atlasTile_);
    if (!shadow) {
        static const char* const kExtraSamplers[] = {
            "noisetex", "depthtex0", "depthtex1", "depthtex2",
            "shadowtex0", "shadowtex1", "shadowcolor0", "shadowcolor1",
            "gaux1", "gaux2", "gaux3", "gaux4",
            "normals", "specular", "shadow", "watershadow", "shadowcolor", "gdepthtex", "gcolor", "gdepth", "gnormal", "composite",
            "colortex0", "colortex1", "colortex2", "colortex3", "colortex4", "colortex5", "colortex6", "colortex7",
            "colortex8", "colortex9", "colortex10", "colortex11", "colortex12", "colortex13", "colortex14", "colortex15"};
        int unit = 2;
        for (const char* name : kExtraSamplers) {
            const gl::GLint location = uniform(pass, name);
            if (location < 0) continue;
            // In a geometry stage gcolor is the old ShadersMod name for the picture the stage
            // draws with - the block atlas, the hand's skin, the sun/moon or weather picture, whatever
            // the game binds at texture unit 0 - not the colortex0 it names in a composite program.
            if (!shadow && std::strcmp(name, "gcolor") == 0) {
                gl::Uniform1i(location, 0);
                continue;
            }
            gl::GLuint texture = customTextureOf(pass.name, name);
            if (texture == 0) texture = textureOf(name);
            if (texture == 0) continue;
            gl::Uniform1i(location, unit);
            gl::ActiveTexture(static_cast<gl::GLenum>(kTEXTURE0 + static_cast<gl::GLenum>(unit)));
            gl::BindTexture(targetOf(texture), texture);
            setCompare(pass, name);
            ++unit;
        }
        bindNamedTextures(pass, unit);
    }
    bindImages(pass);
    gl::ActiveTexture(kTEXTURE0);
    return true;
}

bool IrisPipeline::useTerrain(bool translucent) {
    Pass& pass = translucent && water_.program != 0 ? water_ : terrain_;
    // The render stage the pack's shader reads (`renderStage`): the solid layer, or the translucent one.
    pass.stage = translucent ? 15 : 6;  // (MC_RENDER_STAGE_TERRAIN_TRANSLUCENT / TERRAIN_SOLID)
    if (!use(pass, false)) return false;
    if (translucent) {
        // Which of the pack's outputs blend: shaders.properties' blend.gbuffers_water[.colortexN],
        // else every output the program writes (a translucent pass blends by default). The factors
        // are the pack's too (SEUS uses ONE ZERO ONE ZERO: the water's gbuffer values overwrite
        // the opaque ones instead of blending with them).
        bool firstBlend = true;
        for (std::size_t slot = 0; slot < pass.targets.size(); ++slot) {
            const int index = pass.targets[slot];
            bool blend = true;
            if (const auto it = pass.blend.find(index); it != pass.blend.end()) blend = it->second;
            else if (const auto all = pass.blend.find(-1); all != pass.blend.end()) blend = all->second;
            if (blend) gl::Enablei(gl::BLEND, static_cast<gl::GLuint>(slot));
            else gl::Disablei(gl::BLEND, static_cast<gl::GLuint>(slot));
            if (slot == 0) firstBlend = blend;
        }
        if (firstBlend) {
            gl::Enable(gl::BLEND);
            applyBlendFactors(blendFactorsFor(pass.blendFactors, pass.targets.empty() ? 0 : pass.targets[0]),
                              gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        } else {
            gl::Disable(gl::BLEND);
        }
    }
    return true;
}

bool IrisPipeline::useLod(bool water, float floorLayer, float holeX, float holeZ, float holeRadius2) {
    Pass& pass = water ? lodWater_ : lodTerrain_;
    if (pass.program == 0) return false;
    pass.texture0 = lodAtlas_;
    pass.stage = water ? 15 : 6;
    if (!use(pass, false)) return false;
    if (pass.lodPassLocation >= 0) gl::Uniform1i(pass.lodPassLocation, water ? 1 : lodWater_.program != 0 ? 0 : 2);
    if (pass.lodFloorLocation >= 0) gl::Uniform1f(pass.lodFloorLocation, floorLayer);
    if (pass.lodWaterIdLocation >= 0) {
        const std::shared_ptr<const IrisBlockIds> ids = currentIrisBlockIds();
        const auto sea = blockRegistry().find("water");
        gl::Uniform1f(pass.lodWaterIdLocation, ids && sea ? static_cast<float>(ids->of(*sea)) : 0.0f);
    }
    if (pass.lodHoleLocation >= 0) gl::Uniform3f(pass.lodHoleLocation, holeX, holeZ, holeRadius2);
    if (water) {
        for (std::size_t slot = 0; slot < pass.targets.size(); ++slot) {
            const int index = pass.targets[slot];
            bool blend = true;
            if (const auto it = pass.blend.find(index); it != pass.blend.end()) blend = it->second;
            else if (const auto all = pass.blend.find(-1); all != pass.blend.end()) blend = all->second;
            if (blend) gl::Enablei(gl::BLEND, static_cast<gl::GLuint>(slot));
            else gl::Disablei(gl::BLEND, static_cast<gl::GLuint>(slot));
        }
    }
    return true;
}

void IrisPipeline::setLodTile(float x, float y, float z, float cell) {
    setChunkOffset(x, y, z);
    if (current_ == nullptr || current_->lodCellLocation < 0) return;
    gl::Uniform1f(current_->lodCellLocation, cell);
}

bool IrisPipeline::useShadow(bool translucent) { return use(translucent && shadowWater_.program != 0 ? shadowWater_ : shadow_, true); }

void IrisPipeline::setChunkOffset(float x, float y, float z) {
    chunkOffset_[0] = x;
    chunkOffset_[1] = y;
    chunkOffset_[2] = z;
    if (current_ == nullptr || current_->chunkOffsetLocation < 0) return;
    gl::Uniform3f(current_->chunkOffsetLocation, x, y, z);
    // (written outside setUniforms: keep the pass's uniform cache in step with the program)
    const float offset[3] = {x, y, z};
    const auto it = current_->uniforms.find("chunkOffset");
    if (it == current_->uniforms.end() || it->second.location < 0) return;
    it->second.kind = kIrisUniformVec3;
    std::memcpy(it->second.last, offset, sizeof offset);
}

void IrisPipeline::copyShadowOpaqueDepth() {
    if (shadowFbo_ == 0) return;
    if (shadowDepth1Fbo_ == 0) {
        const auto depth1 = targets_.find("shadowtex1");
        if (depth1 != targets_.end()) {
            gl::GenFramebuffers(1, &shadowDepth1Fbo_);
            gl::BindFramebuffer(gl::FRAMEBUFFER, shadowDepth1Fbo_);
            gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDEPTH_STENCIL_ATTACHMENT, gl::TEXTURE_2D, depth1->second.texture, 0);
        }
    }
    if (shadowDepth1Fbo_ != 0) {
        gl::BindFramebuffer(kREAD_FRAMEBUFFER, shadowFbo_);
        gl::BindFramebuffer(kDRAW_FRAMEBUFFER, shadowDepth1Fbo_);
        gl::BlitFramebuffer(0, 0, shadowSize_, shadowSize_, 0, 0, shadowSize_, shadowSize_, gl::DEPTH_BUFFER_BIT, kNEAREST);
        gl::BindFramebuffer(gl::FRAMEBUFFER, shadowFbo_);
    }
}

void IrisPipeline::endShadow() {
    struct Compute {  // (shadowcomp: the pack's work on the map just drawn, once the pass below is over)
        IrisPipeline& pipeline;
        ~Compute() { pipeline.runComputes("shadowcomp", 99); gl::UseProgram(0); }
    } const afterwards{*this};
    endTiming(shadowTiming_);
    inShadow_ = false;
    current_ = nullptr;
    gl::UseProgram(0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::Enable(gl::CULL_FACE);
}

void IrisPipeline::endGeometry() {
    printSceneStats("after_water");
    checkGl("endGeometry");
    endTiming(waterTiming_);
    // (the blend flags are per output: put them back the way an opaque pass expects them)
    for (gl::GLuint slot = 0; slot < 8; ++slot) {
        gl::Enablei(gl::BLEND, slot);
    }
    current_ = nullptr;
    gl::UseProgram(0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, sceneFbo_ != 0 ? sceneFbo_ : 0);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

}  // namespace falcon
