#pragma once

// The part of OpenGL the renderers use, implemented on Direct3D 9: the objects (buffers, textures, programs, vertex arrays, framebuffers, queries), the state machine
// (what is bound, what is enabled), and the calls that turn into D3D9 ones. It mirrors src/vulkan/gl_state.hpp: the files d3d9_*.cpp each hold one kind of call and this
// header is what they share.
//
// D3D9 has no shader-independent buffers, no texture arrays, no uniform registers named by the program and no GLSL. What the renderers hand over is mapped as:
//   - gl::BufferData keeps a CPU copy; each buffer gets an IDirect3DVertexBuffer9 / IDirect3DIndexBuffer9 when a draw first reads it (D3DPOOL_MANAGED, or the default
//     pool when managed refuses a size), updated by Lock. An attribute's pointer is a byte offset into the buffer, which is exactly the OffsetInBytes of SetStreamSource.
//   - A GL texture object is an IDirect3DTexture9, IDirect3DVolumeTexture9 or IDirect3DCubeTexture9. A sampler2DArray (the block pictures: 16 x 16 tiles, five mip levels
//     each, repeat wrap, nearest magnification) is flattened into one 2D texture: every layer is a 32 x 16 cell holding its 16 x 16 level 0 and, to its right, levels
//     1..4; the HLSL reads the cell itself (d3d9ArraySample in d3d9_shaders.cpp) with the level picked from screen derivatives.
//   - Each GLSL pair has an HLSL twin (vs_3_0 / ps_3_0, d3d9_shaders.cpp) tagged with the same "// vk: name" line as the Vulkan twins. The twin's table gives every
//     uniform a constant register (cN) and every sampler a sampler register (sN); glGetUniformLocation returns the entry's index, glUniform* writes the program's
//     register image, and each draw uploads that image to both stages.
//   - Clip space: the OpenGL matrices stay as they are; every vertex shader maps z from [-w, w] to [0, w] at the end and leaves y alone (NDC +1 is the top of the window in
//     both APIs, so the picture is upright as it is - only D3D9's window and viewport rows count from the top, which the viewport, scissor and ReadPixels turn round). A
//     triangle that is counter-clockwise on OpenGL's screen is a back face in D3D9's rasterizer (measured against the OpenGL picture), so FrontFace(CCW) + CullFace(BACK)
//     culls D3DCULL_CW.
//
// Not provided, and the renderers' fallbacks are used instead: glDrawElementsBaseVertex (null: the world and LOD renderers move the attribute offsets to the section's
// first vertex), glVertexAttribDivisor and glMultiDrawElementsIndirect (null: one draw per section), glFenceSync / glClientWaitSync / glDeleteSync and
// glGetQueryObjectui64v (null: no frame queue, no GPU timers). Shader packs need GLSL compiled while the game runs; the client turns them off for every API but OpenGL.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <map>
#include <memory>
#include <string>
#include <d3dcompiler.h>
#include <windows.h>

#include <d3d9.h>

// (windows.h spells this one an intrinsic, and gl.hpp has an entry point of the same name)
#ifdef MemoryBarrier
#undef MemoryBarrier
#endif

#include "falcon/gfx/gl.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon::d3d9 {

using gl::GLbitfield;
using gl::GLboolean;
using gl::GLchar;
using gl::GLenum;
using gl::GLfloat;
using gl::GLint;
using gl::GLintptr;
using gl::GLsizei;
using gl::GLsizeiptr;
using gl::GLsync;
using gl::GLubyte;
using gl::GLuint;
using gl::GLuint64;

// ---- buffers ------------------------------------------------------------------------------------------------------------------------------------------------

// Bumped on every buffer content / size change and every texture binding / texture state change: the per-draw caches key on these,
// so a common sequence of hundreds of draws checks one integer instead of walking the VAO's attributes or the program's samplers.
inline std::uint32_t& bufferGeneration() {
    static std::uint32_t generation = 0;
    return generation;
}
inline std::uint32_t& samplerGeneration() {
    static std::uint32_t generation = 0;
    return generation;
}
inline std::uint32_t& indexGeneration() {
    static std::uint32_t generation = 0;
    return generation;
}
inline std::uint32_t& vaoGeneration() {
    static std::uint32_t generation = 0;
    return generation;
}

