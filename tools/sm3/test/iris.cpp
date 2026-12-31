// Runs the real IrisPipeline with a shader pack on the Direct3D 9 backend, over a synthetic scene (no Minecraft assets), and saves the frame.
//   falcon_d3d9_iris_test <shaderpacks dir> <pack.zip> <out.png>
// (translated programs are read from the game's cache in %LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9).
// What the pack's full-screen programs make of the scene is real; the scene itself (colour and depth) stands in for the gbuffers.
#include "../../../src/d3d9/d3d9_state.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/world/mesher.hpp"
#include "falcon/shaderpacks/iris_programs.hpp"
#include "falcon/shaderpacks/iris_uniforms.hpp"
#include "falcon/shaderpacks/shader_packs.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gl = falcon::gl;

namespace {

constexpr int kWidth = 854, kHeight = 480;
const int kFrames = std::getenv("FALCON_TEST_FRAMES") ? std::atoi(std::getenv("FALCON_TEST_FRAMES")) : 8;

const char* const kSceneVertex = R"(// falcon-hlsl
uniform float falconFlipY;
uniform float4 gl_HalfPixel;
struct SPIRV_Cross_Input { float2 falconCorner : TEXCOORD0; };  // (the shape the translator writes, which linking looks for)
void main(SPIRV_Cross_Input input, out float4 position : POSITION, out float2 uv : TEXCOORD0) {
    float2 corner = input.falconCorner;
    uv = corner;
    position = float4(corner * 2.0 - 1.0, 0.5, 1.0);
    position.x -= gl_HalfPixel.x;
    position.y = position.y * falconFlipY + gl_HalfPixel.y;
}
)";

// A floor, a few boxes and a sky, ray cast; colour in linear light, depth as OpenGL would have stored it.
const char* const kSceneFragment = R"(// falcon-hlsl
uniform float4 right, up, forward_, sun, planes;

float box(float3 o, float3 d, float3 lo, float3 hi, out float3 normal) {
    float3 inv = 1.0 / d;
    float3 a = (lo - o) * inv, b = (hi - o) * inv;
    float3 t0 = min(a, b), t1 = max(a, b);
    float enter = max(max(t0.x, t0.y), t0.z), leave = min(min(t1.x, t1.y), t1.z);
    normal = -sign(d) * step(t0.yzx, t0.xyz) * step(t0.zxy, t0.xyz);
    return (enter < leave && enter > 0.001) ? enter : 1e6;
}

float trace(float3 o, float3 d, out float3 normal, out float3 albedo) {
    float best = 1e6;
    normal = float3(0, 1, 0);
    albedo = 0;
    float floorAt = d.y < -1e-4 ? (-4.0 - o.y) / d.y : 1e6;
    if (floorAt > 0.001 && floorAt < 200.0) {
        best = floorAt;
        float2 cell = floor(o.xz + d.xz * floorAt);
        albedo = lerp(float3(0.10, 0.23, 0.04), float3(0.15, 0.31, 0.06), frac((cell.x + cell.y) * 0.5) * 2.0);
    }
    float3 n;
    float t = box(o, d, float3(-5, -4, -13), float3(-2, 0, -10), n);
    if (t < best) { best = t; normal = n; albedo = float3(0.25, 0.25, 0.27); }
    t = box(o, d, float3(1, -4, -18), float3(4, 3, -15), n);
    if (t < best) { best = t; normal = n; albedo = float3(0.33, 0.14, 0.07); }
    t = box(o, d, float3(2, -4, -9), float3(3, -3, -8), n);
    if (t < best) { best = t; normal = n; albedo = float3(0.75, 0.55, 0.08); }
    return best;
}

