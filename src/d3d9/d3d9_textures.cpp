#include "d3d9_state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace falcon::d3d9 {

namespace {

constexpr GLenum kTexture2D = 0x0DE1;
constexpr GLenum kTexture2DArray = 0x8C1A;
constexpr GLenum kTexture3D = 0x806F;
constexpr GLenum kTextureCube = 0x8513;
constexpr GLenum kCubeFirstFace = 0x8515;
constexpr GLenum kRed = 0x1903;
constexpr GLenum kR8 = 0x8229;
constexpr D3DFORMAT kIntz = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));  // a depth buffer a shader can sample

bool isDepthFormat(GLenum f) { return f == 0x1902 || f == 0x81A5 || f == 0x81A6 || f == 0x8CAC || f == 0x88F0; }
constexpr GLenum kTextureMaxLevel = 0x813D;
constexpr GLenum kMirroredRepeat = 0x8370;
constexpr GLenum kClampToBorder = 0x812D;

bool kindOfTarget(GLenum target, TexKind& kind) {
    if (target == kTexture2D) kind = Tex2D;
    else if (target == kTexture2DArray) kind = Tex2DArray;
    else if (target == kTexture3D) kind = Tex3D;
    else if (target == kTextureCube || (target >= kCubeFirstFace && target < kCubeFirstFace + 6)) kind = TexCube;
    else return false;
    return true;
}

GlTexture* boundTexture(GLenum target) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return nullptr;
    GlState& s = gls();
    return texturePtr(s.units[s.activeUnit].texture[kind]);
}

int pow2AtLeast(int v) {
    int p = 1;
    while (p < v) p <<= 1;
    return p;
}

std::uint16_t toHalf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::int32_t exponent = static_cast<std::int32_t>((bits >> 23) & 0xFF) - 127 + 15;
    std::uint32_t mantissa = bits & 0x7FFFFFu;
    if (((bits >> 23) & 0xFF) == 0xFF) return static_cast<std::uint16_t>(sign | 0x7C00u | (mantissa != 0 ? 0x200u : 0u));
    if (exponent >= 31) return static_cast<std::uint16_t>(sign | 0x7C00u);
    if (exponent <= 0) {
        if (exponent < -10) return static_cast<std::uint16_t>(sign);
        mantissa |= 0x800000u;
        const std::uint32_t shift = static_cast<std::uint32_t>(14 - exponent);
        return static_cast<std::uint16_t>(sign | ((mantissa + (1u << (shift - 1))) >> shift));
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exponent) << 10) | ((mantissa + 0x1000u) >> 13));
}

unsigned char byteOf(float value) {
    if (!(value > 0.0f)) return 0;  // (also not-a-number)
    if (value >= 1.0f) return 255;
    return static_cast<unsigned char>(value * 255.0f + 0.5f);
}