struct GlBuffer {
    bool exists = false;
    GLsizeiptr size = 0;
    std::vector<unsigned char> shadow;  // the contents, as the game gave them
    IDirect3DVertexBuffer9* vb = nullptr;
    GLsizeiptr vbSize = 0;
    bool streaming = false;  // STREAM / DYNAMIC usage: one default-pool buffer is kept and refilled, not made again for every upload
    bool discard = false;    // the next write into the dynamic buffer may throw the old contents away (glBufferData orphaned them)
    // The lowest and highest vertex a range of indices reads (first byte and count -> the pair), so that an index range is scanned once, not at every draw.
    std::unordered_map<std::uint64_t, std::pair<int, int>> indexRanges;
    std::uint32_t rangeGeneration = 0;  // bumped when the index contents change (invalidates the one-entry range cache)
    bool vbDynamic = false;  // default pool (the managed pool refused the size): made again after a device reset
    IDirect3DIndexBuffer9* ib = nullptr;
    GLsizeiptr ibSize = 0;
    D3DFORMAT ibFormat = D3DFMT_INDEX16;
};

struct VertexAttrib {
    bool enabled = false;
    GLint size = 4;
    GLenum type = gl::FLOAT;
    bool normalized = false;
    GLsizei stride = 0;
    std::uintptr_t offset = 0;
    GLuint buffer = 0;
};
constexpr int kMaxAttribs = 16;

struct GlVao {
    bool exists = false;
    VertexAttrib attribs[kMaxAttribs];
    GLuint elementBuffer = 0;
    std::uint32_t layoutGeneration = 0;  // bumped when any attribute pointer, size, type or enable state changes
};

// ---- textures -----------------------------------------------------------------------------------------------------------------------------------------------

enum TexKind { Tex2D = 0, Tex2DArray = 1, Tex3D = 2, TexCube = 3 };

// What a GL texture object is on the device: one D3D9 texture (or volume / cube), plus, for one drawn into, its render-target surface.
struct GlTexture {
    bool exists = false;
    bool kindKnown = false;
    TexKind kind = Tex2D;
    GLenum internalFormat = 0;
    int width = 0;
    int height = 0;
    int depth = 0;              // layers of an array, depth of a volume (6 for a cube)
    int levelsDefined = 0;      // as many as glTexImage was called for
    int maxLevel = 1000;
    GLenum minFilter = 0x2702;  // NEAREST_MIPMAP_LINEAR, the initial value
    GLenum magFilter = gl::LINEAR;
    GLenum wrapS = 0x2901;      // REPEAT
    GLenum wrapT = 0x2901;
    GLenum wrapR = 0x2901;
    bool attachable = false;    // created empty: it may be drawn into
    bool renderTarget = false;  // a default-pool texture made to be drawn into

    IDirect3DTexture9* tex2d = nullptr;    // Tex2D, and the flattened atlas of Tex2DArray
    IDirect3DVolumeTexture9* tex3d = nullptr;
    IDirect3DCubeTexture9* cube = nullptr;
    IDirect3DSurface9* rtSurface = nullptr;  // the level-0 surface of a renderTarget texture

    D3DFORMAT format = D3DFMT_A8R8G8B8;
    bool floatFormat = false;   // D3DFMT_A16B16G16R16F
    bool float32Format = false; // D3DFMT_A32B32G32R32F
    bool r8Format = false;      // D3DFMT_L8

    // The flattened array's layout (Tex2DArray).
    int atlasCols = 0;
    int atlasTile = 0;
    int atlasSize = 0;  // width = height of the square atlas texture
    int atlasMaxMip = 0;
    std::uint32_t generation = 0;  // bumped when the handle, size, format or sampler state changes (the sampler binding cache keys on it)
};

constexpr int kMaxColorTargets = 4;    // what Direct3D 9 draws into at once
constexpr int kMaxAttachments = 8;     // what a GL framebuffer may hold (a pack picks up to four of them with glDrawBuffers)

