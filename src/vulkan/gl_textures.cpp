#include "gl_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace falcon::vulkan {

namespace {

constexpr GLenum kTexture2D = 0x0DE1;
constexpr GLenum kTexture2DArray = 0x8C1A;
constexpr GLenum kTexture3D = 0x806F;
constexpr GLenum kTextureCube = 0x8513;
constexpr GLenum kCubeFirstFace = 0x8515;
constexpr GLenum kRed = 0x1903;
constexpr GLenum kRgb = 0x1907;
constexpr GLenum kBgr = 0x80E0;
constexpr GLenum kBgra = 0x80E1;
constexpr GLenum kR8 = 0x8229;
constexpr GLenum kRg8 = 0x822B;
constexpr GLenum kR8Snorm = 0x8F94;
constexpr GLenum kRg8Snorm = 0x8F95;
constexpr GLenum kRgb8Snorm = 0x8F96;
constexpr GLenum kRgba8Snorm = 0x8F97;
constexpr GLenum kR16 = 0x822A;
constexpr GLenum kRg16 = 0x822C;
constexpr GLenum kR16Snorm = 0x8F98;
constexpr GLenum kRg16Snorm = 0x8F99;
constexpr GLenum kRgb16Snorm = 0x8F9A;
constexpr GLenum kRgba16Snorm = 0x8F9B;
constexpr GLenum kRgb8 = 0x8051;
constexpr GLenum kRgb16 = 0x8054;
constexpr GLenum kRgba16 = 0x805B;
constexpr GLenum kR16F = 0x822D;
constexpr GLenum kR32F = 0x822E;
constexpr GLenum kRg32F = 0x8230;
constexpr GLenum kRgb16F = 0x881B;
constexpr GLenum kRgb32F = 0x8815;
constexpr GLenum kRgba32F = 0x8814;
constexpr GLenum kR11FG11FB10F = 0x8C3A;
constexpr GLenum kRgb9E5 = 0x8C3D;
constexpr GLenum kRgb10A2 = 0x8059;
constexpr GLenum kRgb10 = 0x8052;
constexpr GLenum kSrgb8Alpha8 = 0x8C43;
constexpr GLenum kTextureMaxLevel = 0x813D;
constexpr GLenum kFramebufferIncompleteAttachment = 0x8CD6;
constexpr GLenum kMirroredRepeat = 0x8370;
constexpr GLenum kClampToBorder = 0x812D;
constexpr GLenum kDepthStencilFormat = 0x88F0;
constexpr GLenum kDepthStencilAttachment = 0x821A;
constexpr GLenum kDepthAttachment = 0x8D00;
constexpr GLenum kReadFramebuffer = 0x8CA8;
constexpr GLenum kDrawFramebuffer = 0x8CA9;

constexpr GLenum kTextureCompareMode = 0x884C;
constexpr GLenum kTextureCompareFunc = 0x884D;
constexpr GLenum kCompareRefToTexture = 0x884E;

constexpr GLenum kByte = 0x1400;
constexpr GLenum kInt = 0x1404;
constexpr GLenum kHalfFloat = 0x140B;
constexpr GLenum kUnsignedInt1010102 = 0x8036;
constexpr GLenum kUnsignedInt2101010Rev = 0x8368;
constexpr GLenum kUnsignedShort565 = 0x8363;
constexpr GLenum kUnsignedShort4444 = 0x8033;
constexpr GLenum kUnsignedShort5551 = 0x8034;
constexpr GLenum kDepthComponent = 0x1902;
constexpr GLenum kDepthStencil = 0x84F9;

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

VkFormat vkFormatOf(GLenum internalFormat) {
    switch (internalFormat) {
        case gl::RGBA8:
        case gl::RGBA:
        case kRgb8:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case kRgba8Snorm:
        case kRgb8Snorm:
            return VK_FORMAT_R8G8B8A8_SNORM;
        case kRgba16:
        case kRgb16:
        case kRgb10A2:
        case kRgb10:
            return VK_FORMAT_R16G16B16A16_UNORM;
        case kRgba16Snorm:
        case kRgb16Snorm:
            return VK_FORMAT_R16G16B16A16_SNORM;
        case gl::RGBA16F:
        case kRgb16F:
        case kR11FG11FB10F:
        case kRgb9E5:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case kRgba32F:
        case kRgb32F:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        case kR8:
            return VK_FORMAT_R8_UNORM;
        case kRg8:
        case gl::RG:
            return VK_FORMAT_R8G8_UNORM;
        case kR8Snorm:
            return VK_FORMAT_R8_SNORM;
        case kRg8Snorm:
            return VK_FORMAT_R8G8_SNORM;
        case kR16:
            return VK_FORMAT_R16_UNORM;
        case kRg16:
            return VK_FORMAT_R16G16_UNORM;
        case kR16Snorm:
            return VK_FORMAT_R16_SNORM;
        case kRg16Snorm:
            return VK_FORMAT_R16G16_SNORM;
        case kR16F:
            return VK_FORMAT_R16_SFLOAT;
        case gl::RG16F:
            return VK_FORMAT_R16G16_SFLOAT;
        case kR32F:
            return VK_FORMAT_R32_SFLOAT;
        case kRg32F:
            return VK_FORMAT_R32G32_SFLOAT;
        case kSrgb8Alpha8:
            return VK_FORMAT_R8G8B8A8_SRGB;
        case kDepthStencilFormat:
        case kDepthComponent:
        case 0x81A5:  // DEPTH_COMPONENT16
        case 0x81A6:  // DEPTH_COMPONENT24
            return core().depthFormat;
        default:
            return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

bool isDepthFormat(VkFormat format) {
    return format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT;
}

VkImageAspectFlags aspectOf(VkFormat format) { return isDepthFormat(format) ? core().depthAspect : VK_IMAGE_ASPECT_COLOR_BIT; }

enum class FormatKind { UNorm, SNorm, SRGB, SFloat };
struct FormatTraits {
    int channels = 4;
    int bytes = 4;
    FormatKind kind = FormatKind::UNorm;
};

FormatTraits formatTraits(VkFormat format) {
    switch (format) {
        case VK_FORMAT_R8_UNORM: return {1, 1, FormatKind::UNorm};
        case VK_FORMAT_R8_SNORM: return {1, 1, FormatKind::SNorm};
        case VK_FORMAT_R8G8_UNORM: return {2, 2, FormatKind::UNorm};
        case VK_FORMAT_R8G8_SNORM: return {2, 2, FormatKind::SNorm};
        case VK_FORMAT_R8G8B8A8_UNORM: return {4, 4, FormatKind::UNorm};
        case VK_FORMAT_R8G8B8A8_SNORM: return {4, 4, FormatKind::SNorm};
        case VK_FORMAT_R8G8B8A8_SRGB: return {4, 4, FormatKind::SRGB};
        case VK_FORMAT_R16_UNORM: return {1, 2, FormatKind::UNorm};
        case VK_FORMAT_R16_SNORM: return {1, 2, FormatKind::SNorm};
        case VK_FORMAT_R16G16_UNORM: return {2, 4, FormatKind::UNorm};
        case VK_FORMAT_R16G16_SNORM: return {2, 4, FormatKind::SNorm};
        case VK_FORMAT_R16G16B16A16_UNORM: return {4, 8, FormatKind::UNorm};
        case VK_FORMAT_R16G16B16A16_SNORM: return {4, 8, FormatKind::SNorm};
        case VK_FORMAT_R16_SFLOAT: return {1, 2, FormatKind::SFloat};
        case VK_FORMAT_R16G16_SFLOAT: return {2, 4, FormatKind::SFloat};
        case VK_FORMAT_R16G16B16A16_SFLOAT: return {4, 8, FormatKind::SFloat};
        case VK_FORMAT_R32_SFLOAT: return {1, 4, FormatKind::SFloat};
        case VK_FORMAT_R32G32_SFLOAT: return {2, 8, FormatKind::SFloat};
        case VK_FORMAT_R32G32B32A32_SFLOAT: return {4, 16, FormatKind::SFloat};
        default: return {4, 4, FormatKind::UNorm};
    }
}

std::uint32_t bytesPerPixel(VkFormat format) { return static_cast<std::uint32_t>(formatTraits(format).bytes); }

std::size_t alignUp(std::size_t value, std::size_t alignment) {
    if (alignment <= 1) return value;
    return (value + alignment - 1) / alignment * alignment;
}

VkFilter filterOf(GLenum f) { return f == gl::NEAREST || f == 0x2700 || f == 0x2702 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR; }

VkSamplerAddressMode wrapOf(GLenum w) {
    switch (w) {
        case gl::CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case kMirroredRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case kClampToBorder: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

// A float as the 16 bits of a half float.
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

float fromHalf(std::uint16_t h) {
    const std::uint32_t sign = (static_cast<std::uint32_t>(h) & 0x8000u) << 16;
    std::uint32_t exponent = (h >> 10) & 0x1Fu;
    std::uint32_t mantissa = h & 0x3FFu;
    std::uint32_t bits = 0;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            std::int32_t e = -14;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1;
                --e;
            }
            mantissa &= 0x3FFu;
            bits = sign | (static_cast<std::uint32_t>(e + 127) << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof out);
    return out;
}

void encodeTexturePixel(VkFormat format, const float in[4], unsigned char* dst) {
    const FormatTraits t = formatTraits(format);
    const int bpc = t.bytes / t.channels;
    for (int i = 0; i < t.channels; ++i) {
        const float raw = in[i];
        unsigned char* p = dst + i * bpc;
        switch (t.kind) {
            case FormatKind::UNorm: {
                const float c = std::clamp(raw, 0.0f, 1.0f);
                if (bpc == 1) {
                    p[0] = static_cast<unsigned char>(std::lround(c * 255.0f));
                } else if (bpc == 2) {
                    const std::uint16_t u = static_cast<std::uint16_t>(std::lround(c * 65535.0f));
                    std::memcpy(p, &u, 2);
                }
                break;
            }
            case FormatKind::SNorm: {
                const float c = std::clamp(raw, -1.0f, 1.0f);
                if (bpc == 1) {
                    const std::int8_t s = static_cast<std::int8_t>(std::lround(c < 0.0f ? c * 128.0f : c * 127.0f));
                    std::memcpy(p, &s, 1);
                } else if (bpc == 2) {
                    const std::int16_t s = static_cast<std::int16_t>(std::lround(c < 0.0f ? c * 32768.0f : c * 32767.0f));
                    std::memcpy(p, &s, 2);
                }
                break;
            }
            case FormatKind::SRGB: {
                float c = std::clamp(raw, 0.0f, 1.0f);
                c = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
                p[0] = static_cast<unsigned char>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f));
                break;
            }
            case FormatKind::SFloat:
                if (bpc == 2) {
                    const std::uint16_t h = toHalf(raw);
                    std::memcpy(p, &h, 2);
                } else if (bpc == 4) {
                    std::memcpy(p, &raw, 4);
                }
                break;
        }
    }
}

enum class GlTypeKind { U8, S8, U16, S16, U32, S32, F32, F16, P10_10_10_2, P2_10_10_10_REV, P5_6_5, P4_4_4_4, P5_5_5_1 };

struct GlSource {
    int comps = 0;
    int pixelBytes = 0;
    GlTypeKind kind = GlTypeKind::U8;
    bool valid = false;
};

GlSource glSourceOf(GLenum format, GLenum type) {
    GlSource s;
    switch (format) {
        case kRed: s.comps = 1; break;
        case gl::RG: s.comps = 2; break;
        case kRgb: case kBgr: s.comps = 3; break;
        case gl::RGBA: case kBgra: s.comps = 4; break;
        default: return s;
    }
    switch (type) {
        case gl::UNSIGNED_BYTE: s.kind = GlTypeKind::U8; s.pixelBytes = s.comps; break;
        case kByte: s.kind = GlTypeKind::S8; s.pixelBytes = s.comps; break;
        case gl::UNSIGNED_SHORT: s.kind = GlTypeKind::U16; s.pixelBytes = s.comps * 2; break;
        case gl::SHORT: s.kind = GlTypeKind::S16; s.pixelBytes = s.comps * 2; break;
        case gl::UNSIGNED_INT: s.kind = GlTypeKind::U32; s.pixelBytes = s.comps * 4; break;
        case kInt: s.kind = GlTypeKind::S32; s.pixelBytes = s.comps * 4; break;
        case gl::FLOAT: s.kind = GlTypeKind::F32; s.pixelBytes = s.comps * 4; break;
        case kHalfFloat: s.kind = GlTypeKind::F16; s.pixelBytes = s.comps * 2; break;
        case kUnsignedInt1010102: s.kind = GlTypeKind::P10_10_10_2; s.comps = 4; s.pixelBytes = 4; break;
        case kUnsignedInt2101010Rev: s.kind = GlTypeKind::P2_10_10_10_REV; s.comps = 4; s.pixelBytes = 4; break;
        case kUnsignedShort565: s.kind = GlTypeKind::P5_6_5; s.comps = 3; s.pixelBytes = 2; break;
        case kUnsignedShort4444: s.kind = GlTypeKind::P4_4_4_4; s.comps = 4; s.pixelBytes = 2; break;
        case kUnsignedShort5551: s.kind = GlTypeKind::P5_5_5_1; s.comps = 4; s.pixelBytes = 2; break;
        default: return s;
    }
    s.valid = true;
    return s;
}

void decodeGlPixel(const GlSource& s, const unsigned char* p, float rgba[4]) {
    rgba[0] = rgba[1] = rgba[2] = 0.0f;
    rgba[3] = 1.0f;
    const auto load16 = [&]() {
        std::uint16_t v = 0;
        std::memcpy(&v, p, 2);
        return v;
    };
    const auto load32 = [&]() {
        std::uint32_t v = 0;
        std::memcpy(&v, p, 4);
        return v;
    };
    switch (s.kind) {
        case GlTypeKind::U8:
            for (int i = 0; i < s.comps; ++i) rgba[i] = p[i] / 255.0f;
            break;
        case GlTypeKind::S8:
            for (int i = 0; i < s.comps; ++i) {
                std::int8_t v = 0;
                std::memcpy(&v, p + i, 1);
                rgba[i] = std::max(-1.0f, v / 127.0f);
            }
            break;
        case GlTypeKind::U16:
            for (int i = 0; i < s.comps; ++i) {
                std::uint16_t v = 0;
                std::memcpy(&v, p + i * 2, 2);
                rgba[i] = v / 65535.0f;
            }
            break;
        case GlTypeKind::S16:
            for (int i = 0; i < s.comps; ++i) {
                std::int16_t v = 0;
                std::memcpy(&v, p + i * 2, 2);
                rgba[i] = std::max(-1.0f, v / 32767.0f);
            }
            break;
        case GlTypeKind::U32:
            for (int i = 0; i < s.comps; ++i) {
                std::uint32_t v = 0;
                std::memcpy(&v, p + i * 4, 4);
                rgba[i] = static_cast<float>(v / 4294967295.0);
            }
            break;
        case GlTypeKind::S32:
            for (int i = 0; i < s.comps; ++i) {
                std::int32_t v = 0;
                std::memcpy(&v, p + i * 4, 4);
                rgba[i] = static_cast<float>(v / 2147483647.0);
            }
            break;
        case GlTypeKind::F32:
            for (int i = 0; i < s.comps; ++i) std::memcpy(&rgba[i], p + i * 4, 4);
            break;
        case GlTypeKind::F16:
            for (int i = 0; i < s.comps; ++i) {
                std::uint16_t v = 0;
                std::memcpy(&v, p + i * 2, 2);
                rgba[i] = fromHalf(v);
            }
            break;
        case GlTypeKind::P10_10_10_2:
        case GlTypeKind::P2_10_10_10_REV: {
            const std::uint32_t v = load32();
            rgba[0] = static_cast<float>((v & 0x3FFu) / 1023.0);
            rgba[1] = static_cast<float>(((v >> 10) & 0x3FFu) / 1023.0);
            rgba[2] = static_cast<float>(((v >> 20) & 0x3FFu) / 1023.0);
            rgba[3] = static_cast<float>(((v >> 30) & 3u) / 3.0);
            break;
        }
        case GlTypeKind::P5_6_5: {
            const std::uint16_t v = load16();
            rgba[0] = ((v >> 11) & 31u) / 31.0f;
            rgba[1] = ((v >> 5) & 63u) / 63.0f;
            rgba[2] = (v & 31u) / 31.0f;
            break;
        }
        case GlTypeKind::P4_4_4_4: {
            const std::uint16_t v = load16();
            rgba[0] = ((v >> 12) & 15u) / 15.0f;
            rgba[1] = ((v >> 8) & 15u) / 15.0f;
            rgba[2] = ((v >> 4) & 15u) / 15.0f;
            rgba[3] = (v & 15u) / 15.0f;
            break;
        }
        case GlTypeKind::P5_5_5_1: {
            const std::uint16_t v = load16();
            rgba[0] = ((v >> 11) & 31u) / 31.0f;
            rgba[1] = ((v >> 6) & 31u) / 31.0f;
            rgba[2] = ((v >> 1) & 31u) / 31.0f;
            rgba[3] = static_cast<float>(v & 1u);
            break;
        }
    }
}

void transitionRange(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, std::uint32_t baseMip, std::uint32_t mips, std::uint32_t layers,
                     VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
    VkImageMemoryBarrier2 b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, baseMip, mips, 0, layers};
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    api::vkCmdPipelineBarrier2(cb, &dep);
}

void destroyTextureImage(GlTexture& t) {
    if (t.image.image == VK_NULL_HANDLE) return;
    VkImageView view = t.view;
    DeviceImage image = t.image;
    defer([view, image]() mutable {
        if (view != VK_NULL_HANDLE) api::vkDestroyImageView(core().device, view, nullptr);
        destroyImage(image);
    });
    t.image = DeviceImage{};
    t.view = VK_NULL_HANDLE;
    t.created = false;
    t.attachmentUsage = false;
    t.targetValid = false;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    t.dirty = false;
}

void markDirty(GLuint id, GlTexture& t) {
    if (t.dirty) return;
    t.dirty = true;
    gls().dirtyTextures.push_back(id);
}

GLuint idOf(const GlTexture& t) { return static_cast<GLuint>(&t - gls().textures.data()); }

// Puts pixels into a texture (levels, layers and offsets as the game gave them), converted to what the image holds.
void upload(GlTexture& t, int level, int x, int y, int z, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    if (data == nullptr || w <= 0 || h <= 0 || d <= 0) return;
    if (!ensureTextureImage(t)) return;
    const GlSource source = glSourceOf(format, type);
    if (!source.valid) throw std::runtime_error("Vulkan: a texture upload of a kind the renderers do not make");
    const bool bgr = format == kBgr || format == kBgra;
    const std::uint32_t dstPixel = bytesPerPixel(t.format);
    const int alignment = std::max(1, gls().unpackAlignment);
    const std::size_t srcRow = alignUp(static_cast<std::size_t>(w) * static_cast<std::size_t>(source.pixelBytes), static_cast<std::size_t>(alignment));
    const std::size_t dstRow = static_cast<std::size_t>(w) * dstPixel;
    const std::size_t total = dstRow * static_cast<std::size_t>(h) * static_cast<std::size_t>(d);
    const bool plain = !bgr && ((t.format == VK_FORMAT_R8G8B8A8_UNORM && format == gl::RGBA && type == gl::UNSIGNED_BYTE) ||
                                (t.format == VK_FORMAT_R8_UNORM && format == kRed && type == gl::UNSIGNED_BYTE));

    beforeTransfer();
    const HostSlice staging = frame().arena.allocate(total, 16);
    auto* out = static_cast<unsigned char*>(staging.ptr);
    const auto* in = static_cast<const unsigned char*>(data);
    for (int slice = 0; slice < d; ++slice) {
        for (int row = 0; row < h; ++row) {
            const unsigned char* src = in + (static_cast<std::size_t>(slice) * static_cast<std::size_t>(h) + static_cast<std::size_t>(row)) * srcRow;
            unsigned char* dst = out + (static_cast<std::size_t>(slice) * static_cast<std::size_t>(h) + static_cast<std::size_t>(row)) * dstRow;
            if (plain) {
                std::memcpy(dst, src, dstRow);
            } else {
                for (int px = 0; px < w; ++px) {
                    float rgba[4];
                    decodeGlPixel(source, src + static_cast<std::size_t>(px) * static_cast<std::size_t>(source.pixelBytes), rgba);
                    if (bgr) std::swap(rgba[0], rgba[2]);
                    encodeTexturePixel(t.format, rgba, dst + static_cast<std::size_t>(px) * dstPixel);
                }
            }
        }
    }

    VkCommandBuffer cb = cmd();
    const VkImageAspectFlags aspect = aspectOf(t.format);
    if (t.layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        transitionRange(cb, t.image.image, t.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, t.levels, t.layers, aspect);
        t.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    }
    VkBufferImageCopy region{};
    region.bufferOffset = staging.offset;
    region.imageSubresource.aspectMask = aspect;
    region.imageSubresource.mipLevel = static_cast<std::uint32_t>(level);
    if (t.kind == Tex3D) {
        region.imageSubresource.baseArrayLayer = 0;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = {x, y, z};
        region.imageExtent = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), static_cast<std::uint32_t>(d)};
    } else {
        region.imageSubresource.baseArrayLayer = static_cast<std::uint32_t>(z);
        region.imageSubresource.layerCount = static_cast<std::uint32_t>(d);
        region.imageOffset = {x, y, 0};
        region.imageExtent = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), 1};
    }
    api::vkCmdCopyBufferToImage(cb, staging.buffer, t.image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    t.written = true;
    markDirty(idOf(t), t);
}

