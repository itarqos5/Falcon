#include "falcon/gfx/post_process.hpp"

#include "falcon/gfx/gfx_backend.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <string>
#include <utility>

namespace falcon {
namespace {

// GL 3.x depth/stencil constants (gl.hpp only names what the classic paths needed).
constexpr gl::GLenum kDepthStencilFormat = 0x88F0;       // GL_DEPTH24_STENCIL8
constexpr gl::GLenum kDepthStencil = 0x84F9;             // GL_DEPTH_STENCIL
constexpr gl::GLenum kUnsignedInt248 = 0x84FA;           // GL_UNSIGNED_INT_24_8
constexpr gl::GLenum kDepthStencilAttachment = 0x821A;   // GL_DEPTH_STENCIL_ATTACHMENT
constexpr gl::GLenum kTexture2 = 0x84C2;                 // GL_TEXTURE2 (gl.hpp only names TEXTURE0/TEXTURE1)
constexpr gl::GLenum kTexture3 = 0x84C3;                 // GL_TEXTURE3
constexpr gl::GLenum kReadFramebuffer = 0x8CA8;          // GL_READ_FRAMEBUFFER
constexpr gl::GLenum kDrawFramebuffer = 0x8CA9;          // GL_DRAW_FRAMEBUFFER

// The fraction of the reprojected history the temporal upscale keeps each frame (DLSS 5 path).
constexpr float kTemporalHistoryBlend = 0.25f;

// Leaves every texture unit the passes touch empty and GL_TEXTURE0 active, so the caller's
// raw bind calls start from a known unit.
void resetTextureUnits() {
    gl::ActiveTexture(kTexture3);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::ActiveTexture(kTexture2);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, 0);
}

const char* const kFullscreenVertex =
    "// vk: postfx_fullscreen.vert\n"
    "#version 330 core\n"
    "out vec2 vUv;\n"
    "void main() {\n"
    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "    vUv = p;\n"
    "}\n";

// 3x3 Catmull-Rom-style bicubic upscale. Each tap is one source texel around the nearest texel;
// the cubic kernel weights are evaluated at the sub-texel position and renormalised. With history
// valid (DLSS 5 experimental), the previous upscaled frame is looked up through the camera-delta
// reprojection, clamped to the 3x3 current-neighbourhood min/max against ghosting (the same nine
// taps the filter already reads), and blended in. With depth valid (the native scene path keeps a
// depth history), the previous frame is reprojected per pixel with the full clip-space camera
// delta (previousViewProj * inverse(currentViewProj), sub-pixel jitter removed and re-applied) and
// the blend is reduced where the sampled previous depth disagrees with the depth the point is
// expected to have there (disocclusion). Without depth the 2D history homography is the fallback.
const char* const kUpscaleFragment =
    "// vk: postfx_upscale.frag\n"
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uSource;\n"
    "uniform vec2 uSourceSize;\n"
    "uniform sampler2D uHistory;\n"
    "uniform float uHistoryValid;\n"
    "uniform float uHistoryBlend;\n"
    "uniform mat4 uHistoryTransform;\n"
    "uniform sampler2D uPrevDepth;\n"
    "uniform sampler2D uCurDepth;\n"
    "uniform float uDepthValid;\n"
    "uniform mat4 uReprojection;\n"
    "uniform vec4 uJitter;\n"
    "uniform vec4 uDepthLinear;\n"  // current clipA/B, previous clipA/B (m[10], m[14] of each projection)
    "uniform float uReprojectionValid;\n"
    "out vec4 fragColor;\n"
    "float crKernel(float x) {\n"
    "    x = abs(x);\n"
    "    if (x < 1.0) return (1.5 * x - 2.5) * x * x + 1.0;\n"
    "    if (x < 2.0) return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;\n"
    "    return 0.0;\n"
    "}\n"
    "vec3 crWeights(float f) {\n"
    "    vec3 w = vec3(crKernel(-1.0 - f), crKernel(-f), crKernel(1.0 - f));\n"
    "    float s = w.x + w.y + w.z;\n"
    "    return s > 0.0001 ? w / s : vec3(0.0, 1.0, 0.0);\n"
    "}\n"
    "float linearDepth(float d, float a, float b) {\n"
    "    return b / ((d * 2.0 - 1.0) + a);\n"
    "}\n"
    "bool reprojectHistory(vec2 uv, out vec2 huv, out float confidence) {\n"
    "    confidence = 0.0;\n"
    "    if (uReprojectionValid > 0.5 && uDepthValid > 0.5) {\n"
    "        float dCur = texture(uCurDepth, uv).r;\n"
    "        vec2 ndc = uv * 2.0 - 1.0 - uJitter.xy;\n"
    "        vec4 hp = uReprojection * vec4(ndc, dCur * 2.0 - 1.0, 1.0);\n"
    "        if (hp.w <= 0.0001) return false;\n"
    "        huv = (hp.xy / hp.w + 1.0) * 0.5 + uJitter.zw * 0.5;\n"
    "        if (huv.x < 0.0 || huv.x > 1.0 || huv.y < 0.0 || huv.y > 1.0) return false;\n"
    "        float dPrev = texture(uPrevDepth, huv).r;\n"
    "        float expected = linearDepth(dCur, uDepthLinear.x, uDepthLinear.y) * hp.w;\n"
    "        float actual = linearDepth(dPrev, uDepthLinear.z, uDepthLinear.w);\n"
    "        float rel = abs(actual - expected) / max(max(actual, expected), 0.001);\n"
    "        confidence = 1.0 - smoothstep(0.08, 0.25, rel);\n"
    "        return true;\n"
    "    }\n"
    "    vec4 hp = uHistoryTransform * vec4(uv, 1.0, 0.0);\n"
    "    if (abs(hp.z) <= 0.00001) return false;\n"
    "    huv = hp.xy / hp.z;\n"
    "    if (huv.x < 0.0 || huv.x > 1.0 || huv.y < 0.0 || huv.y > 1.0) return false;\n"
    "    confidence = 1.0;\n"
    "    if (uDepthValid > 0.5) {\n"
    "        float linCur = linearDepth(texture(uCurDepth, uv).r, uDepthLinear.x, uDepthLinear.y);\n"
    "        float linPrev = linearDepth(texture(uPrevDepth, huv).r, uDepthLinear.z, uDepthLinear.w);\n"
    "        float rel = abs(linPrev - linCur) / max(max(linPrev, linCur), 0.001);\n"
    "        confidence *= 1.0 - smoothstep(0.08, 0.25, rel);\n"
    "    }\n"
    "    return true;\n"
    "}\n"
    "void main() {\n"
    "    vec2 srcSize = max(uSourceSize, vec2(1.0));\n"
    "    vec2 pos = vUv * srcSize;\n"
    "    vec2 center = floor(pos - 0.5) + 0.5;\n"
    "    vec2 f = pos - center;\n"
    "    vec3 wx = crWeights(f.x);\n"
    "    vec3 wy = crWeights(f.y);\n"
    "    vec3 col = vec3(0.0);\n"
    "    vec3 nbrMin = vec3(1.0);\n"
    "    vec3 nbrMax = vec3(0.0);\n"
    "    for (int j = 0; j < 3; ++j) {\n"
    "        for (int i = 0; i < 3; ++i) {\n"
    "            vec2 samplePos = center + vec2(float(i - 1), float(j - 1));\n"
    "            float wxi = i == 0 ? wx.x : (i == 1 ? wx.y : wx.z);\n"
    "            float wyj = j == 0 ? wy.x : (j == 1 ? wy.y : wy.z);\n"
    "            vec3 sampleCol = texture(uSource, samplePos / srcSize).rgb;\n"
    "            col += sampleCol * (wxi * wyj);\n"
    "            nbrMin = min(nbrMin, sampleCol);\n"
    "            nbrMax = max(nbrMax, sampleCol);\n"
    "        }\n"
    "    }\n"
    "    if (uHistoryValid > 0.5) {\n"
    "        vec2 huv;\n"
    "        float confidence;\n"
    "        if (reprojectHistory(vUv, huv, confidence) && confidence > 0.0) {\n"
    "            vec3 hist = texture(uHistory, huv).rgb;\n"
    "            hist = clamp(hist, nbrMin, nbrMax);\n"
    "            float blend = clamp(uHistoryBlend, 0.0, 0.9) * confidence;\n"
    "            col = mix(col, hist, blend);\n"
    "        }\n"
    "    }\n"
    "    fragColor = vec4(clamp(col, 0.0, 1.0), 1.0);\n"
    "}\n";

// RCAS-style contrast-adaptive sharpening: an unsharp mask over the 4-neighbour cross, damped in
// very flat and very high-contrast areas, and clamped to the 3x3 neighbourhood min/max so edges
// gain crispness without ringing.
const char* const kRcasFragment =
    "// vk: postfx_rcas.frag\n"
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uSource;\n"
    "uniform vec2 uTargetSize;\n"
    "uniform float uSharpness;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec2 px = 1.0 / max(uTargetSize, vec2(1.0));\n"
    "    vec3 c = texture(uSource, vUv).rgb;\n"
    "    vec3 n = texture(uSource, vUv + vec2(0.0, -px.y)).rgb;\n"
    "    vec3 s = texture(uSource, vUv + vec2(0.0, px.y)).rgb;\n"
    "    vec3 w = texture(uSource, vUv + vec2(-px.x, 0.0)).rgb;\n"
    "    vec3 e = texture(uSource, vUv + vec2(px.x, 0.0)).rgb;\n"
    "    vec3 nw = texture(uSource, vUv + vec2(-px.x, -px.y)).rgb;\n"
    "    vec3 ne = texture(uSource, vUv + vec2(px.x, -px.y)).rgb;\n"
    "    vec3 sw = texture(uSource, vUv + vec2(-px.x, px.y)).rgb;\n"
    "    vec3 se = texture(uSource, vUv + vec2(px.x, px.y)).rgb;\n"
    "    vec3 mn = min(min(min(nw, n), min(ne, w)), min(min(c, e), min(sw, s)));\n"
    "    mn = min(mn, se);\n"
    "    vec3 mx = max(max(max(nw, n), max(ne, w)), max(max(c, e), max(sw, s)));\n"
    "    mx = max(mx, se);\n"
    "    vec3 blur = (n + s + w + e) * 0.25;\n"
    "    vec3 detail = c - blur;\n"
    "    float range = max(max(mx.r, mx.g), mx.b) - min(min(mn.r, mn.g), mn.b);\n"
    "    float contrast = smoothstep(0.02, 0.25, range) * (1.0 - 0.35 * smoothstep(0.45, 1.0, range));\n"
    "    float amount = uSharpness * (0.75 + 0.5 * contrast);\n"
    "    vec3 sharpened = c + detail * amount;\n"
    "    fragColor = vec4(clamp(sharpened, mn, mx), 1.0);\n"
    "}\n";

const char* const kCopyFragment =
    "// vk: postfx_copy.frag\n"
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uSource;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    fragColor = texture(uSource, vUv);\n"
    "}\n";

// Frame generation: blends the previous and the current full-resolution world frame. With camera
// matrices and depth the previous frame is reprojected per pixel through the full clip-space
// camera delta (depth-aware: view-space bob translation and parallax land on the right pixel),
// with the depth difference in linear view space deciding how much of the previous frame to
// trust at disocclusions. Without depth a 2D history homography is the fallback; without camera
// data a small optical-flow-like estimate of local motion (luminance gradients between the two
// frames) shifts the previous sample along the estimated motion.
const char* const kFrameGenFragment =
    "// vk: postfx_framegen.frag\n"
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uPrev;\n"
    "uniform sampler2D uCur;\n"
    "uniform sampler2D uPrevDepth;\n"
    "uniform sampler2D uCurDepth;\n"
    "uniform float uDepthValid;\n"
    "uniform float uAlpha;\n"
    "uniform float uUseReproj;\n"
    "uniform mat4 uHistoryTransform;\n"
    "uniform vec2 uFrameSize;\n"
    "uniform mat4 uReprojection;\n"
    "uniform vec4 uJitter;\n"
    "uniform vec4 uDepthLinear;\n"  // current clipA/B, previous clipA/B (m[10], m[14] of each projection)
    "uniform float uReprojectionValid;\n"
    "out vec4 fragColor;\n"
    "float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "float linearDepth(float d, float a, float b) {\n"
    "    return b / ((d * 2.0 - 1.0) + a);\n"
    "}\n"
    "void main() {\n"
    "    vec3 cur = texture(uCur, vUv).rgb;\n"
    "    vec2 framePx = 1.0 / max(uFrameSize, vec2(1.0));\n"
    "    vec3 prev;\n"
    "    if (uUseReproj > 0.5) {\n"
    "        vec2 puv = vUv;\n"
    "        float confidence = 0.0;\n"
    "        if (uReprojectionValid > 0.5 && uDepthValid > 0.5) {\n"
    "            float dCur = texture(uCurDepth, vUv).r;\n"
    "            vec2 ndc = vUv * 2.0 - 1.0 - uJitter.xy;\n"
    "            vec4 hp = uReprojection * vec4(ndc, dCur * 2.0 - 1.0, 1.0);\n"
    "            if (hp.w > 0.0001) {\n"
    "                vec2 tuv = (hp.xy / hp.w + 1.0) * 0.5 + uJitter.zw * 0.5;\n"
    "                if (tuv.x >= 0.0 && tuv.x <= 1.0 && tuv.y >= 0.0 && tuv.y <= 1.0) {\n"
    "                    puv = tuv;\n"
    "                    float expected = linearDepth(dCur, uDepthLinear.x, uDepthLinear.y) * hp.w;\n"
    "                    float actual = linearDepth(texture(uPrevDepth, puv).r, uDepthLinear.z, uDepthLinear.w);\n"
    "                    float rel = abs(actual - expected) / max(max(actual, expected), 0.001);\n"
    "                    confidence = 1.0 - smoothstep(0.08, 0.25, rel);\n"
    "                }\n"
    "            }\n"
    "        } else {\n"
    "            vec4 hp = uHistoryTransform * vec4(vUv, 1.0, 0.0);\n"
    "            vec2 tuv = abs(hp.z) > 0.00001 ? hp.xy / hp.z : vUv;\n"
    "            bool inside = tuv.x >= 0.0 && tuv.x <= 1.0 && tuv.y >= 0.0 && tuv.y <= 1.0;\n"
    "            if (inside) {\n"
    "                puv = tuv;\n"
    "                confidence = 1.0;\n"
    "                if (uDepthValid > 0.5) {\n"
    "                    float linCur = linearDepth(texture(uCurDepth, vUv).r, uDepthLinear.x, uDepthLinear.y);\n"
    "                    float linPrev = linearDepth(texture(uPrevDepth, puv).r, uDepthLinear.z, uDepthLinear.w);\n"
    "                    float rel = abs(linPrev - linCur) / max(max(linPrev, linCur), 0.001);\n"
    "                    confidence *= 1.0 - smoothstep(0.08, 0.25, rel);\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "        prev = mix(cur, texture(uPrev, puv).rgb, confidence);\n"
    "    } else {\n"
    "        vec3 pl = texture(uPrev, vUv - vec2(framePx.x, 0.0)).rgb;\n"
    "        vec3 pr = texture(uPrev, vUv + vec2(framePx.x, 0.0)).rgb;\n"
    "        vec3 pd = texture(uPrev, vUv - vec2(0.0, framePx.y)).rgb;\n"
    "        vec3 pu = texture(uPrev, vUv + vec2(0.0, framePx.y)).rgb;\n"
    "        float pcL = luma(texture(uPrev, vUv).rgb);\n"
    "        float pAvg = 0.25 * (luma(pl) + luma(pr) + luma(pd) + luma(pu));\n"
    "        float cL = luma(texture(uCur, vUv - vec2(framePx.x, 0.0)).rgb);\n"
    "        float cR = luma(texture(uCur, vUv + vec2(framePx.x, 0.0)).rgb);\n"
    "        float cD = luma(texture(uCur, vUv - vec2(0.0, framePx.y)).rgb);\n"
    "        float cU = luma(texture(uCur, vUv + vec2(0.0, framePx.y)).rgb);\n"
    "        float cAvg = 0.25 * (cL + cR + cD + cU);\n"
    "        float dt = 0.5 * ((luma(cur) - pcL) + (cAvg - pAvg));\n"
    "        vec2 grad = 0.25 * vec2((cR - cL) + (luma(pr) - luma(pl)), (cU - cD) + (luma(pu) - luma(pd)));\n"
    "        vec2 flow = -grad * dt / (dot(grad, grad) + 0.0005);\n"
    "        flow = clamp(flow, vec2(-1.5), vec2(1.5));\n"
    "        vec2 puv = clamp(vUv + flow * framePx * (1.0 - uAlpha), vec2(0.0), vec2(1.0));\n"
    "        prev = texture(uPrev, puv).rgb;\n"
    "    }\n"
    "    fragColor = vec4(mix(prev, cur, clamp(uAlpha, 0.0, 1.0)), 1.0);\n"
    "}\n";

// Column-major 4x4 inverse (row-major Gauss-Jordan internally). Returns false if singular.
bool invert4x4(const float* m, double out[16]) {
    double a[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = static_cast<double>(m[c * 4 + r]);
            a[r][4 + c] = r == c ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col])) pivot = r;
        }
        if (std::fabs(a[pivot][col]) < 1e-12) return false;
        if (pivot != col) {
            for (int c = 0; c < 8; ++c) std::swap(a[pivot][c], a[col][c]);
        }
        const double div = a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] /= div;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double f = a[r][col];
            if (f == 0.0) continue;
            for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) out[c * 4 + r] = a[r][4 + c];
    }
    return true;
}

}  // namespace

