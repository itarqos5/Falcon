#include "falcon/gfx/gl.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace falcon::gl {

#define FALCON_GL_DEFINE(ret, name, args) PFN_##name name = nullptr;
FALCON_GL_FUNCTIONS(FALCON_GL_DEFINE)
FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GL_DEFINE)
#undef FALCON_GL_DEFINE
PFN_BindImageTexture BindImageTexture = nullptr;
PFN_GetProgramBinary GetProgramBinary = nullptr;
PFN_ProgramBinary ProgramBinary = nullptr;
PFN_ProgramParameteri ProgramParameteri = nullptr;
PFN_MaxShaderCompilerThreadsKHR MaxShaderCompilerThreadsKHR = nullptr;
PFN_ClearTexImage ClearTexImage = nullptr;

int contextMajor = 0;
int contextMinor = 0;
namespace {
bool gOpenGl31 = false;
bool gGles = false;
void APIENTRY noFragDataLocation(GLuint, GLuint, const GLchar*) {}  // (ES shaders name their output places themselves)
using DepthRangeF = void(APIENTRY*)(float, float);
using QueryUnsigned = void(APIENTRY*)(GLuint, GLenum, GLuint*);
DepthRangeF gDepthRangeF = nullptr;
QueryUnsigned gQueryUnsigned = nullptr;
void APIENTRY esDepthRange(double from, double to) { gDepthRangeF(static_cast<float>(from), static_cast<float>(to)); }
void APIENTRY esQueryObjectiv(GLuint query, GLenum name, GLint* out) {
    GLuint value = 0;
    gQueryUnsigned(query, name, &value);
    *out = static_cast<GLint>(value);
}

// OpenGL ES has some of these under another name only, and no desktop-only one: a driver's answer for those names cannot be trusted.
void useEsNames(std::string& missing) {
    const auto found = [&missing](const char* name) {
        if (const std::size_t at = missing.find(name); at != std::string::npos) missing.erase(at, std::char_traits<char>::length(name));
    };
    gDepthRangeF = reinterpret_cast<DepthRangeF>(glfwGetProcAddress("glDepthRangef"));
    gQueryUnsigned = reinterpret_cast<QueryUnsigned>(glfwGetProcAddress("glGetQueryObjectuiv"));
    if (gDepthRangeF != nullptr) {
        DepthRange = esDepthRange;
        found(" glDepthRange");
    }
    if (gQueryUnsigned != nullptr) {
        GetQueryObjectiv = esQueryObjectiv;
        found(" glGetQueryObjectiv");
    }
    BindFragDataLocation = noFragDataLocation;
    found(" glBindFragDataLocation");
}
}

void load() {
    std::string missing;
#define FALCON_GL_LOAD(ret, name, args)                                                  \
    name = reinterpret_cast<PFN_##name>(glfwGetProcAddress("gl" #name));               \
    if (name == nullptr) missing += " gl" #name;
    FALCON_GL_FUNCTIONS(FALCON_GL_LOAD)
#undef FALCON_GL_LOAD
    if (gGles) useEsNames(missing);
    if (!missing.empty()) {
        throw std::runtime_error("OpenGL 3.1 is required; missing entry points:" + missing);
    }
    // The newer entry points are optional: their absence only means the older way of drawing is used.
#define FALCON_GL_LOAD_OPTIONAL(ret, name, args) name = reinterpret_cast<PFN_##name>(glfwGetProcAddress("gl" #name));
    FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GL_LOAD_OPTIONAL)
#undef FALCON_GL_LOAD_OPTIONAL
    GetProgramBinary = reinterpret_cast<PFN_GetProgramBinary>(glfwGetProcAddress("glGetProgramBinary"));
    ProgramBinary = reinterpret_cast<PFN_ProgramBinary>(glfwGetProcAddress("glProgramBinary"));
    ProgramParameteri = reinterpret_cast<PFN_ProgramParameteri>(glfwGetProcAddress("glProgramParameteri"));
    MaxShaderCompilerThreadsKHR = reinterpret_cast<PFN_MaxShaderCompilerThreadsKHR>(glfwGetProcAddress("glMaxShaderCompilerThreadsKHR"));
    BindImageTexture = reinterpret_cast<PFN_BindImageTexture>(glfwGetProcAddress("glBindImageTexture"));
    ClearTexImage = reinterpret_cast<PFN_ClearTexImage>(glfwGetProcAddress("glClearTexImage"));
    if (gGles) {  // (not part of ES: see useEsNames)
        MultiDrawElementsIndirect = nullptr;
        MultiDrawElementsBaseVertex = nullptr;
        GetQueryObjectui64v = nullptr;
        GetShadingRateImagePaletteNV = nullptr;
    }
    const char* version = reinterpret_cast<const char*>(GetString(VERSION));
    if (version == nullptr || std::sscanf(version, "%d.%d", &contextMajor, &contextMinor) != 2) {
        contextMajor = 3;
        contextMinor = 3;
    }
    if (std::getenv("FALCON_NO_BASEVERTEX") != nullptr) DrawElementsBaseVertex = nullptr;  // (to test the 3.1 fallback on a newer driver)
}

void requestOpenGl31(bool on) { gOpenGl31 = on; }

bool openGl31Mode() { return gOpenGl31; }

void requestGles(bool on) { gGles = on; }

bool glesMode() { return gGles; }

int glslVersion() {
    if (gGles) return 330;  // (no 1.40 rewrite: ES has layout(location = N))
    if (gOpenGl31) return 140;
    static const bool force140 = std::getenv("FALCON_GLSL140") != nullptr;  // (to test the 1.40 shader rewrite on a newer context)
    if (force140) return 140;
    return (contextMajor > 3 || (contextMajor == 3 && contextMinor >= 3)) ? 330 : 140;
}

bool multiDrawIndirectAvailable() {
    if (gOpenGl31) return false;  // (the 3.1 path does not use 4.3 entry points, even where a compatibility driver happens to have them)
    static const bool forcedOff = std::getenv("FALCON_NO_MDI") != nullptr;  // (to compare with the one-call-per-section way of drawing)
    return !forcedOff && MultiDrawElementsIndirect != nullptr && (contextMajor > 4 || (contextMajor == 4 && contextMinor >= 3));
}

bool computeShadersAvailable() {
    if (gOpenGl31) return false;
    static const bool forcedOff = std::getenv("FALCON_NO_COMPUTE") != nullptr;
    return !forcedOff && DispatchCompute != nullptr && (contextMajor > 4 || (contextMajor == 4 && contextMinor >= 3));
}

bool vrsAvailable() {
    if (gOpenGl31) return false;
    static const bool forcedOff = std::getenv("FALCON_NO_VRS") != nullptr;
    // VRS requires GL_EXT_shading_rate_image or GL_NV_shading_rate_image
    // Check for the palette function which is part of the extension
    return !forcedOff && GetShadingRateImagePaletteNV != nullptr &&
           (contextMajor > 4 || (contextMajor == 4 && contextMinor >= 5));
}

}  // namespace falcon::gl
