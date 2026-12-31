#include "d3d9_state.hpp"

#include "d3d9_shaders.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <tuple>
#include <array>
#include <utility>
#include <vector>

namespace falcon::d3d9 {

namespace {

// FALCON_D3D9_NO_FASTDRAW=1 restores the upstream per-draw lookup path, for comparing the picture and the speed.
const bool fastDraw = std::getenv("FALCON_D3D9_NO_FASTDRAW") == nullptr;
// FALCON_D3D9_NO_GENFAST=1 restores the previous per-draw verification loops, for comparing the picture and the speed.
const bool genFast = fastDraw && std::getenv("FALCON_D3D9_NO_GENFAST") == nullptr;

int typeSize(GLenum type) {
    switch (type) {
        case gl::FLOAT: return 4;
        case gl::SHORT:
        case gl::UNSIGNED_SHORT: return 2;
        default: return 1;
    }
}

// The D3D9 vertex declaration type for a GL attribute, or D3DDECLTYPE_UNUSED when D3D9 has no such layout (none of the renderers asks for one).
D3DDECLTYPE declTypeOf(const VertexAttrib& a) {
    const int size = std::clamp<int>(a.size, 1, 4);
    if (size == 1 && (a.type == gl::UNSIGNED_BYTE || a.type == gl::SHORT || a.type == gl::UNSIGNED_SHORT)) return D3DDECLTYPE_FLOAT1;  // (converted, see needsConversion)
    switch (a.type) {
        case gl::FLOAT: {
            static const D3DDECLTYPE t[4] = {D3DDECLTYPE_FLOAT1, D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4};
            return t[size - 1];
        }
        case gl::SHORT:
            if (!a.normalized) {
                if (size == 2) return D3DDECLTYPE_SHORT2;
                if (size == 4) return D3DDECLTYPE_SHORT4;
            } else {
                if (size == 2) return D3DDECLTYPE_SHORT2N;
                if (size == 4) return D3DDECLTYPE_SHORT4N;
            }
            break;
        case gl::UNSIGNED_SHORT:
            if (a.normalized && size == 2) return D3DDECLTYPE_USHORT2N;
            if (a.normalized && size == 4) return D3DDECLTYPE_USHORT4N;
            break;
        case gl::UNSIGNED_BYTE:
            if (size == 4) return a.normalized ? D3DDECLTYPE_UBYTE4N : D3DDECLTYPE_UBYTE4;
            break;
        default: break;
    }
    return D3DDECLTYPE_UNUSED;
}

D3DCMPFUNC compareOf(GLenum func) {
    const int value = static_cast<int>(func) - 0x0200 + 1;  // GL_NEVER (0x200) is D3DCMP_NEVER (1), GL_ALWAYS (0x207) is D3DCMP_ALWAYS (8)
    return static_cast<D3DCMPFUNC>(std::clamp(value, 1, 8));
}

D3DBLEND blendOf(GLenum factor) {
    switch (factor) {
        case 0: return D3DBLEND_ZERO;
        case 1: return D3DBLEND_ONE;
        case 0x0300: return D3DBLEND_SRCCOLOR;
        case 0x0301: return D3DBLEND_INVSRCCOLOR;
        case 0x0302: return D3DBLEND_SRCALPHA;
        case 0x0303: return D3DBLEND_INVSRCALPHA;
        case 0x0304: return D3DBLEND_DESTALPHA;
        case 0x0305: return D3DBLEND_INVDESTALPHA;
        case 0x0306: return D3DBLEND_DESTCOLOR;
        case 0x0307: return D3DBLEND_INVDESTCOLOR;
        case 0x0308: return D3DBLEND_SRCALPHASAT;
        default: return D3DBLEND_ONE;
    }
}

// The vertex declarations made so far, by program inputs and attribute layouts. A handful exist, so they are found by comparing a small fixed-size key: a draw
// builds no string and allocates nothing.
constexpr std::size_t kMaxInputs = 16;

struct LayoutKey {
    const ShaderPair* pair = nullptr;
    std::array<std::uint32_t, kMaxInputs> inputs{};  // per input: 0 when nothing is behind it, else (declaration type + 1) << 16 | element offset
    bool operator==(const LayoutKey&) const = default;
};

struct DeclarationCache {
    std::vector<std::pair<LayoutKey, IDirect3DVertexDeclaration9*>> entries;
    // Consecutive terrain draws use the same program and vertex array: one generation check, without even building a LayoutKey.
    const ShaderPair* genPair = nullptr;
    GLuint genVaoId = 0;
    std::uint32_t genVaoLayout = 0;
    IDirect3DVertexDeclaration9* genDecl = nullptr;
    // Fallback one-entry cache when a VAO's attributes change often.
    LayoutKey lastKey{};
    IDirect3DVertexDeclaration9* lastDecl = nullptr;
};

DeclarationCache& declarationCache() {
    static DeclarationCache cache;
    return cache;
}

int effectiveStride(const VertexAttrib& a) {
    return a.stride != 0 ? a.stride : a.size * typeSize(a.type);
}

// Where an attribute starts inside its vertex: OpenGL's pointer is a byte offset into the buffer, and the world renderer's 3.2-less fallback moves it to
// baseVertex * stride + the attribute's place. The place goes in the declaration (a WORD), the whole offset into the stream (a DWORD).
int elementOffsetOf(const VertexAttrib& a) {
    const int stride = effectiveStride(a);
    return stride > 0 ? static_cast<int>(a.offset % static_cast<std::uintptr_t>(stride)) : 0;
}

// One-component bytes and shorts, and attributes off a DWORD boundary, have no vertex format: they are read as floats from a converted copy.
bool needsConversion(const VertexAttrib& a) {
    return a.size == 1 && (a.type == gl::UNSIGNED_BYTE || a.type == gl::SHORT || a.type == gl::UNSIGNED_SHORT);
}

struct Converted {
    std::uint32_t generation = 0;
    IDirect3DVertexBuffer9* vb = nullptr;
    std::size_t capacity = 0;  // vertices the copy has room for
};
std::map<std::tuple<GLuint, std::uintptr_t, int, GLenum, bool>, Converted>& convertedBuffers() {
    static std::map<std::tuple<GLuint, std::uintptr_t, int, GLenum, bool>, Converted> map;
    return map;
}

void convertVertices(float* to, const GlBuffer& buffer, GLenum type, bool normalized, int stride, int within, std::size_t first, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* from = buffer.shadow.data() + (first + i) * static_cast<std::size_t>(stride) + within;
        if (type == gl::UNSIGNED_BYTE) {
            to[i] = static_cast<float>(*from) / (normalized ? 255.0f : 1.0f);
        } else if (type == gl::SHORT) {
            std::int16_t v;
            std::memcpy(&v, from, 2);
            to[i] = normalized ? std::max(static_cast<float>(v) / 32767.0f, -1.0f) : static_cast<float>(v);
        } else {
            std::uint16_t v;
            std::memcpy(&v, from, 2);
            to[i] = static_cast<float>(v) / (normalized ? 65535.0f : 1.0f);
        }
    }
}

// One float a vertex: element i is the attribute of vertex i. Made again when the buffer's contents change (the whole of it).
IDirect3DVertexBuffer9* convertedBufferOf(const VertexAttrib& a) {
    const GlBuffer* buffer = bufferPtr(a.buffer);
    const int stride = effectiveStride(a), within = elementOffsetOf(a);
    if (buffer == nullptr || stride <= 0) return nullptr;
    Converted& c = convertedBuffers()[{a.buffer, static_cast<std::uintptr_t>(within), stride, a.type, a.normalized}];
    const std::size_t count = buffer->shadow.size() / static_cast<std::size_t>(stride);
    if (c.vb != nullptr && c.generation == buffer->rangeGeneration && count <= c.capacity) return c.vb;
    if (c.vb != nullptr) c.vb->Release();
    c.vb = nullptr;
    const std::size_t capacity = std::max(count, static_cast<std::size_t>(buffer->size) / static_cast<std::size_t>(stride));
    float* to = nullptr;
    c.capacity = capacity;
    if (count == 0 || FAILED(device().dev->CreateVertexBuffer(static_cast<UINT>(capacity * 4), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &c.vb, nullptr)) ||
        FAILED(c.vb->Lock(0, 0, reinterpret_cast<void**>(&to), 0))) return nullptr;
    convertVertices(to, *buffer, a.type, a.normalized, stride, within, 0, count);
    c.vb->Unlock();
    c.generation = buffer->rangeGeneration;
    return c.vb;
}

IDirect3DVertexBuffer9* cornerBuffer(Device& d, std::size_t count) {
    if (d.cornerVB != nullptr && d.cornerCount >= count) return d.cornerVB;
    if (d.cornerVB != nullptr) d.cornerVB->Release();
    d.cornerVB = nullptr;
    d.cornerCount = std::max<std::size_t>(count * 2, 65536);
    float* to = nullptr;
    if (FAILED(d.dev->CreateVertexBuffer(static_cast<UINT>(d.cornerCount * 4 + 16), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &d.cornerVB, nullptr)) ||
        FAILED(d.cornerVB->Lock(0, 0, reinterpret_cast<void**>(&to), 0))) return nullptr;
    for (std::size_t i = 0; i < d.cornerCount + 4; ++i) to[i] = static_cast<float>(i & 3);
    d.cornerVB->Unlock();
    return d.cornerVB;
}

}  // namespace