// ---- pure helpers (post_process_config.hpp) ------------------------------------------------

float upscalingScale(UpscalingMode mode) {
    switch (mode) {
        case UpscalingMode::Off: return 1.0f;
        case UpscalingMode::Quality: return 0.77f;
        case UpscalingMode::Balanced: return 0.67f;
        case UpscalingMode::Performance: return 0.58f;
        case UpscalingMode::UltraPerformance: return 0.50f;
    }
    return 1.0f;
}

RenderSize computeRenderSize(int outputWidth, int outputHeight, UpscalingMode mode) {
    if (outputWidth <= 0 || outputHeight <= 0) return {0, 0};
    if (mode == UpscalingMode::Off) return {outputWidth, outputHeight};
    const float scale = upscalingScale(mode);
    const int width = std::max(16, static_cast<int>(std::lround(static_cast<double>(outputWidth) * scale)));
    const int height = std::max(16, static_cast<int>(std::lround(static_cast<double>(outputHeight) * scale)));
    return {width, height};
}

float sharpnessAmount(int sharpness0to100) {
    return static_cast<float>(std::clamp(sharpness0to100, 0, 100)) / 100.0f;
}

float clampFrameGenerationMultiplier(float multiplier) {
    if (!std::isfinite(multiplier)) return kDefaultFrameGenerationMultiplier;
    return std::clamp(multiplier, kMinFrameGenerationMultiplier, kMaxFrameGenerationMultiplier);
}

