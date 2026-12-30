#include "falcon/gfx/shader_pipeline.hpp"
#include "falcon/shaderpacks/shader_packs.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <string>
#include <vector>
#include <sstream>

namespace falcon {
namespace {

// Common vertex shader for fullscreen passes
const char* const kFullscreenVertexSource =
    "#version 330 core\n"
    "out vec2 vUv;\n"
    "void main() {\n"
    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "    vUv = p;\n"
    "}\n";

// Default fragment header for Falcon native packs
const char* const kFragmentHeader =
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uScene;\n"
    "uniform vec2 uResolution;\n"
    "uniform float uTime;\n"
    "out vec4 fragColor;\n";

// (GL 3.3 levels, which gl.hpp does not name because the game itself never makes a depth texture.)
constexpr gl::GLenum kDepthStencilFormat = 0x88F0;   // GL_DEPTH24_STENCIL8
constexpr gl::GLenum kDepthStencil = 0x84F9;         // GL_DEPTH_STENCIL
constexpr gl::GLenum kUnsignedInt248 = 0x84FA;       // GL_UNSIGNED_INT_24_8
constexpr gl::GLenum kDepthStencilAttachment = 0x821A;
constexpr gl::GLenum kClampToEdge = 0x812F;
constexpr gl::GLenum kLinear = 0x2601;
constexpr gl::GLenum kNearest = 0x2600;
constexpr gl::GLenum kRGBA16F = 0x881A;
constexpr gl::GLenum kRG16F = 0x822F;
constexpr gl::GLenum kRGBA8 = 0x8058;
constexpr gl::GLenum kCOLOR_ATTACHMENT0 = 0x8CE0;
constexpr gl::GLenum kCOLOR_ATTACHMENT1 = 0x8CE1;
constexpr gl::GLenum kCOLOR_ATTACHMENT2 = 0x8CE2;
constexpr gl::GLenum kCOLOR_ATTACHMENT3 = 0x8CE3;
constexpr gl::GLenum kFRAMEBUFFER = 0x8D40;
constexpr gl::GLenum kFRAMEBUFFER_COMPLETE = 0x8CD5;
constexpr gl::GLenum kTEXTURE_2D = 0x0DE1;
constexpr gl::GLenum kRGBA = 0x1908;
constexpr gl::GLenum kUNSIGNED_BYTE = 0x1401;

std::string withoutVersion(std::string source) {
    std::size_t start = 0;
    while (start < source.size()) {
        std::size_t end = source.find('\n', start);
        if (end == std::string::npos) end = source.size();
        std::string line = source.substr(start, end - start);
        const std::size_t first = line.find_first_not_of(" \t\r");
        if (first != std::string::npos && line.compare(first, 8, "#version") == 0) {
            source.erase(start, std::min(end + 1, source.size()) - start);
            continue;
        }
        if (first != std::size_t(-1) && line[first] != '#' && line[first] != '/' && line[first] != '\n') break;
        start = end + 1;
    }
    return source;
}

// Old Iris/OptiFine packs use GLSL 1.20 conventions: `varying`/`attribute`, `gl_FragColor`,
// `texture2D`, `texcoord`, `colortex0`/`normaltex`/`depthtex`, `sunPosition`, `worldTime`.
// Normalize them to what this pipeline's headers declare so simple packs compile without the user
// editing them. Complex multi-pass packs still compile but may not look exactly like Iris.
std::string replaceAll(std::string source, const std::string& from, const std::string& to) {
    std::size_t pos = 0;
    while ((pos = source.find(from, pos)) != std::string::npos) {
        source.replace(pos, from.size(), to);
        pos += to.size();
    }
    return source;
}

std::string normalizeIrisSource(std::string source) {
    source = withoutVersion(source);
    std::istringstream lines(source);
    std::string line, out;
    // Drop old-style varying/attribute declarations (my fullscreen vertex already outputs vUv), and drop any
    // sampler uniform the pack declares under an Iris name: the header provides uScene/uNormal/uDepth/...
    // under those names, and the body replacements below map the Iris names onto them.
    const std::vector<std::string> droppedUniforms = {"colortex0", "normaltex", "depthtex", "shadowtex", "lightmap", "uScene", "uNormal", "uDepth", "uLightmap", "uShadow"};
    while (std::getline(lines, line)) {
        const std::size_t first = line.find_first_not_of(" \t");
        bool drop = false;
        if (first != std::string::npos) {
            if (line.compare(first, 7, "varying") == 0) drop = true;
            else if (line.compare(first, 9, "attribute") == 0) drop = true;
            else {
                // uniform sampler2D <name>;
                for (const std::string& name : droppedUniforms) {
                    if (line.compare(first, 18, "uniform sampler2D ") == 0 && line.compare(first + 18, name.size(), name) == 0 &&
                        (line.size() == first + 18 + name.size() || line[first + 18 + name.size()] == ';')) {
                        drop = true;
                        break;
                    }
                }
            }
        }
        if (!drop) out += line + "\n";
    }
    source = out;
    source = replaceAll(source, "gl_FragColor", "fragColor");
    source = replaceAll(source, "texture2D(", "texture(");
    source = replaceAll(source, "colortex0", "uScene");
    source = replaceAll(source, "normaltex", "uNormal");
    source = replaceAll(source, "depthtex", "uDepth");
    source = replaceAll(source, "shadowtex", "uShadow");
    source = replaceAll(source, "lightmap", "uLightmap");
    source = replaceAll(source, "shadowLightPosition", "uSunDirection");
    source = replaceAll(source, "sunPosition", "uSunDirection");
    source = replaceAll(source, "worldTime", "uTime");
    source = replaceAll(source, "texcoord", "vUv");
    return source;
}

// A shader object's log, for error().
std::string logOf(gl::GLuint shader) {
    gl::GLint length = 0;
    gl::GetShaderiv(shader, gl::INFO_LOG_LENGTH, &length);
    std::vector<char> log(static_cast<std::size_t>(std::max(length, 1)));
    gl::GetShaderInfoLog(shader, length, nullptr, log.data());
    return log.data();
}

std::string programLog(gl::GLuint program) {
    gl::GLint length = 0;
    gl::GetProgramiv(program, gl::INFO_LOG_LENGTH, &length);
    std::vector<char> log(static_cast<std::size_t>(std::max(length, 1)));
    gl::GetProgramInfoLog(program, length, nullptr, log.data());
    return log.data();
}

gl::GLuint compileShader(gl::GLenum type, const std::string& source, std::string& error) {
    const gl::GLuint shader = gl::CreateShader(type);
    const char* text = source.c_str();
    gl::ShaderSource(shader, 1, &text, nullptr);
    gl::CompileShader(shader);
    gl::GLint ok = 0;
    gl::GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
    if (ok == 0) {
        error = logOf(shader);
        gl::DeleteShader(shader);
        return 0;
    }
    return shader;
}

bool linkProgram(gl::GLuint program, std::string& error) {
    gl::LinkProgram(program);
    gl::GLint linked = 0;
    gl::GetProgramiv(program, gl::LINK_STATUS, &linked);
    if (linked == 0) {
        error = programLog(program);
        return false;
    }
    return true;
}

}  // namespace

ShaderPipeline::~ShaderPipeline() {
    destroyAll();
}

void ShaderPipeline::destroyAll() {
    for (auto& pass : passes_) destroyPass(pass);
    passes_.clear();

    if (mainTarget_.fbo != 0) gl::DeleteFramebuffers(1, &mainTarget_.fbo);
    if (mainTarget_.colorTex != 0) gl::DeleteTextures(1, &mainTarget_.colorTex);
    if (mainTarget_.depthTex != 0) gl::DeleteTextures(1, &mainTarget_.depthTex);
    if (mainTarget_.normalTex != 0) gl::DeleteTextures(1, &mainTarget_.normalTex);
    mainTarget_ = {};

    if (finishFbo_ != 0) gl::DeleteFramebuffers(1, &finishFbo_);
    if (finishTexture_ != 0) gl::DeleteTextures(1, &finishTexture_);
    finishFbo_ = 0;
    finishTexture_ = 0;
    finishWidth_ = 0;
    finishHeight_ = 0;

    for (auto& [name, target] : namedTargets_) {
        if (target.fbo != 0) gl::DeleteFramebuffers(1, &target.fbo);
        if (target.colorTex != 0) gl::DeleteTextures(1, &target.colorTex);
        if (target.depthTex != 0) gl::DeleteTextures(1, &target.depthTex);
        if (target.normalTex != 0) gl::DeleteTextures(1, &target.normalTex);
    }
    namedTargets_.clear();

    if (quadVao_ != 0) gl::DeleteVertexArrays(1, &quadVao_);
    if (quadVbo_ != 0) gl::DeleteBuffers(1, &quadVbo_);
    quadVao_ = 0;
    quadVbo_ = 0;

    error_.clear();
    packName_.clear();
    isIris_ = false;
}

void ShaderPipeline::destroyPass(Pass& pass) {
    if (pass.program != 0) gl::DeleteProgram(pass.program);
    if (pass.vao != 0) gl::DeleteVertexArrays(1, &pass.vao);
    if (pass.vertShader != 0) gl::DeleteShader(pass.vertShader);
    if (pass.fragShader != 0) gl::DeleteShader(pass.fragShader);
    pass = {};
}

void ShaderPipeline::clear() {
    destroyAll();
    iris_.clear();
    irisFrame_ = {};
    isIris_ = false;
}

void ShaderPipeline::setShader(const std::optional<std::string>& fragmentSource, const std::string& name) {
    clear();
    error_.clear();
    packName_.clear();
    isIris_ = false;
    if (!fragmentSource || fragmentSource->empty()) return;

    Pass pass;
    pass.name = "final";
    pass.targetNames = {"color"};
    pass.clearColor = true;
    pass.clearDepth = true;

    const std::string fragment = std::string(kFragmentHeader) + normalizeIrisSource(*fragmentSource);

    std::string error;
    if (!compilePass(pass, kFullscreenVertexSource, fragment, error)) {
        error_ = error;
        falcon::log::warn("shaders", "'%s' did not compile: %s", name.c_str(), error.c_str());
        return;
    }

    passes_.push_back(std::move(pass));
    isIris_ = false;
    packName_ = name;
    error_.clear();
    falcon::log::line("shaders: '%s' compiled (Falcon native)\n", name.c_str());
}

bool ShaderPipeline::setIrisPrograms(const std::vector<IrisProgram>& programs, const std::string& name, std::string& error) {
    clear();
    error_.clear();
    packName_.clear();
    isIris_ = true;

    std::string why;
    if (!iris_.load(programs, name, why)) {
        isIris_ = false;
        error_ = why;
        error = why;
        return false;
    }
    packName_ = name;
    error = why;  // (a program the pack has that this renderer could not build, if any)
    return true;
}

bool ShaderPipeline::compilePass(Pass& pass, const std::string& vertSource, const std::string& fragSource,
                                 std::string& error) {
    pass.vertShader = compileShader(gl::VERTEX_SHADER, vertSource, error);
    if (pass.vertShader == 0) return false;

    pass.fragShader = compileShader(gl::FRAGMENT_SHADER, fragSource, error);
    if (pass.fragShader == 0) {
        gl::DeleteShader(pass.vertShader);
        return false;
    }

    pass.program = gl::CreateProgram();
    gl::AttachShader(pass.program, pass.vertShader);
    gl::AttachShader(pass.program, pass.fragShader);
    gl::LinkProgram(pass.program);
    gl::DeleteShader(pass.vertShader);
    gl::DeleteShader(pass.fragShader);
    pass.vertShader = 0;  // (deleted now: destroyPass must not delete them again, the names may be reused)
    pass.fragShader = 0;

    if (!linkProgram(pass.program, error)) {
        gl::DeleteProgram(pass.program);
        pass.program = 0;
        return false;
    }

    // Get uniform locations
    pass.sceneLoc = gl::GetUniformLocation(pass.program, "uScene");
    pass.resolutionLoc = gl::GetUniformLocation(pass.program, "uResolution");
    pass.timeLoc = gl::GetUniformLocation(pass.program, "uTime");

    // Iris GBuffer uniform locations
    const std::vector<std::string> gbufferUniforms = {
        "uColor", "uNormal", "uDepth", "uLightmap", "uShadow",
        "uSunDirection", "uCameraPosition",
        "uProjectionMatrix", "uViewMatrix",
        "uInverseProjectionMatrix", "uInverseViewMatrix"
    };
    for (const auto& uname : gbufferUniforms) {
        gl::GLint loc = gl::GetUniformLocation(pass.program, uname.c_str());
        if (loc >= 0) pass.inputLocs[uname] = loc;
    }

    // Create VAO
    gl::GenVertexArrays(1, &pass.vao);
    gl::BindVertexArray(pass.vao);
    gl::BindVertexArray(0);

    return true;
}

void ShaderPipeline::ensureTargets(int width, int height) {
    if (width <= 0 || height <= 0) return;

    // Main target (final output)
    if (mainTarget_.fbo == 0 || mainTarget_.width != width || mainTarget_.height != height) {
        if (mainTarget_.fbo != 0) gl::DeleteFramebuffers(1, &mainTarget_.fbo);
        if (mainTarget_.colorTex != 0) gl::DeleteTextures(1, &mainTarget_.colorTex);
        if (mainTarget_.depthTex != 0) gl::DeleteTextures(1, &mainTarget_.depthTex);
        if (mainTarget_.normalTex != 0) gl::DeleteTextures(1, &mainTarget_.normalTex);

        mainTarget_.width = width;
        mainTarget_.height = height;

        gl::GenFramebuffers(1, &mainTarget_.fbo);
        gl::BindFramebuffer(gl::FRAMEBUFFER, mainTarget_.fbo);

        // Color texture
        gl::GenTextures(1, &mainTarget_.colorTex);
        gl::BindTexture(gl::TEXTURE_2D, mainTarget_.colorTex);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLinear));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLinear));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kClampToEdge));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kClampToEdge));
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, mainTarget_.colorTex, 0);

        // Depth texture
        gl::GenTextures(1, &mainTarget_.depthTex);
        gl::BindTexture(gl::TEXTURE_2D, mainTarget_.depthTex);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kDepthStencilFormat), width, height, 0, kDepthStencil, kUnsignedInt248, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kNearest));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kNearest));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kClampToEdge));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kClampToEdge));
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDepthStencilAttachment, gl::TEXTURE_2D, mainTarget_.depthTex, 0);

        // Normal texture (RG16F for world-space normals)
        gl::GenTextures(1, &mainTarget_.normalTex);
        gl::BindTexture(gl::TEXTURE_2D, mainTarget_.normalTex);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kRG16F), width, height, 0, gl::RG, gl::HALF_FLOAT, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLinear));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLinear));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kClampToEdge));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kClampToEdge));
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT1, gl::TEXTURE_2D, mainTarget_.normalTex, 0);

        // Set draw buffers for GBuffer
        const gl::GLenum drawBuffers[] = {gl::COLOR_ATTACHMENT0, gl::COLOR_ATTACHMENT1};
        gl::DrawBuffers(2, drawBuffers);

        if (gl::CheckFramebufferStatus(gl::FRAMEBUFFER) != gl::FRAMEBUFFER_COMPLETE) {
            falcon::log::warn("shaders", "main GBuffer framebuffer incomplete");
        }

        mainTarget_.valid = true;
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    }

    // Create fullscreen quad VAO if needed
    if (quadVao_ == 0) {
        gl::GenVertexArrays(1, &quadVao_);
        gl::GenBuffers(1, &quadVbo_);
        gl::BindVertexArray(quadVao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, quadVbo_);
        const float quadVertices[] = {
            -1.0f, -1.0f, 0.0f, 0.0f,
             1.0f, -1.0f, 1.0f, 0.0f,
            -1.0f,  1.0f, 0.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 1.0f,
             1.0f, -1.0f, 1.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 1.0f,
        };
        gl::BufferData(gl::ARRAY_BUFFER, sizeof(quadVertices), quadVertices, gl::STATIC_DRAW);
        gl::EnableVertexAttribArray(0);
        gl::VertexAttribPointer(0, 2, gl::FLOAT, 0, 4 * sizeof(float), nullptr);
        gl::EnableVertexAttribArray(1);
        gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, 4 * sizeof(float), reinterpret_cast<const void*>(2 * sizeof(float)));
        gl::BindVertexArray(0);
    }
}