void main(float2 uv : TEXCOORD0, out float4 color : COLOR0, out float depth : DEPTH) {
    float2 p = uv * 2.0 - 1.0;
    float3 d = normalize(forward_.xyz + right.xyz * (p.x * planes.z) + up.xyz * (p.y * planes.w));
    float3 normal, albedo, n2, a2;
    float t = trace(float3(0, 0, 0), d, normal, albedo);
    if (t > 1e5) {
        color = float4(lerp(float3(0.42, 0.58, 0.85), float3(0.08, 0.18, 0.55), saturate(d.y * 2.5)), 1.0);
        depth = 1.0;
        return;
    }
    float3 hit = d * t;
    float lit = max(dot(normal, sun.xyz), 0.0);
    if (lit > 0.0 && trace(hit + normal * 0.01, sun.xyz, n2, a2) < 1e5) lit = 0.0;
    color = float4(albedo * (float3(0.22, 0.27, 0.40) + float3(1.25, 1.10, 0.85) * lit), 1.0);
    float z = t * dot(d, forward_.xyz), nearAt = planes.x, farAt = planes.y;
    depth = saturate(0.5 * (farAt + nearAt) / (farAt - nearAt) - farAt * nearAt / ((farAt - nearAt) * z) + 0.5);
}
)";

gl::GLuint sceneProgram() {
    const gl::GLuint program = gl::CreateProgram();
    for (const auto& [type, text] : {std::pair{gl::VERTEX_SHADER, kSceneVertex}, std::pair{gl::FRAGMENT_SHADER, kSceneFragment}}) {
        const gl::GLuint shader = gl::CreateShader(type);
        gl::ShaderSource(shader, 1, &text, nullptr);
        gl::CompileShader(shader);
        char log[600] = {};
        gl::GetShaderInfoLog(shader, sizeof log, nullptr, log);
        gl::GLint ok = 0;
        gl::GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
        if (ok == 0) std::printf("scene shader: %s\n", log);
        gl::AttachShader(program, shader);
    }
    gl::LinkProgram(program);
    gl::GLint ok = 0;
    gl::GetProgramiv(program, gl::LINK_STATUS, &ok);
    return ok != 0 ? program : 0;
}

// FALCON_TEST_TERRAIN: real chunk geometry drawn through the pack's gbuffers and shadow programs, the way the world renderer draws it.
struct Terrain {
    gl::GLuint vao = 0;
    gl::GLsizei indices = 0;
    gl::GLuint lightmap = 0;
};