struct GlFramebuffer {
    bool exists = false;
    std::array<GLuint, kMaxAttachments> color{};
    GLuint depth = 0;
    std::array<int, kMaxColorTargets> drawBuffers{0, -1, -1, -1};  // the attachment each fragment output writes; -1: nowhere
};

// ---- shaders ------------------------------------------------------------------------------------------------------------------------------------------------

// One twin of a GLSL shader pair: the two HLSL sources and the uniforms and samplers they declare, with the register each lives in.
struct ShaderPair;

// A shader translated from a pack (d3d9_translated.cpp): its constants as the compiled bytecode names them.
struct TranslatedConstant {
    std::string name;
    int reg = 0;
    int count = 1;  // registers
    int component = 0;  // first component of the register (uniforms packed into a float4 by the translator)
    int columns = 1;
    bool columnMajor = false;
    int set = 2;  // register file: 0 bool, 1 int, 2 float
    bool sampler = false;
    bool volume = false;
    bool cube = false;
};
struct TranslatedStage {
    std::vector<TranslatedConstant> table;
    std::vector<float> regs;
    std::array<int, 16 * 4> ints{};
    std::array<BOOL, 16> bools{};
};
struct TranslatedUniform {
    std::string name;
    int at[2] = {-1, -1};  // index into the vertex / fragment table
    int unit = 0;          // samplers: the texture unit read
};
struct TranslatedProgram {
    TranslatedStage stage[2];  // vertex, fragment
    std::vector<TranslatedUniform> uniforms;  // the GL locations
    const ShaderPair* geometry = nullptr;     // the vertex inputs of a geometry program; null for a full-screen one
};

struct GlShader {
    bool exists = false;
    GLenum type = 0;
    std::string source;
    const ShaderPair* pair = nullptr;
    std::uint32_t specMask = 0;
    bool compiled = false;
    std::string log;
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    bool translated = false;
    std::vector<TranslatedConstant> constants;
};

struct GlProgram {
    bool exists = false;
    std::vector<GLuint> attached;
    bool linked = false;
    std::string log;
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    const ShaderPair* pair = nullptr;
    std::uint32_t specMask = 0;
    std::vector<float> regs;      // the constant registers: 4 floats a register, register 0 first
    int regCount = 0;
    // Registers whose value changed since they were last sent to the device (bit r = constant register r; all ones means "send everything").
    // Avoids comparing every register of a program on each of the thousands of draws a frame makes.
    std::uint64_t dirtyRegs = ~0ull;
    std::shared_ptr<TranslatedProgram> translated;  // set instead of `pair` for a pack's program
    int samplerUnit[8] = {};      // the texture unit each sampler (by its index in the pair's table) reads
};

struct GlQuery {
    bool exists = false;
};

// ---- the state ----------------------------------------------------------------------------------------------------------------------------------------------

struct Unit {
    GLuint texture[4] = {};  // bound per kind of texture
};

struct GlState {
    // objects (by id; an id is never given out twice)
    std::vector<GlBuffer> buffers = std::vector<GlBuffer>(1);
    std::vector<GlVao> vaos = std::vector<GlVao>(1);
    std::vector<GlTexture> textures = std::vector<GlTexture>(1);
    std::vector<GlFramebuffer> framebuffers = std::vector<GlFramebuffer>(1);
    std::vector<GlShader> shaders = std::vector<GlShader>(1);
    std::vector<GlProgram> programs = std::vector<GlProgram>(1);
    std::vector<GlQuery> queries = std::vector<GlQuery>(1);

    // bindings
    GLuint arrayBuffer = 0;
    GLuint copyReadBuffer = 0;
    GLuint copyWriteBuffer = 0;
    GLuint drawIndirectBuffer = 0;
    GLuint vao = 0;
    GLuint framebuffer = 0;      // drawn into
    GLuint readFramebuffer = 0;  // read by glBlitFramebuffer and glReadPixels
    GLuint program = 0;
    int activeUnit = 0;
    Unit units[16];