void ShaderPipeline::ensureFinishTarget(int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (finishFbo_ != 0 && finishTexture_ != 0 && finishWidth_ == width && finishHeight_ == height) return;
    if (finishFbo_ != 0) {
        gl::DeleteFramebuffers(1, &finishFbo_);
        finishFbo_ = 0;
    }
    if (finishTexture_ != 0) {
        gl::DeleteTextures(1, &finishTexture_);
        finishTexture_ = 0;
    }
    finishWidth_ = width;
    finishHeight_ = height;
    gl::GenTextures(1, &finishTexture_);
    gl::BindTexture(gl::TEXTURE_2D, finishTexture_);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kRGBA8), width, height, 0, kRGBA, kUNSIGNED_BYTE, nullptr);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLinear));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLinear));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kClampToEdge));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kClampToEdge));
    gl::GenFramebuffers(1, &finishFbo_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, finishFbo_);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kCOLOR_ATTACHMENT0, gl::TEXTURE_2D, finishTexture_, 0);
    const gl::GLenum drawBuffer = kCOLOR_ATTACHMENT0;
    gl::DrawBuffers(1, &drawBuffer);
    if (gl::CheckFramebufferStatus(gl::FRAMEBUFFER) != kFRAMEBUFFER_COMPLETE) {
        falcon::log::warn("shaders", "finish target framebuffer incomplete");
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
        gl::DeleteFramebuffers(1, &finishFbo_);
        gl::DeleteTextures(1, &finishTexture_);
        finishFbo_ = 0;
        finishTexture_ = 0;
        finishWidth_ = 0;
        finishHeight_ = 0;
        return;
    }
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
}