int takeFrameGenerationCount(float multiplier, float& credit) {
    const float m = clampFrameGenerationMultiplier(multiplier);
    if (!std::isfinite(credit) || credit < 0.0f) credit = 0.0f;
    credit += m - 1.0f;
    int count = static_cast<int>(std::floor(credit + 1e-4f));  // (the epsilon keeps exact halves, like 0.5 + 0.5, from rounding down)
    count = std::clamp(count, 0, kMaxGeneratedFramesPerFrame);
    credit -= static_cast<float>(count);
    if (!std::isfinite(credit) || credit < 0.0f) credit = 0.0f;
    // With the multiplier clamped to at most 12 the remainder is always below 1 already; keep the
    // invariant even if rounding left it at exactly 1.
    if (credit >= 1.0f) credit = std::nextafter(1.0f, 0.0f);
    return count;
}

float generatedFrameAlpha(int index, int count) {
    if (count <= 0) return 0.5f;
    return static_cast<float>(std::clamp(index, 0, count - 1) + 1) / static_cast<float>(count + 1);
}

double frameGenerationPresentIntervalSeconds(int refreshRateHz) {
    const int rate = refreshRateHz <= 0 ? 60 : std::clamp(refreshRateHz, 24, 1000);
    return 1.0 / static_cast<double>(rate);
}

double frameGenerationPresentWaitSeconds(double elapsedSeconds, double intervalSeconds) {
    if (!std::isfinite(intervalSeconds) || intervalSeconds <= 0.0) return 0.0;
    if (!(elapsedSeconds > 0.0)) elapsedSeconds = 0.0;  // (also catches NaN)
    return std::max(0.0, intervalSeconds - std::min(elapsedSeconds, intervalSeconds));
}

float haltonSequence(int index, int base) {
    if (index <= 0 || base < 2) return 0.0f;
    double fraction = 1.0;
    double result = 0.0;
    int i = index;
    while (i > 0) {
        fraction /= static_cast<double>(base);
        result += fraction * static_cast<double>(i % base);
        i /= base;
    }
    return static_cast<float>(result);
}

void haltonJitterPixels(int index, float& jitterX, float& jitterY) {
    if (index <= 0) index = 1;
    jitterX = haltonSequence(index, 2) - 0.5f;
    jitterY = haltonSequence(index, 3) - 0.5f;
}

float outputPixelJitterToNdc(float jitterPixels, int outputSize) {
    if (outputSize <= 0) return 0.0f;
    return 2.0f * jitterPixels / static_cast<float>(outputSize);
}

PostProcessSettings resolvePostProcessSettings(UpscalingMode upscalingMode, int sharpness0to100, bool frameGeneration, bool dlss5Experimental,
                                               float frameGenerationMultiplier) {
    PostProcessSettings settings;
    settings.sharpness = sharpnessAmount(sharpness0to100);
    settings.frameGenerationMultiplier = clampFrameGenerationMultiplier(frameGenerationMultiplier);
    settings.dlss5 = dlss5Experimental;
    if (dlss5Experimental) {
        // The experimental DLSS 5 path needs both pieces: upscaling (a preset to pick the internal
        // size) and frame generation. With no preset chosen, Quality is used.
        settings.upscaling = true;
        settings.upscalingMode = upscalingMode == UpscalingMode::Off ? UpscalingMode::Quality : upscalingMode;
        settings.frameGeneration = true;
        settings.temporalAccumulation = true;
        settings.jitterAware = true;
    } else {
        settings.upscaling = upscalingMode != UpscalingMode::Off;
        settings.upscalingMode = upscalingMode;
        settings.frameGeneration = frameGeneration;
        settings.temporalAccumulation = false;
        settings.jitterAware = false;
    }
    return settings;
}

bool composeHistoryTransform(const float* previousViewProj16, const float* currentViewProj16, float* outMatrix4x4ColumnMajor) {
    if (previousViewProj16 == nullptr || currentViewProj16 == nullptr || outMatrix4x4ColumnMajor == nullptr) return false;
    double inv[16];
    if (!invert4x4(currentViewProj16, inv)) return false;
    // M = previous * inverse(current), column-major multiply.
    double M[16] = {};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) sum += static_cast<double>(previousViewProj16[k * 4 + r]) * inv[c * 4 + k];
            M[c * 4 + r] = sum;
        }
    }
    const auto a = [&M](int r, int c) { return M[c * 4 + r]; };
    const double a00 = a(0, 0), a01 = a(0, 1), a03 = a(0, 3);
    const double a10 = a(1, 0), a11 = a(1, 1), a13 = a(1, 3);
    const double a30 = a(3, 0), a31 = a(3, 1), a33 = a(3, 3);
    // UV (u, v) -> NDC (2u-1, 2v-1) -> previous clip through M -> previous NDC -> previous UV,
    // with the assumed clip w current = 1 and z contribution dropped (camera-delta approximation).
    double h[3][3];
    h[0][0] = a00 + a30;
    h[0][1] = a01 + a31;
    h[0][2] = 0.5 * (a03 - a00 - a01 + a33 - a30 - a31);
    h[1][0] = a10 + a30;
    h[1][1] = a11 + a31;
    h[1][2] = 0.5 * (a13 - a10 - a11 + a33 - a30 - a31);
    h[2][0] = 2.0 * a30;
    h[2][1] = 2.0 * a31;
    h[2][2] = a33 - a30 - a31;
    if (std::fabs(h[2][0]) + std::fabs(h[2][1]) + std::fabs(h[2][2]) < 1e-12) return false;
    // Normalise so the denominator is well conditioned when it can be.
    const double norm = std::fabs(h[2][2]) > 1e-9 ? h[2][2] : 1.0;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) h[r][c] /= norm;
    }
    for (int i = 0; i < 16; ++i) outMatrix4x4ColumnMajor[i] = 0.0f;
    // The shader multiplies mat4 * vec4(uv, 1.0, 0.0): the 3x3 homography sits in columns 0..2,
    // column 2 being the homogeneous translation/denominator column.
    outMatrix4x4ColumnMajor[0] = static_cast<float>(h[0][0]);
    outMatrix4x4ColumnMajor[1] = static_cast<float>(h[1][0]);
    outMatrix4x4ColumnMajor[2] = static_cast<float>(h[2][0]);
    outMatrix4x4ColumnMajor[4] = static_cast<float>(h[0][1]);
    outMatrix4x4ColumnMajor[5] = static_cast<float>(h[1][1]);
    outMatrix4x4ColumnMajor[6] = static_cast<float>(h[2][1]);
    outMatrix4x4ColumnMajor[8] = static_cast<float>(h[0][2]);
    outMatrix4x4ColumnMajor[9] = static_cast<float>(h[1][2]);
    outMatrix4x4ColumnMajor[10] = static_cast<float>(h[2][2]);
    outMatrix4x4ColumnMajor[15] = 1.0f;
    return true;
}

