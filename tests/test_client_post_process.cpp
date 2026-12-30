// The post-processing feature (gfx/post_process_*): render scaling sizes, option resolution and
// persistence, and the camera-delta history transform. Everything here is pure (no GL context).
#include "test_support.hpp"

#include "falcon/gfx/post_process.hpp"
#include "falcon/gfx/post_process_config.hpp"

#include <cmath>
#include <limits>
#include <utility>

void test_post_process_pipeline_helpers() {
    using namespace falcon;

    // ---- render scaling presets (Quality 77%, Balanced 67%, Performance 58%, Ultra 50%, Off 100%) ----
    CHECK(near(upscalingScale(UpscalingMode::Off), 1.0f));
    CHECK(near(upscalingScale(UpscalingMode::Quality), 0.77f));
    CHECK(near(upscalingScale(UpscalingMode::Balanced), 0.67f));
    CHECK(near(upscalingScale(UpscalingMode::Performance), 0.58f));
    CHECK(near(upscalingScale(UpscalingMode::UltraPerformance), 0.50f));

    const RenderSize off = computeRenderSize(1280, 720, UpscalingMode::Off);
    CHECK(off.width == 1280 && off.height == 720);
    const RenderSize q = computeRenderSize(1280, 720, UpscalingMode::Quality);
    CHECK(q.width == 986 && q.height == 554);  // 985.6, 554.4 rounded
    const RenderSize b = computeRenderSize(1920, 1080, UpscalingMode::Balanced);
    CHECK(b.width == 1286 && b.height == 724);  // 1286.4, 723.6
    const RenderSize p = computeRenderSize(1920, 1080, UpscalingMode::Performance);
    CHECK(p.width == 1114 && p.height == 626);  // 1113.6, 626.4
    const RenderSize u = computeRenderSize(2560, 1440, UpscalingMode::UltraPerformance);
    CHECK(u.width == 1280 && u.height == 720);  // exact half
    // The same factor on both axes keeps the aspect ratio (within rounding).
    const RenderSize wide = computeRenderSize(3440, 1440, UpscalingMode::Balanced);
    CHECK(wide.width == 2305 && wide.height == 965);  // 2304.8, 964.8
    CHECK(near(static_cast<float>(wide.width) / static_cast<float>(wide.height), 3440.0f / 1440.0f, 0.01f));

    // Sides are clamped to at least 16 texels; a non-positive output size gives {0, 0}.
    const RenderSize tiny = computeRenderSize(20, 40, UpscalingMode::UltraPerformance);
    CHECK(tiny.width == 16 && tiny.height == 20);
    const RenderSize zero = computeRenderSize(0, 720, UpscalingMode::Off);
    CHECK(zero.width == 0 && zero.height == 0);
    const RenderSize negative = computeRenderSize(-10, -10, UpscalingMode::Quality);
    CHECK(negative.width == 0 && negative.height == 0);

    // ---- sharpness ----
    CHECK(near(sharpnessAmount(0), 0.0f));
    CHECK(near(sharpnessAmount(50), 0.5f));
    CHECK(near(sharpnessAmount(100), 1.0f));
    CHECK(near(sharpnessAmount(-20), 0.0f));
    CHECK(near(sharpnessAmount(250), 1.0f));

    // ---- mode resolution ----
    const PostProcessSettings none = resolvePostProcessSettings(UpscalingMode::Off, 50, false, false);
    CHECK(!none.upscaling && !none.frameGeneration && !none.dlss5 && !none.temporalAccumulation && !none.jitterAware);
    CHECK(near(none.sharpness, 0.5f));

    const PostProcessSettings quality = resolvePostProcessSettings(UpscalingMode::Quality, 30, false, false);
    CHECK(quality.upscaling && quality.upscalingMode == UpscalingMode::Quality && !quality.frameGeneration && !quality.dlss5);
    CHECK(!quality.temporalAccumulation && !quality.jitterAware && near(quality.sharpness, 0.3f));

    const PostProcessSettings frameOnly = resolvePostProcessSettings(UpscalingMode::Off, 50, true, false);
    CHECK(!frameOnly.upscaling && frameOnly.frameGeneration && !frameOnly.dlss5 && !frameOnly.temporalAccumulation);

    // DLSS 5 (Experimental) implies upscaling and frame generation; with no preset picked, Quality.
    const PostProcessSettings dlssDefault = resolvePostProcessSettings(UpscalingMode::Off, 50, false, true);
    CHECK(dlssDefault.dlss5 && dlssDefault.upscaling && dlssDefault.upscalingMode == UpscalingMode::Quality);
    CHECK(dlssDefault.frameGeneration && dlssDefault.temporalAccumulation && dlssDefault.jitterAware);
    // ...and keeps an explicitly chosen upscaling preset and frame generation.
    const PostProcessSettings dlssBalanced = resolvePostProcessSettings(UpscalingMode::Balanced, 120, false, true);
    CHECK(dlssBalanced.dlss5 && dlssBalanced.upscalingMode == UpscalingMode::Balanced && dlssBalanced.frameGeneration);
    CHECK(dlssBalanced.temporalAccumulation && dlssBalanced.jitterAware && near(dlssBalanced.sharpness, 1.0f));

    // ---- camera-delta history transform ----
    float identity[16] = {};
    for (int i = 0; i < 4; ++i) identity[i * 5] = 1.0f;
    float history[16] = {};
    CHECK(composeHistoryTransform(identity, identity, history));
    CHECK(near(history[0], 1.0f) && near(history[5], 1.0f) && near(history[10], 1.0f) && near(history[15], 1.0f));
    CHECK(near(history[4], 0.0f) && near(history[8], 0.0f) && near(history[9], 0.0f));
    // A current camera shifted +0.1 in clip-space X maps a current UV to 0.05 further left in the
    // previous frame: the shader evaluates mat4 * vec4(uv, 1, 0) and divides by z.
    float shifted[16];
    for (int i = 0; i < 16; ++i) shifted[i] = identity[i];
    shifted[12] = 0.1f;  // column 3, row 0 (column-major)
    CHECK(composeHistoryTransform(identity, shifted, history));
    const auto mapU = [&history](float u, float v) {
        const float x = history[0] * u + history[4] * v + history[8];
        const float z = history[2] * u + history[6] * v + history[10];
        return x / z;
    };
    const auto mapV = [&history](float u, float v) {
        const float y = history[1] * u + history[5] * v + history[9];
        const float z = history[2] * u + history[6] * v + history[10];
        return y / z;
    };
    CHECK(near(mapU(0.5f, 0.5f), 0.45f) && near(mapV(0.5f, 0.5f), 0.5f));
    // A singular current matrix is rejected.
    float singular[16] = {};
    CHECK(!composeHistoryTransform(identity, singular, history));

    // ---- frame generation multiplier clamping ----
    CHECK(near(clampFrameGenerationMultiplier(2.0f), 2.0f));
    CHECK(near(clampFrameGenerationMultiplier(1.5f), 1.5f));
    CHECK(near(clampFrameGenerationMultiplier(12.0f), 12.0f));
    CHECK(near(clampFrameGenerationMultiplier(0.1f), 1.5f));
    CHECK(near(clampFrameGenerationMultiplier(-5.0f), 1.5f));
    CHECK(near(clampFrameGenerationMultiplier(25.0f), 12.0f));
    const float nanValue = std::nanf("");
    CHECK(near(clampFrameGenerationMultiplier(nanValue), 2.0f));
    const float infValue = std::numeric_limits<float>::infinity();
    CHECK(near(clampFrameGenerationMultiplier(infValue), 2.0f));

    // ---- fractional generated-frame schedule ----
    // 1.5x alternates 0, 1, 0, 1... and averages 0.5 generated frames per rendered frame.
    float credit = 0.0f;
    int previous = -1;
    int total = 0;
    for (int i = 0; i < 10; ++i) {
        const int count = takeFrameGenerationCount(1.5f, credit);
        CHECK(count == 0 || count == 1);
        if (previous >= 0) CHECK(count != previous);
        previous = count;
        total += count;
        CHECK(credit >= -1e-5f && credit < 1.0f);
    }
    CHECK(total == 5);
    // Whole-number multipliers emit a constant count every rendered frame.
    for (const auto& [multiplier, expected] : {std::pair<float, int>{2.0f, 1}, {3.0f, 2}, {12.0f, 11}}) {
        float c = 0.0f;
        for (int i = 0; i < 25; ++i) {
            const int count = takeFrameGenerationCount(multiplier, c);
            CHECK(count == expected);
            CHECK(c >= -1e-5f && c < 1.0f);
        }
    }
    // Fractional multipliers (half steps) stay in 0..11, keep the credit bounded, and average
    // (M - 1) generated frames per rendered frame over time.
    for (const float multiplier : {1.5f, 2.5f, 3.5f, 4.5f, 7.5f, 11.5f, 12.0f}) {
        float c = 0.0f;
        long long emitted = 0;
        for (int i = 0; i < 2000; ++i) {
            const int count = takeFrameGenerationCount(multiplier, c);
            CHECK(count >= 0 && count <= kMaxGeneratedFramesPerFrame);
            emitted += count;
            CHECK(c >= -1e-5f && c < 1.0f);
        }
        const double average = static_cast<double>(emitted) / 2000.0;
        CHECK(std::abs(average - (static_cast<double>(multiplier) - 1.0)) < 0.01);
    }
    // Bounds: an absurd multiplier still emits at most 11; a damaged credit is recovered.
    {
        float c = 0.0f;
        CHECK(takeFrameGenerationCount(99.0f, c) == 11);
        CHECK(c >= 0.0f && c < 1.0f);
        c = -3.0f;
        CHECK(takeFrameGenerationCount(2.0f, c) == 1);
        c = std::numeric_limits<float>::quiet_NaN();
        CHECK(takeFrameGenerationCount(2.0f, c) == 1);
        CHECK(c >= 0.0f && c < 1.0f);
    }

    // ---- generated-frame blend alphas: (i + 1) / (K + 1) ----
    CHECK(near(generatedFrameAlpha(0, 1), 0.5f));
    CHECK(near(generatedFrameAlpha(0, 3), 0.25f));
    CHECK(near(generatedFrameAlpha(1, 3), 0.5f));
    CHECK(near(generatedFrameAlpha(2, 3), 0.75f));
    CHECK(near(generatedFrameAlpha(0, 11), 1.0f / 12.0f));
    CHECK(near(generatedFrameAlpha(10, 11), 11.0f / 12.0f));
    CHECK(near(generatedFrameAlpha(0, 0), 0.5f));  // no generated frames: natural midpoint
    for (int count = 1; count <= kMaxGeneratedFramesPerFrame; ++count) {
        float last = 0.0f;
        for (int i = 0; i < count; ++i) {
            const float alpha = generatedFrameAlpha(i, count);
            CHECK(alpha > last && alpha < 1.0f);
            last = alpha;
        }
    }

    // ---- Halton(2,3) sub-pixel jitter ----
    CHECK(near(haltonSequence(0, 2), 0.0f));
    CHECK(near(haltonSequence(1, 2), 0.5f));
    CHECK(near(haltonSequence(2, 2), 0.25f));
    CHECK(near(haltonSequence(3, 2), 0.75f));
    CHECK(near(haltonSequence(4, 2), 0.125f));
    CHECK(near(haltonSequence(1, 3), 1.0f / 3.0f));
    CHECK(near(haltonSequence(2, 3), 2.0f / 3.0f));
    CHECK(near(haltonSequence(3, 3), 1.0f / 9.0f));
    CHECK(near(haltonSequence(4, 3), 4.0f / 9.0f));
    // The jitter offset is Halton - 0.5, so it lies in [-0.5, 0.5) output pixels and the first
    // step sits at (0, -1/6); later steps spread over both axes.
    float jx = 0.0f, jy = 0.0f;
    haltonJitterPixels(1, jx, jy);
    CHECK(near(jx, 0.0f) && near(jy, -1.0f / 6.0f));
    haltonJitterPixels(2, jx, jy);
    CHECK(near(jx, -0.25f) && near(jy, 1.0f / 6.0f));
    bool sawLeft = false, sawRight = false, sawUp = false, sawDown = false;
    for (int index = 1; index <= 64; ++index) {
        haltonJitterPixels(index, jx, jy);
        CHECK(jx >= -0.5f && jx < 0.5f);
        CHECK(jy >= -0.5f && jy < 0.5f);
        if (jx < 0.0f) sawLeft = true;
        if (jx > 0.0f) sawRight = true;
        if (jy < 0.0f) sawDown = true;
        if (jy > 0.0f) sawUp = true;
    }
    CHECK(sawLeft && sawRight && sawUp && sawDown);
    // Output pixels -> NDC: 2 * px / size (full output spans 2 NDC units).
    CHECK(near(outputPixelJitterToNdc(0.5f, 1920), 1.0f / 1920.0f));
    CHECK(near(outputPixelJitterToNdc(-0.5f, 1080), -1.0f / 1080.0f));
    CHECK(near(outputPixelJitterToNdc(0.25f, 1280), 0.5f / 1280.0f));
    CHECK(near(outputPixelJitterToNdc(0.25f, 0), 0.0f));
}