Terrain makeTerrain() {
    std::vector<falcon::MeshVertex> vertices;
    // Faces: 1 = +x, 2 = -x, 3 = +y, 4 = -y, 5 = +z, 6 = -z, as the pack's falconFaceNormal reads the byte.
    const auto quad = [&](std::array<std::array<float, 3>, 4> p, int face) {
        const int uv[4][2] = {{0, 0}, {0, 1024}, {1024, 1024}, {1024, 0}};
        for (int i = 0; i < 4; ++i) {
            falcon::MeshVertex v{};
            v.x = static_cast<std::int16_t>(p[i][0] * 1024);
            v.y = static_cast<std::int16_t>(p[i][1] * 1024);
            v.z = static_cast<std::int16_t>(p[i][2] * 1024);
            v.u = static_cast<std::int16_t>(uv[i][0]);
            v.v = static_cast<std::int16_t>(uv[i][1]);
            v.r = v.g = v.b = 255;
            v.shade = 255;
            v.sky = 255;
            v.face = static_cast<std::uint8_t>(face);
            vertices.push_back(v);
        }
    };
    // (the section's corner is at x -8, y -4, z -16 from the camera)
    for (int x = 0; x < 15; ++x) {
        for (int z = 0; z < 15; ++z) {
            const float a = static_cast<float>(x), b = static_cast<float>(z);
            quad({{{a, 0, b}, {a, 0, b + 1}, {a + 1, 0, b + 1}, {a + 1, 0, b}}}, 3);
        }
    }
    for (const auto& [x, z, h] : {std::array<int, 3>{3, 4, 3}, {10, 2, 6}, {9, 9, 1}}) {
        const float x0 = static_cast<float>(x), x1 = x0 + 2, z0 = static_cast<float>(z), z1 = z0 + 2, y = static_cast<float>(h);
        quad({{{x0, y, z0}, {x0, y, z1}, {x1, y, z1}, {x1, y, z0}}}, 3);
        quad({{{x0, y, z1}, {x0, 0, z1}, {x1, 0, z1}, {x1, y, z1}}}, 5);
        quad({{{x1, y, z0}, {x1, 0, z0}, {x0, 0, z0}, {x0, y, z0}}}, 6);
        quad({{{x1, y, z1}, {x1, 0, z1}, {x1, 0, z0}, {x1, y, z0}}}, 1);
        quad({{{x0, y, z0}, {x0, 0, z0}, {x0, 0, z1}, {x0, y, z1}}}, 2);
    }
    std::vector<std::uint16_t> indices;
    for (std::size_t q = 0; q < vertices.size() / 4; ++q) {
        for (const int i : {0, 1, 2, 0, 2, 3}) indices.push_back(static_cast<std::uint16_t>(q * 4 + i));
    }
    Terrain out;
    out.indices = static_cast<gl::GLsizei>(indices.size());
    gl::GLuint buffers[2] = {};
    gl::GenVertexArrays(1, &out.vao);
    gl::BindVertexArray(out.vao);
    gl::GenBuffers(2, buffers);
    gl::BindBuffer(gl::ARRAY_BUFFER, buffers[0]);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(falcon::MeshVertex)), vertices.data(), gl::STATIC_DRAW);
    const auto attribute = [&](int at, int size, gl::GLenum type, int normalized, int offset) {
        gl::EnableVertexAttribArray(at);
        gl::VertexAttribPointer(at, size, type, normalized, sizeof(falcon::MeshVertex), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(offset)));
    };
    attribute(0, 4, gl::SHORT, 0, 0);
    attribute(1, 2, gl::SHORT, 0, 8);
    attribute(2, 4, gl::UNSIGNED_BYTE, 1, 12);
    attribute(3, 4, gl::UNSIGNED_BYTE, 1, 16);
    attribute(4, 1, gl::SHORT, 0, 6);
    attribute(5, 1, gl::UNSIGNED_BYTE, 1, 18);
    attribute(6, 1, gl::UNSIGNED_BYTE, 1, 19);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, buffers[1]);
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(indices.size() * 2), indices.data(), gl::STATIC_DRAW);
    gl::BindVertexArray(0);

    const std::vector<unsigned char> white(16 * 16 * 4, 255);
    gl::GenTextures(1, &out.lightmap);
    gl::BindTexture(gl::TEXTURE_2D, out.lightmap);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), 16, 16, 0, gl::RGBA, gl::UNSIGNED_BYTE, white.data());
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    return out;
}