bool composeReprojectionMatrix(const float* previousViewProj16, const float* currentViewProj16, float* outMatrix16) {
    if (previousViewProj16 == nullptr || currentViewProj16 == nullptr || outMatrix16 == nullptr) return false;
    double inv[16];
    if (!invert4x4(currentViewProj16, inv)) return false;
    // M = previous * inverse(current), column-major; the same clip-space point of the current
    // frame maps straight to where it was in the previous frame, at any depth.
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) sum += static_cast<double>(previousViewProj16[k * 4 + r]) * inv[c * 4 + k];
            outMatrix16[c * 4 + r] = static_cast<float>(sum);
        }
    }
    return true;
}

bool reprojectSampleWithDepth(const float* prevFromCur16, float u, float v, float windowDepth, float curJitterNdcX, float curJitterNdcY,
                              float prevJitterNdcX, float prevJitterNdcY, float clipA, float clipB, ReprojectedSample& out) {
    if (prevFromCur16 == nullptr) return false;
    if (!std::isfinite(u) || !std::isfinite(v) || !std::isfinite(windowDepth) || !std::isfinite(curJitterNdcX) || !std::isfinite(curJitterNdcY) ||
        !std::isfinite(prevJitterNdcX) || !std::isfinite(prevJitterNdcY) || !std::isfinite(clipA) || !std::isfinite(clipB)) {
        return false;
    }
    // Current sample in the unjittered clip space. The camera's jitter shifted NDC by +jitter, so
    // the world point seen at screen UV `u,v` is at unjittered NDC (2u-1, 2v-1) - jitter; window
    // depth is directly NDC z (2d-1). Homogeneous w is set to 1: the matrix is linear, so any
    // non-zero scale cancels in the divide, and the scale of the real clip w is restored below.
    const double ndcX = 2.0 * static_cast<double>(u) - 1.0 - static_cast<double>(curJitterNdcX);
    const double ndcY = 2.0 * static_cast<double>(v) - 1.0 - static_cast<double>(curJitterNdcY);
    const double ndcZ = 2.0 * static_cast<double>(windowDepth) - 1.0;
    const float* m = prevFromCur16;
    const double px = m[0] * ndcX + m[4] * ndcY + m[8] * ndcZ + m[12];
    const double py = m[1] * ndcX + m[5] * ndcY + m[9] * ndcZ + m[13];
    const double pz = m[2] * ndcX + m[6] * ndcY + m[10] * ndcZ + m[14];
    const double pw = m[3] * ndcX + m[7] * ndcY + m[11] * ndcZ + m[15];
    if (!(pw > 1e-6)) return false;  // at or behind the previous camera
    const double nx = px / pw, ny = py / pw, nz = pz / pw;
    // Linear view depth of the current sample: with a standard perspective matrix the window
    // depth d has ndc z = 2d-1 = -A + B/viewDepth, so viewDepth = B / (ndc z + A).
    const double denominator = ndcZ + static_cast<double>(clipA);
    const double viewDepth = std::fabs(clipB) > 1e-12 && std::fabs(denominator) > 1e-12 ? static_cast<double>(clipB) / denominator : 0.0;
    out.u = static_cast<float>((nx + 1.0) * 0.5 + static_cast<double>(prevJitterNdcX) * 0.5);
    out.v = static_cast<float>((ny + 1.0) * 0.5 + static_cast<double>(prevJitterNdcY) * 0.5);
    out.expectedDepth = static_cast<float>((nz + 1.0) * 0.5);
    out.viewDepth = static_cast<float>(viewDepth);
    return true;
}

// ---- PostProcessPipeline -------------------------------------------------------------------

PostProcessPipeline::PostProcessPipeline() = default;

PostProcessPipeline::~PostProcessPipeline() { reset(); }

bool PostProcessPipeline::available() const {
    if (shaderFailed_) return false;
    return gfxCaps().postProcess;
}

void PostProcessPipeline::fail(const char* why) {
    active_ = false;
    discardHistory();
    const std::string message = why != nullptr ? why : "post-processing unavailable";
    if (error_ != message) {
        error_ = message;
        log::warn("postfx", "%s", error_.c_str());
    } else {
        error_ = message;
    }
}

bool PostProcessPipeline::ensureShaders() {
    if (shadersReady_) return true;
    if (shaderFailed_) return false;
    if (vao_ == 0) {
        gl::GenVertexArrays(1, &vao_);
        if (vao_ == 0) {
            shaderFailed_ = true;
            error_ = "could not create a vertex array for post-processing";
            log::warn("postfx", "%s", error_.c_str());
            return false;
        }
    }
    try {
        upscaleProg_ = ShaderProgram("postfx-upscale", kFullscreenVertex, kUpscaleFragment);
        rcasProg_ = ShaderProgram("postfx-rcas", kFullscreenVertex, kRcasFragment);
        copyProg_ = ShaderProgram("postfx-copy", kFullscreenVertex, kCopyFragment);
        frameGenProg_ = ShaderProgram("postfx-framegen", kFullscreenVertex, kFrameGenFragment);
    } catch (const std::exception& e) {
        shaderFailed_ = true;
        error_ = std::string("post-processing shaders could not be created: ") + e.what();
        log::warn("postfx", "%s", error_.c_str());
        upscaleProg_ = ShaderProgram();
        rcasProg_ = ShaderProgram();
        copyProg_ = ShaderProgram();
        frameGenProg_ = ShaderProgram();
        return false;
    }
    // Uniform locations never change while the program lives: look them up once here instead of
    // asking the driver on every pass (the 12x generated-frame path draws many times a second).
    upscaleU_.source = upscaleProg_.uniform("uSource");
    upscaleU_.sourceSize = upscaleProg_.uniform("uSourceSize");
    upscaleU_.history = upscaleProg_.uniform("uHistory");
    upscaleU_.historyValid = upscaleProg_.uniform("uHistoryValid");
    upscaleU_.historyBlend = upscaleProg_.uniform("uHistoryBlend");
    upscaleU_.historyTransform = upscaleProg_.uniform("uHistoryTransform");
    upscaleU_.prevDepth = upscaleProg_.uniform("uPrevDepth");
    upscaleU_.curDepth = upscaleProg_.uniform("uCurDepth");
    upscaleU_.depthValid = upscaleProg_.uniform("uDepthValid");
    upscaleU_.reprojection = upscaleProg_.uniform("uReprojection");
    upscaleU_.jitter = upscaleProg_.uniform("uJitter");
    upscaleU_.depthLinear = upscaleProg_.uniform("uDepthLinear");
    upscaleU_.reprojectionValid = upscaleProg_.uniform("uReprojectionValid");
    rcasU_.source = rcasProg_.uniform("uSource");
    rcasU_.targetSize = rcasProg_.uniform("uTargetSize");
    rcasU_.sharpness = rcasProg_.uniform("uSharpness");
    copyU_.source = copyProg_.uniform("uSource");
    frameGenU_.cur = frameGenProg_.uniform("uCur");
    frameGenU_.prev = frameGenProg_.uniform("uPrev");
    frameGenU_.prevDepth = frameGenProg_.uniform("uPrevDepth");
    frameGenU_.curDepth = frameGenProg_.uniform("uCurDepth");
    frameGenU_.depthValid = frameGenProg_.uniform("uDepthValid");
    frameGenU_.alpha = frameGenProg_.uniform("uAlpha");
    frameGenU_.useReproj = frameGenProg_.uniform("uUseReproj");
    frameGenU_.historyTransform = frameGenProg_.uniform("uHistoryTransform");
    frameGenU_.frameSize = frameGenProg_.uniform("uFrameSize");
    frameGenU_.reprojection = frameGenProg_.uniform("uReprojection");
    frameGenU_.jitter = frameGenProg_.uniform("uJitter");
    frameGenU_.depthLinear = frameGenProg_.uniform("uDepthLinear");
    frameGenU_.reprojectionValid = frameGenProg_.uniform("uReprojectionValid");
    shadersReady_ = true;
    return true;
}