// Part of a buffer was written: only those vertices of its converted copies are made again (a block edit writes a few
// hundred vertices into an arena of millions). A copy that was already out of date is left to be made again whole.
void dropConverted(const GlBuffer& gone) {
    auto& copies = convertedBuffers();
    for (auto it = copies.begin(); it != copies.end();) {
        if (bufferPtr(std::get<0>(it->first)) != &gone) {
            ++it;
            continue;
        }
        if (it->second.vb != nullptr) it->second.vb->Release();
        it = copies.erase(it);
    }
}

void updateConverted(const GlBuffer& written, std::uint32_t before, std::size_t offset, std::size_t bytes) {
    static const bool off = std::getenv("FALCON_D3D9_FULL_CONVERT") != nullptr;  // every copy is then made again whole
    if (off) return;
    for (auto& [key, c] : convertedBuffers()) {
        const auto& [id, within, stride, type, normalized] = key;
        if (bufferPtr(id) != &written || c.vb == nullptr || c.generation != before || bytes == 0) continue;
        const std::size_t step = static_cast<std::size_t>(stride);
        const std::size_t count = written.shadow.size() / step, first = offset / step;
        if (count > c.capacity) continue;  // (written past what was declared: the copy is made again, larger)
        const std::size_t end = std::min(count, (offset + bytes + step - 1) / step);
        if (first < end) {
            float* to = nullptr;
            if (FAILED(c.vb->Lock(static_cast<UINT>(first * 4), static_cast<UINT>((end - first) * 4), reinterpret_cast<void**>(&to), 0))) continue;
            convertVertices(to, written, type, normalized, stride, static_cast<int>(within), first, end - first);
            c.vb->Unlock();
        }
        c.generation = written.rangeGeneration;
    }
}