namespace {

bool nearDouble(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

struct ProjectedPoint {
    float u = 0.0f;
    float v = 0.0f;
    float depth = 0.0f;
    float viewDepth = 0.0f;
};

ProjectedPoint projectWorldPoint(const falcon::Matrix4f& viewProj, const falcon::Matrix4f& view, float x, float y, float z) {
    const float* m = viewProj.m.data();
    const float cx = m[0] * x + m[4] * y + m[8] * z + m[12];
    const float cy = m[1] * x + m[5] * y + m[9] * z + m[13];
    const float cz = m[2] * x + m[6] * y + m[10] * z + m[14];
    const float cw = m[3] * x + m[7] * y + m[11] * z + m[15];
    const float* v = view.m.data();
    const float vz = v[2] * x + v[6] * y + v[10] * z + v[14];
    ProjectedPoint out;
    out.u = (cx / cw + 1.0f) * 0.5f;
    out.v = (cy / cw + 1.0f) * 0.5f;
    out.depth = (cz / cw + 1.0f) * 0.5f;
    out.viewDepth = -vz;
    return out;
}

}  // namespace

void test_post_process_reprojection() {
    using namespace falcon;

    // ---- presentation pacing for generated frames ----
    CHECK(nearDouble(frameGenerationPresentIntervalSeconds(0), 1.0 / 60.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentIntervalSeconds(-10), 1.0 / 60.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentIntervalSeconds(10), 1.0 / 24.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentIntervalSeconds(5000), 1.0 / 1000.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentIntervalSeconds(240), 1.0 / 240.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentIntervalSeconds(144), 1.0 / 144.0, 1e-12));
    const double interval = 1.0 / 240.0;
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(0.0, interval), interval, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(-0.01, interval), interval, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(std::nan(""), interval), interval, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(0.001, interval), interval - 0.001, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(interval, interval), 0.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(interval * 2.0, interval), 0.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(0.001, 0.0), 0.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(0.001, -0.004), 0.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(0.001, std::numeric_limits<double>::infinity()), 0.0, 1e-12));
    CHECK(nearDouble(frameGenerationPresentWaitSeconds(0.001, std::nan("")), 0.0, 1e-12));

    // ---- depth-aware full 4x4 camera reprojection ----
    const float aspect = 16.0f / 9.0f;
    const float nearPlane = 0.05f, farPlane = 512.0f;
    const Matrix4f projection = perspective(70.0f, aspect, nearPlane, farPlane);
    const float clipA = projection.m[10], clipB = projection.m[14];

    float identity[16] = {};
    for (int i = 0; i < 4; ++i) identity[i * 5] = 1.0f;
    float matrix[16];
    CHECK(composeReprojectionMatrix(identity, identity, matrix));
    for (int i = 0; i < 16; ++i) CHECK(near(matrix[i], identity[i], 1e-6f));
    float sentinel[16];
    for (int i = 0; i < 16; ++i) sentinel[i] = 7.0f;
    float singular[16] = {};
    CHECK(!composeReprojectionMatrix(identity, singular, sentinel));
    for (int i = 0; i < 16; ++i) CHECK(near(sentinel[i], 7.0f));
    CHECK(!composeReprojectionMatrix(nullptr, identity, sentinel));

    // Pure rotation: the 4x4 reprojection lands every world point exactly on its previous
    // screen position at every depth, and reports its previous window depth and view depth.
    {
        const Matrix4f prevV = viewRotation(Look{8.0f, -3.0f});
        const Matrix4f curV = viewRotation(Look{10.0f, -2.0f});
        const Matrix4f prevVP = projection * prevV;
        const Matrix4f curVP = projection * curV;
        CHECK(composeReprojectionMatrix(prevVP.m.data(), curVP.m.data(), matrix));
        const float points[][3] = {{0.0f, 0.0f, 12.0f}, {2.0f, 1.0f, 12.0f}, {-1.0f, -0.5f, 4.0f}, {0.5f, 0.25f, 48.0f}};
        for (const auto& point : points) {
            const ProjectedPoint cur = projectWorldPoint(curVP, curV, point[0], point[1], point[2]);
            const ProjectedPoint prev = projectWorldPoint(prevVP, prevV, point[0], point[1], point[2]);
            ReprojectedSample sample;
            CHECK(reprojectSampleWithDepth(matrix, cur.u, cur.v, cur.depth, 0.0f, 0.0f, 0.0f, 0.0f, clipA, clipB, sample));
            CHECK(near(sample.u, prev.u, 1e-3f) && near(sample.v, prev.v, 1e-3f));
            CHECK(near(sample.expectedDepth, prev.depth, 1e-4f));
            CHECK(near(sample.viewDepth, cur.viewDepth, 1e-3f));
        }
    }

    // Walking view bob is a view-space translation (bobTransform): the old 3x3 UV homography
    // misplaces near points by tens of pixels, while depth-aware 4x4 reprojection stays on the
    // true previous screen position (it is depth-dependent parallax, not a 2D warp).
    {
        const Look look{10.0f, -2.0f};
        const Matrix4f prevV = bobTransform(0.01f, 0.004f, 0.0f, 0.0f) * viewRotation(look);
        const Matrix4f curV = bobTransform(-0.01f, -0.004f, 0.0f, 0.0f) * viewRotation(look);
        const Matrix4f prevVP = projection * prevV;
        const Matrix4f curVP = projection * curV;
        CHECK(composeReprojectionMatrix(prevVP.m.data(), curVP.m.data(), matrix));
        float homography[16];
        CHECK(composeHistoryTransform(prevVP.m.data(), curVP.m.data(), homography));
        const auto homographyUv = [&homography](float u, float v, float& outU, float& outV) {
            const float x = homography[0] * u + homography[4] * v + homography[8];
            const float y = homography[1] * u + homography[5] * v + homography[9];
            const float w = homography[2] * u + homography[6] * v + homography[10];
            outU = x / w;
            outV = y / w;
        };
        float worstHomographyPixels = 0.0f;
        const float points[][3] = {{0.0f, 0.0f, 12.0f}, {2.0f, 1.0f, 12.0f}, {-1.0f, -0.5f, 4.0f}, {0.5f, 0.25f, 48.0f}};
        for (const auto& point : points) {
            const ProjectedPoint cur = projectWorldPoint(curVP, curV, point[0], point[1], point[2]);
            const ProjectedPoint prev = projectWorldPoint(prevVP, prevV, point[0], point[1], point[2]);
            ReprojectedSample sample;
            CHECK(reprojectSampleWithDepth(matrix, cur.u, cur.v, cur.depth, 0.0f, 0.0f, 0.0f, 0.0f, clipA, clipB, sample));
            CHECK(near(sample.u, prev.u, 1e-3f) && near(sample.v, prev.v, 1e-3f));
            CHECK(near(sample.expectedDepth, prev.depth, 1e-4f));
            float hu = 0.0f, hv = 0.0f;
            homographyUv(cur.u, cur.v, hu, hv);
            const float errorPx = std::hypot(hu - prev.u, hv - prev.v) * 1920.0f;
            worstHomographyPixels = std::max(worstHomographyPixels, errorPx);
        }
        CHECK(worstHomographyPixels > 5.0f);  // the homography approximation really is wrong under translation
    }

    // Sub-pixel projection jitter: the current sample is unjittered by the current NDC offset,
    // reprojected, and the previous NDC jitter is re-applied; previous window depth is unaffected.
    {
        Camera prevCam;
        prevCam.fov = 70.0f;
        prevCam.look = Look{8.0f, -3.0f};
        prevCam.jitterX = -0.0007f;
        prevCam.jitterY = 0.0004f;
        Camera curCam;
        curCam.fov = 70.0f;
        curCam.look = Look{10.0f, -2.0f};
        curCam.jitterX = 0.0006f;
        curCam.jitterY = -0.0005f;
        const Matrix4f prevV = viewRotation(prevCam.look);
        const Matrix4f curV = viewRotation(curCam.look);
        const Matrix4f prevVPUnjittered = perspective(prevCam.fov, aspect, nearPlane, farPlane) * prevV;
        const Matrix4f curVPUnjittered = perspective(curCam.fov, aspect, nearPlane, farPlane) * curV;
        const Matrix4f prevVPJittered = cameraProjection(prevCam, aspect, nearPlane, farPlane) * prevV;
        const Matrix4f curVPJittered = cameraProjection(curCam, aspect, nearPlane, farPlane) * curV;
        CHECK(composeReprojectionMatrix(prevVPUnjittered.m.data(), curVPUnjittered.m.data(), matrix));
        const float points[][3] = {{0.0f, 0.0f, 12.0f}, {2.0f, 1.0f, 12.0f}, {-1.0f, -0.5f, 4.0f}};
        for (const auto& point : points) {
            const ProjectedPoint curJittered = projectWorldPoint(curVPJittered, curV, point[0], point[1], point[2]);
            const ProjectedPoint prevJittered = projectWorldPoint(prevVPJittered, prevV, point[0], point[1], point[2]);
            ReprojectedSample sample;
            CHECK(reprojectSampleWithDepth(matrix, curJittered.u, curJittered.v, curJittered.depth, curCam.jitterX, curCam.jitterY, prevCam.jitterX,
                                           prevCam.jitterY, clipA, clipB, sample));
            CHECK(near(sample.u, prevJittered.u, 1e-3f) && near(sample.v, prevJittered.v, 1e-3f));
            CHECK(near(sample.expectedDepth, prevJittered.depth, 1e-4f));
        }
    }

    // A point in front of the current camera but behind the previous one cannot be reprojected.
    {
        const Matrix4f prevV = viewRotation(Look{180.0f, 0.0f});
        const Matrix4f curV = viewRotation(Look{0.0f, 0.0f});
        const Matrix4f prevVP = projection * prevV;
        const Matrix4f curVP = projection * curV;
        CHECK(composeReprojectionMatrix(prevVP.m.data(), curVP.m.data(), matrix));
        const ProjectedPoint cur = projectWorldPoint(curVP, curV, 0.0f, 0.0f, 12.0f);
        ReprojectedSample sample;
        CHECK(!reprojectSampleWithDepth(matrix, cur.u, cur.v, cur.depth, 0.0f, 0.0f, 0.0f, 0.0f, clipA, clipB, sample));
    }

    // Malformed inputs are rejected instead of producing a bogus sample.
    {
        ReprojectedSample sample;
        CHECK(!reprojectSampleWithDepth(nullptr, 0.5f, 0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, clipA, clipB, sample));
        CHECK(!reprojectSampleWithDepth(identity, std::nanf(""), 0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, clipA, clipB, sample));
        CHECK(!reprojectSampleWithDepth(identity, 0.5f, 0.5f, std::numeric_limits<float>::infinity(), 0.0f, 0.0f, 0.0f, 0.0f, clipA, clipB, sample));
    }
}