// The common part of glTexImage2D and glTexImage3D.
void specify(GLenum target, GLint level, GLint internalFormat, GLsizei w, GLsizei h, GLsizei depth, GLenum format, GLenum type, const void* data) {
    TexKind kind;
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !kindOfTarget(target, kind)) return;
    int face = 0;
    int layers = depth;
    if (kind == TexCube) {
        face = target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
        layers = 6;
    }
    t->kind = kind;
    t->kindKnown = true;
    const GLenum newFormat = static_cast<GLenum>(internalFormat);
    if (level == 0) {
        const bool changed = t->created && (t->width != w || t->height != h || t->depth != layers || t->internalFormat != newFormat);
        if (changed) destroyTextureImage(*t);
        if (!t->created) t->levelsDefined = 0;
        t->width = w;
        t->height = h;
        t->depth = layers;
        t->internalFormat = newFormat;
        t->format = vkFormatOf(newFormat);
    }
    t->levelsDefined = std::max(t->levelsDefined, static_cast<int>(level) + 1);
    if (data != nullptr) {
        upload(*t, level, 0, 0, kind == TexCube ? face : 0, w, h, kind == Tex2D || kind == TexCube ? 1 : depth, format, type, data);
    } else if (kind == Tex2D && level == 0) {
        t->attachable = true;  // (made empty: the game draws into it)
    }
}

}  // namespace

