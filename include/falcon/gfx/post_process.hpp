#pragma once

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/post_process_config.hpp"
#include "falcon/gfx/shader.hpp"

#include <string>

namespace falcon {

// Falcon's own render-scaling, temporal-upscale and frame-generation pipeline, drawn through the
// OpenGL call table (falcon/gfx/gl.hpp). It only turns on where the renderer can compile shaders
// while the game runs and draw into off-screen targets (the OpenGL renderers); elsewhere
// beginFrame() returns false and the caller draws the world and HUD directly, as before.
//
// This is NOT NVIDIA DLSS. "DLSS 5 (Experimental)" is Falcon's own approximation built from
// ordinary GLSL passes: an upscale with temporal accumulation against a camera-delta reprojected
// history (with sub-pixel jitter compensation, depth-aware disocclusion rejection and a 3x3
// neighbourhood clamp), followed by RCAS-style sharpening, plus generated in-between frames
// interpolated from the previous and current full-resolution world frames. It does not read or
// write NVIDIA's SDK, drivers or motion vectors. Expect ghosting on fast motion and disocclusions;
// generated frames are visual approximations only and never carry the HUD or menus.
//
// Typical integration (world then HUD, one real frame; optional generated frames):
//
//   const PostProcessSettings pp = resolvePostProcessSettings(...);
//   // native world path: sub-pixel jitter before drawing the world (NDC clip offset), and
//   //   session->setProjectionJitter(2 * jx / fbW, 2 * jy / fbH); pipeline.setJitter(jx, jy);
//   // pack path (no camera jitter): session->setProjectionJitter(0, 0); pipeline.setJitter(0, 0);
//   // output size = window framebuffer size (or the --record target size)
//   if (pipeline.beginFrame(fbW, fbH, pp)) {
//       pipeline.bindSceneTarget();                        // scene FBO at internal size (RGBA8 + depth24stencil8)
//       gl::ClearColor(...); gl::Clear(COLOR | DEPTH);
//       session->renderWorld(pipeline.internalWidth(), pipeline.internalHeight());
//       // shader packs that already produce a full picture instead call
//       //   pipeline.upscaleSourceToOutput(sourceTexture, sourceW, sourceH, targetFbo)
//       pipeline.resolveWorldToOutput(0);                  // upscale + sharpen world -> window, captured for frame gen
//       const int generated = pipeline.takeGeneratedFrameCount();
//       for (int i = 0; i < generated; ++i) {
//           if (!pipeline.renderGeneratedFrame(0, generatedFrameAlpha(i, generated))) break;
//           drawHud();                                     // HUD/menus drawn over the generated world frame too
//           window.swapBuffers();                          // the generated in-between frame
//       }
//       if (generated > 0) pipeline.presentCapturedFrame(0);  // put the real world frame back
//       session->noteGeneratedFrames(generated);
//       drawHud();                                         // real world frame + HUD at native fbW x fbH
//       window.swapBuffers();
//   } else {
//       // unchanged path: render world + HUD at full resolution
//   }
//
// The pipeline never throws to the caller: a failed backend check, shader or framebuffer leaves
// active() false and error() explaining why; active frames are always rendered at the scene's
// internal size, so the world renderer must be told internalWidth() x internalHeight(),
// while the HUD, menus, vignette and screenshots stay at the native output size.
class PostProcessPipeline {
public:
    PostProcessPipeline();
    ~PostProcessPipeline();

    PostProcessPipeline(const PostProcessPipeline&) = delete;
    PostProcessPipeline& operator=(const PostProcessPipeline&) = delete;

    // ---- configuration and lifetime ------------------------------------------------

    // Settings used by the size-only beginFrame overload.
    void setSettings(const PostProcessSettings& settings) { settings_ = settings; }