    // fixed-function state
    bool depthTest = false;
    bool cullFace = false;
    bool blend = false;
    bool scissorTest = false;
    GLenum depthFunc = 0x0201;  // LESS
    bool depthMask = true;
    GLenum cullMode = 0x0405;   // BACK
    GLenum frontFace = 0x0901;  // CCW
    GLenum blendSrcRgb = gl::ONE, blendDstRgb = gl::ZERO, blendSrcAlpha = gl::ONE, blendDstAlpha = gl::ZERO;
    GLint viewport[4] = {0, 0, 0, 0};
    GLint scissor[4] = {0, 0, 0, 0};
    float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLint unpackAlignment = 4;
    GLint packAlignment = 4;
    bool viewportSet = false;
};

// ---- the device ---------------------------------------------------------------------------------------------------------------------------------------------

struct Device {
    bool active = false;
    IDirect3D9* d3d = nullptr;
    IDirect3DDevice9* dev = nullptr;
    D3DPRESENT_PARAMETERS pp{};
    HWND hwnd = nullptr;
    int width = 0;
    int height = 0;
    bool vsync = false;
    bool inScene = false;
    bool lost = false;  // the device was lost: Present tries Reset again
    bool resizing = false;

    D3DCAPS9 caps{};
    bool sm2 = false;             // the shaders are compiled to vs_2_0 / ps_2_0 (the card has no shader model 3.0)
    bool softwareVertex = false;  // vertices are processed by the CPU
    int maxTextureSize = 4096;
    bool separateAlphaBlend = false;
    bool floatLightmap = false;  // D3DFMT_A16B16G16R16F may be sampled with a linear filter
    std::string deviceName;
    std::string versionText;

    // what the device is set to now (the D3D9 objects behind the GL state above)
    IDirect3DSurface9* renderTarget = nullptr;   // the surface last set as render target 0
    IDirect3DSurface9* depthSurface = nullptr;   // the backbuffer's depth-stencil, kept to set it again
    bool currentIsBackbuffer = true;
    IDirect3DSurface9* depthTarget = nullptr;    // the depth surface set together with an offscreen target
    std::map<IDirect3DBaseTexture9*, IDirect3DTexture9*> vertexCopies;  // float copies of what a vertex shader reads and cannot fetch
    std::vector<IDirect3DSurface9*> standIns;    // colour targets for depth-only framebuffers, one per size
    std::array<IDirect3DSurface9*, kMaxColorTargets - 1> extraTargets{};  // render targets 1..3 as set now
    IDirect3DVertexBuffer9* translatedVB = nullptr;     // the full-screen triangle of pack programs
    int flipSent = -1;                                  // the value of falconFlip (c255) on the device; -1: unknown
    IDirect3DVertexShader9* depthCopyVS = nullptr;      // glBlitFramebuffer of depth: a quad that writes what it samples
    IDirect3DPixelShader9* depthCopyPS = nullptr;
    IDirect3DVertexBuffer9* cornerVB = nullptr;         // 0,1,2,3,0,1...: stands in for gl_VertexID & 3
    std::size_t cornerCount = 0;
    IDirect3DVertexDeclaration9* translatedDecl = nullptr;
    IDirect3DVertexShader9* boundVS = nullptr;
    IDirect3DPixelShader9* boundPS = nullptr;
    IDirect3DVertexDeclaration9* boundDecl = nullptr;
    IDirect3DIndexBuffer9* boundIB = nullptr;

    // Every state the draws set is remembered, so that a draw only hands the driver what differs from the draw before it: on an old CPU the thousands of
    // redundant Set* calls a frame cost more than the draws.
    struct Stream {
        IDirect3DVertexBuffer9* vb = nullptr;
        UINT offset = 0;
        UINT stride = 0;
        bool known = false;
    };
    std::array<Stream, kMaxAttribs> streams{};
    std::array<DWORD, 256> renderState{};
    std::array<bool, 256> renderStateKnown{};
    std::array<std::array<DWORD, 14>, 16> samplerState{};
    std::array<std::array<bool, 14>, 16> samplerStateKnown{};
    std::array<IDirect3DBaseTexture9*, 16> texture{};
    std::array<bool, 16> textureKnown{};
    D3DVIEWPORT9 viewportNow{};
    RECT scissorNow{};
    bool viewportKnown = false;
    bool scissorKnown = false;
    // What the constant registers of each stage hold now: the registers that differ from a program's image are the only ones sent (and only as one run).
    std::vector<float> sentVsConstants, sentPsConstants;

