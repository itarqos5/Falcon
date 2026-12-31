// Draws translated programs through the Direct3D 9 backend with nothing but gl:: calls, and reads the pixels back.
//   falcon_d3d9_pack_test <dir with a|b|c.vert|frag.hlsl> [dir of a translated pack, to compile and link its full-screen programs]
#include "../../../src/d3d9/d3d9_state.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace gl = falcon::gl;

namespace {

int failures = 0;

std::string slurp(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// A linked program, or 0 with the reason in `why`.
gl::GLuint build(const std::filesystem::path& base, std::string& why) {
    const gl::GLuint program = gl::CreateProgram();
    for (const auto& [type, extension] : {std::pair{gl::VERTEX_SHADER, ".vert.hlsl"}, std::pair{gl::FRAGMENT_SHADER, ".frag.hlsl"}}) {
        const std::string source = slurp(base.string() + extension);
        const char* text = source.c_str();
        const gl::GLuint shader = gl::CreateShader(type);
        gl::ShaderSource(shader, 1, &text, nullptr);
        gl::CompileShader(shader);
        gl::GLint ok = 0;
        gl::GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
        if (ok == 0) {
            char log[600] = {};
            gl::GetShaderInfoLog(shader, sizeof log, nullptr, log);
            why = log;
            return 0;
        }
        gl::AttachShader(program, shader);
    }
    gl::LinkProgram(program);
    gl::GLint ok = 0;
    gl::GetProgramiv(program, gl::LINK_STATUS, &ok);
    if (ok != 0) return program;
    char log[600] = {};
    gl::GetProgramInfoLog(program, sizeof log, nullptr, log);
    why = log;
    return 0;
}

gl::GLuint texture(int width, int height, gl::GLenum format) {
    gl::GLuint id = 0;
    gl::GenTextures(1, &id);
    gl::BindTexture(gl::TEXTURE_2D, id);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(format), width, height, 0, gl::RGBA, gl::FLOAT, nullptr);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::NEAREST));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::NEAREST));
    return id;
}

// The pixel (x, row of the surface's memory) of a render target, as floats.
void read(IDirect3DSurface9* surface, int x, int row, float out[4]) {
    auto& d = falcon::d3d9::device();
    D3DSURFACE_DESC desc{};
    surface->GetDesc(&desc);
    IDirect3DSurface9* copy = nullptr;
    d.dev->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr);
    D3DLOCKED_RECT locked{};
    if (copy == nullptr || FAILED(d.dev->GetRenderTargetData(surface, copy)) || FAILED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
        std::printf("cannot read a target back\n");
        ++failures;
        return;
    }
    const auto* at = static_cast<const unsigned char*>(locked.pBits) + row * locked.Pitch;
    if (desc.Format == D3DFMT_A16B16G16R16F) {
        const auto* half = reinterpret_cast<const unsigned short*>(at) + x * 4;
        for (int i = 0; i < 4; ++i) {
            const int e = (half[i] >> 10) & 31, m = half[i] & 1023;
            out[i] = (half[i] & 0x8000 ? -1.0f : 1.0f) * (e == 0 ? std::ldexp(float(m), -24) : std::ldexp(float(m + 1024), e - 25));
        }
    } else {
        const unsigned char* p = at + x * 4;  // B G R A
        out[0] = p[2] / 255.0f, out[1] = p[1] / 255.0f, out[2] = p[0] / 255.0f, out[3] = p[3] / 255.0f;
    }
    copy->UnlockRect();
    copy->Release();
}