float fromHalf(std::uint16_t h) {
    const std::uint32_t sign = (static_cast<std::uint32_t>(h) & 0x8000u) << 16;
    std::uint32_t exponent = (static_cast<std::uint32_t>(h) >> 10) & 0x1Fu;
    std::uint32_t mantissa = static_cast<std::uint32_t>(h) & 0x3FFu;
    std::uint32_t bits;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            exponent = 127 - 15 + 1;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FFu;
            bits = sign | (exponent << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

// What glTexImage was handed, and what the D3D9 texture stores (RGBA channels, expanded from 1..4).
enum class SrcKind { UByte, Byte, UShort, Short, Half, Float, UInt, Int };
enum class DstKind { Byte, Half, Float32, L8 };

SrcKind srcKindOf(GLenum type, bool& known) {
    known = true;
    switch (type) {
        case 0x1400: return SrcKind::Byte;
        case 0x1401: return SrcKind::UByte;
        case 0x1402: return SrcKind::Short;
        case 0x1403: return SrcKind::UShort;
        case 0x1404: return SrcKind::Int;
        case 0x1405: return SrcKind::UInt;
        case 0x1406: return SrcKind::Float;
        case 0x140B: return SrcKind::Half;
        default: known = false; return SrcKind::UByte;
    }
}

int srcBytesOf(SrcKind kind) {
    switch (kind) {
        case SrcKind::UByte: case SrcKind::Byte: return 1;
        case SrcKind::UShort: case SrcKind::Short: case SrcKind::Half: return 2;
        default: return 4;
    }
}

int srcComponentsOf(GLenum format) {
    if (format == kRed) return 1;
    if (format == 0x8227) return 2;  // GL_RG
    if (format == 0x1907) return 3;  // GL_RGB
    return 4;
}

float srcChannel(const unsigned char* pixel, int c, SrcKind kind) {
    const std::size_t at = static_cast<std::size_t>(c) * static_cast<std::size_t>(srcBytesOf(kind));
    const unsigned char* p = pixel + at;
    switch (kind) {
        case SrcKind::UByte: return static_cast<float>(p[0]) / 255.0f;
        case SrcKind::Byte: return static_cast<float>(static_cast<std::int8_t>(p[0])) / 127.0f;
        case SrcKind::UShort: { std::uint16_t v; std::memcpy(&v, p, sizeof v); return static_cast<float>(v) / 65535.0f; }
        case SrcKind::Short: { std::int16_t v; std::memcpy(&v, p, sizeof v); return static_cast<float>(v) / 32767.0f; }
        case SrcKind::Half: { std::uint16_t v; std::memcpy(&v, p, sizeof v); return fromHalf(v); }
        case SrcKind::Float: { float v; std::memcpy(&v, p, sizeof v); return v; }
        case SrcKind::UInt: { std::uint32_t v; std::memcpy(&v, p, sizeof v); return static_cast<float>(v); }
        case SrcKind::Int: { std::int32_t v; std::memcpy(&v, p, sizeof v); return static_cast<float>(v); }
    }
    return 0.0f;
}

void touchTexture(GlTexture& t) {
    ++t.generation;
    ++samplerGeneration();
}

void releaseTexture(GlTexture& t) {
    touchTexture(t);
    if (t.tex2d != nullptr) t.tex2d->Release();
    if (t.tex3d != nullptr) t.tex3d->Release();
    if (t.cube != nullptr) t.cube->Release();
    Device& d = device();
    if (d.dev != nullptr && t.rtSurface != nullptr && d.depthTarget == t.rtSurface) {
        d.dev->SetDepthStencilSurface(nullptr);
        d.depthTarget = nullptr;
        d.renderTarget = nullptr;  // (the next bind sets both again)
    }
    if (t.rtSurface != nullptr) t.rtSurface->Release();
    t.tex2d = nullptr;
    t.tex3d = nullptr;
    t.cube = nullptr;
    t.rtSurface = nullptr;
    t.renderTarget = false;
    if (device().renderTarget != nullptr) {
        // (the surface the device has bound may have been this texture's: the next draw binds again)
        device().renderTarget = nullptr;
        device().currentIsBackbuffer = false;
    }
}

void fillZero2D(IDirect3DTexture9* tex, int w, int h) {
    if (tex == nullptr) return;
    D3DLOCKED_RECT locked{};
    if (SUCCEEDED(tex->LockRect(0, &locked, nullptr, 0))) {
        for (int y = 0; y < h; ++y) std::memset(static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(y) * static_cast<std::size_t>(locked.Pitch), 0,
                                               static_cast<std::size_t>(w) * 4);
        tex->UnlockRect(0);
    }
}

// One row of pixels converted from what OpenGL was given (1 to 4 channels of bytes, shorts, halves, floats or
// 32-bit integers) to the D3D9 texture's channels (four bytes BGRA, four half floats, four floats or L8).
void convertRow(const unsigned char* src, int width, int components, SrcKind srcKind, DstKind dstKind, unsigned char* dst) {
    if (dstKind == DstKind::L8 && srcKind == SrcKind::UByte && components == 1) {
        std::memcpy(dst, src, static_cast<std::size_t>(width));
        return;
    }
    const int srcPixel = components * srcBytesOf(srcKind);
    if (dstKind == DstKind::L8) {
        for (int x = 0; x < width; ++x) dst[x] = byteOf(srcChannel(src + static_cast<std::size_t>(x) * srcPixel, 0, srcKind));
        return;
    }
    if (dstKind == DstKind::Byte) {
        for (int x = 0; x < width; ++x) {
            const unsigned char* p = src + static_cast<std::size_t>(x) * srcPixel;
            const float r = components > 0 ? srcChannel(p, 0, srcKind) : 0.0f;
            const float g = components > 1 ? srcChannel(p, 1, srcKind) : 0.0f;
            const float b = components > 2 ? srcChannel(p, 2, srcKind) : 0.0f;
            const float a = components > 3 ? srcChannel(p, 3, srcKind) : 1.0f;
            dst[x * 4 + 0] = byteOf(b);
            dst[x * 4 + 1] = byteOf(g);
            dst[x * 4 + 2] = byteOf(r);
            dst[x * 4 + 3] = byteOf(a);
        }
        return;
    }
    if (dstKind == DstKind::Half) {
        auto* h = reinterpret_cast<std::uint16_t*>(dst);
        for (int x = 0; x < width; ++x) {
            const unsigned char* p = src + static_cast<std::size_t>(x) * srcPixel;
            for (int c = 0; c < 4; ++c) {
                if (c < components) {
                    if (srcKind == SrcKind::Half) {
                        std::uint16_t v;
                        std::memcpy(&v, p + static_cast<std::size_t>(c) * 2, sizeof v);
                        h[x * 4 + c] = v;
                    } else {
                        h[x * 4 + c] = toHalf(srcChannel(p, c, srcKind));
                    }
                } else {
                    h[x * 4 + c] = c == 3 ? 0x3C00u : 0u;
                }
            }
        }
        return;
    }
    auto* f = reinterpret_cast<float*>(dst);
    for (int x = 0; x < width; ++x) {
        const unsigned char* p = src + static_cast<std::size_t>(x) * srcPixel;
        for (int c = 0; c < 4; ++c) {
            f[x * 4 + c] = c < components ? srcChannel(p, c, srcKind) : (c == 3 ? 1.0f : 0.0f);
        }
    }
}

// Writes an atlas cell (or part of one) of the flattened texture array: level 0 sits at the cell's top left (2T x T cells), the smaller levels stacked to its right.
void writeAtlasRect(GlTexture& t, int level, int layer, int x, int y, int w, int h, int components, SrcKind srcKind, const unsigned char* src, std::size_t srcRowBytes) {
    if (t.tex2d == nullptr) return;
    const int T = t.atlasTile;
    const int levelSize = std::max(1, T >> level);
    const int cy = layer / t.atlasCols;
    const int cx = layer - cy * t.atlasCols;
    const int ox = cx * 2 * T + (level == 0 ? 0 : T);
    const int oy = cy * T + (level == 0 ? 0 : T - 2 * levelSize);
    RECT rect{static_cast<LONG>(ox + x), static_cast<LONG>(oy + y), static_cast<LONG>(ox + x + w), static_cast<LONG>(oy + y + h)};
    D3DLOCKED_RECT locked{};
    if (FAILED(t.tex2d->LockRect(0, &locked, &rect, 0))) return;
    const DstKind dstKind = t.r8Format ? DstKind::L8 : DstKind::Byte;
    for (int row = 0; row < h; ++row) {
        auto* dst = static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(locked.Pitch);
        convertRow(src + static_cast<std::size_t>(row) * srcRowBytes, w, components, srcKind, dstKind, dst);
    }
    t.tex2d->UnlockRect(0);
}

void upload(GlTexture& t, int level, int x, int y, int z, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    if (data == nullptr || w <= 0 || h <= 0 || d <= 0) return;
    bool known = false;
    const SrcKind srcKind = srcKindOf(type, known);
    if (!known) return;
    if (!ensureTexture(t)) return;
    const int components = srcComponentsOf(format);
    const int srcPixel = components * srcBytesOf(srcKind);
    const std::size_t align = static_cast<std::size_t>(std::max(gls().unpackAlignment, 1));
    const std::size_t srcRowBytes = (static_cast<std::size_t>(w) * static_cast<std::size_t>(srcPixel) + align - 1) / align * align;
    const auto* in = static_cast<const unsigned char*>(data);

    if (t.kind == Tex2DArray) {
        for (int slice = 0; slice < d; ++slice) {
            writeAtlasRect(t, level, z + slice, x, y, w, h, components, srcKind, in + static_cast<std::size_t>(slice) * srcRowBytes * static_cast<std::size_t>(h),
                           srcRowBytes);
        }
        return;
    }
    if (t.kind == Tex2D) {
        if (t.tex2d == nullptr || level != 0) return;
        RECT rect{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + w), static_cast<LONG>(y + h)};
        D3DLOCKED_RECT locked{};
        if (FAILED(t.tex2d->LockRect(0, &locked, &rect, 0))) return;
        const DstKind dstKind = t.r8Format ? DstKind::L8 : (t.float32Format ? DstKind::Float32 : (t.floatFormat ? DstKind::Half : DstKind::Byte));
        for (int row = 0; row < h; ++row) {
            auto* dst = static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(locked.Pitch);
            convertRow(in + static_cast<std::size_t>(row) * srcRowBytes, w, components, srcKind, dstKind, dst);
        }
        t.tex2d->UnlockRect(0);
        return;
    }
    if (t.kind == TexCube) {
        if (t.cube == nullptr || level != 0 || z < 0 || z > 5) return;
        RECT rect{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + w), static_cast<LONG>(y + h)};
        D3DLOCKED_RECT locked{};
        if (FAILED(t.cube->LockRect(static_cast<D3DCUBEMAP_FACES>(z), 0, &locked, &rect, 0))) return;
        for (int row = 0; row < h; ++row) {
            auto* dst = static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(locked.Pitch);
            convertRow(in + static_cast<std::size_t>(row) * srcRowBytes, w, components, srcKind, DstKind::Byte, dst);
        }
        t.cube->UnlockRect(static_cast<D3DCUBEMAP_FACES>(z), 0);
        return;
    }
    if (t.kind == Tex3D) {
        if (t.tex3d == nullptr || level != 0) return;
        // (a boxed LockBox is refused on a managed volume texture, even for the whole volume: lock it all and place the rows ourselves)
        D3DLOCKED_BOX locked{};
        if (FAILED(t.tex3d->LockBox(0, &locked, nullptr, 0))) return;
        const DstKind dstKind = t.r8Format ? DstKind::L8 : (t.float32Format ? DstKind::Float32 : (t.floatFormat ? DstKind::Half : DstKind::Byte));
        const std::size_t dstPixel = dstKind == DstKind::L8 ? 1 : dstKind == DstKind::Byte ? 4 : dstKind == DstKind::Half ? 8 : 16;
        for (int slice = 0; slice < d; ++slice) {
            for (int row = 0; row < h; ++row) {
                auto* dst = static_cast<unsigned char*>(locked.pBits) +
                            static_cast<std::size_t>(z + slice) * static_cast<std::size_t>(locked.SlicePitch) +
                            static_cast<std::size_t>(y + row) * static_cast<std::size_t>(locked.RowPitch) +
                            static_cast<std::size_t>(x) * dstPixel;
                convertRow(in + (static_cast<std::size_t>(slice) * static_cast<std::size_t>(h) + static_cast<std::size_t>(row)) * srcRowBytes, w, components, srcKind, dstKind, dst);
            }
        }
        t.tex3d->UnlockBox(0);
    }
}