ShaderPipeline::RenderTarget& ShaderPipeline::getOrCreateTarget(const std::string& name, int width, int height) {
    auto it = namedTargets_.find(name);
    if (it != namedTargets_.end()) {
        RenderTarget& target = it->second;
        if (target.fbo == 0 || target.width != width || target.height != height) {
            if (target.fbo != 0) gl::DeleteFramebuffers(1, &target.fbo);
            if (target.colorTex != 0) gl::DeleteTextures(1, &target.colorTex);
            if (target.depthTex != 0) gl::DeleteTextures(1, &target.depthTex);
            if (target.normalTex != 0) gl::DeleteTextures(1, &target.normalTex);
            target = {};
        } else {
            return target;
        }
    }

    RenderTarget& target = namedTargets_[name];
    target.width = width > 0 ? width : width_;
    target.height = height > 0 ? height : height_;
    if (target.width <= 0) target.width = width_;
    if (target.height <= 0) target.height = height_;

    gl::GenFramebuffers(1, &target.fbo);
    gl::BindFramebuffer(gl::FRAMEBUFFER, target.fbo);

    // Color texture
    gl::GenTextures(1, &target.colorTex);
    gl::BindTexture(gl::TEXTURE_2D, target.colorTex);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), target.width, target.height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kLinear));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kLinear));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kClampToEdge));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kClampToEdge));
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, target.colorTex, 0);

    // Depth texture
    gl::GenTextures(1, &target.depthTex);
    gl::BindTexture(gl::TEXTURE_2D, target.depthTex);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kDepthStencilFormat), target.width, target.height, 0, kDepthStencil, kUnsignedInt248, nullptr);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(kNearest));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(kNearest));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(kClampToEdge));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(kClampToEdge));
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDepthStencilAttachment, gl::TEXTURE_2D, target.depthTex, 0);

    if (gl::CheckFramebufferStatus(gl::FRAMEBUFFER) != gl::FRAMEBUFFER_COMPLETE) {
        falcon::log::warn("shaders", "target '%s' framebuffer incomplete", name.c_str());
    }

    target.valid = true;
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    return target;
}