void decodeTexturePixel(VkFormat format, const unsigned char* source, float rgba[4]) {
    const FormatTraits t = formatTraits(format);
    rgba[0] = rgba[1] = rgba[2] = 0.0f;
    rgba[3] = 1.0f;
    const int bpc = t.bytes / t.channels;
    for (int i = 0; i < t.channels; ++i) {
        const unsigned char* p = source + i * bpc;
        float v = 0.0f;
        switch (t.kind) {
            case FormatKind::UNorm:
                if (bpc == 1) v = p[0] / 255.0f;
                else if (bpc == 2) {
                    std::uint16_t u = 0;
                    std::memcpy(&u, p, 2);
                    v = u / 65535.0f;
                }
                break;
            case FormatKind::SNorm:
                if (bpc == 1) {
                    std::int8_t s = 0;
                    std::memcpy(&s, p, 1);
                    v = std::max(-1.0f, s / 127.0f);
                } else if (bpc == 2) {
                    std::int16_t s = 0;
                    std::memcpy(&s, p, 2);
                    v = std::max(-1.0f, s / 32767.0f);
                }
                break;
            case FormatKind::SRGB:
                v = p[0] / 255.0f;
                break;
            case FormatKind::SFloat:
                if (bpc == 2) {
                    std::uint16_t h = 0;
                    std::memcpy(&h, p, 2);
                    v = fromHalf(h);
                } else if (bpc == 4) {
                    std::memcpy(&v, p, 4);
                }
                break;
        }
        rgba[i] = v;
    }
}