void specify(GLenum target, GLint level, GLint internalFormat, GLsizei w, GLsizei h, GLsizei depth, GLenum format, GLenum type, const void* data) {
    TexKind kind;
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !kindOfTarget(target, kind) || w <= 0 || h <= 0) return;
    int face = 0;
    int layers = depth;
    if (kind == TexCube) {
        face = target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
        layers = 6;
    }
    const GLenum newFormat = static_cast<GLenum>(internalFormat);
    const bool formatChanged = t->kindKnown && (t->kind != kind || (level == 0 && (t->width != w || t->height != h || t->depth != layers || t->internalFormat != newFormat)));
    if (formatChanged) releaseTexture(*t);
    t->kind = kind;
    t->kindKnown = true;
    if (level == 0) {
        t->width = w;
        t->height = h;
        t->depth = layers;
        t->internalFormat = newFormat;
        // 32-bit and 16-bit float formats keep their precision (and range) when sampled as lookups;
        // 1..3 channel data is expanded to four channels by the upload conversion.
        const bool is32F = newFormat == 0x8814 || newFormat == 0x8815 || newFormat == 0x8230 || newFormat == 0x822E;
        const bool is16F = newFormat == 0x881A || newFormat == 0x881B || newFormat == 0x822F || newFormat == 0x822D;
        if (newFormat == kR8) {
            t->format = D3DFMT_L8;
            t->r8Format = true;
            t->floatFormat = false;
            t->float32Format = false;
        } else if (is32F) {
            t->format = D3DFMT_A32B32G32R32F;
            t->r8Format = false;
            t->floatFormat = false;
            t->float32Format = true;
        } else if (is16F) {
            t->format = D3DFMT_A16B16G16R16F;
            t->r8Format = false;
            t->floatFormat = true;
            t->float32Format = false;
        } else {
            t->format = D3DFMT_A8R8G8B8;
            t->r8Format = false;
            t->floatFormat = false;
            t->float32Format = false;
        }
    }
    const int levelsBefore = t->levelsDefined;
    t->levelsDefined = std::max(t->levelsDefined, static_cast<int>(level) + 1);
    if (t->levelsDefined != levelsBefore || formatChanged) touchTexture(*t);
    if (data != nullptr && !isDepthFormat(newFormat)) {
        upload(*t, level, 0, 0, kind == TexCube ? face : 0, w, h, (kind == Tex2D || kind == TexCube) ? 1 : depth, format, type, data);
    } else if (kind == Tex2D && level == 0) {
        t->attachable = true;  // (made empty: the game may draw into it)
    }
}

void computeAtlasLayout(GlTexture& t) {
    const int T = std::max(1, t.width);
    const int layers = std::max(1, t.depth);
    int cols = 1;
    while (2 * cols * cols < layers) cols <<= 1;
    const int maxSize = device().maxTextureSize;
    while (cols > 1 && cols * 2 * T > maxSize) cols >>= 1;
    t.atlasTile = T;
    t.atlasCols = cols;
    t.atlasSize = pow2AtLeast(cols * 2 * T);
}