    // Consecutive draws of the terrain change almost nothing: remember the render-state and sampler setup of the last draw so those
    // dozens of cached calls (and the viewport/scissor arithmetic) are skipped entirely when the setup is identical.
    struct StateKey {
        IDirect3DSurface9* targetSurface = nullptr;
        bool backbuffer = false, withDepth = false, noColor = false;
        int width = 0, height = 0;
        bool depthTest = false, depthMask = false, cullFace = false, blend = false, scissorTest = false, viewportSet = false;
        GLenum depthFunc = 0, cullMode = 0, frontFace = 0;
        GLenum blendSrcRgb = 0, blendDstRgb = 0, blendSrcAlpha = 0, blendDstAlpha = 0;
        std::array<GLint, 4> viewport{};
        std::array<GLint, 4> scissor{};
        bool operator==(const StateKey&) const = default;
    };
    StateKey lastStateKey{};
    bool lastStateKnown = false;

    const GlProgram* lastSamplerProgram = nullptr;
    std::uint32_t lastSamplerGeneration = 0;
    std::array<GLuint, 8> lastSamplerTex{};
    std::array<std::uint32_t, 8> lastSamplerGen{};
    std::array<int, 8> lastSamplerUnit{};
    bool lastSamplerKnown = false;

    // The last draw's entire stream setup: consecutive terrain draws use the same VAO, program and firstVertex, so the attribute loop is skipped.
    struct StreamKey {
        const ShaderPair* pair = nullptr;
        const GlVao* vao = nullptr;
        GLint firstVertex = 0;
        std::uint32_t vaoLayout = 0;
        std::uint32_t bufferGen = 0;
        bool operator==(const StreamKey&) const = default;
    };
    StreamKey lastStreamKey{};
    bool lastStreamKeyKnown = false;

    IDirect3DVertexBuffer9* fullscreenVB = nullptr;  // three vertices (0,0) (1,0) (2,0): the vertex number the sky and blur shaders read
    IDirect3DVertexBuffer9* zeroVB = nullptr;        // one vertex (0,0,0,1): a vertex attribute with no array behind it
    GLuint dummyTextures[4] = {};
};

[[nodiscard]] Device& device();
[[nodiscard]] GlState& gls();

// ---- state set through the cache (every change of these goes through here) ---------------------------------------------------------------------------------

inline void setRenderState(Device& d, D3DRENDERSTATETYPE state, DWORD value) {
    const auto i = static_cast<std::size_t>(state);
    if (i < d.renderState.size()) {
        if (d.renderStateKnown[i] && d.renderState[i] == value) return;
        d.renderState[i] = value;
        d.renderStateKnown[i] = true;
    }
    d.dev->SetRenderState(state, value);
}

inline void setSamplerState(Device& d, DWORD sampler, D3DSAMPLERSTATETYPE state, DWORD value) {
    const auto i = static_cast<std::size_t>(state);
    if (sampler < d.samplerState.size() && i < d.samplerState[sampler].size()) {
        if (d.samplerStateKnown[sampler][i] && d.samplerState[sampler][i] == value) return;
        d.samplerState[sampler][i] = value;
        d.samplerStateKnown[sampler][i] = true;
    }
    d.dev->SetSamplerState(sampler, state, value);
}

// (the device keeps its own reference to what is bound, so an address cannot come back as a new object while it is remembered here)
inline void setTexture(Device& d, DWORD stage, IDirect3DBaseTexture9* texture) {
    if (stage < d.texture.size()) {
        if (d.textureKnown[stage] && d.texture[stage] == texture) return;
        d.texture[stage] = texture;
        d.textureKnown[stage] = true;
    }
    d.dev->SetTexture(stage, texture);
}

inline void setStreamSource(Device& d, UINT stream, IDirect3DVertexBuffer9* vb, UINT offset, UINT stride) {
    if (stream < d.streams.size()) {
        Device::Stream& s = d.streams[stream];
        if (s.known && s.vb == vb && s.offset == offset && s.stride == stride) return;
        s = {vb, offset, stride, true};
    }
    d.dev->SetStreamSource(stream, vb, offset, stride);
}