namespace {

LayoutKey layoutKey(const ShaderPair& pair, const GlVao& vao) {
    LayoutKey key;
    key.pair = &pair;
    if (pair.fullscreen) return key;
    for (std::size_t i = 0; i < kMaxInputs && pair.inputs[i] != '\0'; ++i) {
        const VertexAttrib& a = vao.attribs[pair.inputs[i] - '0'];
        if (a.enabled && bufferPtr(a.buffer) != nullptr) {
            key.inputs[i] = (static_cast<std::uint32_t>(declTypeOf(a)) + 1u) << 16 | (static_cast<std::uint32_t>(needsConversion(a) ? 0 : elementOffsetOf(a)) & 0xFFFFu);
        }
    }
    return key;
}

IDirect3DVertexDeclaration9* declarationFor(const ShaderPair& pair, const GlVao& vao, GLuint vaoId) {
    DeclarationCache& cache = declarationCache();
    const auto rememberGen = [&](IDirect3DVertexDeclaration9* declaration) {
        cache.genPair = &pair;
        cache.genVaoId = vaoId;
        cache.genVaoLayout = vao.layoutGeneration;
        cache.genDecl = declaration;
    };
    if (genFast && cache.genDecl != nullptr && cache.genPair == &pair && cache.genVaoId == vaoId && cache.genVaoLayout == vao.layoutGeneration) {
        return cache.genDecl;
    }
    const LayoutKey key = layoutKey(pair, vao);
    if (fastDraw && cache.lastDecl != nullptr && cache.lastKey == key) {
        if (genFast) rememberGen(cache.lastDecl);
        return cache.lastDecl;
    }
    for (const auto& [known, declaration] : cache.entries) {
        if (known == key) {
            if (fastDraw) cache.lastKey = key, cache.lastDecl = declaration;
            if (genFast) rememberGen(declaration);
            return declaration;
        }
    }
    Device& d = device();
    D3DVERTEXELEMENT9 elements[16] = {};
    int count = 0;
    if (pair.fullscreen) {
        elements[count++] = {0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0};
    } else {
        for (const char* p = pair.inputs; *p != '\0'; ++p) {
            const int location = *p - '0';
            const VertexAttrib& a = vao.attribs[location];
            const bool usable = a.enabled && bufferPtr(a.buffer) != nullptr;
            if (usable) {
                const D3DDECLTYPE type = declTypeOf(a);
                if (type == D3DDECLTYPE_UNUSED) {
                    static bool warned = false;
                    if (!warned) {
                        warned = true;
                        std::fprintf(stderr, "[d3d9] attribute %d: no D3D9 vertex format for size %d type 0x%X normalized %d\n", location, a.size, a.type, a.normalized ? 1 : 0);
                    }
                    return nullptr;
                }
                elements[count++] = {static_cast<WORD>(location), static_cast<WORD>(needsConversion(a) ? 0 : elementOffsetOf(a)), static_cast<BYTE>(type), D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD,
                                     static_cast<BYTE>(location)};
            } else {
                // An attribute with no array behind it is the constant (0, 0, 0, 1) in OpenGL; the stream reads the one vertex of zeroVB with stride 0.
                elements[count++] = {static_cast<WORD>(location), 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, static_cast<BYTE>(location)};
            }
        }
    }
    elements[count++] = D3DDECL_END();
    IDirect3DVertexDeclaration9* declaration = nullptr;
    if (FAILED(d.dev->CreateVertexDeclaration(elements, &declaration)) || declaration == nullptr) return nullptr;
    cache.entries.emplace_back(key, declaration);
    if (fastDraw) cache.lastKey = key, cache.lastDecl = declaration;
    if (genFast) rememberGen(declaration);
    return declaration;
}

void releaseDeclarations() {
    DeclarationCache& cache = declarationCache();
    for (auto& [key, declaration] : cache.entries) {
        if (declaration != nullptr) declaration->Release();
    }
    cache.entries.clear();
    cache.lastDecl = nullptr;
    cache.genDecl = nullptr;
}

}  // namespace