// Makes the lower mip levels of every layer out of level 0 (a box filter, as a linear blit does for exact halves).
void generateAtlasMipmaps(GlTexture& t) {
    if (t.tex2d == nullptr || t.atlasTile <= 1) return;
    const int T = t.atlasTile;
    const int layers = std::max(1, t.depth);
    const int levels = std::clamp(std::min(t.levelsDefined, t.maxLevel + 1), 1, 5);
    if (levels <= 1) return;
    D3DLOCKED_RECT locked{};
    if (FAILED(t.tex2d->LockRect(0, &locked, nullptr, 0))) return;
    auto* base = static_cast<unsigned char*>(locked.pBits);
    const std::size_t pitch = static_cast<std::size_t>(locked.Pitch);
    std::vector<unsigned char> pixels(static_cast<std::size_t>(T) * static_cast<std::size_t>(T) * 4);
    std::vector<unsigned char> next(static_cast<std::size_t>(T) * static_cast<std::size_t>(T) * 4);
    for (int layer = 0; layer < layers; ++layer) {
        const int cy = layer / t.atlasCols;
        const int cx = layer - cy * t.atlasCols;
        const int cellX = cx * 2 * T;
        const int cellY = cy * T;
        // level 0 out of the atlas
        for (int y = 0; y < T; ++y) {
            std::memcpy(pixels.data() + static_cast<std::size_t>(y) * T * 4, base + static_cast<std::size_t>(cellY + y) * pitch + static_cast<std::size_t>(cellX) * 4,
                        static_cast<std::size_t>(T) * 4);
        }
        int size = T;
        for (int level = 1; level < levels; ++level) {
            const int ns = std::max(1, size / 2);
            for (int y = 0; y < ns; ++y) {
                for (int x = 0; x < ns; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        const int x0 = std::min(x * 2, size - 1), x1 = std::min(x * 2 + 1, size - 1);
                        const int y0 = std::min(y * 2, size - 1), y1 = std::min(y * 2 + 1, size - 1);
                        const auto at = [&](int px, int py) {
                            return static_cast<int>(pixels[(static_cast<std::size_t>(py) * size + static_cast<std::size_t>(px)) * 4 + c]);
                        };
                        next[(static_cast<std::size_t>(y) * ns + static_cast<std::size_t>(x)) * 4 + c] = static_cast<unsigned char>((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
                    }
                }
            }
            const int ox = cellX + T;
            const int oy = cellY + T - 2 * ns;
            for (int y = 0; y < ns; ++y) {
                std::memcpy(base + static_cast<std::size_t>(oy + y) * pitch + static_cast<std::size_t>(ox) * 4, next.data() + static_cast<std::size_t>(y) * ns * 4,
                            static_cast<std::size_t>(ns) * 4);
            }
            pixels.swap(next);
            size = ns;
        }
    }
    t.tex2d->UnlockRect(0);
}

}  // namespace

GlTexture* texturePtr(GLuint id) {
    auto& all = gls().textures;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

namespace {

// The format of a texture that is drawn into: a pack's HDR buffers must not be cut to 8 bits.
D3DFORMAT targetFormat(Device& d, GLenum internalFormat) {
    D3DFORMAT wanted = D3DFMT_A8R8G8B8;
    switch (internalFormat) {
        case 0x8814: case 0x8815: case 0x8230: case 0x822E: wanted = D3DFMT_A32B32G32R32F; break;  // 32-bit floats
        // 16-bit normalised targets need their full 16 bits per channel: half floats only keep 10 bits of
        // mantissa, which corrupts the 8+8 bit packing SEUS (and other packs) store in RGBA16 buffers.
        case 0x805B: case 0x8054: case 0x822C: case 0x822A: wanted = D3DFMT_A16B16G16R16; break;
        case 0x881A: case 0x881B: case 0x822F: case 0x822D: case 0x8C3A: case 0x8059:             // half floats, R11F_G11F_B10F, RGB10_A2
            wanted = D3DFMT_A16B16G16R16F;
            break;
        default: return wanted;
    }
    D3DDEVICE_CREATION_PARAMETERS made{};
    D3DDISPLAYMODE mode{};
    if (FAILED(d.dev->GetCreationParameters(&made)) || FAILED(d.d3d->GetAdapterDisplayMode(made.AdapterOrdinal, &mode))) return D3DFMT_A8R8G8B8;
    const HRESULT ok = d.d3d->CheckDeviceFormat(made.AdapterOrdinal, made.DeviceType, mode.Format, D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, wanted);
    return SUCCEEDED(ok) ? wanted : D3DFMT_A8R8G8B8;
}

// A depth-only framebuffer: Direct3D 9 still wants a colour target of the same size.
IDirect3DSurface9* standIn(Device& d, int width, int height) {
    for (IDirect3DSurface9* surface : d.standIns) {
        D3DSURFACE_DESC desc{};
        if (SUCCEEDED(surface->GetDesc(&desc)) && desc.Width == static_cast<UINT>(width) && desc.Height == static_cast<UINT>(height)) return surface;
    }
    IDirect3DSurface9* made = nullptr;
    if (FAILED(d.dev->CreateRenderTarget(static_cast<UINT>(width), static_cast<UINT>(height), D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &made, nullptr))) return nullptr;
    d.standIns.push_back(made);
    return made;
}

}  // namespace

bool ensureTexture(GlTexture& t) {
    if (!t.exists || !t.kindKnown || t.width <= 0 || t.height <= 0) return false;
    Device& d = device();
    if (!d.active || d.dev == nullptr) return false;
    if (t.kind == Tex2D) {
        if (t.tex2d != nullptr) return true;
        if (isDepthFormat(t.internalFormat)) {
            const HRESULT made = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, D3DUSAGE_DEPTHSTENCIL, kIntz,
                                                      D3DPOOL_DEFAULT, &t.tex2d, nullptr);
            if (FAILED(made) || t.tex2d == nullptr || FAILED(t.tex2d->GetSurfaceLevel(0, &t.rtSurface))) {
                if (t.tex2d != nullptr) t.tex2d->Release();
                t.tex2d = nullptr;
                return false;
            }
            t.renderTarget = true;  // (default pool: let go before a device reset)
            touchTexture(t);
            return true;
        }
        if (t.attachable) {
            // Drawn into: a default-pool texture with a render-target surface (it cannot be locked; the game writes it with draws).
            const D3DFORMAT made = targetFormat(d, t.internalFormat);
            HRESULT hr = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, D3DUSAGE_RENDERTARGET, made, D3DPOOL_DEFAULT, &t.tex2d, nullptr);
            if (FAILED(hr) || t.tex2d == nullptr) {
                t.tex2d = nullptr;
                return false;
            }
            t.format = made;
            if (FAILED(t.tex2d->GetSurfaceLevel(0, &t.rtSurface)) || t.rtSurface == nullptr) {
                t.tex2d->Release();
                t.tex2d = nullptr;
                return false;
            }
            // (the card's memory as it was: a pack's history buffers would blur that garbage on forever)
            if (!isDepthFormat(t.internalFormat)) d.dev->ColorFill(t.rtSurface, nullptr, 0);
            t.renderTarget = true;
            touchTexture(t);
            return true;
        }
        HRESULT hr = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, 0, t.format, D3DPOOL_MANAGED, &t.tex2d, nullptr);
        if (FAILED(hr) || t.tex2d == nullptr) {
            // (a card without managed 32-bit float textures: 16-bit half floats, then the 8-bit stand-in)
            if (t.tex2d != nullptr) { t.tex2d->Release(); t.tex2d = nullptr; }
            if (t.float32Format) {
                t.float32Format = false;
                t.floatFormat = true;
                t.format = D3DFMT_A16B16G16R16F;
                hr = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, 0, t.format, D3DPOOL_MANAGED, &t.tex2d, nullptr);
            }
            if ((FAILED(hr) || t.tex2d == nullptr) && (t.floatFormat || t.r8Format)) {
                if (t.tex2d != nullptr) { t.tex2d->Release(); t.tex2d = nullptr; }
                t.format = D3DFMT_A8R8G8B8;
                t.floatFormat = false;
                t.float32Format = false;
                t.r8Format = false;
                hr = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, 0, t.format, D3DPOOL_MANAGED, &t.tex2d, nullptr);
            }
        }
        if (FAILED(hr) || t.tex2d == nullptr) {
            t.tex2d = nullptr;
            return false;
        }
        fillZero2D(t.tex2d, t.width, t.height);
        touchTexture(t);
        return true;
    }
    if (t.kind == Tex2DArray) {
        if (t.tex2d != nullptr) return true;
        computeAtlasLayout(t);
        const UINT size = static_cast<UINT>(std::max(1, t.atlasSize));
        if (FAILED(d.dev->CreateTexture(size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t.tex2d, nullptr)) || t.tex2d == nullptr) {
            t.tex2d = nullptr;
            return false;
        }
        fillZero2D(t.tex2d, static_cast<int>(size), static_cast<int>(size));
        touchTexture(t);
        return true;
    }
    if (t.kind == TexCube) {
        if (t.cube != nullptr) return true;
        const UINT side = static_cast<UINT>(t.width);
        if (FAILED(d.dev->CreateCubeTexture(side, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t.cube, nullptr)) || t.cube == nullptr) {
            t.cube = nullptr;
            return false;
        }
        for (int face = 0; face < 6; ++face) {
            D3DLOCKED_RECT locked{};
            if (SUCCEEDED(t.cube->LockRect(static_cast<D3DCUBEMAP_FACES>(face), 0, &locked, nullptr, 0))) {
                for (UINT y = 0; y < side; ++y) std::memset(static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(y) * static_cast<std::size_t>(locked.Pitch), 0, side * 4);
                t.cube->UnlockRect(static_cast<D3DCUBEMAP_FACES>(face), 0);
            }
        }
        touchTexture(t);
        return true;
    }
    if (t.kind == Tex3D) {
        if (t.tex3d != nullptr) return true;
        D3DFORMAT format = t.r8Format ? D3DFMT_L8 : (t.float32Format ? D3DFMT_A32B32G32R32F : (t.floatFormat ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8));
        const UINT w = static_cast<UINT>(t.width), h = static_cast<UINT>(t.height), depth = static_cast<UINT>(std::max(t.depth, 1));
        HRESULT hr = d.dev->CreateVolumeTexture(w, h, depth, 1, 0, format, D3DPOOL_MANAGED, &t.tex3d, nullptr);
        if (FAILED(hr) || t.tex3d == nullptr) {
            if (t.tex3d != nullptr) { t.tex3d->Release(); t.tex3d = nullptr; }
            if (t.float32Format) {
                t.float32Format = false;
                t.floatFormat = true;
                format = D3DFMT_A16B16G16R16F;
                hr = d.dev->CreateVolumeTexture(w, h, depth, 1, 0, format, D3DPOOL_MANAGED, &t.tex3d, nullptr);
            }
            if (FAILED(hr) || t.tex3d == nullptr) {
                if (t.tex3d != nullptr) { t.tex3d->Release(); t.tex3d = nullptr; }
                if (t.floatFormat || t.r8Format) {
                    t.float32Format = false;
                    t.floatFormat = false;
                    t.r8Format = false;
                    format = D3DFMT_A8R8G8B8;
                    hr = d.dev->CreateVolumeTexture(w, h, depth, 1, 0, format, D3DPOOL_MANAGED, &t.tex3d, nullptr);
                }
            }
        }
        if (FAILED(hr) || t.tex3d == nullptr) {
            t.tex3d = nullptr;
            return false;
        }
        t.format = format;
        D3DLOCKED_BOX locked{};
        if (SUCCEEDED(t.tex3d->LockBox(0, &locked, nullptr, 0))) {
            const auto bytes = static_cast<std::size_t>(locked.SlicePitch) * static_cast<std::size_t>(std::max(t.depth, 1));
            std::memset(locked.pBits, 0, bytes);
            t.tex3d->UnlockBox(0);
        }
        touchTexture(t);
        return true;
    }
    return false;
}