std::uint32_t textureFormatBytes(VkFormat format) { return bytesPerPixel(format); }

GlTexture* texturePtr(GLuint id) {
    auto& all = gls().textures;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

bool ensureTextureImage(GlTexture& t) {
    if (t.created) return true;
    if (!t.exists || !t.kindKnown || t.width <= 0 || t.height <= 0) return false;
    int maxDim = std::max(t.width, t.height);
    if (t.kind == Tex3D) maxDim = std::max(maxDim, t.depth);
    int full = 1;
    while ((maxDim >> full) > 0) ++full;
    t.levels = static_cast<std::uint32_t>(std::clamp(t.levelsDefined, 1, std::min(full, std::max(t.maxLevel, 0) + 1)));
    t.layers = t.kind == Tex2DArray ? static_cast<std::uint32_t>(std::max(t.depth, 1)) : (t.kind == TexCube ? 6u : 1u);

    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = t.kind == Tex3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = t.format;
    info.extent = {static_cast<std::uint32_t>(t.width), static_cast<std::uint32_t>(t.height), t.kind == Tex3D ? static_cast<std::uint32_t>(std::max(t.depth, 1)) : 1u};
    info.mipLevels = t.levels;
    info.arrayLayers = t.layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    if (isDepthFormat(t.format)) {
        info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    } else {
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (t.attachable) info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (t.kind == TexCube) info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!createImage(info, t.image)) throw std::runtime_error("Vulkan: no memory on the graphics card for a texture of " + std::to_string(t.width) + "x" + std::to_string(t.height));
    t.attachmentUsage = (info.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0;

    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = t.image.image;
    vi.viewType = t.kind == Tex3D ? VK_IMAGE_VIEW_TYPE_3D : (t.kind == Tex2DArray ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : (t.kind == TexCube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D));
    vi.format = t.format;
    const VkImageAspectFlags viewAspect = isDepthFormat(t.format) ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT);
    vi.subresourceRange = {viewAspect, 0, t.levels, 0, t.layers};
    if (api::vkCreateImageView(core().device, &vi, nullptr, &t.view) != VK_SUCCESS) throw std::runtime_error("Vulkan: vkCreateImageView failed");
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    t.created = true;
    return true;
}

void samplerBinding(int unit, int kind, VkImageView& view, VkSampler& sampler) {
    GlState& s = gls();
    GlTexture* t = texturePtr(s.units[unit].texture[kind]);
    if (t == nullptr || !ensureTextureImage(*t)) t = texturePtr(s.dummyTextures[kind]);
    if (t == nullptr || !ensureTextureImage(*t)) {
        view = VK_NULL_HANDLE;
        sampler = VK_NULL_HANDLE;
        return;
    }
    // (A texture nothing has written yet is made readable so the draw is valid; it holds whatever the memory held.)
    // A texture that was last a render target or a copy source is moved back to what the descriptor expects.
    if (t->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        endRendering();
        transitionRange(cmd(), t->image.image, t->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, t->levels, t->layers, aspectOf(t->format));
        t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    view = t->view;
    const bool mipmapped = t->minFilter >= 0x2700 && t->minFilter <= 0x2703;
    const VkFilter minFilter = filterOf(t->minFilter);
    const VkSamplerMipmapMode mipMode = (t->minFilter == 0x2702 || t->minFilter == 0x2703) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    const float maxLod = mipmapped ? static_cast<float>(std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(t->maxLevel, 0)), t->levels - 1)) : 0.0f;
    const bool compareEnable = t->compareMode == kCompareRefToTexture;
    const VkCompareOp compareOp = static_cast<VkCompareOp>(std::clamp<int>(static_cast<int>(t->compareFunc) - 0x0200, 0, 7));
    sampler = samplerFor(minFilter, filterOf(t->magFilter), mipMode, wrapOf(t->wrapS), wrapOf(t->wrapT), wrapOf(t->wrapR), maxLod, compareEnable, compareOp);
}

