// glBlitFramebuffer of a depth attachment: how the Iris pipeline fills depthtex1.
#include "../../../src/d3d9/d3d9_state.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

namespace gl = falcon::gl;

// depth.exe [dir holding the translated shadowcmp.*.hlsl]: also checks sampler2DShadow
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!glfwInit()) return 2;
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(64, 64, "depth", nullptr, nullptr);
    std::string why;
    if (window == nullptr || !falcon::d3d9::compilerAvailable(&why) ||
        !falcon::d3d9::createDevice(glfwGetWin32Window(window), 64, 64, false, false, why)) {
        std::printf("no Direct3D 9: %s\n", why.c_str());
        return 2;
    }
    falcon::d3d9::resetGlState();
    falcon::d3d9::installGlFunctions();
    falcon::d3d9::createDummyTextures();

    const auto build = [](const char* v, const char* f) {
        const gl::GLuint program = gl::CreateProgram();
        for (const auto& [type, text] : {std::pair{gl::VERTEX_SHADER, v}, std::pair{gl::FRAGMENT_SHADER, f}}) {
            const gl::GLuint shader = gl::CreateShader(type);
            gl::ShaderSource(shader, 1, &text, nullptr);
            gl::CompileShader(shader);
            gl::AttachShader(program, shader);
        }
        gl::LinkProgram(program);
        gl::GLint ok = 0;
        gl::GetProgramiv(program, gl::LINK_STATUS, &ok);
        return ok != 0 ? program : 0;
    };
    const char* const vertex = R"(// falcon-hlsl