    // Starts a frame. Returns true when post-processing runs this frame: the scene target and the
    // full-size intermediates are ready. Returns false (and active() is false) when the settings ask
    // for nothing (render straight to the output as before) or when the pipeline cannot run here;
    // error() then says why. Sizes are clamped to at least 1.
    bool beginFrame(int outputWidth, int outputHeight, int internalWidth, int internalHeight, const PostProcessSettings& settings);
    // The common overload: the internal size follows the upscaling preset in `settings`.
    bool beginFrame(int outputWidth, int outputHeight, const PostProcessSettings& settings);
    // Explicit sizes with the settings last given to setSettings() (if they are all off, a smaller
    // internal size still turns upscaling on at the default sharpness).
    bool beginFrame(int outputWidth, int outputHeight, int internalWidth, int internalHeight);

    [[nodiscard]] bool active() const { return active_; }
    // Whether this renderer can run the pipeline at all (off-screen targets + runtime GLSL).
    [[nodiscard]] bool available() const;
    // Why the last beginFrame returned false (empty when settings simply asked for nothing).
    [[nodiscard]] const std::string& error() const { return error_; }
    [[nodiscard]] const PostProcessSettings& settings() const { return settings_; }
    [[nodiscard]] int outputWidth() const { return outW_; }
    [[nodiscard]] int outputHeight() const { return outH_; }
    [[nodiscard]] int internalWidth() const { return internalW_; }
    [[nodiscard]] int internalHeight() const { return internalH_; }

    // ---- scene target (internal resolution) ----------------------------------------

    // The off-screen scene framebuffer (RGBA8 colour + depth24stencil8) the world is drawn into.
    [[nodiscard]] gl::GLuint sceneFramebuffer() const { return scene_.fbo; }
    [[nodiscard]] gl::GLuint sceneColorTexture() const { return scene_.color; }
    [[nodiscard]] gl::GLuint sceneDepthTexture() const { return scene_.depth; }

    // Makes the internal scene target current and sets the viewport to internalWidth() x
    // internalHeight(). It does not clear; the caller clears colour and depth as usual.
    void bindSceneTarget();

    // ---- world -> output -----------------------------------------------------------

    // Upscales the internal scene colour into `targetFbo` (0 = the window's back buffer) at the
    // output size: Catmull-Rom-style 3x3 upscale (with temporal accumulation when enabled) then
    // RCAS-style contrast-adaptive sharpening. With frame generation on, the full-resolution world
    // frame is also stored in the frame history for renderGeneratedFrame()/presentCapturedFrame().
    // When nothing needs upscaling (frame generation alone at native size) the world picture is
    // copied straight through, and sharpening is skipped when the sharpness is 0.
    // The scene depth is kept in an internal depth history (double-buffered) for the temporal
    // upscale's disocclusion test and for depth-aware frame generation.
    void resolveWorldToOutput(gl::GLuint targetFbo = 0);

    // For shader packs and other callers with an existing picture: upscales `sourceTexture`
    // (sourceWidth x sourceHeight) into `targetFbo` with the same filter and sharpening, and
    // captures the result for frame generation. The caller keeps ownership of the texture.
    // There is no scene depth on this path, so the temporal upscale has no depth test and frame
    // generation uses depth only when setDepthTextures() was given both textures.
    void upscaleSourceToOutput(gl::GLuint sourceTexture, int sourceWidth, int sourceHeight, gl::GLuint targetFbo = 0);

    // Copies a full-resolution world frame texture into the current frame history (for callers that
    // rendered at output resolution themselves). The texture must not be attached to the
    // framebuffer currently bound for drawing; the pipeline binds its own target.
    void captureFrame(gl::GLuint outputTexture);

    // Draws the last captured full-resolution world frame into `targetFbo` (0 = window), e.g. to put
    // the real frame back after a generated frame was swapped onto the window, before the HUD.
    void presentCapturedFrame(gl::GLuint targetFbo = 0);

    // ---- frame generation ----------------------------------------------------------