void drawTerrain(falcon::IrisPipeline& pipeline, const Terrain& terrain) {
    const falcon::BlockAtlasLayers atlas{16, 1, [](int) {
        falcon::Image image{16, 16, std::vector<unsigned char>(16 * 16 * 4, 255)};
        for (std::size_t i = 0; i < 16 * 16; ++i) {
            const bool odd = ((i % 16) / 4 + (i / 64)) % 2 != 0;
            image.rgba[i * 4] = odd ? 150 : 110;
            image.rgba[i * 4 + 1] = odd ? 150 : 110;
            image.rgba[i * 4 + 2] = odd ? 150 : 110;
        }
        return image;
    }};
    const auto draw = [&] {
        pipeline.setChunkOffset(-8.0f, -4.0f, -16.0f);
        gl::DrawElements(gl::TRIANGLES, terrain.indices, gl::UNSIGNED_SHORT, nullptr);
    };
    gl::BindVertexArray(terrain.vao);
    pipeline.beginShadow();
    if (pipeline.useShadow(false)) {
        draw();
        pipeline.copyShadowOpaqueDepth();
    }
    pipeline.endShadow();
    pipeline.beginGeometry(kWidth, kHeight, atlas, terrain.lightmap);
    gl::BindVertexArray(terrain.vao);
    if (!pipeline.useTerrain(false)) std::printf("no terrain program\n");
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(0x0203);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::CULL_FACE);
    draw();
    pipeline.runDeferred();
    pipeline.endGeometry();
    gl::BindVertexArray(0);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4 || !glfwInit()) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(kWidth, kHeight, "iris test", nullptr, nullptr);
    std::string why;
    if (window == nullptr || !falcon::d3d9::compilerAvailable(&why) ||
        !falcon::d3d9::createDevice(glfwGetWin32Window(window), kWidth, kHeight, false, false, why)) {
        std::printf("no Direct3D 9: %s\n", why.c_str());
        return 2;
    }
    falcon::d3d9::resetGlState();
    falcon::d3d9::installGlFunctions();
    falcon::d3d9::createDummyTextures();

    falcon::ShaderPacks packs(argv[1]);
    const falcon::ShaderPackInfo* pack = packs.find(argv[2]);
    if (pack == nullptr) {
        std::printf("pack not found\n");
        return 2;
    }
    falcon::IrisPipeline pipeline;
    std::string error;
    pipeline.setProperties(falcon::readIrisProperties(packs, *pack));
    if (!pipeline.load(falcon::readIrisPrograms(packs, *pack), argv[2], error)) {
        std::printf("the pack did not load: %s\n", error.c_str());
        return 1;
    }
    pipeline.setProperties(falcon::readIrisProperties(packs, *pack));
    pipeline.setCustomTextures(falcon::readIrisTextures(packs, *pack));

    gl::GLuint vao = 0;
    gl::GenVertexArrays(1, &vao);
    const gl::GLuint scene = sceneProgram();
    if (scene == 0) {
        std::printf("the scene program did not link\n");
        return 1;
    }

    falcon::IrisFrame frame;
    const falcon::Matrix4f projection = falcon::perspective(70.0f, static_cast<float>(kWidth) / kHeight, 0.05f, 512.0f);
    frame.projection = projection;  // (the camera looks along -Z: the view matrix is the identity)
    frame.camera = {0.0f, 70.0f, 0.0f};
    frame.skyColor = {0.47f, 0.65f, 1.0f};
    frame.fogColor = {0.75f, 0.85f, 1.0f};
    frame.sunAngle = 0.9f;
    frame.worldTime = 3400;
    frame.farPlane = 512.0f;
    const auto computed = falcon::readIrisComputedValues(packs, *pack);
    // The direction the pipeline puts the sun in for this angle, roughly: high, to the side.
    const float sun[3] = {std::cos(frame.sunAngle) * 0.8f, std::sin(frame.sunAngle), 0.45f};
    const float length = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);

    const bool real = std::getenv("FALCON_TEST_TERRAIN") != nullptr;
    const Terrain terrain = real ? makeTerrain() : Terrain{};
    for (int i = 0; i < kFrames; ++i) {  // (several frames: the packs' temporal passes settle)
        if (i > 0) falcon::d3d9::presentDevice();
        frame.frameCounter = i;
        frame.time = 10.0f + i * 0.02f;
        pipeline.setComputedValues(computed);
        pipeline.setFrame(frame);
        pipeline.beginScene(kWidth, kHeight);

        if (real) {
            drawTerrain(pipeline, terrain);
            pipeline.finishScene(kWidth, kHeight, frame);
            continue;
        }
        gl::BindVertexArray(vao);
        gl::UseProgram(scene);
        const auto set = [&](const char* name, float x, float y, float z, float w) { gl::Uniform4f(gl::GetUniformLocation(scene, name), x, y, z, w); };
        set("right", 1, 0, 0, 0);
        set("up", 0, 1, 0, 0);
        set("forward_", 0, 0, -1, 0);
        set("sun", sun[0] / length, sun[1] / length, sun[2] / length, 0);
        set("planes", 0.05f, 512.0f, 1.0f / projection.m[0], 1.0f / projection.m[5]);
        gl::Disable(gl::CULL_FACE);
        gl::Disable(gl::BLEND);
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthFunc(0x0207);
        gl::DepthMask(gl::TRUE_);
        gl::DrawArrays(gl::TRIANGLES, 0, 3);
        gl::DepthFunc(0x0203);

        pipeline.finishScene(kWidth, kHeight, frame);
    }

    std::vector<unsigned char> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::ReadPixels(0, 0, kWidth, kHeight, gl::RGBA, gl::UNSIGNED_BYTE, pixels.data());
    falcon::Image image{kWidth, kHeight, std::move(pixels)};
    image.flipVertical();
    for (std::size_t at = 3; at < image.rgba.size(); at += 4) image.rgba[at] = 255;
    if (!falcon::writePng(argv[3], kWidth, kHeight, image.rgba.data())) return 1;
    std::printf("wrote %s\n", argv[3]);
    return 0;
}
