#pragma once

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/shaderpacks/shader_packs.hpp"

#include <optional>
#include <string>
#include <vector>
#include <unordered_map>

namespace falcon {

// The world's picture through a shader pack: supports both Falcon native (single pass) and
// Iris/OptiFine (multi-pass with GBuffer) shader packs.
//
// Falcon native: one full-screen pass with uScene, uResolution, uTime
// Iris: multi-pass pipeline with GBuffer (color, normal, depth, etc.) and composite passes
//
// The Vulkan renderer compiles only its own ahead-of-time shaders, so there the pipeline
// stays off (active() false) and the frame is drawn as usual.
class ShaderPipeline {
public:
    ShaderPipeline() = default;
    ~ShaderPipeline();
    ShaderPipeline(const ShaderPipeline&) = delete;
    ShaderPipeline& operator=(const ShaderPipeline&) = delete;

    // Compiles a Falcon native pack's fragment shader (single pass).
    void setShader(const std::optional<std::string>& fragmentSource, const std::string& name);
    // Loads an Iris/OptiFine pack: its screen-space programs run over the frame the game drew, on
    // the pack's own colortex, depth and shadow buffers. False, with `error`, when no program of
    // the pack could be built. A program that fails is left out and named in `error`.
    bool setIrisPrograms(const std::vector<IrisProgram>& programs, const std::string& name, std::string& error);
    void setIrisTextures(const std::vector<IrisTexture>& textures) { iris_.setCustomTextures(textures); }
    // The pack's shaders.properties as readIrisProperties reads it: its geometry switches (sun,
    // clouds, ...), the const values its programs read, and the sizes it asks its buffers to be.
    void setIrisProperties(const IrisProperties& properties) { iris_.setProperties(properties); }
    // The pack's own computed uniforms (shaders.properties' variable./uniform. lines).
    void setIrisComputedValues(const std::vector<IrisComputedValue>& values) { iris_.setComputedValues(values); }
    // The camera and the time the pack's uniforms are given for the frame being drawn.
    void setIrisFrame(const IrisFrame& frame) { irisFrame_ = frame; iris_.setFrame(frame); }
    // The pack's programs, for the world renderer to draw the chunks through.
    [[nodiscard]] IrisPipeline* iris() { return &iris_; }
    void clear();

    [[nodiscard]] bool active() const { return !passes_.empty() || iris_.active(); }
    [[nodiscard]] bool isIris() const { return iris_.active(); }
    [[nodiscard]] const std::string& error() const { return error_; }
    [[nodiscard]] const std::string& packName() const { return packName_; }

    // Makes the off-screen target the place the frame is drawn (and clears it).
    void beginScene(int width, int height);
    // Draws all passes through the pipeline onto the window.
    void finishScene(int width, int height, float timeSeconds);
    // Like finishScene, but draws the pack's final picture into an RGBA8 texture of width x height
    // owned by the pipeline instead of the window (for an upscaler to sample). The returned texture
    // stays valid until the next beginScene/finishScene/finishSceneToTexture/clear; 0 when inactive.
    [[nodiscard]] gl::GLuint finishSceneToTexture(int width, int height, float timeSeconds);

private:
    struct Pass {
        std::string name;
        gl::GLuint program = 0;
        gl::GLuint vao = 0;
        gl::GLuint vertShader = 0;
        gl::GLuint fragShader = 0;
        std::vector<std::string> targetNames;  // names of output targets this pass writes
        std::vector<std::string> inputNames;   // names of input textures this pass reads
        int width = 0;              // 0 = full screen
        int height = 0;
        bool clearColor = false;
        bool clearDepth = false;
        gl::GLint sceneLoc = -1;
        gl::GLint resolutionLoc = -1;
        gl::GLint timeLoc = -1;
        // Uniform locations for GBuffer textures
        std::unordered_map<std::string, gl::GLint> inputLocs;
    };

    struct RenderTarget {
        gl::GLuint fbo = 0;
        gl::GLuint colorTex = 0;
        gl::GLuint depthTex = 0;
        gl::GLuint normalTex = 0;
        int width = 0;
        int height = 0;
        bool valid = false;
    };

    void destroyAll();
    void destroyPass(Pass& pass);
    bool compilePass(Pass& pass, const std::string& vertSource, const std::string& fragSource, std::string& error);
    void ensureTargets(int width, int height);
    void ensureFinishTarget(int width, int height);
    RenderTarget& getOrCreateTarget(const std::string& name, int width, int height);
    void drawFullscreenQuad();

    std::vector<Pass> passes_;
    IrisPipeline iris_;
    IrisFrame irisFrame_;
    bool isIris_ = false;
    std::string error_;
    std::string packName_;

    // Main screen-sized target (the final output)
    RenderTarget mainTarget_;

    // Off-screen final picture for finishSceneToTexture (pack output at the internal render size).
    gl::GLuint finishFbo_ = 0;
    gl::GLuint finishTexture_ = 0;
    int finishWidth_ = 0;
    int finishHeight_ = 0;

    // GBuffer targets (created as needed)
    std::unordered_map<std::string, RenderTarget> namedTargets_;

    // Fullscreen quad VAO
    gl::GLuint quadVao_ = 0;
    gl::GLuint quadVbo_ = 0;

    int width_ = 0;
    int height_ = 0;
};

}  // namespace falcon