void PostProcessPipeline::destroyTarget(Target& target) {
    if (target.fbo != 0) gl::DeleteFramebuffers(1, &target.fbo);
    if (target.color != 0) gl::DeleteTextures(1, &target.color);
    if (target.depth != 0) gl::DeleteTextures(1, &target.depth);
    target = Target{};
}

bool PostProcessPipeline::ensureTarget(Target& target, int width, int height, bool withDepth) {
    if (width <= 0 || height <= 0) return false;
    if (target.fbo != 0 && target.width == width && target.height == height && target.hasDepth == withDepth) return true;
    destroyTarget(target);
    target.width = width;
    target.height = height;
    target.hasDepth = withDepth;

    gl::GenTextures(1, &target.color);
    gl::BindTexture(gl::TEXTURE_2D, target.color);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);

    gl::GenFramebuffers(1, &target.fbo);
    gl::BindFramebuffer(gl::FRAMEBUFFER, target.fbo);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, target.color, 0);
    if (withDepth) {
        gl::GenTextures(1, &target.depth);
        gl::BindTexture(gl::TEXTURE_2D, target.depth);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::NEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::NEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kDepthStencilFormat), width, height, 0, kDepthStencil, kUnsignedInt248, nullptr);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDepthStencilAttachment, gl::TEXTURE_2D, target.depth, 0);
    }
    const gl::GLenum status = gl::CheckFramebufferStatus(gl::FRAMEBUFFER);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    if (target.fbo == 0 || target.color == 0 || status != gl::FRAMEBUFFER_COMPLETE) {
        destroyTarget(target);
        return false;
    }
    return true;
}

bool PostProcessPipeline::beginFrame(int outputWidth, int outputHeight, int internalWidth, int internalHeight, const PostProcessSettings& settings) {
    // The caller sets this frame's depth projection after beginFrame(); what was current until
    // now belongs to the depth history frame (needed when near/far change between frames).
    prevDepthClipA_ = depthClipA_;
    prevDepthClipB_ = depthClipB_;
    active_ = false;
    currentCaptured_ = false;
    settings_ = settings;
    outW_ = std::max(outputWidth, 1);
    outH_ = std::max(outputHeight, 1);
    internalW_ = std::max(internalWidth, 1);
    internalH_ = std::max(internalHeight, 1);

    const bool wantsUpscale = settings_.upscaling || internalW_ != outW_ || internalH_ != outH_;
    const bool wantsTemporal = settings_.temporalAccumulation && wantsUpscale;
    const bool wantsFrameGen = settings_.frameGeneration;
    if (!wantsUpscale && !wantsFrameGen) {
        error_.clear();
        discardHistory();
        return false;
    }
    if (shaderFailed_) return false;
    if (!gfxCaps().postProcess) {
        fail("upscaling and frame generation need a renderer with off-screen targets and post-process shaders");
        return false;
    }
    if (!ensureShaders()) {
        discardHistory();
        return false;
    }

    if (!ensureTarget(scene_, internalW_, internalH_, true)) {
        fail("could not create the scaled scene framebuffer (colour + depth24stencil8)");
        return false;
    }
    if (wantsTemporal) {
        if (!ensureTarget(accum_[0], outW_, outH_, false) || !ensureTarget(accum_[1], outW_, outH_, false)) {
            fail("could not create the temporal accumulation framebuffers");
            return false;
        }
    } else if (!ensureTarget(resolved_, outW_, outH_, false)) {
        fail("could not create the full-resolution upscale framebuffer");
        return false;
    }
    if (wantsFrameGen) {
        if (!ensureTarget(frames_[0], outW_, outH_, false) || !ensureTarget(frames_[1], outW_, outH_, false)) {
            fail("could not create the frame generation history framebuffers");
            return false;
        }
    }
    if (wantsTemporal || wantsFrameGen) {
        // Depth history at the internal (scene) size: the temporal upscale rejects disoccluded
        // history with it and frame generation uses it to back off from the previous frame.
        if (!ensureTarget(depthHist_[0], internalW_, internalH_, true) || !ensureTarget(depthHist_[1], internalW_, internalH_, true)) {
            fail("could not create the depth history framebuffers");
            return false;
        }
    }

    // History bookkeeping. Changing sizes, or switching frame generation / temporal accumulation
    // on or off, drops stale history so a generated or accumulated frame never blends a frame from
    // a different resolution or an unrelated moment. A multiplier change only resets the
    // fractional generated-frame credit.
    const bool sizeChange = !sized_ || outW_ != prevOutW_ || outH_ != prevOutH_ || internalW_ != prevInternalW_ || internalH_ != prevInternalH_;
    const bool toggleFrameGen = wantsFrameGen != prevWantsFrameGen_;
    const bool toggleTemporal = wantsTemporal != prevWantsTemporal_;
    const float multiplier = clampFrameGenerationMultiplier(settings_.frameGenerationMultiplier);
    const bool multiplierChange = std::fabs(multiplier - prevMultiplier_) > 1e-4f;
    if (sizeChange) {
        sized_ = true;
        prevOutW_ = outW_;
        prevOutH_ = outH_;
        prevInternalW_ = internalW_;
        prevInternalH_ = internalH_;
        frameWrite_ = 0;
        frameCount_ = 0;
        prevFrameValid_ = false;
        lastFrameCaptured_ = false;
        swappedThisFrame_ = false;
        accumWrite_ = 0;
        accumValid_ = false;
        depthWrite_ = 0;
        depthCount_ = 0;
        frameJitter_[0][0] = frameJitter_[0][1] = frameJitter_[1][0] = frameJitter_[1][1] = 0.0f;
    } else if (toggleFrameGen) {
        frameWrite_ = 0;
        frameCount_ = 0;
        prevFrameValid_ = false;
        lastFrameCaptured_ = false;
        swappedThisFrame_ = false;
        depthWrite_ = 0;
        depthCount_ = 0;
        frameJitter_[0][0] = frameJitter_[0][1] = frameJitter_[1][0] = frameJitter_[1][1] = 0.0f;
    } else if (swappedThisFrame_) {
        swappedThisFrame_ = false;  // swapHistory() already advanced the history this cycle
    } else {
        if (lastFrameCaptured_ && wantsFrameGen) {
            frameCount_ = std::min(2, frameCount_ + 1);
            frameWrite_ ^= 1;
        }
        lastFrameCaptured_ = false;
        prevFrameValid_ = wantsFrameGen && frameCount_ >= 1;
    }
    if (sizeChange || toggleFrameGen || multiplierChange || !wantsFrameGen) genCredit_ = 0.0f;
    if (toggleTemporal || !wantsTemporal) {
        accumWrite_ = 0;
        accumValid_ = false;
    }
    if (!wantsTemporal && !wantsFrameGen) {
        depthWrite_ = 0;
        depthCount_ = 0;
    }
    prevMultiplier_ = multiplier;
    prevWantsFrameGen_ = wantsFrameGen;
    prevWantsTemporal_ = wantsTemporal;

    active_ = true;
    error_.clear();
    return true;
}