void releaseRenderTargetTextures() {
    for (GlTexture& t : gls().textures) {
        if (t.renderTarget) releaseTexture(t);
    }
    Device& d = device();
    d.renderTarget = nullptr;
    d.currentIsBackbuffer = true;
}

void releaseTextureObjects() {
    for (GlTexture& t : gls().textures) releaseTexture(t);
}

void createDummyTextures() {
    GlState& s = gls();
    Device& d = device();
    const GLuint savedBinding[4] = {s.units[0].texture[0], s.units[0].texture[1], s.units[0].texture[2], s.units[0].texture[3]};
    const int savedUnit = s.activeUnit;
    s.activeUnit = 0;
    const GLenum targets[4] = {kTexture2D, kTexture2DArray, kTexture3D, kTextureCube};
    const unsigned char black[4] = {0, 0, 0, 255};
    for (int kind = 0; kind < 4; ++kind) {
        glemu::GenTextures(1, &d.dummyTextures[kind]);
        glemu::BindTexture(targets[kind], d.dummyTextures[kind]);
        if (kind == TexCube) {
            for (GLenum face = 0; face < 6; ++face) glemu::TexImage2D(kCubeFirstFace + face, 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else if (kind == Tex2D) {
            glemu::TexImage2D(targets[kind], 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else if (kind == Tex2DArray) {
            std::vector<unsigned char> tile(16 * 16 * 4, 0);
            for (std::size_t i = 3; i < tile.size(); i += 4) tile[i] = 255;
            glemu::TexImage3D(targets[kind], 0, gl::RGBA8, 16, 16, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, tile.data());
        } else {
            glemu::TexImage3D(targets[kind], 0, gl::RGBA8, 1, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        }
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::NEAREST));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::NEAREST));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_WRAP_R, static_cast<GLint>(gl::CLAMP_TO_EDGE));
    }
    for (int kind = 0; kind < 4; ++kind) s.units[0].texture[kind] = savedBinding[kind];
    ++samplerGeneration();
    s.activeUnit = savedUnit;
}