bool targetOf(GLuint framebuffer, Target& out) {
    out = Target{};
    GlState& s = gls();
    if (framebuffer == 0) {
        if (backbuffer().color.image == VK_NULL_HANDLE) ensureBackbuffer();
        Backbuffer& bb = backbuffer();
        out.isBackbuffer = true;
        out.width = bb.width;
        out.height = bb.height;
        const GlFramebuffer& fb = s.framebuffers[0];
        int count = 0;
        for (int i = 0; i < fb.drawBufferCount && i < kMaxDrawBuffers; ++i) {
            const GLenum entry = fb.drawBuffers[i];
            TargetAttachment& a = out.color[count];
            a.format = VK_FORMAT_UNDEFINED;
            if (entry == 0x0405 || entry == gl::COLOR_ATTACHMENT0) {  // GL_BACK
                a.image = bb.color.image;
                a.view = bb.colorView;
                a.format = VK_FORMAT_R8G8B8A8_UNORM;
                a.layout = &bb.colorLayout;
                a.valid = &bb.colorValid;
                a.clear = &bb.clear;
            }
            ++count;
        }
        out.colorCount = count;
        out.depthImage = bb.depth.image;
        out.depthView = bb.depthView;
        out.depthFormat = core().depthFormat;
        out.depthLayout = &bb.depthLayout;
        out.depthValid = &bb.depthValid;
        out.depthClear = &bb.clear;
        return out.colorCount > 0 || out.depthImage != VK_NULL_HANDLE;
    }
    if (framebuffer >= s.framebuffers.size() || !s.framebuffers[framebuffer].exists) return false;
    const GlFramebuffer& fb = s.framebuffers[framebuffer];
    out.isBackbuffer = false;
    int width = 0;
    int height = 0;
    int activeColors = 0;
    const int count = std::clamp(fb.drawBufferCount, 0, kMaxDrawBuffers);
    for (int i = 0; i < count; ++i) {
        TargetAttachment& a = out.color[i];
        a.format = VK_FORMAT_UNDEFINED;
        const GLenum entry = fb.drawBuffers[i];
        if (entry >= gl::COLOR_ATTACHMENT0 && entry < gl::COLOR_ATTACHMENT0 + kMaxDrawBuffers) {
            const int slot = static_cast<int>(entry - gl::COLOR_ATTACHMENT0);
            GlTexture* t = texturePtr(fb.colorTexture[slot]);
            if (t != nullptr && t->attachable && !isDepthFormat(t->format) && ensureTextureImage(*t)) {
                a.texture = t;
                a.image = t->image.image;
                a.view = t->view;
                a.format = t->format;
                a.layout = &t->layout;
                a.valid = &t->targetValid;
                a.clear = &t->clear;
                ++activeColors;
                if (width == 0) {
                    width = t->width;
                    height = t->height;
                }
            }
        }
    }
    out.colorCount = activeColors > 0 ? count : 0;
    bool any = activeColors > 0;
    if (GlTexture* dt = texturePtr(fb.depthTexture)) {
        if (dt->attachable && isDepthFormat(dt->format) && ensureTextureImage(*dt)) {
            out.depthTexture = dt;
            out.depthImage = dt->image.image;
            out.depthView = dt->view;
            out.depthFormat = dt->format;
            out.depthLayout = &dt->layout;
            out.depthValid = &dt->targetValid;
            out.depthClear = &dt->clear;
            any = true;
            if (width == 0) {
                width = dt->width;
                height = dt->height;
            }
        }
    }
    if (!any) return false;
    out.width = static_cast<std::uint32_t>(width);
    out.height = static_cast<std::uint32_t>(height);
    return true;
}