uniform float falconFlipY;
struct SPIRV_Cross_Input { float2 falconCorner : TEXCOORD0; };
void main(SPIRV_Cross_Input i, out float4 position : POSITION, out float2 uv : TEXCOORD0) {
    uv = i.falconCorner;
    position = float4(uv * 2.0 - 1.0, 0.5, 1.0);
    position.y *= falconFlipY;
}
)";
    // depth rises from the bottom row to the top one
    const gl::GLuint gradient = build(vertex, R"(// falcon-hlsl
void main(float2 uv : TEXCOORD0, out float4 c : COLOR0, out float z : DEPTH) { c = 1.0; z = uv.y; }
)");
    const gl::GLuint show = build(vertex, R"(// falcon-hlsl
sampler2D depth : register(s0);
void main(float2 uv : TEXCOORD0, out float4 c : COLOR0) { c = float4(tex2D(depth, uv).r, 0.0, 0.0, 1.0); }
)");
    if (gradient == 0 || show == 0) { std::printf("FAIL link\n"); return 1; }

    gl::GLuint textures[2] = {}, framebuffers[2] = {}, vao = 0;
    gl::GenTextures(2, textures);
    gl::GenFramebuffers(2, framebuffers);
    for (int i = 0; i < 2; ++i) {
        gl::BindTexture(gl::TEXTURE_2D, textures[i]);
        gl::TexImage2D(gl::TEXTURE_2D, 0, 0x81A6, 64, 64, 0, 0x1902, 0x1406, nullptr);
        gl::BindFramebuffer(gl::FRAMEBUFFER, framebuffers[i]);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, 0x8D00, gl::TEXTURE_2D, textures[i], 0);
        gl::Clear(gl::DEPTH_BUFFER_BIT);
    }
    gl::GenVertexArrays(1, &vao);
    gl::BindVertexArray(vao);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Viewport(0, 0, 64, 64);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(0x0207);
    gl::DepthMask(gl::TRUE_);
    gl::BindFramebuffer(gl::FRAMEBUFFER, framebuffers[0]);
    gl::UseProgram(gradient);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);

    gl::BindFramebuffer(0x8CA8, framebuffers[0]);
    gl::BindFramebuffer(0x8CA9, framebuffers[1]);
    gl::BlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, gl::DEPTH_BUFFER_BIT, 0x2600);
    // the copy must be its own: clearing the source afterwards leaves it alone
    gl::BindFramebuffer(gl::FRAMEBUFFER, framebuffers[0]);
    gl::Clear(gl::DEPTH_BUFFER_BIT);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::Disable(gl::DEPTH_TEST);
    gl::UseProgram(show);
    gl::Uniform1i(gl::GetUniformLocation(show, "depth"), 0);

    int failures = 0;
    for (int which = 1; which >= 0; --which) {
        gl::BindTexture(gl::TEXTURE_2D, textures[which]);
        gl::DrawArrays(gl::TRIANGLES, 0, 3);
        for (const int y : {8, 56}) {
            unsigned char px[4] = {};
            gl::ReadPixels(32, y, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
            const int want = which == 1 ? (y * 255 + 127) / 64 : 255;
            const bool good = std::abs(px[0] - want) <= 4;
            std::printf("%s %s row %d: %d (want %d)\n", good ? "ok  " : "FAIL", which == 1 ? "copy  " : "source", y, px[0], want);
            failures += good ? 0 : 1;
        }
    }
    if (argc > 1) {  // textures[1] still holds the gradient: compare it with 0.5
        const auto read = [&](const char* name) {
            std::ifstream in(std::string(argv[1]) + "/" + name, std::ios::binary);
            std::stringstream text;
            text << in.rdbuf();
            return text.str();
        };
        const std::string v = read("shadowcmp.vert.hlsl"), f = read("shadowcmp.frag.hlsl");
        const gl::GLuint compare = build(v.c_str(), f.c_str());
        if (compare == 0) { std::printf("FAIL link shadowcmp\n"); return 1; }
        gl::UseProgram(compare);
        gl::Uniform1i(gl::GetUniformLocation(compare, "depth"), 0);
        gl::Uniform1f(gl::GetUniformLocation(compare, "falconFlipY"), 1.0f);
        gl::BindTexture(gl::TEXTURE_2D, textures[1]);
        gl::DrawArrays(gl::TRIANGLES, 0, 3);
        for (const int y : {8, 56}) {
            unsigned char px[4] = {};
            gl::ReadPixels(32, y, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
            const int want = y < 32 ? 0 : 255;  // GL_LEQUAL: lit where 0.5 <= stored depth
            const bool good = px[0] == want && px[1] == want && px[2] == want;
            std::printf("%s shadow row %d: %d %d %d (want %d)\n", good ? "ok  " : "FAIL", y, px[0], px[1], px[2], want);
            failures += good ? 0 : 1;
        }
    }
    if (argc > 1) {  // textures[1] still holds the gradient: compare it with 0.5
        const auto read = [&](const char* name) {
            std::ifstream in(std::string(argv[1]) + "/" + name, std::ios::binary);
            std::stringstream text;
            text << in.rdbuf();
            return text.str();
        };
        const std::string v = read("shadowcmp.vert.hlsl"), f = read("shadowcmp.frag.hlsl");
        const gl::GLuint compare = build(v.c_str(), f.c_str());
        if (compare == 0) { std::printf("FAIL link shadowcmp\n"); return 1; }
        gl::UseProgram(compare);
        gl::Uniform1i(gl::GetUniformLocation(compare, "depth"), 0);
        gl::Uniform1f(gl::GetUniformLocation(compare, "falconFlipY"), 1.0f);
        gl::BindTexture(gl::TEXTURE_2D, textures[1]);
        gl::DrawArrays(gl::TRIANGLES, 0, 3);
        for (const int y : {8, 56}) {
            unsigned char px[4] = {};
            gl::ReadPixels(32, y, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
            const int want = y < 32 ? 0 : 255;  // GL_LEQUAL: lit where 0.5 <= stored depth
            const bool good = px[0] == want && px[1] == want && px[2] == want;
            std::printf("%s shadow row %d: %d %d %d (want %d)\n", good ? "ok  " : "FAIL", y, px[0], px[1], px[2], want);
            failures += good ? 0 : 1;
        }
    }
    if (argc > 1) {  // textures[1] still holds the gradient: compare it with 0.5
        const auto read = [&](const char* name) {
            std::ifstream in(std::string(argv[1]) + "/" + name, std::ios::binary);
            std::stringstream text;
            text << in.rdbuf();
            return text.str();
        };
        const std::string v = read("shadowcmp.vert.hlsl"), f = read("shadowcmp.frag.hlsl");
        const gl::GLuint compare = build(v.c_str(), f.c_str());
        if (compare == 0) { std::printf("FAIL link shadowcmp\n"); return 1; }
        gl::UseProgram(compare);
        gl::Uniform1i(gl::GetUniformLocation(compare, "depth"), 0);
        gl::Uniform1f(gl::GetUniformLocation(compare, "falconFlipY"), 1.0f);
        gl::BindTexture(gl::TEXTURE_2D, textures[1]);
        gl::DrawArrays(gl::TRIANGLES, 0, 3);
        for (const int y : {8, 56}) {
            unsigned char px[4] = {};
            gl::ReadPixels(32, y, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
            const int want = y < 32 ? 0 : 255;  // GL_LEQUAL: lit where 0.5 <= stored depth
            const bool good = px[0] == want && px[1] == want && px[2] == want;
            std::printf("%s shadow row %d: %d %d %d (want %d)\n", good ? "ok  " : "FAIL", y, px[0], px[1], px[2], want);
            failures += good ? 0 : 1;
        }
    }
    if (argc > 1) {  // textures[1] still holds the gradient: compare it with 0.5
        const auto read = [&](const char* name) {
            std::ifstream in(std::string(argv[1]) + "/" + name, std::ios::binary);
            std::stringstream text;
            text << in.rdbuf();
            return text.str();
        };
        const std::string v = read("shadowcmp.vert.hlsl"), f = read("shadowcmp.frag.hlsl");
        const gl::GLuint compare = build(v.c_str(), f.c_str());
        if (compare == 0) { std::printf("FAIL link shadowcmp\n"); return 1; }
        gl::UseProgram(compare);
        gl::Uniform1i(gl::GetUniformLocation(compare, "depth"), 0);
        gl::Uniform1f(gl::GetUniformLocation(compare, "falconFlipY"), 1.0f);
        gl::BindTexture(gl::TEXTURE_2D, textures[1]);
        gl::DrawArrays(gl::TRIANGLES, 0, 3);
        for (const int y : {8, 56}) {
            unsigned char px[4] = {};
            gl::ReadPixels(32, y, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
            const int want = y < 32 ? 0 : 255;  // GL_LEQUAL: lit where 0.5 <= stored depth
            const bool good = px[0] == want && px[1] == want && px[2] == want;
            std::printf("%s shadow row %d: %d %d %d (want %d)\n", good ? "ok  " : "FAIL", y, px[0], px[1], px[2], want);
            failures += good ? 0 : 1;
        }
    }
    return failures == 0 ? 0 : 1;
}