bool PostProcessPipeline::beginFrame(int outputWidth, int outputHeight, const PostProcessSettings& settings) {
    const bool upscale = settings.upscaling || settings.dlss5;
    const UpscalingMode mode = upscale ? (settings.upscalingMode == UpscalingMode::Off ? UpscalingMode::Quality : settings.upscalingMode) : UpscalingMode::Off;
    const RenderSize internal = computeRenderSize(outputWidth, outputHeight, mode);
    return beginFrame(outputWidth, outputHeight, internal.width, internal.height, settings);
}

bool PostProcessPipeline::beginFrame(int outputWidth, int outputHeight, int internalWidth, int internalHeight) {
    PostProcessSettings settings = settings_;
    const bool any = settings.upscaling || settings.frameGeneration || settings.dlss5;
    if (!any && (internalWidth != outputWidth || internalHeight != outputHeight)) {
        settings.upscaling = true;
        if (settings.upscalingMode == UpscalingMode::Off) settings.upscalingMode = UpscalingMode::Quality;
        if (!(settings.sharpness > 0.0f)) settings.sharpness = 0.5f;
    }
    return beginFrame(outputWidth, outputHeight, internalWidth, internalHeight, settings);
}

void PostProcessPipeline::bindSceneTarget() {
    if (!active_ || scene_.fbo == 0) return;
    gl::BindFramebuffer(gl::FRAMEBUFFER, scene_.fbo);
    gl::Viewport(0, 0, scene_.width, scene_.height);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

void PostProcessPipeline::drawFullscreen() {
    gl::BindVertexArray(vao_);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    gl::BindVertexArray(0);
}

void PostProcessPipeline::copyTextureTo(gl::GLuint texture, gl::GLuint targetFbo, int targetWidth, int targetHeight) {
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetFbo);
    gl::Viewport(0, 0, targetWidth, targetHeight);
    copyProg_.use();
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, texture);
    if (copyU_.source >= 0) gl::Uniform1i(copyU_.source, 0);
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();
}

void PostProcessPipeline::storeSceneDepth(gl::GLuint targetFbo) {
    if (scene_.fbo == 0 || scene_.depth == 0 || depthHist_[depthWrite_].fbo == 0) return;
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::BindFramebuffer(kReadFramebuffer, scene_.fbo);
    gl::BindFramebuffer(kDrawFramebuffer, depthHist_[depthWrite_].fbo);
    gl::BlitFramebuffer(0, 0, internalW_, internalH_, 0, 0, depthHist_[depthWrite_].width, depthHist_[depthWrite_].height, gl::DEPTH_BUFFER_BIT, gl::NEAREST);
    depthWrite_ ^= 1;
    depthCount_ = std::min(2, depthCount_ + 1);
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetFbo);
    gl::Viewport(0, 0, outW_, outH_);
}

bool PostProcessPipeline::runWorldPass(gl::GLuint sourceTexture, int sourceWidth, int sourceHeight, gl::GLuint targetFbo, int targetWidth, int targetHeight,
                                       bool upscale, bool temporal, bool sharpen, bool capture, gl::GLuint prevDepthTex, gl::GLuint curDepthTex) {
    if (!active_ || !shadersReady_ || sourceTexture == 0 || targetWidth <= 0 || targetHeight <= 0) return false;
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);

    const gl::GLuint captureFbo = capture ? frames_[frameWrite_].fbo : 0;
    if (capture && captureFbo == 0) return false;
    const gl::GLuint finalFbo = capture ? captureFbo : targetFbo;

    if (!upscale) {
        // ---- nothing to upscale (frame generation alone at native size): straight copy ----
        // The Catmull-Rom filter and RCAS sharpening only exist to repair a scaled picture, so skip
        // both and hand the world picture through untouched.
        copyTextureTo(sourceTexture, finalFbo, targetWidth, targetHeight);
        if (capture) {
            // Present the captured full-resolution frame to the caller's target (window or record FBO).
            copyTextureTo(frames_[frameWrite_].color, targetFbo, targetWidth, targetHeight);
            currentCaptured_ = true;
            lastFrameCaptured_ = true;
        }
        return true;
    }

    // ---- pass 1: Catmull-Rom upscale (+ temporal accumulation, DLSS 5 path) ----
    const bool temporalOk = temporal && accum_[0].fbo != 0 && accum_[1].fbo != 0;
    const bool historyValid = temporalOk && accumValid_ && accum_[accumWrite_ ^ 1].width == outW_ && accum_[accumWrite_ ^ 1].height == outH_;
    const bool wantSharpen = sharpen && settings_.sharpness > 0.0f;
    // With neither temporal ping-pong nor sharpening needing an intermediate, the upscale pass
    // writes the final picture directly (the captured frame, or the caller's window/record target),
    // saving the resolved_ intermediate and one full-size copy.
    const bool directUpscale = !temporalOk && !wantSharpen;
    Target& upscaleTarget = temporalOk ? accum_[accumWrite_] : resolved_;
    const gl::GLuint upscaleFbo = directUpscale ? finalFbo : upscaleTarget.fbo;
    if (!directUpscale && upscaleFbo == 0) return false;

    const bool jitterActive = settings_.jitterAware && jitterSet_ && outW_ > 0 && outH_ > 0;
    const float curJitterX = jitterActive ? jitterX_ : 0.0f;
    const float curJitterY = jitterActive ? jitterY_ : 0.0f;
    const float prevJitterX = jitterActive ? prevJitterX_ : 0.0f;
    const float prevJitterY = jitterActive ? prevJitterY_ : 0.0f;
    float transform[16];
    std::memcpy(transform, historyTransform_, sizeof(transform));
    if (jitterActive) {
        // Re-align history: current pixels were jittered by +jitter, previous by +prevJitter.
        transform[8] += (prevJitterX - curJitterX) / static_cast<float>(outW_);
        transform[9] += (prevJitterY - curJitterY) / static_cast<float>(outH_);
    }

    const bool depthValid = historyValid && prevDepthTex != 0 && curDepthTex != 0;
    gl::BindFramebuffer(gl::FRAMEBUFFER, upscaleFbo);
    gl::Viewport(0, 0, targetWidth, targetHeight);
    upscaleProg_.use();
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, sourceTexture);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_2D, historyValid ? accum_[accumWrite_ ^ 1].color : 0);
    gl::ActiveTexture(kTexture2);
    gl::BindTexture(gl::TEXTURE_2D, depthValid ? prevDepthTex : 0);
    gl::ActiveTexture(kTexture3);
    gl::BindTexture(gl::TEXTURE_2D, depthValid ? curDepthTex : 0);
    if (upscaleU_.source >= 0) gl::Uniform1i(upscaleU_.source, 0);
    if (upscaleU_.sourceSize >= 0) gl::Uniform2f(upscaleU_.sourceSize, static_cast<float>(sourceWidth), static_cast<float>(sourceHeight));
    if (upscaleU_.history >= 0) gl::Uniform1i(upscaleU_.history, 1);
    if (upscaleU_.historyValid >= 0) gl::Uniform1f(upscaleU_.historyValid, historyValid ? 1.0f : 0.0f);
    if (upscaleU_.historyBlend >= 0) gl::Uniform1f(upscaleU_.historyBlend, historyValid ? kTemporalHistoryBlend : 0.0f);
    if (upscaleU_.historyTransform >= 0) gl::UniformMatrix4fv(upscaleU_.historyTransform, 1, gl::FALSE_, transform);
    if (upscaleU_.prevDepth >= 0) gl::Uniform1i(upscaleU_.prevDepth, 2);
    if (upscaleU_.curDepth >= 0) gl::Uniform1i(upscaleU_.curDepth, 3);
    if (upscaleU_.depthValid >= 0) gl::Uniform1f(upscaleU_.depthValid, depthValid ? 1.0f : 0.0f);
    if (upscaleU_.reprojection >= 0) gl::UniformMatrix4fv(upscaleU_.reprojection, 1, gl::FALSE_, reprojection_);
    if (upscaleU_.jitter >= 0) {
        const float invW = outW_ > 0 ? 2.0f / static_cast<float>(outW_) : 0.0f;
        const float invH = outH_ > 0 ? 2.0f / static_cast<float>(outH_) : 0.0f;
        gl::Uniform4f(upscaleU_.jitter, curJitterX * invW, curJitterY * invH, prevJitterX * invW, prevJitterY * invH);
    }
    if (upscaleU_.depthLinear >= 0) gl::Uniform4f(upscaleU_.depthLinear, depthClipA_, depthClipB_, prevDepthClipA_, prevDepthClipB_);
    if (upscaleU_.reprojectionValid >= 0) gl::Uniform1f(upscaleU_.reprojectionValid, hasCamera_ ? 1.0f : 0.0f);
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();

    const gl::GLuint upscaledTexture = upscaleTarget.color;
    if (temporalOk) {
        accumWrite_ ^= 1;  // the target just written becomes the history for the next frame
        accumValid_ = true;
    }

    if (directUpscale) {
        // pass 1 wrote the final picture already
    } else if (wantSharpen) {
        // ---- pass 2: RCAS-style sharpening into the final destination ----
        gl::BindFramebuffer(gl::FRAMEBUFFER, finalFbo);
        gl::Viewport(0, 0, targetWidth, targetHeight);
        rcasProg_.use();
        gl::ActiveTexture(gl::TEXTURE0);
        gl::BindTexture(gl::TEXTURE_2D, upscaledTexture);
        if (rcasU_.source >= 0) gl::Uniform1i(rcasU_.source, 0);
        if (rcasU_.targetSize >= 0) gl::Uniform2f(rcasU_.targetSize, static_cast<float>(targetWidth), static_cast<float>(targetHeight));
        if (rcasU_.sharpness >= 0) gl::Uniform1f(rcasU_.sharpness, settings_.sharpness);
        drawFullscreen();
        gl::UseProgram(0);
        resetTextureUnits();
    } else {
        // Temporal accumulation without sharpening: hand the accumulated picture to the destination.
        copyTextureTo(upscaledTexture, finalFbo, targetWidth, targetHeight);
    }

    if (capture) {
        // Present the captured full-resolution frame to the caller's target (window or record FBO).
        copyTextureTo(frames_[frameWrite_].color, targetFbo, targetWidth, targetHeight);
        currentCaptured_ = true;
        lastFrameCaptured_ = true;
    }
    return true;
}