void applyRenderStates(Device& d, const RenderTargetInfo& target, const GlState& s, bool flipY) {
    if (fastDraw && !flipY) {
        Device::StateKey key{};
        key.targetSurface = target.surface;
        key.backbuffer = target.backbuffer;
        key.withDepth = target.backbuffer || target.depth != nullptr;
        key.noColor = target.noColor;
        key.width = target.width;
        key.height = target.height;
        key.depthTest = s.depthTest;
        key.depthMask = s.depthMask;
        key.cullFace = s.cullFace;
        key.blend = s.blend;
        key.scissorTest = s.scissorTest;
        key.viewportSet = s.viewportSet;
        key.depthFunc = s.depthFunc;
        key.cullMode = s.cullMode;
        key.frontFace = s.frontFace;
        key.blendSrcRgb = s.blendSrcRgb;
        key.blendDstRgb = s.blendDstRgb;
        key.blendSrcAlpha = s.blendSrcAlpha;
        key.blendDstAlpha = s.blendDstAlpha;
        key.viewport = {s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]};
        key.scissor = {s.scissor[0], s.scissor[1], s.scissor[2], s.scissor[3]};
        if (d.lastStateKnown && d.lastStateKey == key) return;
        d.lastStateKey = key;
        d.lastStateKnown = true;
    } else {
        d.lastStateKnown = false;  // the states below are not the ones the key describes
    }
    const bool hasDepth = target.backbuffer || target.depth != nullptr;
    setRenderState(d, D3DRS_ZENABLE, s.depthTest && hasDepth ? D3DZB_TRUE : D3DZB_FALSE);
    setRenderState(d, D3DRS_ZWRITEENABLE, s.depthTest && hasDepth && s.depthMask ? TRUE : FALSE);
    setRenderState(d, D3DRS_ZFUNC, compareOf(s.depthFunc));

    DWORD cull = D3DCULL_NONE;
    if (s.cullFace) {
        // The shaders hand the OpenGL clip position on (y left alone), and D3D9 takes a triangle that is counter-clockwise in OpenGL's window for one
        // of its own back faces: with FrontFace(CCW), culling the back faces is D3DCULL_CW (measured against the OpenGL picture).
        const bool frontIsCw = (s.frontFace == gl::CCW) != flipY;  // (drawn upside down, the winding turns)
        if (s.cullMode == 0x0404) cull = frontIsCw ? D3DCULL_CCW : D3DCULL_CW;  // GL_FRONT
        else cull = frontIsCw ? D3DCULL_CW : D3DCULL_CCW;                      // GL_BACK
    }
    setRenderState(d, D3DRS_CULLMODE, cull);

    setRenderState(d, D3DRS_ALPHABLENDENABLE, s.blend ? TRUE : FALSE);
    setRenderState(d, D3DRS_SRCBLEND, blendOf(s.blendSrcRgb));
    setRenderState(d, D3DRS_DESTBLEND, blendOf(s.blendDstRgb));
    const bool separate = s.blendSrcRgb != s.blendSrcAlpha || s.blendDstRgb != s.blendDstAlpha;
    if (separate && d.separateAlphaBlend) {
        setRenderState(d, D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
        setRenderState(d, D3DRS_SRCBLENDALPHA, blendOf(s.blendSrcAlpha));
        setRenderState(d, D3DRS_DESTBLENDALPHA, blendOf(s.blendDstAlpha));
    } else {
        setRenderState(d, D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    }
    setRenderState(d, D3DRS_ALPHATESTENABLE, FALSE);
    setRenderState(d, D3DRS_LIGHTING, FALSE);
    setRenderState(d, D3DRS_FOGENABLE, FALSE);
    setRenderState(d, D3DRS_STENCILENABLE, FALSE);
    setRenderState(d, D3DRS_DITHERENABLE, FALSE);
    setRenderState(d, D3DRS_COLORWRITEENABLE,
                        target.noColor ? 0 : D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    setRenderState(d, D3DRS_ANTIALIASEDLINEENABLE, FALSE);
    setRenderState(d, D3DRS_CLIPPING, TRUE);

    // Viewport and scissor: OpenGL measures both from the bottom-left corner and D3D9 from the top-left.
    D3DVIEWPORT9 viewport{};
    if (s.viewportSet && s.viewport[2] > 0 && s.viewport[3] > 0) {
        viewport.Width = static_cast<DWORD>(s.viewport[2]);
        viewport.Height = static_cast<DWORD>(s.viewport[3]);
        viewport.X = static_cast<DWORD>(std::max(0, s.viewport[0]));
        viewport.Y = static_cast<DWORD>(std::max(0, flipY ? s.viewport[1] : target.height - s.viewport[1] - s.viewport[3]));
    } else {
        viewport.Width = static_cast<DWORD>(target.width);
        viewport.Height = static_cast<DWORD>(target.height);
    }
    viewport.MinZ = 0.0f;
    viewport.MaxZ = 1.0f;
    setViewport(d, viewport);

    if (s.scissorTest) {
        const int sx = std::clamp<int>(s.scissor[0], 0, target.width);
        const int sw = std::clamp<int>(s.scissor[2], 0, target.width - sx);
        const int sh = std::clamp<int>(s.scissor[3], 0, target.height);
        const int sy = std::clamp<int>(flipY ? s.scissor[1] : target.height - s.scissor[1] - sh, 0, target.height - sh);
        RECT rect{static_cast<LONG>(sx), static_cast<LONG>(sy), static_cast<LONG>(sx + sw), static_cast<LONG>(sy + sh)};
        setScissorRect(d, rect);
        setRenderState(d, D3DRS_SCISSORTESTENABLE, TRUE);
    } else {
        setRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    }
}

bool prepareDraw(GLenum mode, GLsizei count, bool indexed, GLenum indexType, std::uintptr_t indexOffset, GLint firstVertex, DrawInfo& out, GLint baseVertex) {
    Device& d = device();
    if (!d.active || d.dev == nullptr || count <= 0) return false;
    GlState& s = gls();
    GlProgram* p = programPtr(s.program);
    if (p == nullptr || !p->linked || p->vs == nullptr || p->ps == nullptr) return false;
    const bool packGeometry = p->translated != nullptr && p->translated->geometry != nullptr;
    if (p->translated != nullptr && !packGeometry) return prepareTranslatedDraw(*p, mode, count, out);
    if (!packGeometry && p->pair == nullptr) return false;

    // Culling both faces draws nothing.
    if (s.cullFace && s.cullMode == 0x0408) return false;

    const ShaderPair& pair = packGeometry ? *p->translated->geometry : *p->pair;
    if (s.vao == 0 || s.vao >= s.vaos.size()) return false;
    const GlVao& vao = s.vaos[s.vao];

    out.baseVertex = baseVertex;
    out.primitive = mode == gl::LINES ? D3DPT_LINELIST : D3DPT_TRIANGLELIST;
    const int perPrimitive = mode == gl::LINES ? 2 : 3;
    out.primitiveCount = count / perPrimitive;
    if (out.primitiveCount <= 0) return false;

    RenderTargetInfo target;
    if (!currentRenderTarget(target)) return false;
    bindRenderTarget(target);
    if (!ensureInScene()) return false;
    // (a pack draws into textures upside down, as OpenGL lays them out)
    const bool flip = !target.backbuffer && glLayout();
    applyRenderStates(d, target, s, flip);
    if (packGeometry && !bindTranslated(*p, flip)) return false;
    if (!packGeometry && glLayout() && d.flipSent != static_cast<int>(flip)) {
        const float value[4] = {flip ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
        d.dev->SetVertexShaderConstantF(255, value, 1);
        d.flipSent = static_cast<int>(flip);
    }

    // Vertex declaration and streams.
    IDirect3DVertexDeclaration9* declaration = declarationFor(pair, vao, s.vao);
    if (declaration == nullptr) return false;
    if (d.boundDecl != declaration) {
        d.dev->SetVertexDeclaration(declaration);
        d.boundDecl = declaration;
    }
    Device::StreamKey streamKey{&pair, &vao, firstVertex, vao.layoutGeneration, bufferGeneration()};
    const bool streamHit = genFast && d.lastStreamKeyKnown && d.lastStreamKey == streamKey;
    if (!streamHit) {
        d.lastStreamKeyKnown = false;  // a draw abandoned half-way leaves other streams bound
        if (pair.fullscreen) {
            setStreamSource(d, 0, d.fullscreenVB, 0, 2 * sizeof(float));
        } else {
            for (const char* q = pair.inputs; *q != '\0'; ++q) {
                const int location = *q - '0';
                const VertexAttrib& a = vao.attribs[location];
                const bool usable = a.enabled && bufferPtr(a.buffer) != nullptr;
                if (!usable) {
                    // location 8 is falconCornerId (tools/sm3/translate.py): the vertex number modulo 4
                    const VertexAttrib& first = vao.attribs[0];
                    const GlBuffer* vertices = packGeometry && location == 8 ? bufferPtr(first.buffer) : nullptr;
                    if (vertices != nullptr && effectiveStride(first) > 0) {
                        IDirect3DVertexBuffer9* corner = cornerBuffer(d, vertices->shadow.size() / static_cast<std::size_t>(effectiveStride(first)) + 4);
                        if (corner == nullptr) return false;
                        setStreamSource(d, static_cast<UINT>(location), corner, static_cast<UINT>(firstVertex & 3) * 4, 4);
                    } else {
                        setStreamSource(d, static_cast<UINT>(location), d.zeroVB, 0, 0);
                    }
                    continue;
                }
                if (needsConversion(a)) {
                    IDirect3DVertexBuffer9* converted = convertedBufferOf(a);
                    if (converted == nullptr) return false;
                    const std::size_t skipped = (a.offset - static_cast<std::uintptr_t>(elementOffsetOf(a))) / static_cast<std::size_t>(effectiveStride(a));
                    setStreamSource(d, static_cast<UINT>(location), converted, static_cast<UINT>((skipped + static_cast<std::size_t>(firstVertex)) * 4), 4);
                    continue;
                }
                IDirect3DVertexBuffer9* vb = vertexBufferOf(a.buffer);
                if (vb == nullptr) return false;
                const int stride = effectiveStride(a);
                const int elementOffset = elementOffsetOf(a);
                const std::uintptr_t offset = a.offset - static_cast<std::uintptr_t>(elementOffset) +
                                              static_cast<std::uintptr_t>(firstVertex) * static_cast<std::uintptr_t>(stride);
                setStreamSource(d, static_cast<UINT>(location), vb, static_cast<UINT>(offset), static_cast<UINT>(stride));
            }
        }
        if (genFast) {
            d.lastStreamKey = streamKey;
            d.lastStreamKeyKnown = true;
        }
    }

    if (indexed) {
        const GLuint ibId = vao.elementBuffer;
        IDirect3DIndexBuffer9* ib = indexBufferOf(ibId, indexType);
        if (ib == nullptr) return false;
        if (d.boundIB != ib) {
            d.dev->SetIndices(ib);
            d.boundIB = ib;
        }
        const int isize = indexType == gl::UNSIGNED_INT ? 4 : 2;
        out.startIndex = static_cast<int>(indexOffset) / isize;
        // D3D9 wants the range of vertex indices the draw reads: taken from the copy of the index buffer (a scan of the drawn indices).
        GlBuffer* buffer = bufferPtr(ibId);
        if (buffer == nullptr) return false;
        const std::size_t first = static_cast<std::size_t>(indexOffset);
        const std::size_t bytes = static_cast<std::size_t>(count) * static_cast<std::size_t>(isize);
        if (first + bytes > buffer->shadow.size()) return false;
        const std::uint64_t rangeKey = static_cast<std::uint64_t>(first) | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(count)) << 32) |
                                       (indexType == gl::UNSIGNED_INT ? 0x8000000000000000ull : 0ull);
        int lo = 0x7FFFFFFF, hi = -1;
        // The terrain draws hundreds of sections from the same index buffer: a one-entry cache hits on consecutive draws without hashing.
        static const GlBuffer* lastBuf = nullptr;
        static std::uint32_t lastGen = 0;
        static std::uint64_t lastRangeKey = 0;
        static int lastLo = 0, lastHi = -1;
        const bool lastHit = fastDraw && lastBuf == buffer && lastGen == buffer->rangeGeneration && lastRangeKey == rangeKey;
        if (lastHit) {
            lo = lastLo;
            hi = lastHi;
        } else if (const auto known = buffer->indexRanges.find(rangeKey); known != buffer->indexRanges.end()) {
            lo = known->second.first;
            hi = known->second.second;
        } else {
            if (indexType == gl::UNSIGNED_INT) {
                const auto* idx = reinterpret_cast<const std::uint32_t*>(buffer->shadow.data() + first);
                for (GLsizei i = 0; i < count; ++i) {
                    const int v = static_cast<int>(idx[i]);
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            } else {
                const auto* idx = reinterpret_cast<const std::uint16_t*>(buffer->shadow.data() + first);
                for (GLsizei i = 0; i < count; ++i) {
                    const int v = idx[i];
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            }
            if (buffer->indexRanges.size() >= 65536) {
                buffer->indexRanges.clear();
                buffer->rangeGeneration = ++indexGeneration();
            }
            buffer->indexRanges.emplace(rangeKey, std::make_pair(lo, hi));
        }
        if (fastDraw && !lastHit) {
            lastBuf = buffer;
            lastGen = buffer->rangeGeneration;
            lastRangeKey = rangeKey;
            lastLo = lo;
            lastHi = hi;
        }
        if (hi < lo) return false;
        out.minVertex = lo;
        out.numVertices = hi - lo + 1;
    } else {
        out.minVertex = 0;
        out.numVertices = count;
    }

    // Samplers: each declares which texture unit it reads; the unit's bound texture of the sampler's kind is put in the sampler's register.
    const auto kindOf = [](UniformKind k) {
        switch (k) {
            case kSampler2D: return Tex2D;
            case kSampler2DArray: return Tex2DArray;
            case kSampler3D: return Tex3D;
            default: return TexCube;
        }
    };
    const SamplerBinding* arrayBinding = nullptr;
    SamplerBinding arrayStorage;
    bool samplerHit = false;
    if (genFast && d.lastSamplerKnown && d.lastSamplerProgram == p && d.lastSamplerGeneration == samplerGeneration()) {
        samplerHit = true;
    } else if (fastDraw && d.lastSamplerKnown && d.lastSamplerProgram == p) {
        samplerHit = true;
        for (int i = 0; i < pair.uniformCount; ++i) {
            const UniformDef& def = pair.uniforms[i];
            if (def.kind < kSampler2D || def.kind > kSamplerCube || def.reg < 0 || def.reg >= 8) continue;
            const int unit = std::clamp(p->samplerUnit[def.reg], 0, 15);
            const GLuint id = s.units[unit].texture[kindOf(def.kind)];
            GlTexture* t = texturePtr(id);
            if (d.lastSamplerTex[def.reg] != id || d.lastSamplerGen[def.reg] != (t != nullptr ? t->generation : 0u) ||
                d.lastSamplerUnit[def.reg] != unit) {
                samplerHit = false;
                break;
            }
        }
    }
    if (!samplerHit) {
        d.lastSamplerKnown = false;  // same for the texture stages
        for (int i = 0; i < pair.uniformCount; ++i) {
            const UniformDef& def = pair.uniforms[i];
            if (def.kind < kSampler2D || def.kind > kSamplerCube) continue;
            const int kind = kindOf(def.kind);
            const int unit = def.reg < 8 ? std::clamp(p->samplerUnit[def.reg], 0, 15) : 0;
            SamplerBinding binding;
            samplerFor(unit, kind, binding);
            if (binding.texture == nullptr) return false;
            setTexture(d, static_cast<DWORD>(def.reg), binding.texture);
            setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_MINFILTER, binding.minFilter);
            setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_MAGFILTER, binding.magFilter);
            setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_MIPFILTER, binding.mipFilter);
            setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_ADDRESSU, binding.addrU);
            setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_ADDRESSV, binding.addrV);
            setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_ADDRESSW, binding.addrW);
            if (binding.flattenedArray) {
                arrayStorage = binding;
                arrayBinding = &arrayStorage;
            }
        }
        if (fastDraw) {
            d.lastSamplerProgram = p;
            d.lastSamplerGeneration = samplerGeneration();
            d.lastSamplerKnown = true;
            for (int i = 0; i < pair.uniformCount; ++i) {
                const UniformDef& def = pair.uniforms[i];
                if (def.kind < kSampler2D || def.kind > kSamplerCube || def.reg < 0 || def.reg >= 8) continue;
                const int unit = std::clamp(p->samplerUnit[def.reg], 0, 15);
                const GLuint id = s.units[unit].texture[kindOf(def.kind)];
                GlTexture* t = texturePtr(id);
                d.lastSamplerTex[def.reg] = id;
                d.lastSamplerGen[def.reg] = t != nullptr ? t->generation : 0u;
                d.lastSamplerUnit[def.reg] = unit;
            }
        }
    }
    if (!samplerHit && pair.arrayParamReg >= 0 && arrayBinding != nullptr) {
        const int base = pair.arrayParamReg * 4;
        if (base + 4 <= static_cast<int>(p->regs.size())) {
            std::memcpy(p->regs.data() + base, arrayBinding->arrayParams, sizeof arrayBinding->arrayParams);
            if (pair.arrayParamReg >= 0 && pair.arrayParamReg < 64) p->dirtyRegs |= 1ull << pair.arrayParamReg;
            else p->dirtyRegs = ~0ull;
        }
    }

    if (d.boundVS != p->vs) {
        d.dev->SetVertexShader(p->vs);
        d.boundVS = p->vs;
    }
    if (d.boundPS != p->ps) {
        d.dev->SetPixelShader(p->ps);
        d.boundPS = p->ps;
    }
    // The registers that differ from what the device has, as one run (between two sections of the world only the offset does). The constant registers are the
    // device's, shared by every program, so what is remembered is what the device holds, not which program put it there.
    const auto send = [&](std::vector<float>& sent, auto set) {
        const auto registers = static_cast<std::size_t>(p->regCount);
        const auto differs = [&](std::size_t r) { return (r + 1) * 4 > sent.size() || std::memcmp(sent.data() + r * 4, p->regs.data() + r * 4, 4 * sizeof(float)) != 0; };
        std::size_t first = 0, end = registers;
        if (genFast && p->dirtyRegs != ~0ull && registers <= 64) {
            // Only the registers touched since the last draw can differ; the terrain changes one (uOffset) per section.
            // (std::countr_zero and bit_width, not _BitScanForward64: that one does not exist in 32-bit builds)
            if (p->dirtyRegs != 0) {
                first = static_cast<std::size_t>(std::countr_zero(p->dirtyRegs));
                end = static_cast<std::size_t>(std::bit_width(p->dirtyRegs));
            } else {
                first = registers;
                end = 0;
            }
        } else if (fastDraw && p->dirtyRegs != ~0ull && registers <= 64) {
            first = registers;
            end = 0;
            for (std::size_t r = 0; r < registers; ++r) {
                if (p->dirtyRegs & (1ull << r)) {
                    first = std::min(first, r);
                    end = std::max(end, r + 1);
                }
            }
        }
        while (first < end && !differs(first)) ++first;
        while (end > first && !differs(end - 1)) --end;
        if (first >= end) return;
        set(static_cast<UINT>(first), p->regs.data() + first * 4, static_cast<UINT>(end - first));
        if (sent.size() < end * 4) sent.resize(end * 4);
        std::memcpy(sent.data() + first * 4, p->regs.data() + first * 4, (end - first) * 4 * sizeof(float));
    };
    send(d.sentVsConstants, [&](UINT at, const float* data, UINT registers) { d.dev->SetVertexShaderConstantF(at, data, registers); });
    send(d.sentPsConstants, [&](UINT at, const float* data, UINT registers) { d.dev->SetPixelShaderConstantF(at, data, registers); });
    if (fastDraw) p->dirtyRegs = 0;
    return true;
}