    [[nodiscard]] bool frameGenerationActive() const { return active_ && settings_.frameGeneration; }
    // Whether a previous full-resolution frame exists to interpolate against.
    [[nodiscard]] bool generatedFrameReady() const { return active_ && settings_.frameGeneration && currentCaptured_ && prevFrameValid_; }

    // Draws an in-between frame generated from the previous and the current captured frame into
    // `targetFbo` (0 = window). `alpha` is clamped to [0, 1]: 0 = previous frame, 1 = current
    // frame; 0.5 is the natural midpoint. When camera matrices were given the previous frame is
    // reprojected with the camera delta (including the per-frame sub-pixel jitter correction);
    // otherwise a small optical-flow-like estimate of local motion is used. With depth available
    // (the internal scene depth history on the native path, or setDepthTextures() as an override)
    // the blend backs off where the depths disagree (disocclusion). Returns false when there is not
    // yet enough history (first frame after start or resize), and draws nothing then.
    bool renderGeneratedFrame(gl::GLuint targetFbo = 0, float alpha = 0.5f);

    // How many generated frames this rendered frame should show: advances the fractional schedule
    // for the configured multiplier (credit += M - 1, emit floor(credit), keep the remainder; at
    // most 11). Returns 0 when there is nothing to generate yet (generatedFrameReady() false), so
    // call it once per frame after resolveWorldToOutput()/upscaleSourceToOutput(), before the
    // generated-frame loop. The credit resets on history invalidation, size changes, frame
    // generation toggling and multiplier changes.
    int takeGeneratedFrameCount();

    // Advances the frame history so the captured frame becomes the previous one. beginFrame() does
    // this automatically at the start of the next frame; calling it explicitly marks the swap done
    // so the next beginFrame() does not advance twice.
    void swapHistory();

    // Optional camera data for reprojection. `previousViewProj` and `currentViewProj` are
    // column-major 4x4 (unjittered) view-projection matrices of the previous and the current world
    // frame. Both the full clip-space delta (composeReprojectionMatrix(), used for depth-aware
    // reprojection so view translation/parallax and the walking bob land correctly) and the 2D UV
    // homography fallback (composeHistoryTransform(), used when no depth is available) are derived
    // from them. Calling this replaces any explicit history transform override.
    void setCameraMatrices(const float* previousViewProj16, const float* currentViewProj16);
    void clearCameraMatrices() { hasCamera_ = false; }

    // The perspective projection's depth terms for linearising the depth textures in the
    // disocclusion tests: `clipA`/`clipB` are m[10]/m[14] of the unjittered projection the depth
    // was rendered with (view depth = clipB / ((2 * windowDepth - 1) + clipA)). Defaults to the
    // near 0.05 / far 512 range; callers should set the range they actually use. Call this once
    // per frame after beginFrame(); the previous frame's values are kept for linearising the
    // previous depth texture, so a near/far change between frames is handled correctly.
    void setDepthProjection(float clipA, float clipB);

    // Optional sub-pixel jitter (in output pixels) the caller applied to the projection of the
    // current frame. History sampling subtracts the jitter difference, which is what makes the
    // experimental DLSS 5 path jitter-aware (the accumulation shader re-aligns the history).
    void setJitter(float jitterX, float jitterY);

    // Optional depth history override for frame generation: depth textures of the previous and
    // the current frame (sampleable, .r depth). The native scene path supplies its own depth
    // history automatically (resolveWorldToOutput copies the scene depth); this override takes
    // priority when both handles are non-zero (e.g. for callers using captureFrame()). When
    // neither is available, colour and reprojection guide the blend alone. The pipeline does not
    // own or free these textures.
    void setDepthTextures(gl::GLuint previousDepthTexture, gl::GLuint currentDepthTexture);

