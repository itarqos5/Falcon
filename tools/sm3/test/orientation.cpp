// The game's own shaders through a framebuffer texture, in the OpenGL layout (needs the game's translated shader cache in
// %LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9).
// (Without it the blur turns an uploaded texture over: it expects to read what was drawn into one.)
#include "../../../src/d3d9/d3d9_state.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace gl = falcon::gl;

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!glfwInit()) return 2;
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(64, 64, "orientation", nullptr, nullptr);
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
    const gl::GLuint blur = build("// vk:blur.vert\n", "// vk:blur.frag\n");  // the game's own shader
    if (blur == 0) { std::printf("FAIL link\n"); return 1; }

    // source: bottom half red, top half green (OpenGL: the first row uploaded is the bottom)
    std::vector<unsigned char> pixels(64 * 64 * 4, 255);
    for (int i = 0; i < 64 * 64; ++i) {
        pixels[i * 4] = i < 64 * 32 ? 255 : 0;
        pixels[i * 4 + 1] = i < 64 * 32 ? 0 : 255;
        pixels[i * 4 + 2] = 0;
    }
    gl::GLuint textures[2] = {}, framebuffer = 0, vao = 0;
    gl::GenTextures(2, textures);
    for (int i = 0; i < 2; ++i) {
        gl::BindTexture(gl::TEXTURE_2D, textures[i]);
        gl::TexImage2D(gl::TEXTURE_2D, 0, gl::RGBA8, 64, 64, 0, gl::RGBA, gl::UNSIGNED_BYTE, i == 0 ? pixels.data() : nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, gl::NEAREST);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, gl::NEAREST);
    }
    gl::GenFramebuffers(1, &framebuffer);
    gl::BindFramebuffer(gl::FRAMEBUFFER, framebuffer);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, textures[1], 0);
    gl::GenVertexArrays(1, &vao);
    gl::BindVertexArray(vao);
    gl::UseProgram(blur);
    gl::Uniform2f(gl::GetUniformLocation(blur, "uInSize"), 64, 64);
    gl::Uniform2f(gl::GetUniformLocation(blur, "uBlurDir"), 0, 0);
    gl::Uniform1f(gl::GetUniformLocation(blur, "uRadius"), 1);
    gl::Uniform1i(gl::GetUniformLocation(blur, "uInput"), 0);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::BLEND);
    gl::Viewport(0, 0, 64, 64);

    int failures = 0;
    const auto expect = [&](const char* what, int y, int r, int g, int b) {
        unsigned char px[4] = {};
        gl::ReadPixels(32, y, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
        const bool good = std::abs(px[0] - r) < 8 && std::abs(px[1] - g) < 8 && std::abs(px[2] - b) < 8;
        std::printf("%s %-34s %d %d %d\n", good ? "ok  " : "FAIL", what, px[0], px[1], px[2]);
        failures += good ? 0 : 1;
    };

    gl::BindTexture(gl::TEXTURE_2D, textures[0]);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    expect("texture: bottom", 16, 255, 0, 0);
    expect("texture: top", 48, 0, 255, 0);
    // a scissored clear of the bottom 8 rows of the texture
    gl::Enable(gl::SCISSOR_TEST);
    gl::Scissor(0, 0, 64, 8);
    gl::ClearColor(0, 0, 1, 1);
    gl::Clear(gl::COLOR_BUFFER_BIT);
    gl::Disable(gl::SCISSOR_TEST);
    expect("texture: scissored clear", 4, 0, 0, 255);
    expect("texture: above the clear", 16, 255, 0, 0);
    // that texture onto the screen
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::BindTexture(gl::TEXTURE_2D, textures[1]);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    expect("screen: clear stays at the bottom", 4, 0, 0, 255);
    expect("screen: bottom", 16, 255, 0, 0);
    expect("screen: top", 48, 0, 255, 0);
    return failures == 0 ? 0 : 1;
}