namespace glemu {

void DrawArrays(GLenum mode, GLint first, GLsizei count) {
    DrawInfo info;
    if (!prepareDraw(mode, count, false, 0, 0, first, info)) return;
    device().dev->DrawPrimitive(info.primitive, 0, static_cast<UINT>(info.primitiveCount));
}

void DrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    DrawInfo info;
    if (!prepareDraw(mode, count, true, type, reinterpret_cast<std::uintptr_t>(indices), 0, info)) return;
    device().dev->DrawIndexedPrimitive(info.primitive, 0, static_cast<UINT>(info.minVertex), static_cast<UINT>(info.numVertices), static_cast<UINT>(info.startIndex),
                                       static_cast<UINT>(info.primitiveCount));
}

void DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint baseVertex) {
    DrawInfo info;
    if (!prepareDraw(mode, count, true, type, reinterpret_cast<std::uintptr_t>(indices), 0, info, baseVertex)) return;
    device().dev->DrawIndexedPrimitive(info.primitive, baseVertex, static_cast<UINT>(info.minVertex), static_cast<UINT>(info.numVertices), static_cast<UINT>(info.startIndex),
                                       static_cast<UINT>(info.primitiveCount));
}

}  // namespace glemu

void releaseDrawObjects() {
    Device& d = device();
    if (d.translatedDecl != nullptr) d.translatedDecl->Release();
    if (d.translatedVB != nullptr) d.translatedVB->Release();
    d.translatedDecl = nullptr;
    d.translatedVB = nullptr;
    if (d.cornerVB != nullptr) d.cornerVB->Release();
    d.cornerVB = nullptr;
    if (d.depthCopyVS != nullptr) d.depthCopyVS->Release();
    if (d.depthCopyPS != nullptr) d.depthCopyPS->Release();
    d.depthCopyVS = nullptr;
    d.depthCopyPS = nullptr;
    for (auto& [key, converted] : convertedBuffers()) {
        if (converted.vb != nullptr) converted.vb->Release();
    }
    convertedBuffers().clear();
    releaseDeclarations(); }

}  // namespace falcon::d3d9