void PostProcessPipeline::resolveWorldToOutput(gl::GLuint targetFbo) {
    if (!active_ || scene_.color == 0) return;
    const bool upscale = settings_.upscaling || settings_.dlss5 || internalW_ != outW_ || internalH_ != outH_;
    const bool temporal = settings_.temporalAccumulation && upscale;
    const bool capture = settings_.frameGeneration;
    const gl::GLuint prevDepth = depthCount_ >= 1 && depthHist_[depthWrite_ ^ 1].depth != 0 ? depthHist_[depthWrite_ ^ 1].depth : 0;
    const gl::GLuint curDepth = scene_.depth;
    const bool ok = runWorldPass(scene_.color, internalW_, internalH_, targetFbo, outW_, outH_, upscale, temporal, upscale, capture, prevDepth, curDepth);
    if (!ok) return;
    // Keep this frame's depth for the next frame's temporal disocclusion test and for the generated
    // frames drawn right after this (both the previous and the current depth stay in the ring).
    storeSceneDepth(targetFbo);
    if (jitterSet_) {
        prevJitterX_ = jitterX_;
        prevJitterY_ = jitterY_;
    }
    frameJitter_[frameWrite_][0] = jitterSet_ ? jitterX_ : 0.0f;
    frameJitter_[frameWrite_][1] = jitterSet_ ? jitterY_ : 0.0f;
}

void PostProcessPipeline::upscaleSourceToOutput(gl::GLuint sourceTexture, int sourceWidth, int sourceHeight, gl::GLuint targetFbo) {
    if (!active_ || sourceTexture == 0 || sourceWidth <= 0 || sourceHeight <= 0) return;
    const bool upscale = settings_.upscaling || settings_.dlss5 || sourceWidth != outW_ || sourceHeight != outH_;
    const bool temporal = settings_.temporalAccumulation && upscale;
    const bool capture = settings_.frameGeneration;
    // A shader pack's picture has no scene depth: drop the internal history so stale native depth
    // is never compared against pack colours (setDepthTextures() still overrides for frame gen).
    depthWrite_ = 0;
    depthCount_ = 0;
    const bool ok = runWorldPass(sourceTexture, sourceWidth, sourceHeight, targetFbo, outW_, outH_, upscale, temporal, upscale, capture, 0, 0);
    if (!ok) return;
    if (jitterSet_) {
        prevJitterX_ = jitterX_;
        prevJitterY_ = jitterY_;
    }
    frameJitter_[frameWrite_][0] = jitterSet_ ? jitterX_ : 0.0f;
    frameJitter_[frameWrite_][1] = jitterSet_ ? jitterY_ : 0.0f;
}

void PostProcessPipeline::captureFrame(gl::GLuint outputTexture) {
    if (!active_ || !settings_.frameGeneration || outputTexture == 0 || frames_[frameWrite_].fbo == 0) return;
    copyTextureTo(outputTexture, frames_[frameWrite_].fbo, outW_, outH_);
    currentCaptured_ = true;
    lastFrameCaptured_ = true;
    // The caller's depth is unknown: no internal depth history for this frame.
    depthWrite_ = 0;
    depthCount_ = 0;
    frameJitter_[frameWrite_][0] = jitterSet_ ? jitterX_ : 0.0f;
    frameJitter_[frameWrite_][1] = jitterSet_ ? jitterY_ : 0.0f;
}

void PostProcessPipeline::presentCapturedFrame(gl::GLuint targetFbo) {
    if (!active_ || !currentCaptured_ || frames_[frameWrite_].fbo == 0) return;
    copyTextureTo(frames_[frameWrite_].color, targetFbo, outW_, outH_);
}

int PostProcessPipeline::takeGeneratedFrameCount() {
    if (!generatedFrameReady()) return 0;
    const float multiplier = clampFrameGenerationMultiplier(settings_.frameGenerationMultiplier);
    return takeFrameGenerationCount(multiplier, genCredit_);
}