void flushTransfers() {
    GlState& s = gls();
    for (const GLuint id : s.dirtyTextures) {
        GlTexture* t = texturePtr(id);
        if (t == nullptr) continue;
        t->dirty = false;
        if (t->created && t->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            transitionRange(cmd(), t->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, t->levels, t->layers, aspectOf(t->format));
            t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
    }
    s.dirtyTextures.clear();
    if (s.bufferBarrierPending) {
        fullBarrier(cmd());
        s.bufferBarrierPending = false;
    }
}

void createDummyTextures() {
    GlState& s = gls();
    const unsigned char black[4] = {0, 0, 0, 255};
    const GLuint savedBinding[4] = {s.units[0].texture[0], s.units[0].texture[1], s.units[0].texture[2], s.units[0].texture[3]};
    const int savedUnit = s.activeUnit;
    s.activeUnit = 0;
    const GLenum targets[4] = {kTexture2D, kTexture2DArray, kTexture3D, kTextureCube};
    for (int kind = 0; kind < 4; ++kind) {
        glemu::GenTextures(1, &s.dummyTextures[kind]);
        glemu::BindTexture(targets[kind], s.dummyTextures[kind]);
        if (kind == TexCube) {
            for (GLint face = 0; face < 6; ++face) glemu::TexImage2D(kCubeFirstFace + static_cast<GLenum>(face), 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else if (kind == Tex2D) {
            glemu::TexImage2D(targets[kind], 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else {
            glemu::TexImage3D(targets[kind], 0, gl::RGBA8, 1, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        }
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::NEAREST));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::NEAREST));
    }
    for (int kind = 0; kind < 4; ++kind) s.units[0].texture[kind] = savedBinding[kind];
    s.activeUnit = savedUnit;
}

void destroyTextureObjects() {
    Core& c = core();
    for (GlTexture& t : gls().textures) {
        if (t.view != VK_NULL_HANDLE) api::vkDestroyImageView(c.device, t.view, nullptr);
        destroyImage(t.image);
        t.view = VK_NULL_HANDLE;
    }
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
        bool inUse = s.renderTarget.depthTexture == t;
        for (int slot = 0; slot < s.renderTarget.colorCount; ++slot) {
            if (s.renderTarget.color[slot].texture == t) inUse = true;
        }
        if (inUse) endRendering();
        destroyTextureImage(*t);
        for (GlFramebuffer& fb : s.framebuffers) {
            for (int slot = 0; slot < kMaxDrawBuffers; ++slot) {
                if (fb.colorTexture[slot] == ids[i]) fb.colorTexture[slot] = 0;
            }
            if (fb.depthTexture == ids[i]) fb.depthTexture = 0;
        }
        for (Unit& u : s.units) {
            for (GLuint& bound : u.texture) {
                if (bound == ids[i]) bound = 0;
            }
        }
        *t = GlTexture{};
    }
}

void BindTexture(GLenum target, GLuint id) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return;
    GlState& s = gls();
    if (id != 0 && texturePtr(id) == nullptr) return;
    s.units[s.activeUnit].texture[kind] = id;
    if (GlTexture* t = texturePtr(id)) {
        if (!t->kindKnown) {
            t->kind = kind;
            t->kindKnown = true;
        }
    }
}