namespace {

// The last binding handed out per texture unit and kind. Almost every draw binds the same block atlas and light map, and
// the filters, wrap modes and atlas layout behind a binding only change with the texture's generation.
struct SamplerCacheEntry {
    GLuint id = 0;
    int kind = -1;
    std::uint32_t generation = 0;
    bool valid = false;
    SamplerBinding binding;
};
std::array<std::array<SamplerCacheEntry, 4>, 16> g_samplerCache;

}  // namespace

void samplerFor(int unit, int kind, SamplerBinding& out) {
    GlState& s = gls();
    GLuint id = s.units[unit].texture[kind];
    GlTexture* t = texturePtr(id);
    SamplerCacheEntry* entry = unit >= 0 && unit < 16 ? &g_samplerCache[static_cast<std::size_t>(unit)][static_cast<std::size_t>(kind)] : nullptr;
    // On the hot path (the same tile or section drawn again and again) the cached binding is still good: no D3D object lookup.
    if (t != nullptr && entry != nullptr && entry->valid && entry->id == id && entry->kind == kind && entry->generation == t->generation) {
        out = entry->binding;
        return;
    }
    if (t == nullptr || !ensureTexture(*t)) {
        id = device().dummyTextures[kind];
        t = texturePtr(id);
        if (t == nullptr || !ensureTexture(*t)) {
            out = SamplerBinding{};
            return;
        }
    }
    if (entry != nullptr && entry->valid && entry->id == id && entry->kind == kind && entry->generation == t->generation) {
        out = entry->binding;
        return;
    }
    if (kind == Tex3D) out.texture = t->tex3d;
    else if (kind == TexCube) out.texture = t->cube;
    else out.texture = t->tex2d;

    const auto filterOf = [](GLenum f, bool& mip) {
        mip = false;
        switch (f) {
            case gl::NEAREST: return D3DTEXF_POINT;
            case gl::LINEAR: return D3DTEXF_LINEAR;
            case 0x2700: mip = true; return D3DTEXF_POINT;   // NEAREST_MIPMAP_NEAREST
            case 0x2701: mip = true; return D3DTEXF_LINEAR;  // LINEAR_MIPMAP_NEAREST
            case 0x2702: mip = true; return D3DTEXF_POINT;   // NEAREST_MIPMAP_LINEAR
            case 0x2703: mip = true; return D3DTEXF_LINEAR;  // LINEAR_MIPMAP_LINEAR
            default: return D3DTEXF_LINEAR;
        }
    };
    const auto wrapOf = [](GLenum w) {
        switch (w) {
            case gl::CLAMP_TO_EDGE: return D3DTADDRESS_CLAMP;
            case kMirroredRepeat: return D3DTADDRESS_MIRROR;
            case kClampToBorder: return D3DTADDRESS_BORDER;
            default: return D3DTADDRESS_WRAP;
        }
    };
    if (kind == Tex2D && isDepthFormat(t->internalFormat)) {
        out.minFilter = out.magFilter = D3DTEXF_POINT;
        out.mipFilter = D3DTEXF_NONE;
        out.addrU = wrapOf(t->wrapS);
        out.addrV = wrapOf(t->wrapT);
        out.addrW = D3DTADDRESS_CLAMP;
        if (entry != nullptr) *entry = SamplerCacheEntry{id, kind, t->generation, true, out};
        return;
    }
    if (kind == Tex2DArray) {
        // Read through the HLSL's own cell lookup (tex2Dlod at texel centres): point sampling, no D3D mip selection, no wrapping at the atlas edges.
        out.minFilter = D3DTEXF_POINT;
        out.magFilter = D3DTEXF_POINT;
        out.mipFilter = D3DTEXF_NONE;
        out.addrU = out.addrV = out.addrW = D3DTADDRESS_CLAMP;
        out.flattenedArray = true;
        const int levels = std::clamp(std::min(t->levelsDefined, t->maxLevel + 1), 1, 5);
        out.arrayParams[0] = static_cast<float>(std::max(t->atlasCols, 1));
        out.arrayParams[1] = static_cast<float>(std::max(t->atlasTile, 1));
        out.arrayParams[2] = 1.0f / static_cast<float>(std::max(t->atlasSize, 1));
        out.arrayParams[3] = static_cast<float>(levels - 1);
    } else {
        bool mipMin = false, mipMag = false;
        out.minFilter = filterOf(t->minFilter, mipMin);
        out.magFilter = filterOf(t->magFilter, mipMag);
        out.mipFilter = mipMin ? ((t->minFilter == 0x2702 || t->minFilter == 0x2703) ? D3DTEXF_LINEAR : D3DTEXF_POINT) : D3DTEXF_NONE;
        // Direct3D 9 does not filter 32-bit float textures: with a linear filter the card reads them as zero instead of
        // the texel. Packs use them as look-up tables and data buffers, read at texel centres, so point sampling gives
        // the value they asked for (and is the same as the linear blend of a texel centre).
        if (t->format == D3DFMT_A32B32G32R32F) {
            out.minFilter = D3DTEXF_POINT;
            out.magFilter = D3DTEXF_POINT;
            out.mipFilter = D3DTEXF_NONE;
        }
        out.addrU = wrapOf(t->wrapS);
        out.addrV = wrapOf(t->wrapT);
        out.addrW = wrapOf(t->wrapR);
        // (many shader model 2.0 cards read a texture whose size is not a power of two only when it is clamped)
        const auto oddSize = [](int v) { return (v & (v - 1)) != 0; };
        if ((device().caps.TextureCaps & D3DPTEXTURECAPS_POW2) != 0 && (oddSize(t->width) || oddSize(t->height))) out.addrU = out.addrV = D3DTADDRESS_CLAMP;
        out.flattenedArray = false;
    }
    if (entry != nullptr) {
        entry->id = id;
        entry->kind = kind;
        entry->generation = t->generation;
        entry->valid = true;
        entry->binding = out;
    }
}