bool PostProcessPipeline::renderGeneratedFrame(gl::GLuint targetFbo, float alpha) {
    if (!generatedFrameReady()) return false;
    const Target& cur = frames_[frameWrite_];
    const Target& prev = frames_[frameWrite_ ^ 1];
    if (cur.fbo == 0 || prev.fbo == 0 || cur.color == 0 || prev.color == 0) return false;

    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetFbo);
    gl::Viewport(0, 0, outW_, outH_);
    frameGenProg_.use();

    // Explicit setDepthTextures() wins; otherwise the native scene path uses its own depth ring:
    // depthHist_[depthWrite_ ^ 1] is the current frame's scene depth (stored after resolve) and
    // depthHist_[depthWrite_] the previous frame's. The pack path has neither, unless overridden.
    const bool explicitDepth = prevDepthTex_ != 0 && curDepthTex_ != 0;
    const bool internalDepth = depthCount_ >= 2 && depthHist_[depthWrite_].depth != 0 && depthHist_[depthWrite_ ^ 1].depth != 0;
    const bool depthValid = explicitDepth || internalDepth;
    const gl::GLuint prevDepth = explicitDepth ? prevDepthTex_ : (internalDepth ? depthHist_[depthWrite_].depth : 0);
    const gl::GLuint curDepth = explicitDepth ? curDepthTex_ : (internalDepth ? depthHist_[depthWrite_ ^ 1].depth : 0);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, cur.color);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_2D, prev.color);
    gl::ActiveTexture(kTexture2);
    gl::BindTexture(gl::TEXTURE_2D, depthValid ? prevDepth : prev.color);
    gl::ActiveTexture(kTexture3);
    gl::BindTexture(gl::TEXTURE_2D, depthValid ? curDepth : cur.color);

    // Reprojection with the camera delta; when the frames were sub-pixel jittered, the same
    // (previous - current) jitter correction the temporal upscale uses re-aligns the previous frame.
    // The depth-aware path takes the jitters separately (uJitter: current xy, previous zw) so the
    // homography fallback and the 4x4 path always agree on whether jitter was applied.
    const bool jitterActive = settings_.jitterAware && outW_ > 0 && outH_ > 0;
    const float curJx = jitterActive ? frameJitter_[frameWrite_][0] : 0.0f;
    const float curJy = jitterActive ? frameJitter_[frameWrite_][1] : 0.0f;
    const float prevJx = jitterActive ? frameJitter_[frameWrite_ ^ 1][0] : 0.0f;
    const float prevJy = jitterActive ? frameJitter_[frameWrite_ ^ 1][1] : 0.0f;
    float genTransform[16];
    std::memcpy(genTransform, historyTransform_, sizeof(genTransform));
    if (jitterActive) {
        genTransform[8] += (prevJx - curJx) / static_cast<float>(outW_);
        genTransform[9] += (prevJy - curJy) / static_cast<float>(outH_);
    }

    const float clampedAlpha = std::clamp(alpha, 0.0f, 1.0f);
    if (frameGenU_.cur >= 0) gl::Uniform1i(frameGenU_.cur, 0);
    if (frameGenU_.prev >= 0) gl::Uniform1i(frameGenU_.prev, 1);
    if (frameGenU_.prevDepth >= 0) gl::Uniform1i(frameGenU_.prevDepth, 2);
    if (frameGenU_.curDepth >= 0) gl::Uniform1i(frameGenU_.curDepth, 3);
    if (frameGenU_.depthValid >= 0) gl::Uniform1f(frameGenU_.depthValid, depthValid ? 1.0f : 0.0f);
    if (frameGenU_.alpha >= 0) gl::Uniform1f(frameGenU_.alpha, clampedAlpha);
    const bool reproject = hasCamera_ || hasHistoryTransform_;
    if (frameGenU_.useReproj >= 0) gl::Uniform1f(frameGenU_.useReproj, reproject ? 1.0f : 0.0f);
    if (frameGenU_.historyTransform >= 0) gl::UniformMatrix4fv(frameGenU_.historyTransform, 1, gl::FALSE_, genTransform);
    if (frameGenU_.frameSize >= 0) gl::Uniform2f(frameGenU_.frameSize, static_cast<float>(outW_), static_cast<float>(outH_));
    if (frameGenU_.reprojection >= 0) gl::UniformMatrix4fv(frameGenU_.reprojection, 1, gl::FALSE_, reprojection_);
    if (frameGenU_.jitter >= 0) {
        const float invW = outW_ > 0 ? 2.0f / static_cast<float>(outW_) : 0.0f;
        const float invH = outH_ > 0 ? 2.0f / static_cast<float>(outH_) : 0.0f;
        gl::Uniform4f(frameGenU_.jitter, curJx * invW, curJy * invH, prevJx * invW, prevJy * invH);
    }
    if (frameGenU_.depthLinear >= 0) gl::Uniform4f(frameGenU_.depthLinear, depthClipA_, depthClipB_, prevDepthClipA_, prevDepthClipB_);
    if (frameGenU_.reprojectionValid >= 0) gl::Uniform1f(frameGenU_.reprojectionValid, hasCamera_ ? 1.0f : 0.0f);
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();
    return true;
}

void PostProcessPipeline::swapHistory() {
    if (!lastFrameCaptured_) return;
    frameCount_ = std::min(2, frameCount_ + 1);
    frameWrite_ ^= 1;
    lastFrameCaptured_ = false;
    prevFrameValid_ = settings_.frameGeneration && frameCount_ >= 1;
    swappedThisFrame_ = true;
}

void PostProcessPipeline::setCameraMatrices(const float* previousViewProj16, const float* currentViewProj16) {
    hasHistoryTransform_ = false;  // camera matrices replace an explicit history transform override
    if (previousViewProj16 == nullptr || currentViewProj16 == nullptr) {
        hasCamera_ = false;
        return;
    }
    const bool haveReprojection = composeReprojectionMatrix(previousViewProj16, currentViewProj16, reprojection_);
    const bool haveHomography = composeHistoryTransform(previousViewProj16, currentViewProj16, historyTransform_);
    hasCamera_ = haveReprojection && haveHomography;
}

void PostProcessPipeline::setDepthProjection(float clipA, float clipB) {
    if (!std::isfinite(clipA) || !std::isfinite(clipB)) return;
    depthClipA_ = clipA;
    depthClipB_ = clipB;
}

void PostProcessPipeline::setHistoryTransform(const float* matrix4x4ColumnMajor) {
    if (matrix4x4ColumnMajor == nullptr) {
        hasHistoryTransform_ = false;
        return;
    }
    std::memcpy(historyTransform_, matrix4x4ColumnMajor, sizeof(historyTransform_));
    hasHistoryTransform_ = true;
    hasCamera_ = false;
}

void PostProcessPipeline::setJitter(float jitterX, float jitterY) {
    jitterSet_ = true;
    jitterX_ = jitterX;
    jitterY_ = jitterY;
}

void PostProcessPipeline::setDepthTextures(gl::GLuint previousDepthTexture, gl::GLuint currentDepthTexture) {
    prevDepthTex_ = previousDepthTexture;
    curDepthTex_ = currentDepthTexture;
}

void PostProcessPipeline::discardHistory() {
    accumWrite_ = 0;
    accumValid_ = false;
    frameWrite_ = 0;
    frameCount_ = 0;
    prevFrameValid_ = false;
    currentCaptured_ = false;
    lastFrameCaptured_ = false;
    swappedThisFrame_ = false;
    prevWantsFrameGen_ = false;
    prevWantsTemporal_ = false;
    genCredit_ = 0.0f;
    depthWrite_ = 0;
    depthCount_ = 0;
    frameJitter_[0][0] = frameJitter_[0][1] = frameJitter_[1][0] = frameJitter_[1][1] = 0.0f;
    prevJitterX_ = prevJitterY_ = 0.0f;
}

void PostProcessPipeline::reset() {
    destroyTarget(scene_);
    destroyTarget(resolved_);
    destroyTarget(accum_[0]);
    destroyTarget(accum_[1]);
    destroyTarget(frames_[0]);
    destroyTarget(frames_[1]);
    destroyTarget(depthHist_[0]);
    destroyTarget(depthHist_[1]);
    if (vao_ != 0) {
        gl::DeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    upscaleProg_ = ShaderProgram();
    rcasProg_ = ShaderProgram();
    copyProg_ = ShaderProgram();
    frameGenProg_ = ShaderProgram();
    upscaleU_ = UpscaleUniforms{};
    rcasU_ = RcasUniforms{};
    copyU_ = CopyUniforms{};
    frameGenU_ = FrameGenUniforms{};
    shadersReady_ = false;
    shaderFailed_ = false;
    active_ = false;
    error_.clear();
    outW_ = outH_ = internalW_ = internalH_ = 0;
    prevOutW_ = prevOutH_ = prevInternalW_ = prevInternalH_ = 0;
    sized_ = false;
    accumWrite_ = 0;
    accumValid_ = false;
    frameWrite_ = 0;
    frameCount_ = 0;
    prevFrameValid_ = false;
    currentCaptured_ = false;
    lastFrameCaptured_ = false;
    swappedThisFrame_ = false;
    prevWantsFrameGen_ = false;
    prevWantsTemporal_ = false;
    genCredit_ = 0.0f;
    prevMultiplier_ = kDefaultFrameGenerationMultiplier;
    frameJitter_[0][0] = frameJitter_[0][1] = frameJitter_[1][0] = frameJitter_[1][1] = 0.0f;
    depthWrite_ = 0;
    depthCount_ = 0;
    hasCamera_ = false;
    hasHistoryTransform_ = false;
    for (int i = 0; i < 16; ++i) historyTransform_[i] = i % 5 == 0 ? 1.0f : 0.0f;
    for (int i = 0; i < 16; ++i) reprojection_[i] = i % 5 == 0 ? 1.0f : 0.0f;
    depthClipA_ = -1.0001953f;
    depthClipB_ = -0.10000977f;
    prevDepthClipA_ = -1.0001953f;
    prevDepthClipB_ = -0.10000977f;
    jitterSet_ = false;
    jitterX_ = jitterY_ = prevJitterX_ = prevJitterY_ = 0.0f;
    prevDepthTex_ = 0;
    curDepthTex_ = 0;
}

}  // namespace falcon