void ShaderPipeline::drawFullscreenQuad() {
    gl::BindVertexArray(quadVao_);
    gl::DrawArrays(gl::TRIANGLES, 0, 6);
    gl::BindVertexArray(0);
}

void ShaderPipeline::beginScene(int width, int height) {
    width_ = width;
    height_ = height;

    if (iris_.active()) {
        iris_.beginScene(width, height);
        return;
    }
    if (passes_.empty()) return;

    // The world is always drawn into the main target, whether the pack is native or Iris. The pack's passes
    // then run over that picture in finishScene (a pack pass is a full-screen effect, not a geometry pass).
    ensureTargets(width, height);
    gl::BindFramebuffer(gl::FRAMEBUFFER, mainTarget_.fbo);
    gl::Viewport(0, 0, width, height);
    gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthMask(gl::TRUE_);
}

void ShaderPipeline::finishScene(int width, int height, float timeSeconds) {
    if (iris_.active()) {
        iris_.finishScene(width, height, irisFrame_);
        return;
    }
    if (passes_.empty()) return;

    if (!isIris_) {
        // Falcon native: single pass, draw to window
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
        gl::Viewport(0, 0, width, height);
        gl::Disable(gl::DEPTH_TEST);
        gl::Disable(gl::CULL_FACE);
        gl::Disable(gl::BLEND);
        gl::Disable(gl::SCISSOR_TEST);

        const Pass& pass = passes_[0];
        gl::UseProgram(pass.program);
        if (pass.sceneLoc >= 0) gl::Uniform1i(pass.sceneLoc, 0);
        if (pass.resolutionLoc >= 0) gl::Uniform2f(pass.resolutionLoc, static_cast<float>(width), static_cast<float>(height));
        if (pass.timeLoc >= 0) gl::Uniform1f(pass.timeLoc, timeSeconds);

        gl::ActiveTexture(gl::TEXTURE0);
        gl::BindTexture(gl::TEXTURE_2D, mainTarget_.colorTex);
        drawFullscreenQuad();

        gl::BindVertexArray(0);
        gl::UseProgram(0);
        return;
    }

    // Iris multi-pass rendering: the world is already in mainTarget_. Run the pack's passes in order as
    // full-screen effects, ping-ponging between two off-screen targets, and draw the last one to the window.
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);

    gl::GLuint sceneTex = mainTarget_.colorTex;
    for (std::size_t i = 0; i < passes_.size(); ++i) {
        const Pass& pass = passes_[i];
        const bool isLastPass = (i + 1 == passes_.size());

        gl::GLuint destTex = 0;
        if (isLastPass) {
            gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
            gl::Viewport(0, 0, width, height);
        } else {
            RenderTarget& target = getOrCreateTarget(i % 2 == 0 ? "ping0" : "ping1", width, height);
            gl::BindFramebuffer(gl::FRAMEBUFFER, target.fbo);
            gl::Viewport(0, 0, width, height);
            gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            gl::Clear(gl::COLOR_BUFFER_BIT);
            destTex = target.colorTex;
        }

        gl::UseProgram(pass.program);

        // Set common uniforms
        if (pass.resolutionLoc >= 0) gl::Uniform2f(pass.resolutionLoc, static_cast<float>(width), static_cast<float>(height));
        if (pass.timeLoc >= 0) gl::Uniform1f(pass.timeLoc, timeSeconds);

        // Bind input textures. The picture being processed is `sceneTex` (the world on the first pass, the
        // previous pass's output after that); the normals and depth are the world's, unchanged.
        int texUnit = 0;
        const auto bindTex = [&](gl::GLint location, gl::GLuint texture) {
            if (location < 0) return;
            gl::Uniform1i(location, texUnit);
            gl::ActiveTexture(gl::TEXTURE0 + texUnit);
            gl::BindTexture(gl::TEXTURE_2D, texture);
            ++texUnit;
        };
        bindTex(pass.sceneLoc, sceneTex);
        for (const std::string name : {"uColor", "uNormal", "uDepth"}) {
            const auto it = pass.inputLocs.find(name);
            if (it == pass.inputLocs.end()) continue;
            const gl::GLuint texture = name == "uNormal" ? mainTarget_.normalTex : name == "uDepth" ? mainTarget_.depthTex : sceneTex;
            bindTex(it->second, texture);
        }

        // Additional named target inputs (a pack that writes and reads its own buffers).
        for (const std::string& inputName : pass.inputNames) {
            if (inputName == "color" || inputName == "depth" || inputName == "normal") continue;  // bound above
            const auto it = namedTargets_.find(inputName);
            if (it == namedTargets_.end() || !it->second.valid) continue;
            const auto locIt = pass.inputLocs.find("u" + inputName);
            if (locIt != pass.inputLocs.end()) bindTex(locIt->second, it->second.colorTex);
        }

        drawFullscreenQuad();
        if (!isLastPass) sceneTex = destTex;
    }

    gl::BindVertexArray(0);
    gl::UseProgram(0);
}