    // Explicit history transform override (column-major 4x4 holding a 3x3 UV homography in the top
    // three columns, as produced by composeHistoryTransform()); replaces setCameraMatrices() and
    // disables depth-aware reprojection (the homography carries no depth information).
    void setHistoryTransform(const float* matrix4x4ColumnMajor);
    void clearHistoryTransform() { hasHistoryTransform_ = false; }

    // Drops the temporal/frame-generation history without freeing GL objects (e.g. when the world
    // is left for the menus or the pipeline is bypassed for a while), so the next generated frame
    // never blends a picture from before the gap.
    void discardHistory();

    // Frees every GL object and shader. Call on context loss or switches; safe to call any time.
    // The next beginFrame() builds everything again.
    void reset();

    // GL state left after resolveWorldToOutput / upscaleSourceToOutput / captureFrame /
    // presentCapturedFrame / renderGeneratedFrame: the target framebuffer is bound, viewport is
    // (0, 0, outputWidth(), outputHeight()), program 0, VAO 0, GL_TEXTURE0 active with units 0..3
    // unbound, DEPTH_TEST / CULL_FACE / BLEND / SCISSOR_TEST disabled, depth mask unchanged.
    // bindSceneTarget() binds the scene FBO with DEPTH_TEST on, blending off, depth mask on and the
    // viewport at the internal size.

private:
    struct Target {
        gl::GLuint fbo = 0;
        gl::GLuint color = 0;
        gl::GLuint depth = 0;
        int width = 0;
        int height = 0;
        bool hasDepth = false;
    };

    // Uniform locations, looked up once when the shaders compile (no glGetUniformLocation per
    // frame; the 12x generated-frame path runs many draws per second).
    struct UpscaleUniforms {
        gl::GLint source = -1, sourceSize = -1, history = -1, historyValid = -1, historyBlend = -1, historyTransform = -1;
        gl::GLint prevDepth = -1, curDepth = -1, depthValid = -1;
        gl::GLint reprojection = -1, jitter = -1, depthLinear = -1, reprojectionValid = -1;
    };
    struct RcasUniforms {
        gl::GLint source = -1, targetSize = -1, sharpness = -1;
    };
    struct CopyUniforms {
        gl::GLint source = -1;
    };
    struct FrameGenUniforms {
        gl::GLint cur = -1, prev = -1, prevDepth = -1, curDepth = -1, depthValid = -1, alpha = -1, useReproj = -1, historyTransform = -1, frameSize = -1;
        gl::GLint reprojection = -1, jitter = -1, depthLinear = -1, reprojectionValid = -1;
    };

    bool ensureShaders();
    bool ensureTarget(Target& target, int width, int height, bool withDepth);
    void destroyTarget(Target& target);
    void fail(const char* why);
    void drawFullscreen();
    // Copies a texture to `targetFbo` with a fullscreen quad (no filter). Leaves the state
    // contract (target bound, viewport output size, program 0, units 0..3 unbound, textures off).
    void copyTextureTo(gl::GLuint texture, gl::GLuint targetFbo, int targetWidth, int targetHeight);
    // Copies the scene depth into the internal depth-history ring after the upscale pass. Leaves
    // `targetFbo` bound at the output viewport.
    void storeSceneDepth(gl::GLuint targetFbo);
    // Draws the world picture (Catmull-Rom upscale when `upscale`, temporal accumulation when
    // `temporal`, RCAS when `sharpen`) into `targetFbo`, and when `capture` also stores the
    // full-resolution frame in frames_[frameWrite_] and presents it to `targetFbo`.
    bool runWorldPass(gl::GLuint sourceTexture, int sourceWidth, int sourceHeight, gl::GLuint targetFbo, int targetWidth, int targetHeight, bool upscale,
                      bool temporal, bool sharpen, bool capture, gl::GLuint prevDepthTex, gl::GLuint curDepthTex);
    void bindProgram(const ShaderProgram& program) const;