bool currentRenderTarget(RenderTargetInfo& out) {
    Device& d = device();
    if (!d.active || d.dev == nullptr) return false;
    GlState& s = gls();
    if (s.framebuffer == 0) {
        out.surface = nullptr;
        out.depth = nullptr;
        out.noColor = false;
        out.extra = {};
        out.backbuffer = true;
        out.width = d.width;
        out.height = d.height;
        return true;
    }
    if (s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists) return false;
    const GlFramebuffer& fb = s.framebuffers[s.framebuffer];
    const auto attached = [&](int slot) -> GlTexture* {
        const int at = fb.drawBuffers[static_cast<std::size_t>(slot)];
        GlTexture* texture = at < 0 ? nullptr : texturePtr(fb.color[static_cast<std::size_t>(at)]);
        return texture != nullptr && ensureTexture(*texture) && texture->rtSurface != nullptr ? texture : nullptr;
    };
    GlTexture* z = texturePtr(fb.depth);
    if (z != nullptr && (!isDepthFormat(z->internalFormat) || !ensureTexture(*z) || z->rtSurface == nullptr)) z = nullptr;
    out.depth = z != nullptr ? z->rtSurface : nullptr;
    out.extra = {};
    GlTexture* t = attached(0);  // (Direct3D 9 always needs a target 0)
    out.noColor = t == nullptr;
    if (t == nullptr) {
        const bool wanted = std::any_of(fb.drawBuffers.begin(), fb.drawBuffers.end(), [&](int at) { return at >= 0 && fb.color[static_cast<std::size_t>(at)] != 0; });
        if (z == nullptr || wanted) return false;
        out.surface = standIn(d, z->width, z->height);
        out.width = z->width;
        out.height = z->height;
        out.backbuffer = false;
        return out.surface != nullptr;
    }
    out.surface = t->rtSurface;
    for (int slot = 1; slot < kMaxColorTargets; ++slot) {
        if (fb.drawBuffers[static_cast<std::size_t>(slot)] < 0) continue;
        GlTexture* more = attached(slot);
        // (all of one size, and no more than the card draws into at once)
        if (more == nullptr || more->width != t->width || more->height != t->height || slot >= static_cast<int>(d.caps.NumSimultaneousRTs)) return false;
        out.extra[static_cast<std::size_t>(slot - 1)] = more->rtSurface;
    }
    out.backbuffer = false;
    out.width = t->width;
    out.height = t->height;
    return true;
}

void copyDepth(GLuint from, GLuint to) {
    Device& d = device();
    GlTexture* source = texturePtr(from);
    GlTexture* target = texturePtr(to);
    if (!d.active || d.dev == nullptr || source == nullptr || target == nullptr || source == target) return;
    if (!isDepthFormat(source->internalFormat) || !isDepthFormat(target->internalFormat)) return;
    if (source->width != target->width || source->height != target->height) return;
    if (!ensureTexture(*source) || !ensureTexture(*target) || source->tex2d == nullptr || target->rtSurface == nullptr) return;
    if (d.depthCopyPS == nullptr) {
        GlShader vs, ps;
        vs.type = gl::VERTEX_SHADER;
        vs.source = "void main(float3 p : POSITION, float2 uv : TEXCOORD0, out float4 o : POSITION, out float2 t : TEXCOORD0) { o = float4(p, 1.0); t = uv; }";
        ps.type = gl::FRAGMENT_SHADER;
        ps.source = "sampler2D s : register(s0); void main(float2 t : TEXCOORD0, out float4 c : COLOR0, out float z : DEPTH) { z = tex2Dlod(s, float4(t, 0.0, 0.0)).r; c = 0.0; }";
        const pD3DCompile compile = shaderCompiler();
        if (compile == nullptr || !compileTranslated(vs, compile) || !compileTranslated(ps, compile)) {
            if (vs.vs != nullptr) vs.vs->Release();
            return;
        }
        d.depthCopyVS = vs.vs;
        d.depthCopyPS = ps.ps;
    }
    RenderTargetInfo into;
    into.surface = standIn(d, target->width, target->height);
    if (into.surface == nullptr) return;
    into.depth = target->rtSurface;
    into.noColor = true;
    into.backbuffer = false;
    into.width = target->width;
    into.height = target->height;
    bindRenderTarget(into);
    if (!ensureInScene()) return;

    setRenderState(d, D3DRS_ZENABLE, D3DZB_TRUE);
    setRenderState(d, D3DRS_ZWRITEENABLE, TRUE);
    setRenderState(d, D3DRS_ZFUNC, D3DCMP_ALWAYS);
    setRenderState(d, D3DRS_CULLMODE, D3DCULL_NONE);
    setRenderState(d, D3DRS_ALPHABLENDENABLE, FALSE);
    setRenderState(d, D3DRS_ALPHATESTENABLE, FALSE);
    setRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    setRenderState(d, D3DRS_STENCILENABLE, FALSE);
    setRenderState(d, D3DRS_COLORWRITEENABLE, 0);
    const D3DVIEWPORT9 whole{0, 0, static_cast<DWORD>(into.width), static_cast<DWORD>(into.height), 0.0f, 1.0f};
    d.dev->SetViewport(&whole);

    setTexture(d, 0, source->tex2d);
    setSamplerState(d, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    setSamplerState(d, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    setSamplerState(d, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    setSamplerState(d, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    setSamplerState(d, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d.dev->SetVertexShader(d.depthCopyVS);
    d.dev->SetPixelShader(d.depthCopyPS);
    d.dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    const float dx = 1.0f / static_cast<float>(into.width), dy = 1.0f / static_cast<float>(into.height);  // Direct3D 9's half pixel
    const float quad[4][5] = {{-1 - dx, 1 + dy, 0, 0, 0}, {1 - dx, 1 + dy, 0, 1, 0}, {-1 - dx, -1 + dy, 0, 0, 1}, {1 - dx, -1 + dy, 0, 1, 1}};
    d.dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof quad[0]);
    setTexture(d, 0, nullptr);

    // What the draw caches remember about the device no longer holds.
    d.boundVS = nullptr;
    d.boundPS = nullptr;
    d.boundDecl = nullptr;
    d.streams[0] = {};
    d.lastStreamKeyKnown = d.lastSamplerKnown = d.lastStateKnown = d.viewportKnown = false;
}

void setExtraTargets(Device& d, const std::array<IDirect3DSurface9*, kMaxColorTargets - 1>& targets) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (d.extraTargets[i] == targets[i]) continue;
        endScene();
        d.dev->SetRenderTarget(static_cast<DWORD>(i + 1), targets[i]);
        d.extraTargets[i] = targets[i];
    }
}

void bindRenderTarget(const RenderTargetInfo& target) {
    Device& d = device();
    if (!d.active || d.dev == nullptr) return;
    if (target.backbuffer) {
        if (d.currentIsBackbuffer && d.renderTarget == nullptr) return;
        setExtraTargets(d, {});
        // (a change of target ends the scene; the next Clear or draw begins it again)
        endScene();
        // (the back buffer by its surface: SetRenderTarget(0, nullptr) is refused while a depth surface from a frame-buffer texture
        //  is still attached, and the depth is let go before the target changes either way)
        IDirect3DSurface9* bb = nullptr;
        const HRESULT hb = d.dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
        d.dev->SetDepthStencilSurface(nullptr);
        const HRESULT h1 = SUCCEEDED(hb) && bb != nullptr ? d.dev->SetRenderTarget(0, bb) : E_FAIL;
        d.viewportKnown = d.scissorKnown = d.lastStateKnown = false;  // (SetRenderTarget resets both)
        if (bb != nullptr) bb->Release();
        const HRESULT h2 = d.dev->SetDepthStencilSurface(d.depthSurface);
        if (FAILED(h1) || FAILED(h2)) return;
        d.currentIsBackbuffer = true;
        d.renderTarget = nullptr;
        d.depthTarget = nullptr;
        return;
    }
    if (!d.currentIsBackbuffer && d.renderTarget == target.surface && d.extraTargets == target.extra && d.depthTarget == target.depth) return;
    endScene();
    d.dev->SetDepthStencilSurface(nullptr);
    setExtraTargets(d, {});  // (before target 0 changes: the sizes of all four must agree)
    const HRESULT h1 = d.dev->SetRenderTarget(0, target.surface);
    setExtraTargets(d, target.extra);
    d.viewportKnown = d.scissorKnown = d.lastStateKnown = false;
    const HRESULT h2 = d.dev->SetDepthStencilSurface(target.depth);
    d.depthTarget = target.depth;
    if (FAILED(h1) || FAILED(h2)) return;
    d.currentIsBackbuffer = false;
    d.renderTarget = target.surface;
}


namespace glemu {

void GenTextures(GLsizei n, GLuint* ids) {
    auto& all = gls().textures;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteTextures(GLsizei n, const GLuint* ids) {
    GlState& s = gls();
    for (GLsizei i = 0; i < n; ++i) {
        GlTexture* t = texturePtr(ids[i]);
        if (t == nullptr) continue;
        releaseTexture(*t);
        for (GlFramebuffer& fb : s.framebuffers) {
            if (fb.depth == ids[i]) fb.depth = 0;
            for (GLuint& attached : fb.color) {
                if (attached == ids[i]) attached = 0;
            }
        }
        for (Unit& u : s.units) {
            for (GLuint& bound : u.texture) {
                if (bound == ids[i]) bound = 0;
            }
        }
        for (GLuint& dummy : device().dummyTextures) {
            if (dummy == ids[i]) dummy = 0;
        }
        touchTexture(*t);
        *t = GlTexture{};
    }
}

void BindTexture(GLenum target, GLuint id) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return;
    GlState& s = gls();
    if (id != 0 && texturePtr(id) == nullptr) return;
    if (s.units[s.activeUnit].texture[kind] != id) {
        s.units[s.activeUnit].texture[kind] = id;
        ++samplerGeneration();
    }
    if (GlTexture* t = texturePtr(id)) {
        if (!t->kindKnown) {
            t->kind = kind;
            t->kindKnown = true;
        }
    }
}

void ActiveTexture(GLenum unit) {
    const int index = static_cast<int>(unit) - static_cast<int>(gl::TEXTURE0);
    if (index >= 0 && index < 16) gls().activeUnit = index;
}

void TexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint, GLenum format, GLenum type, const void* data) {
    specify(target, level, internalFormat, width, height, 1, format, type, data);
}

void TexImage3D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLsizei depth, GLint, GLenum format, GLenum type,
                const void* data) {
    specify(target, level, internalFormat, width, height, depth, format, type, data);
}

void TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    const int face = t->kind == TexCube && target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
    upload(*t, level, x, y, face, width, height, 1, format, type, data);
}

void TexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type,
                   const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    upload(*t, level, x, y, z, width, height, depth, format, type, data);
}

void TexParameteri(GLenum target, GLenum name, GLint value) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    const auto v = static_cast<GLenum>(value);
    GLenum* slot = nullptr;
    switch (name) {
        case gl::TEXTURE_MIN_FILTER: slot = &t->minFilter; break;
        case gl::TEXTURE_MAG_FILTER: slot = &t->magFilter; break;
        case gl::TEXTURE_WRAP_S: slot = &t->wrapS; break;
        case gl::TEXTURE_WRAP_T: slot = &t->wrapT; break;
        case gl::TEXTURE_WRAP_R: slot = &t->wrapR; break;
        case kTextureMaxLevel:
            if (t->maxLevel != value) touchTexture(*t);
            t->maxLevel = value;
            break;
        default: break;
    }
    if (slot != nullptr && *slot != v) {
        *slot = v;
        touchTexture(*t);
    }
}

void PixelStorei(GLenum name, GLint value) {
    if (name == gl::UNPACK_ALIGNMENT) gls().unpackAlignment = value;
    else if (name == gl::PACK_ALIGNMENT) gls().packAlignment = value;
}

namespace {

// The levels of a drawn-into texture (a pack's bloom and exposure read them). It is made with one level; the first call here
// remakes it with the whole chain, then each level is the one above scaled down by half.
void generateTargetMipmaps(GlTexture& t) {
    Device& d = device();
    if (t.tex2d == nullptr) return;
    if (t.tex2d->GetLevelCount() == 1 && (t.width > 1 || t.height > 1)) {
        D3DSURFACE_DESC desc{};
        IDirect3DTexture9* chain = nullptr;
        IDirect3DSurface9* top = nullptr;
        if (FAILED(t.tex2d->GetLevelDesc(0, &desc))) return;
        if (FAILED(d.dev->CreateTexture(desc.Width, desc.Height, 0, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &chain, nullptr))) return;
        if (FAILED(chain->GetSurfaceLevel(0, &top)) || FAILED(d.dev->StretchRect(t.rtSurface, nullptr, top, nullptr, D3DTEXF_NONE))) {
            if (top != nullptr) top->Release();
            chain->Release();
            return;
        }
        t.rtSurface->Release();
        t.tex2d->Release();
        t.tex2d = chain;
        t.rtSurface = top;
        touchTexture(t);
    }
    for (DWORD level = 1; level < t.tex2d->GetLevelCount(); ++level) {
        IDirect3DSurface9 *above = nullptr, *below = nullptr;
        if (SUCCEEDED(t.tex2d->GetSurfaceLevel(level - 1, &above)) && SUCCEEDED(t.tex2d->GetSurfaceLevel(level, &below)))
            d.dev->StretchRect(above, nullptr, below, nullptr, D3DTEXF_LINEAR);
        if (above != nullptr) above->Release();
        if (below != nullptr) below->Release();
    }
}

}  // namespace

void GenerateMipmap(GLenum target) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return;
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !ensureTexture(*t)) return;
    if (kind == Tex2DArray) generateAtlasMipmaps(*t);
    if (kind == Tex2D && t->renderTarget && !isDepthFormat(t->internalFormat)) generateTargetMipmaps(*t);
}

}  // namespace glemu

}  // namespace falcon::d3d9