gl::GLuint ShaderPipeline::finishSceneToTexture(int width, int height, float timeSeconds) {
    if (!active() || width <= 0 || height <= 0) return 0;
    if (iris_.active()) return iris_.finishSceneToTexture(width, height, irisFrame_);
    if (passes_.empty()) return 0;

    ensureTargets(width, height);
    ensureFinishTarget(width, height);
    if (finishFbo_ == 0) return 0;

    if (!isIris_) {
        // Falcon native: the single pass draws into the off-screen picture instead of the window.
        gl::BindFramebuffer(gl::FRAMEBUFFER, finishFbo_);
        gl::Viewport(0, 0, width, height);
        gl::Disable(gl::DEPTH_TEST);
        gl::Disable(gl::CULL_FACE);
        gl::Disable(gl::BLEND);
        gl::Disable(gl::SCISSOR_TEST);

        const Pass& pass = passes_[0];
        gl::UseProgram(pass.program);
        if (pass.sceneLoc >= 0) gl::Uniform1i(pass.sceneLoc, 0);
        if (pass.resolutionLoc >= 0) gl::Uniform2f(pass.resolutionLoc, static_cast<float>(width), static_cast<float>(height));
        if (pass.timeLoc >= 0) gl::Uniform1f(pass.timeLoc, timeSeconds);

        gl::ActiveTexture(gl::TEXTURE0);
        gl::BindTexture(gl::TEXTURE_2D, mainTarget_.colorTex);
        drawFullscreenQuad();

        gl::BindVertexArray(0);
        gl::UseProgram(0);
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
        return finishTexture_;
    }

    // Iris multi-pass fallback (kept in step with finishScene): the last pass draws into the
    // off-screen picture instead of the window.
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);

    gl::GLuint sceneTex = mainTarget_.colorTex;
    for (std::size_t i = 0; i < passes_.size(); ++i) {
        const Pass& pass = passes_[i];
        const bool isLastPass = (i + 1 == passes_.size());

        gl::GLuint destTex = 0;
        if (isLastPass) {
            gl::BindFramebuffer(gl::FRAMEBUFFER, finishFbo_);
            gl::Viewport(0, 0, width, height);
        } else {
            RenderTarget& target = getOrCreateTarget(i % 2 == 0 ? "ping0" : "ping1", width, height);
            gl::BindFramebuffer(gl::FRAMEBUFFER, target.fbo);
            gl::Viewport(0, 0, width, height);
            gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            gl::Clear(gl::COLOR_BUFFER_BIT);
            destTex = target.colorTex;
        }

        gl::UseProgram(pass.program);

        if (pass.resolutionLoc >= 0) gl::Uniform2f(pass.resolutionLoc, static_cast<float>(width), static_cast<float>(height));
        if (pass.timeLoc >= 0) gl::Uniform1f(pass.timeLoc, timeSeconds);

        int texUnit = 0;
        const auto bindTex = [&](gl::GLint location, gl::GLuint texture) {
            if (location < 0) return;
            gl::Uniform1i(location, texUnit);
            gl::ActiveTexture(gl::TEXTURE0 + texUnit);
            gl::BindTexture(gl::TEXTURE_2D, texture);
            ++texUnit;
        };
        bindTex(pass.sceneLoc, sceneTex);
        for (const std::string name : {"uColor", "uNormal", "uDepth"}) {
            const auto it = pass.inputLocs.find(name);
            if (it == pass.inputLocs.end()) continue;
            const gl::GLuint texture = name == "uNormal" ? mainTarget_.normalTex : name == "uDepth" ? mainTarget_.depthTex : sceneTex;
            bindTex(it->second, texture);
        }

        for (const std::string& inputName : pass.inputNames) {
            if (inputName == "color" || inputName == "depth" || inputName == "normal") continue;
            const auto it = namedTargets_.find(inputName);
            if (it == namedTargets_.end() || !it->second.valid) continue;
            const auto locIt = pass.inputLocs.find("u" + inputName);
            if (locIt != pass.inputLocs.end()) bindTex(locIt->second, it->second.colorTex);
        }

        drawFullscreenQuad();
        if (!isLastPass) sceneTex = destTex;
    }

    gl::BindVertexArray(0);
    gl::UseProgram(0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    return finishTexture_;
}

}  // namespace falcon