    // GL objects
    gl::GLuint vao_ = 0;
    ShaderProgram upscaleProg_;
    ShaderProgram rcasProg_;
    ShaderProgram copyProg_;
    ShaderProgram frameGenProg_;
    UpscaleUniforms upscaleU_;
    RcasUniforms rcasU_;
    CopyUniforms copyU_;
    FrameGenUniforms frameGenU_;
    bool shadersReady_ = false;
    bool shaderFailed_ = false;

    Target scene_;           // internal resolution, RGBA8 + depth24stencil8
    Target resolved_;        // full resolution, non-temporal upscale target
    Target accum_[2];        // full resolution ping-pong for temporal accumulation
    Target frames_[2];       // full resolution ping-pong of world frames for frame generation
    Target depthHist_[2];    // internal resolution ping-pong of scene depth for disocclusion tests

    // configuration / per-frame state
    PostProcessSettings settings_;
    bool active_ = false;
    std::string error_;
    int outW_ = 0, outH_ = 0, internalW_ = 0, internalH_ = 0;
    int prevOutW_ = 0, prevOutH_ = 0, prevInternalW_ = 0, prevInternalH_ = 0;
    bool sized_ = false;

    // temporal accumulation (DLSS 5)
    int accumWrite_ = 0;
    bool accumValid_ = false;

    // frame generation history
    int frameWrite_ = 0;
    int frameCount_ = 0;          // consecutive frames captured at this size, capped at 2
    bool prevFrameValid_ = false; // frames_[frameWrite_ ^ 1] holds the previous frame this cycle
    bool currentCaptured_ = false;
    bool lastFrameCaptured_ = false;
    bool swappedThisFrame_ = false;
    bool prevWantsFrameGen_ = false;
    bool prevWantsTemporal_ = false;
    float genCredit_ = 0.0f;      // fractional generated-frame schedule remainder
    float prevMultiplier_ = kDefaultFrameGenerationMultiplier;  // last resolved multiplier (change resets credit)
    float frameJitter_[2][2] = {{0.0f, 0.0f}, {0.0f, 0.0f}};   // sub-pixel jitter of frames_[i] (output pixels)

    // reprojection / jitter
    bool hasCamera_ = false;
    bool hasHistoryTransform_ = false;
    float historyTransform_[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float reprojection_[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float depthClipA_ = -1.0001953f;   // current frame's projection m[10]/m[14], near 0.05/far 512 fallback
    float depthClipB_ = -0.10000977f;
    float prevDepthClipA_ = -1.0001953f;  // previous frame's (the depth-history frame's) m[10]/m[14]
    float prevDepthClipB_ = -0.10000977f;
    bool jitterSet_ = false;
    float jitterX_ = 0.0f, jitterY_ = 0.0f;
    float prevJitterX_ = 0.0f, prevJitterY_ = 0.0f;

    // internal scene depth history (depthHist_ ring): depthHist_[depthWrite_ ^ 1] is the previous
    // frame's depth when depthCount_ >= 1; the most recent copy is depthHist_[depthWrite_ ^ 1]
    // after depthWrite_ flips (and depthCount_ reaches 2 for frame generation to use both).
    int depthWrite_ = 0;
    int depthCount_ = 0;

    // optional depth history override for frame generation
    gl::GLuint prevDepthTex_ = 0;
    gl::GLuint curDepthTex_ = 0;
};

// Builds the column-major 4x4 history transform for composeHistoryTransform() / the shaders from
// the previous and current column-major view-projection matrices. It is the UV-space homography a
// pixel of the current frame maps through into the previous frame under the camera delta
// (prevViewProj * inverse(curViewProj), projected in 2D at an assumed mid depth). This is a
// rotation/camera-delta approximation: translation parallax and depth changes are not modelled, so
// moving near geometry can ghost. Returns false (leaving the output untouched) if the current
// matrix is not invertible.
[[nodiscard]] bool composeHistoryTransform(const float* previousViewProj16, const float* currentViewProj16, float* outMatrix4x4ColumnMajor);

}  // namespace falcon