void ActiveTexture(GLenum unit) {
    const int index = static_cast<int>(unit) - static_cast<int>(gl::TEXTURE0);
    if (index >= 0 && index < kMaxSamplers) gls().activeUnit = index;
}

void TexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint, GLenum format, GLenum type, const void* data) {
    specify(target, level, internalFormat, width, height, 1, format, type, data);
}

void TexImage3D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLsizei depth, GLint, GLenum format, GLenum type, const void* data) {
    specify(target, level, internalFormat, width, height, depth, format, type, data);
}

void TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    const int face = t->kind == TexCube && target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
    upload(*t, level, x, y, face, width, height, 1, format, type, data);
}

void TexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    upload(*t, level, x, y, z, width, height, depth, format, type, data);
}

void TexParameteri(GLenum target, GLenum name, GLint value) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    const auto v = static_cast<GLenum>(value);
    switch (name) {
        case gl::TEXTURE_MIN_FILTER: t->minFilter = v; break;
        case gl::TEXTURE_MAG_FILTER: t->magFilter = v; break;
        case gl::TEXTURE_WRAP_S: t->wrapS = v; break;
        case gl::TEXTURE_WRAP_T: t->wrapT = v; break;
        case gl::TEXTURE_WRAP_R: t->wrapR = v; break;
        case kTextureMaxLevel: t->maxLevel = value; break;
        case kTextureCompareMode: t->compareMode = v; break;
        case kTextureCompareFunc: t->compareFunc = v; break;
        default: break;
    }
}

void PixelStorei(GLenum name, GLint value) {
    if (name == gl::UNPACK_ALIGNMENT) gls().unpackAlignment = value;
    else if (name == gl::PACK_ALIGNMENT) gls().packAlignment = value;
}

// The levels below the first are made from it, each half the size of the one before (a box filter: what the blit's linear filter does for exact halves).
void GenerateMipmap(GLenum target) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !ensureTextureImage(*t) || t->levels < 2) return;
    beforeTransfer();
    VkCommandBuffer cb = cmd();
    if (t->layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        transitionRange(cb, t->image.image, t->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, t->levels, t->layers);
        t->layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    }
    std::int32_t w = t->width, h = t->height, d = t->kind == Tex3D ? t->depth : 1;
    for (std::uint32_t level = 1; level < t->levels; ++level) {
        transitionRange(cb, t->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, level - 1, 1, t->layers);
        const std::int32_t nw = std::max(1, w / 2), nh = std::max(1, h / 2), nd = std::max(1, d / 2);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, t->layers};
        blit.srcOffsets[1] = {w, h, d};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, t->layers};
        blit.dstOffsets[1] = {nw, nh, nd};
        api::vkCmdBlitImage(cb, t->image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        w = nw;
        h = nh;
        d = nd;
    }
    transitionRange(cb, t->image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, t->levels - 1, t->layers);
    transitionRange(cb, t->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, t->levels - 1, 1, t->layers);
    t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    t->written = true;
}