inline void setViewport(Device& d, const D3DVIEWPORT9& v) {
    if (d.viewportKnown && d.viewportNow.X == v.X && d.viewportNow.Y == v.Y && d.viewportNow.Width == v.Width && d.viewportNow.Height == v.Height &&
        d.viewportNow.MinZ == v.MinZ && d.viewportNow.MaxZ == v.MaxZ) {
        return;
    }
    d.viewportNow = v;
    d.viewportKnown = true;
    d.dev->SetViewport(&v);
}

inline void setScissorRect(Device& d, const RECT& r) {
    if (d.scissorKnown && d.scissorNow.left == r.left && d.scissorNow.top == r.top && d.scissorNow.right == r.right && d.scissorNow.bottom == r.bottom) return;
    d.scissorNow = r;
    d.scissorKnown = true;
    d.dev->SetScissorRect(&r);
}

// ---- shared between the d3d9_*.cpp files -----------------------------------------------------------------------------------------------------------------

// device (d3d9_device.cpp)
// Direct3DCreate9 out of d3d9.dll, which is loaded here: the exe does not import it. Null when there is none.
[[nodiscard]] IDirect3D9* createDirect3D9();
// Whether the adapter can run one of the two shader sets; `sm2` says which (FALCON_D3D9_SM2=1 asks for the 2.0 one, to test it on a newer card).
[[nodiscard]] bool checkDeviceCaps(const D3DCAPS9& caps, bool& sm2, std::string& reason);
bool createDevice(void* nativeWindow, int width, int height, bool presentable, bool vsync, std::string& reason);
// Whether a shader compiler DLL (d3dcompiler_47.dll, else d3dcompiler_43.dll) can be loaded: the D3D9 shaders are compiled at run time.
bool compilerAvailable(std::string* reason);
void destroyDevice();
void installGlFunctions();
void clearGlFunctions();
void resetGlState();
void setDeviceVsync(bool vsync);
void resizeDevice(int width, int height);
void presentDevice();
void releaseDefaultResources();  // default-pool objects before a Reset
bool ensureInScene();
void endScene();
[[nodiscard]] std::string versionText();

// buffers (d3d9_buffers.cpp)
[[nodiscard]] GlBuffer* bufferPtr(GLuint id);
// The D3D9 vertex / index buffer for a GL buffer, made or brought up to date from the CPU copy.
IDirect3DVertexBuffer9* vertexBufferOf(GLuint id);
IDirect3DIndexBuffer9* indexBufferOf(GLuint id, GLenum indexType);
void releaseBufferObjects();
void releaseDynamicBuffers();  // after a device reset: the default-pool ones are gone