void expect(const char* what, const float got[4], float x, float y, float z, float w, int channels = 4) {
    const float want[4] = {x, y, z, w};
    bool ok = true;
    for (int i = 0; i < channels; ++i) ok = ok && std::fabs(got[i] - want[i]) < 0.006f;
    std::printf("%-4s %-34s got %g %g %g %g, want %g %g %g %g\n", ok ? "ok" : "BAD", what, got[0], got[1], got[2], got[3], x, y, z, w);
    failures += ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || !glfwInit()) return 2;
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(320, 240, "pack test", nullptr, nullptr);
    std::string why;
    if (window == nullptr || !falcon::d3d9::compilerAvailable(&why) || !falcon::d3d9::createDevice(glfwGetWin32Window(window), 320, 240, false, false, why)) {
        std::printf("no Direct3D 9: %s\n", why.c_str());
        return 2;
    }
    falcon::d3d9::resetGlState();
    falcon::d3d9::installGlFunctions();
    falcon::d3d9::createDummyTextures();
    const std::filesystem::path dir = argv[1];
    gl::GLuint programs[3];
    for (int i = 0; i < 3; ++i) {
        programs[i] = build(dir / std::string(1, "abc"[i]), why);
        if (programs[i] == 0) {
            std::printf("program %c: %s\n", "abc"[i], why.c_str());
            return 1;
        }
    }
    gl::GLuint vao = 0;
    gl::GenVertexArrays(1, &vao);
    gl::BindVertexArray(vao);
    gl::Viewport(0, 0, 64, 64);

    // Iris's full-screen projection: the unit square onto the screen.
    const float projection[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, -1, 0, -1, -1, 0, 1};
    const auto use = [&](gl::GLuint program) {
        gl::UseProgram(program);
        gl::UniformMatrix4fv(gl::GetUniformLocation(program, "projection"), 1, 0, projection);
    };
    const auto at = [&](const char* name, gl::GLuint program) { return gl::GetUniformLocation(program, name); };
    const auto surfaceOf = [](gl::GLuint id) { return falcon::d3d9::gls().textures[id].rtSurface; };
    const gl::GLenum three[4] = {gl::COLOR_ATTACHMENT0, gl::COLOR_ATTACHMENT0 + 1, gl::COLOR_ATTACHMENT0 + 2, gl::COLOR_ATTACHMENT0 + 3};

    const auto framebuffer = [&](const gl::GLuint* textures, int count) {
        gl::GLuint fbo = 0;
        gl::GenFramebuffers(1, &fbo);
        gl::BindFramebuffer(gl::FRAMEBUFFER, fbo);
        for (int i = 0; i < count; ++i) gl::FramebufferTexture2D(gl::FRAMEBUFFER, three[i], gl::TEXTURE_2D, textures[i], 0);
        gl::DrawBuffers(count, three);
        if (gl::CheckFramebufferStatus(gl::FRAMEBUFFER) != gl::FRAMEBUFFER_COMPLETE) {
            std::printf("BAD  framebuffer with %d targets is incomplete\n", count);
            ++failures;
        }
        return fbo;
    };

    const gl::GLuint low = texture(64, 64, gl::RGBA), hdr = texture(64, 64, gl::RGBA16F), where = texture(64, 64, gl::RGBA);
    const gl::GLuint firstTargets[3] = {low, hdr, where};
    framebuffer(firstTargets, 3);
    use(programs[0]);
    gl::Uniform1i(at("number", programs[0]), 7);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);

    const float x = 10, y = 20, u = 10.5f / 64, v = 20.5f / 64;
    float got[4];
    read(surfaceOf(low), x, y, got);
    expect("target 0 (8 bit)", got, u, v, u, v);
    read(surfaceOf(hdr), x, y, got);
    expect("target 1 (half float)", got, 2.5f, -1.0f, v, 8.0f);
    read(surfaceOf(where), x, y, got);
    expect("target 2 (gl_FragCoord, int)", got, 10.5f / 64, 20.5f / 64, 0.7f, 1.0f);

    gl::GLuint out[4];
    for (gl::GLuint& id : out) id = texture(64, 64, gl::RGBA16F);
    framebuffer(out, 4);
    use(programs[1]);
    gl::ActiveTexture(gl::TEXTURE0 + 3);
    gl::BindTexture(gl::TEXTURE_2D, hdr);
    gl::ActiveTexture(gl::TEXTURE0 + 9);
    gl::BindTexture(gl::TEXTURE_2D, where);
    gl::Uniform1i(at("hdr", programs[1]), 3);
    gl::Uniform1i(at("low", programs[1]), 9);
    gl::Uniform4f(at("fog.color", programs[1]), 0.25f, 0.5f, 0.75f, 1.0f);
    gl::Uniform1f(at("fog.density", programs[1]), 0.125f);
    gl::Uniform2i(at("pair", programs[1]), 4, 6);
    const float matrix[16] = {1, 2, 0, 0, 0, 1, 0, 3, 0, 0, 1, 0, 5, 0, 0, 1};  // column major, nothing symmetric about it
    gl::UniformMatrix4fv(at("matrix", programs[1]), 1, 0, matrix);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    read(surfaceOf(out[0]), x, y, got);
    expect("texture + texelFetch", got, 2.5f + 3.5f / 64, -1.0f + 5.5f / 64, v + 0.7f, 9.0f);
    read(surfaceOf(out[1]), x, y, got);
    expect("mat4 * vec4", got, 21, 4, 3, 10);
    read(surfaceOf(out[2]), x, y, got);
    expect("struct and ivec uniforms", got, 0.25f, 0.5f, 0.125f, 6);
    read(surfaceOf(out[3]), x, y, got);
    expect("texelFetch in the vertex shader", got, 2.5f, -1.0f, v, 8.0f);

    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    const int height = falcon::d3d9::device().height;
    gl::Viewport(0, 0, 64, 64);
    use(programs[2]);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, low);
    gl::Uniform1i(at("first", programs[2]), 0);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    IDirect3DSurface9* back = nullptr;
    falcon::d3d9::device().dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    read(back, x, height - 1 - y, got);  // the screen is the right way up: GL row 20 counts from the bottom
    // (gl_FragCoord.y on the back buffer counts from the top: noted in the README, checked here so that a change shows)
    expect("screen: orientation and sampling", got, u, v, (height - y - 0.5f) / 1024.0f, 1.0f);
    back->Release();

    if (argc > 2) {
        int linked = 0, total = 0;
        for (const auto& entry : std::filesystem::directory_iterator(argv[2])) {
            const std::string file = entry.path().filename().string();
            const bool screen = file.starts_with("composite") || file.starts_with("deferred") || file.starts_with("final") ||
                                file.starts_with("prepare") || file.starts_with("begin") || file.starts_with("setup");
            if (!screen || !file.ends_with(".frag.hlsl")) continue;
            ++total;
            const std::string name = file.substr(0, file.size() - std::string(".frag.hlsl").size());
            if (build(entry.path().parent_path() / name, why) != 0) ++linked;
            else std::printf("     %s: %.200s\n", name.c_str(), why.c_str());
            std::fflush(stdout);
        }
        std::printf("pack full-screen programs linked by the backend: %d / %d\n", linked, total);
    }
    std::printf(failures == 0 ? "PASS\n" : "FAIL (%d)\n", failures);
    return failures != 0;
}