void GenFramebuffers(GLsizei n, GLuint* ids) {
    auto& all = gls().framebuffers;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteFramebuffers(GLsizei n, const GLuint* ids) {
    GlState& s = gls();
    for (GLsizei i = 0; i < n; ++i) {
        if (ids[i] != 0 && ids[i] < s.framebuffers.size()) {
            if (s.rendering && (s.framebuffer == ids[i] || s.readFramebuffer == ids[i])) endRendering();
            s.framebuffers[ids[i]] = GlFramebuffer{};
        }
        if (s.framebuffer == ids[i]) s.framebuffer = 0;
        if (s.readFramebuffer == ids[i]) s.readFramebuffer = 0;
    }
}

void BindFramebuffer(GLenum target, GLuint id) {
    GlState& s = gls();
    if (id != 0 && (id >= s.framebuffers.size() || !s.framebuffers[id].exists)) return;
    if (target == kReadFramebuffer) {
        s.readFramebuffer = id;
        return;
    }
    if (s.framebuffer != id) endRendering();
    s.framebuffer = id;
    if (target != kDrawFramebuffer) s.readFramebuffer = id;
    s.viewportKnown = false;
    s.scissorKnown = false;
}

void FramebufferTexture2D(GLenum, GLenum attachment, GLenum, GLuint texture, GLint) {
    GlState& s = gls();
    if (s.framebuffer == 0 || s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists) return;
    GlFramebuffer& fb = s.framebuffers[s.framebuffer];
    int slot = -1;
    if (attachment >= gl::COLOR_ATTACHMENT0 && attachment < gl::COLOR_ATTACHMENT0 + kMaxDrawBuffers) slot = static_cast<int>(attachment - gl::COLOR_ATTACHMENT0);
    if (slot >= 0) fb.colorTexture[slot] = texture;
    else if (attachment == kDepthStencilAttachment || attachment == kDepthAttachment) fb.depthTexture = texture;
    else return;
    if (GlTexture* t = texturePtr(texture)) {
        t->attachable = true;
        if (!isDepthFormat(t->format) && t->created && !t->attachmentUsage) destroyTextureImage(*t);
        (void)ensureTextureImage(*t);
    }
}

// The renderers only copy a whole depth picture from one framebuffer into another of the same size (the
// scene depth into its history): a depth image copy with both layouts moved through the transfer layouts.
void BlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum) {
    GlState& s = gls();
    if ((mask & gl::DEPTH_BUFFER_BIT) == 0) return;
    if (s.rendering) endRendering();
    Target src;
    Target dst;
    if (!targetOf(s.readFramebuffer, src) || !targetOf(s.framebuffer, dst)) return;
    if (src.depthImage == VK_NULL_HANDLE || dst.depthImage == VK_NULL_HANDLE || src.depthFormat != dst.depthFormat) return;
    const GLint sw = sx1 - sx0;
    const GLint sh = sy1 - sy0;
    const GLint dw = dx1 - dx0;
    const GLint dh = dy1 - dy0;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    const std::uint32_t cw = std::min({static_cast<std::uint32_t>(sw), static_cast<std::uint32_t>(dw), src.width, dst.width});
    const std::uint32_t ch = std::min({static_cast<std::uint32_t>(sh), static_cast<std::uint32_t>(dh), src.height, dst.height});
    if (cw == 0 || ch == 0) return;
    VkCommandBuffer cb = cmd();
    const VkImageAspectFlags aspect = core().depthAspect;
    const VkImageLayout srcBefore = *src.depthLayout;
    const VkImageLayout dstBefore = *dst.depthLayout;
    transitionRange(cb, src.depthImage, srcBefore, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, 1, aspect);
    transitionRange(cb, dst.depthImage, dstBefore, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 1, 1, aspect);
    VkImageCopy region{};
    region.srcSubresource = {aspect, 0, 0, 1};
    region.dstSubresource = {aspect, 0, 0, 1};
    region.extent = {cw, ch, 1};
    api::vkCmdCopyImage(cb, src.depthImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.depthImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    transitionRange(cb, src.depthImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1, 1, aspect);
    transitionRange(cb, dst.depthImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1, 1, aspect);
    *src.depthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    *dst.depthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (dst.depthValid != nullptr) *dst.depthValid = true;
}

GLenum CheckFramebufferStatus(GLenum) {
    GlState& s = gls();
    if (s.framebuffer == 0) return gl::FRAMEBUFFER_COMPLETE;
    if (s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists) return kFramebufferIncompleteAttachment;
    const GlFramebuffer& fb = s.framebuffers[s.framebuffer];
    int width = 0;
    int height = 0;
    bool any = false;
    const auto consider = [&](GLuint id) {
        GlTexture* t = texturePtr(id);
        if (t == nullptr) return true;
        if (t->width <= 0 || t->height <= 0) return false;
        if (!any) {
            width = t->width;
            height = t->height;
            any = true;
        } else if (t->width != width || t->height != height) {
            return false;
        }
        return true;
    };
    for (int slot = 0; slot < kMaxDrawBuffers; ++slot) {
        if (fb.colorTexture[slot] != 0 && !consider(fb.colorTexture[slot])) return kFramebufferIncompleteAttachment;
    }
    if (fb.depthTexture != 0 && !consider(fb.depthTexture)) return kFramebufferIncompleteAttachment;
    if (!any) return kFramebufferIncompleteAttachment;
    return gl::FRAMEBUFFER_COMPLETE;
}

}  // namespace glemu

}  // namespace falcon::vulkan