// textures (d3d9_textures.cpp)
[[nodiscard]] GlTexture* texturePtr(GLuint id);
[[nodiscard]] bool ensureTexture(GlTexture& t);
// The D3D9 texture a sampler of `kind` on `unit` reads (the black stand-in when nothing usable is bound), and the sampler's filter / wrap states.
struct SamplerBinding {
    IDirect3DBaseTexture9* texture = nullptr;
    D3DTEXTUREFILTERTYPE minFilter = D3DTEXF_POINT;
    D3DTEXTUREFILTERTYPE magFilter = D3DTEXF_POINT;
    D3DTEXTUREFILTERTYPE mipFilter = D3DTEXF_NONE;
    D3DTEXTUREADDRESS addrU = D3DTADDRESS_WRAP;
    D3DTEXTUREADDRESS addrV = D3DTADDRESS_WRAP;
    D3DTEXTUREADDRESS addrW = D3DTADDRESS_WRAP;
    bool flattenedArray = false;
    float arrayParams[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // the flattened array's layout: columns, tile size, 1 / atlas size, last mip level
};
void samplerFor(int unit, int kind, SamplerBinding& out);
void createDummyTextures();
void releaseTextureObjects();
void releaseRenderTargetTextures();
// The render target to draw on now: the backbuffer (framebuffer 0) or the framebuffer's texture. False when there is none to draw on.
struct RenderTargetInfo {
    IDirect3DSurface9* surface = nullptr;
    int width = 0;
    int height = 0;
    bool backbuffer = true;
    std::array<IDirect3DSurface9*, kMaxColorTargets - 1> extra{};  // targets 1..3
    IDirect3DSurface9* depth = nullptr;  // a framebuffer's depth texture (the back buffer has the device's own)
    bool noColor = false;                // depth only: `surface` is a stand-in that nothing is written to
};
[[nodiscard]] bool currentRenderTarget(RenderTargetInfo& out);
[[nodiscard]] pD3DCompile shaderCompiler();  // null before one was loaded
// Copies one depth texture into another of the same size (the read and draw framebuffers' depth attachments).
void copyDepth(GLuint from, GLuint to);
// Brings the converted vertex copies of a buffer up to date after a partial write (`before`: its rangeGeneration until then).
void dropConverted(const GlBuffer& gone);  // releases the converted copies of a buffer whose storage goes
void updateConverted(const GlBuffer& written, std::uint32_t before, std::size_t offset, std::size_t bytes);
void bindRenderTarget(const RenderTargetInfo& target);
void setExtraTargets(Device& d, const std::array<IDirect3DSurface9*, kMaxColorTargets - 1>& targets);

void releaseDrawObjects();  // the vertex declarations, before the device goes (d3d9_draw.cpp)

// programs (d3d9_programs.cpp)
[[nodiscard]] GlProgram* programPtr(GLuint id);
void releaseShaderObjects();

// drawing (d3d9_draw.cpp)
struct DrawInfo {
    D3DPRIMITIVETYPE primitive = D3DPT_TRIANGLELIST;
    int primitiveCount = 0;
    int startIndex = 0;
    int minVertex = 0;
    int numVertices = 0;
    int baseVertex = 0;
};
// Prepares the device for a draw of `count` vertices (or indices) of `mode`; vertex streams are taken from the vertex array's attributes (moved `firstVertex`
// vertices along). False when nothing can be drawn.
[[nodiscard]] bool prepareDraw(GLenum mode, GLsizei count, bool indexed, GLenum indexType, std::uintptr_t indexOffset, GLint firstVertex, DrawInfo& out,
                              GLint baseVertex = 0);
void applyRenderStates(Device& d, const RenderTargetInfo& target, const GlState& s, bool flipY = false);

// pack programs (d3d9_translated.cpp)
[[nodiscard]] bool isTranslatedSource(const std::string& source);
[[nodiscard]] bool compileTranslated(GlShader& sh, pD3DCompile compile);
[[nodiscard]] const char* translatedCacheDir();  // %LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9, or null when unavailable
// Every texture drawn into is laid out as OpenGL does it (row 0 at the bottom), by the game's shaders too:
// shader packs need it, and the built-in Direct3D 9 shaders compensate with their falconFlip register.
[[nodiscard]] inline bool glLayout() { return !device().sm2; }
// Reads the translation of a pack's GLSL pair from the cache into the two shaders.
[[nodiscard]] bool loadTranslated(const std::string& vertex, const std::string& fragment, GlShader& vs, GlShader& ps, pD3DCompile compile, std::string& log);
[[nodiscard]] bool linkTranslated(GlProgram& p, const GlShader& vs, const GlShader& ps);
// Samplers, constants and shaders of a translated program (the target and render states are already set).
[[nodiscard]] bool bindTranslated(GlProgram& p, bool flip);
[[nodiscard]] GLint translatedLocation(const GlProgram& p, const char* name);
void translatedUniform(GlProgram& p, GLint location, const float* data, int count);
[[nodiscard]] bool prepareTranslatedDraw(GlProgram& p, GLenum mode, GLsizei count, DrawInfo& out);

// The D3D9 implementations of the GL calls, one for every entry of gl.hpp's lists (they are put into gl:: by installGlFunctions).
namespace glemu {
#define FALCON_GLEMU_DECLARE(ret, name, args) ret name args;
FALCON_GL_FUNCTIONS(FALCON_GLEMU_DECLARE)
FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_DECLARE)
#undef FALCON_GLEMU_DECLARE
}  // namespace glemu

}  // namespace falcon::d3d9
