// Indexed draws of a translated geometry program over the chunk vertex format, checked pixel by pixel.
#include "../../../src/d3d9/d3d9_state.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace gl = falcon::gl;

const char* const kVertex = R"(// falcon-hlsl
struct SPIRV_Cross_Input { float4 pos : TEXCOORD0; float face : TEXCOORD5; float id : TEXCOORD7; float corner : TEXCOORD8; };
void main(SPIRV_Cross_Input i, out float4 position : POSITION, out float3 color : TEXCOORD0) {
    position = float4(i.pos.xy / 1024.0, 0.5, 1.0);
    color = float3(i.face * 255.0 / 10.0, i.id / 1000.0, i.corner / 4.0);
}
)";
const char* const kFragment = R"(// falcon-hlsl
void main(float3 color : TEXCOORD0, out float4 o : COLOR0) { o = float4(color, 1.0); }
)";

struct Vertex {  // MeshVertex: 4 shorts, 2 shorts, 4 bytes, sky, block, face, material
    std::int16_t x, y, z, layer, u, v;
    std::uint8_t tint[4], sky, block, face, material;
};
static_assert(sizeof(Vertex) == 20);

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!glfwInit()) return 2;
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(64, 64, "geometry", nullptr, nullptr);
    std::string why;
    if (window == nullptr || !falcon::d3d9::compilerAvailable(&why) ||
        !falcon::d3d9::createDevice(glfwGetWin32Window(window), 64, 64, false, false, why)) {
        std::printf("no Direct3D 9: %s\n", why.c_str());
        return 2;
    }
    falcon::d3d9::resetGlState();
    falcon::d3d9::installGlFunctions();
    falcon::d3d9::createDummyTextures();

    const gl::GLuint program = gl::CreateProgram();
    for (const auto& [type, text] : {std::pair{gl::VERTEX_SHADER, kVertex}, std::pair{gl::FRAGMENT_SHADER, kFragment}}) {
        const gl::GLuint shader = gl::CreateShader(type);
        gl::ShaderSource(shader, 1, &text, nullptr);
        gl::CompileShader(shader);
        gl::AttachShader(program, shader);
    }
    gl::LinkProgram(program);
    gl::GLint ok = 0;
    gl::GetProgramiv(program, gl::LINK_STATUS, &ok);
    if (ok == 0) { std::printf("FAIL link\n"); return 1; }

    // Quad 0 covers the left half (face 3, id 200), quad 1 the right half (face 7, id 800).
    Vertex vertices[8] = {};
    std::uint16_t ids[8];
    const std::int16_t corners[4][2] = {{0, -1024}, {0, 1024}, {1024, 1024}, {1024, -1024}};
    for (int i = 0; i < 8; ++i) {
        vertices[i].x = static_cast<std::int16_t>(corners[i % 4][0] - (i < 4 ? 1024 : 0));
        vertices[i].y = corners[i % 4][1];
        vertices[i].face = i < 4 ? 3 : 7;
        ids[i] = i < 4 ? 200 : 800;
    }
    const std::uint16_t indices[6] = {0, 1, 2, 0, 2, 3};

    gl::GLuint vao = 0, buffers[3] = {};
    gl::GenVertexArrays(1, &vao);
    gl::BindVertexArray(vao);
    gl::GenBuffers(3, buffers);
    gl::BindBuffer(gl::ARRAY_BUFFER, buffers[0]);
    gl::BufferData(gl::ARRAY_BUFFER, sizeof vertices, vertices, gl::STATIC_DRAW);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), nullptr);
    gl::EnableVertexAttribArray(5);
    gl::VertexAttribPointer(5, 1, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(18));
    gl::BindBuffer(gl::ARRAY_BUFFER, buffers[1]);
    gl::BufferData(gl::ARRAY_BUFFER, sizeof ids, ids, gl::STATIC_DRAW);
    gl::EnableVertexAttribArray(7);
    gl::VertexAttribPointer(7, 1, gl::UNSIGNED_SHORT, 0, 2, nullptr);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, buffers[2]);
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, sizeof indices, indices, gl::STATIC_DRAW);

    gl::UseProgram(program);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::BLEND);
    gl::Viewport(0, 0, 64, 64);
    gl::DrawElements(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr);
    gl::DrawElementsBaseVertex(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr, 4);

    int failures = 0;
    const int expected[2][3] = {{77, 51, 64}, {179, 204, 64}};  // face/10, id/1000, corner 1 of 4 at the centre
    for (int q = 0; q < 2; ++q) {
        unsigned char px[4] = {};
        gl::ReadPixels(16 + q * 32, 32, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
        bool good = true;
        for (int c = 0; c < 3; ++c) good = good && std::abs(px[c] - expected[q][c]) <= 6;
        std::printf("%s quad %d: %d %d %d (want %d %d %d)\n", good ? "ok  " : "FAIL", q, px[0], px[1], px[2], expected[q][0], expected[q][1], expected[q][2]);
        failures += good ? 0 : 1;
    }
    // A block edit writes part of a buffer: the converted copies must follow it (only that range is converted again).
    const std::uint16_t changed[4] = {500, 500, 500, 500};
    gl::BindBuffer(gl::ARRAY_BUFFER, buffers[1]);
    gl::BufferSubData(gl::ARRAY_BUFFER, 4 * sizeof(std::uint16_t), sizeof changed, changed);
    for (int i = 4; i < 8; ++i) vertices[i].face = 5;
    gl::BindBuffer(gl::ARRAY_BUFFER, buffers[0]);
    gl::BufferSubData(gl::ARRAY_BUFFER, 4 * sizeof(Vertex), 4 * sizeof(Vertex), &vertices[4]);
    gl::DrawElements(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr);
    gl::DrawElementsBaseVertex(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr, 4);
    const int after[2][3] = {{77, 51, 64}, {128, 128, 64}};
    for (int q = 0; q < 2; ++q) {
        unsigned char px[4] = {};
        gl::ReadPixels(16 + q * 32, 32, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
        bool good = true;
        for (int c = 0; c < 3; ++c) good = good && std::abs(px[c] - after[q][c]) <= 6;
        std::printf("%s after a partial write, quad %d: %d %d %d\n", good ? "ok  " : "FAIL", q, px[0], px[1], px[2]);
        failures += good ? 0 : 1;
    }
    // The terrain arena: reserved empty, then filled from the front, section after section. The converted copies have
    // to hold what is appended after they were made (a world being joined), and survive the arena growing.
    {
        gl::GLuint arena[2] = {};
        gl::GenBuffers(2, arena);
        const auto reserve = [&](std::size_t capacity) {
            gl::BindBuffer(gl::ARRAY_BUFFER, arena[0]);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(capacity * sizeof(Vertex)), nullptr, gl::STATIC_DRAW);
            gl::EnableVertexAttribArray(0);
            gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), nullptr);
            gl::EnableVertexAttribArray(5);
            gl::VertexAttribPointer(5, 1, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(18));
            gl::BindBuffer(gl::ARRAY_BUFFER, arena[1]);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(capacity * sizeof(std::uint16_t)), nullptr, gl::STATIC_DRAW);
            gl::EnableVertexAttribArray(7);
            gl::VertexAttribPointer(7, 1, gl::UNSIGNED_SHORT, 0, 2, nullptr);
        };
        const auto append = [&](int quad) {
            gl::BindBuffer(gl::ARRAY_BUFFER, arena[0]);
            gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(quad * 4 * sizeof(Vertex)), 4 * sizeof(Vertex), &vertices[quad * 4]);
            gl::BindBuffer(gl::ARRAY_BUFFER, arena[1]);
            const std::uint16_t four[4] = {ids[quad * 4], ids[quad * 4], ids[quad * 4], ids[quad * 4]};
            gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(quad * 4 * 2), sizeof four, four);
        };
        for (int i = 4; i < 8; ++i) vertices[i].face = 7;
        reserve(100000);
        append(0);
        gl::Clear(gl::COLOR_BUFFER_BIT);
        gl::DrawElements(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr);  // (the copies are made here)
        append(1);
        gl::DrawElements(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr);
        gl::DrawElementsBaseVertex(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr, 4);
        for (int q = 0; q < 2; ++q) {
            unsigned char px[4] = {};
            gl::ReadPixels(16 + q * 32, 32, 1, 1, gl::RGBA, gl::UNSIGNED_BYTE, px);
            bool good = true;
            for (int c = 0; c < 3; ++c) good = good && std::abs(px[c] - expected[q][c]) <= 6;
            std::printf("%s appended to an arena, quad %d: %d %d %d\n", good ? "ok  " : "FAIL", q, px[0], px[1], px[2]);
            failures += good ? 0 : 1;
        }
        // the arena grows many times over: the old copies must go with their buffers
        for (int i = 0; i < 40; ++i) {
            gl::DeleteBuffers(2, arena);
            gl::GenBuffers(2, arena);
            reserve(200000);
            append(0);
            gl::DrawElements(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr);
            append(1);
            gl::DrawElementsBaseVertex(gl::TRIANGLES, 6, gl::UNSIGNED_SHORT, nullptr, 4);
        }
        std::printf("ok   40 arena growths\n");
    }
    return failures == 0 ? 0 : 1;
}