void test_post_process_options() {
    using namespace falcon;

    // Defaults: everything off, so the feature changes nothing unless the player turns it on.
    GameOptions defaults;
    CHECK(defaults.upscalingMode == UpscalingMode::Off);
    CHECK(defaults.upscalingSharpness == 50);
    CHECK(!defaults.frameGeneration && !defaults.dlss5Experimental);
    CHECK(near(defaults.frameGenerationMultiplier, 2.0f));
    const PostProcessSettings defaultSettings =
        resolvePostProcessSettings(defaults.upscalingMode, defaults.upscalingSharpness, defaults.frameGeneration, defaults.dlss5Experimental);
    CHECK(!defaultSettings.upscaling && !defaultSettings.frameGeneration && !defaultSettings.dlss5);
    CHECK(near(defaultSettings.frameGenerationMultiplier, 2.0f));  // 5th argument defaults to 2.0x

    // ---- frame generation multiplier resolution / clamping ----
    CHECK(near(resolvePostProcessSettings(UpscalingMode::Off, 50, true, false, 1.5f).frameGenerationMultiplier, 1.5f));
    CHECK(near(resolvePostProcessSettings(UpscalingMode::Off, 50, true, false, 12.0f).frameGenerationMultiplier, 12.0f));
    CHECK(near(resolvePostProcessSettings(UpscalingMode::Off, 50, true, false, 0.5f).frameGenerationMultiplier, 1.5f));
    CHECK(near(resolvePostProcessSettings(UpscalingMode::Off, 50, true, false, 40.0f).frameGenerationMultiplier, 12.0f));
    CHECK(near(resolvePostProcessSettings(UpscalingMode::Off, 50, true, false, std::nanf("")).frameGenerationMultiplier, 2.0f));
    CHECK(near(resolvePostProcessSettings(UpscalingMode::Quality, 50, true, false, 3.5f).frameGenerationMultiplier, 3.5f));

    // Round trip through the options file.
    GameOptions changed;
    changed.upscalingMode = UpscalingMode::Balanced;
    changed.upscalingSharpness = 73;
    changed.frameGeneration = true;
    changed.frameGenerationMultiplier = 3.5f;
    changed.dlss5Experimental = true;
    OptionsFile file;
    changed.save(file);
    const std::string saved = file.toString();
    CHECK(saved.find("upscalingMode") != std::string::npos);
    CHECK(saved.find("upscalingSharpness") != std::string::npos);
    CHECK(saved.find("frameGeneration") != std::string::npos);
    CHECK(saved.find("frameGenerationMultiplier:3.5000") != std::string::npos);
    CHECK(saved.find("dlss5Experimental") != std::string::npos);
    GameOptions back;
    back.load(OptionsFile::parse(saved));
    CHECK(back.upscalingMode == UpscalingMode::Balanced);
    CHECK(back.upscalingSharpness == 73);
    CHECK(back.frameGeneration && back.dlss5Experimental);
    CHECK(near(back.frameGenerationMultiplier, 3.5f));
    const PostProcessSettings backSettings =
        resolvePostProcessSettings(back.upscalingMode, back.upscalingSharpness, back.frameGeneration, back.dlss5Experimental, back.frameGenerationMultiplier);
    CHECK(backSettings.dlss5 && backSettings.upscaling && backSettings.upscalingMode == UpscalingMode::Balanced);
    CHECK(backSettings.frameGeneration && backSettings.temporalAccumulation && backSettings.jitterAware);
    CHECK(near(backSettings.sharpness, 0.73f));
    CHECK(near(backSettings.frameGenerationMultiplier, 3.5f));
    const RenderSize backInternal = computeRenderSize(1920, 1080, backSettings.upscalingMode);
    CHECK(backInternal.width == 1286 && backInternal.height == 724);

    // Half-step multipliers (the slider's 3..24 indices / 2) all survive the round trip.
    for (int step = 3; step <= 24; ++step) {
        GameOptions halfStep;
        halfStep.frameGenerationMultiplier = static_cast<float>(step) / 2.0f;
        OptionsFile halfFile;
        halfStep.save(halfFile);
        GameOptions halfBack;
        halfBack.load(OptionsFile::parse(halfFile.toString()));
        CHECK(near(halfBack.frameGenerationMultiplier, static_cast<float>(step) / 2.0f));
    }

    // Damaged or out-of-range values fall back to defaults or clamp instead of breaking anything.
    GameOptions safe;
    safe.load(OptionsFile::parse("upscalingMode:9\nupscalingSharpness:400\nframeGeneration:bogus\ndlss5Experimental:true\n"));
    CHECK(safe.upscalingMode == UpscalingMode::Off);  // out of range keeps the default
    CHECK(safe.upscalingSharpness == 100);
    CHECK(!safe.frameGeneration && safe.dlss5Experimental);  // a damaged bool keeps the default (off)
    CHECK(near(safe.frameGenerationMultiplier, 2.0f));  // missing key keeps the 2.0x default
    safe.load(OptionsFile::parse("upscalingMode:2\nupscalingSharpness:-20\nframeGeneration:false\ndlss5Experimental:false\n"));
    CHECK(safe.upscalingMode == UpscalingMode::Balanced);
    CHECK(safe.upscalingSharpness == 0);
    CHECK(!safe.frameGeneration && !safe.dlss5Experimental);
    // Multiplier damage: out-of-range clamps to 1.5..12, unparsable falls back to 2.0.
    safe.load(OptionsFile::parse("frameGenerationMultiplier:0.25\n"));
    CHECK(near(safe.frameGenerationMultiplier, 1.5f));
    safe.load(OptionsFile::parse("frameGenerationMultiplier:999\n"));
    CHECK(near(safe.frameGenerationMultiplier, 12.0f));
    safe.load(OptionsFile::parse("frameGenerationMultiplier:-4\n"));
    CHECK(near(safe.frameGenerationMultiplier, 1.5f));
    GameOptions bogusMul;
    bogusMul.load(OptionsFile::parse("frameGenerationMultiplier:bogus\n"));
    CHECK(near(bogusMul.frameGenerationMultiplier, 2.0f));  // unparsable text keeps the default
    GameOptions nanMul;
    nanMul.load(OptionsFile::parse("frameGenerationMultiplier:nan\n"));
    CHECK(near(nanMul.frameGenerationMultiplier, 2.0f));  // NaN falls back to the default
    // DLSS 5 saved alone still resolves to a working upscale + frame generation configuration.
    GameOptions dlssOnly;
    dlssOnly.load(OptionsFile::parse("dlss5Experimental:true\n"));
    CHECK(dlssOnly.upscalingMode == UpscalingMode::Off);
    const PostProcessSettings implied =
        resolvePostProcessSettings(dlssOnly.upscalingMode, dlssOnly.upscalingSharpness, dlssOnly.frameGeneration, dlssOnly.dlss5Experimental);
    CHECK(implied.dlss5 && implied.upscaling && implied.upscalingMode == UpscalingMode::Quality && implied.frameGeneration);
}
