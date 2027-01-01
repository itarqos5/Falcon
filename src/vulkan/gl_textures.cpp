#include "gl_state.hpp"

#include <algorithm>
#include <cmath>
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
constexpr GLenum kR8 = 0x8229;
constexpr GLenum kTextureMaxLevel = 0x813D;
constexpr GLenum kFramebufferIncompleteAttachment = 0x8CD6;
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

// OpenGL's sized formats as Vulkan has them. A three-channel one is held in four (no card need draw into three), its alpha read as 1.
struct Format {
    VkFormat format;
    std::uint8_t channels;
    std::uint8_t bytes;   // per channel; 0: packed, nothing is uploaded to it
    char kind;            // 'u' unorm, 's' snorm, 'f' float, 'h' half float, 'i' integer, 'd' depth
};
Format formatOf(GLenum internalFormat) {
    switch (internalFormat) {
        case 0x8229: case 0x1903: return {VK_FORMAT_R8_UNORM, 1, 1, 'u'};
        case 0x822B: return {VK_FORMAT_R8G8_UNORM, 2, 1, 'u'};
        case 0x8C43: case 0x8C41: return {VK_FORMAT_R8G8B8A8_SRGB, 4, 1, 'u'};
        case 0x822A: return {VK_FORMAT_R16_UNORM, 1, 2, 'u'};
        case 0x822C: return {VK_FORMAT_R16G16_UNORM, 2, 2, 'u'};
        case 0x8054: case 0x805B: return {VK_FORMAT_R16G16B16A16_UNORM, 4, 2, 'u'};
        case 0x8F94: return {VK_FORMAT_R8_SNORM, 1, 1, 's'};
        case 0x8F95: return {VK_FORMAT_R8G8_SNORM, 2, 1, 's'};
        case 0x8F96: case 0x8F97: return {VK_FORMAT_R8G8B8A8_SNORM, 4, 1, 's'};
        case 0x8F98: return {VK_FORMAT_R16_SNORM, 1, 2, 's'};
        case 0x8F99: return {VK_FORMAT_R16G16_SNORM, 2, 2, 's'};
        case 0x8F9A: case 0x8F9B: return {VK_FORMAT_R16G16B16A16_SNORM, 4, 2, 's'};
        case 0x822D: return {VK_FORMAT_R16_SFLOAT, 1, 2, 'h'};
        case 0x822F: return {VK_FORMAT_R16G16_SFLOAT, 2, 2, 'h'};
        case 0x881B: case 0x881A: case 0x8C3D: return {VK_FORMAT_R16G16B16A16_SFLOAT, 4, 2, 'h'};
        case 0x822E: return {VK_FORMAT_R32_SFLOAT, 1, 4, 'f'};
        case 0x8230: return {VK_FORMAT_R32G32_SFLOAT, 2, 4, 'f'};
        case 0x8815: case 0x8814: return {VK_FORMAT_R32G32B32A32_SFLOAT, 4, 4, 'f'};
        case 0x8C3A: return {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, 0, 'f'};
        case 0x8059: case 0x8052: return {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 0, 'u'};
        case 0x8231: return {VK_FORMAT_R8_SINT, 1, 1, 'i'};
        case 0x8232: return {VK_FORMAT_R8_UINT, 1, 1, 'i'};
        case 0x8233: return {VK_FORMAT_R16_SINT, 1, 2, 'i'};
        case 0x8234: return {VK_FORMAT_R16_UINT, 1, 2, 'i'};
        case 0x8235: return {VK_FORMAT_R32_SINT, 1, 4, 'i'};
        case 0x8236: return {VK_FORMAT_R32_UINT, 1, 4, 'i'};
        case 0x8237: return {VK_FORMAT_R8G8_SINT, 2, 1, 'i'};
        case 0x8238: return {VK_FORMAT_R8G8_UINT, 2, 1, 'i'};
        case 0x8239: return {VK_FORMAT_R16G16_SINT, 2, 2, 'i'};
        case 0x823A: return {VK_FORMAT_R16G16_UINT, 2, 2, 'i'};
        case 0x823B: return {VK_FORMAT_R32G32_SINT, 2, 4, 'i'};
        case 0x823C: return {VK_FORMAT_R32G32_UINT, 2, 4, 'i'};
        case 0x8D8E: case 0x8D8F: return {VK_FORMAT_R8G8B8A8_SINT, 4, 1, 'i'};
        case 0x8D7C: case 0x8D7D: return {VK_FORMAT_R8G8B8A8_UINT, 4, 1, 'i'};
        case 0x8D88: case 0x8D89: return {VK_FORMAT_R16G16B16A16_SINT, 4, 2, 'i'};
        case 0x8D76: case 0x8D77: return {VK_FORMAT_R16G16B16A16_UINT, 4, 2, 'i'};
        case 0x8D82: case 0x8D83: return {VK_FORMAT_R32G32B32A32_SINT, 4, 4, 'i'};
        case 0x8D70: case 0x8D71: return {VK_FORMAT_R32G32B32A32_UINT, 4, 4, 'i'};
        case 0x1902: case 0x81A5: case 0x81A6: case 0x81A7: case 0x8CAC: case 0x84F9: case 0x88F0: return {core().depthFormat, 1, 0, 'd'};
        default: return {VK_FORMAT_R8G8B8A8_UNORM, 4, 1, 'u'};
    }
}
bool threeChannel(GLenum f) {
    switch (f) {
        case 0x1907: case 0x8051: case 0x8C41: case 0x8054: case 0x8F96: case 0x8F9A: case 0x881B: case 0x8815: case 0x8C3D: case 0x8C3A: case 0x8052:
        case 0x8D8F: case 0x8D7D: case 0x8D89: case 0x8D77: case 0x8D83: case 0x8D71: return true;
        default: return false;
    }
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

// A float as the 16 bits of a half float (what an RGBA16F texture holds).
std::uint16_t toHalf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::int32_t exponent = static_cast<std::int32_t>((bits >> 23) & 0xFF) - 127 + 15;
    std::uint32_t mantissa = bits & 0x7FFFFFu;
    if (((bits >> 23) & 0xFF) == 0xFF) return static_cast<std::uint16_t>(sign | 0x7C00u | (mantissa != 0 ? 0x200u : 0u));  // infinity, not a number
    if (exponent >= 31) return static_cast<std::uint16_t>(sign | 0x7C00u);
    if (exponent <= 0) {
        if (exponent < -10) return static_cast<std::uint16_t>(sign);
        mantissa |= 0x800000u;
        const std::uint32_t shift = static_cast<std::uint32_t>(14 - exponent);
        return static_cast<std::uint16_t>(sign | ((mantissa + (1u << (shift - 1))) >> shift));
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exponent) << 10) | ((mantissa + 0x1000u) >> 13));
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
    VkImageView targetView = t.targetView;
    DeviceImage image = t.image;
    defer([view, targetView, image]() mutable {
        if (view != VK_NULL_HANDLE) api::vkDestroyImageView(core().device, view, nullptr);
        if (targetView != VK_NULL_HANDLE) api::vkDestroyImageView(core().device, targetView, nullptr);
        destroyImage(image);
    });
    t.image = DeviceImage{};
    t.view = VK_NULL_HANDLE;
    t.targetView = VK_NULL_HANDLE;
    t.targetValid = false;
    t.created = false;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    t.dirty = false;
}

void markDirty(GLuint id, GlTexture& t) {
    if (t.dirty) return;
    t.dirty = true;
    gls().dirtyTextures.push_back(id);
}

GLuint idOf(const GlTexture& t) { return static_cast<GLuint>(&t - gls().textures.data()); }

// One channel of what the game hands over, as the number OpenGL makes of it.
double sourceValue(const unsigned char* at, GLenum type, bool integer) {
    const auto read = [at](auto v) {
        std::memcpy(&v, at, sizeof v);
        return static_cast<double>(v);
    };
    switch (type) {
        case 0x1400: return integer ? read(std::int8_t{}) : std::max(read(std::int8_t{}) / 127.0, -1.0);
        case 0x1402: return integer ? read(std::int16_t{}) : std::max(read(std::int16_t{}) / 32767.0, -1.0);
        case 0x1403: return integer ? read(std::uint16_t{}) : read(std::uint16_t{}) / 65535.0;
        case 0x1404: return integer ? read(std::int32_t{}) : std::max(read(std::int32_t{}) / 2147483647.0, -1.0);
        case 0x1405: return integer ? read(std::uint32_t{}) : read(std::uint32_t{}) / 4294967295.0;
        case 0x1406: return read(float{});
        case 0x140B: {
            std::uint16_t h = 0;
            std::memcpy(&h, at, sizeof h);
            const int exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
            const double magnitude = exponent == 0 ? std::ldexp(mantissa, -24) : exponent == 31 ? 65504.0 : std::ldexp(mantissa + 1024, exponent - 25);
            return (h & 0x8000) != 0 ? -magnitude : magnitude;
        }
        default: return integer ? read(std::uint8_t{}) : read(std::uint8_t{}) / 255.0;
    }
}

void putValue(unsigned char* at, const Format& dest, double value) {
    const auto write = [at](auto v) { std::memcpy(at, &v, sizeof v); };
    const int bits = dest.bytes * 8;
    if (dest.kind == 'f') {
        write(static_cast<float>(value));
    } else if (dest.kind == 'h') {
        write(toHalf(static_cast<float>(value)));
    } else {
        double scaled = value;
        if (dest.kind == 'u') scaled = std::round(std::clamp(value, 0.0, 1.0) * (std::ldexp(1.0, bits) - 1.0));
        else if (dest.kind == 's') scaled = std::round(std::clamp(value, -1.0, 1.0) * (std::ldexp(1.0, bits - 1) - 1.0));
        const auto whole = static_cast<std::int64_t>(scaled);
        if (bits == 8) write(static_cast<std::uint8_t>(whole));
        else if (bits == 16) write(static_cast<std::uint16_t>(whole));
        else write(static_cast<std::uint32_t>(whole));
    }
}

// Puts pixels into a texture (levels, layers and offsets as the game gave them), converted to what the image holds.
void upload(GlTexture& t, int level, int x, int y, int z, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    if (data == nullptr || w <= 0 || h <= 0 || d <= 0) return;
    if (!ensureTextureImage(t)) return;
    const Format dest = formatOf(t.internalFormat);
    if (dest.bytes == 0) return;  // (a depth or a packed format: the renderers and the packs only draw into those)
    std::uint32_t comps = 4;
    if (format == kRed || format == 0x8D94) comps = 1;
    else if (format == 0x8227 || format == 0x8228) comps = 2;
    else if (format == 0x1907 || format == 0x8D98) comps = 3;
    const bool swapped = format == 0x80E1;  // BGRA
    std::uint32_t srcBytes = 1;
    if (type == gl::FLOAT || type == 0x1404 || type == 0x1405 || type == 0x8367) srcBytes = 4;
    else if (type == 0x1402 || type == 0x1403 || type == 0x140B) srcBytes = 2;
    const std::uint32_t srcPixel = type == 0x8367 ? 4u : comps * srcBytes;
    const std::uint32_t dstPixel = static_cast<std::uint32_t>(dest.channels) * dest.bytes;
    const std::size_t srcRowBytes = (static_cast<std::size_t>(w) * srcPixel + static_cast<std::size_t>(gls().unpackAlignment) - 1) / static_cast<std::size_t>(gls().unpackAlignment) *
                                    static_cast<std::size_t>(gls().unpackAlignment);
    // The bytes go over as they are when both sides hold a channel the same way.
    const bool plain = !swapped && comps == dest.channels && srcBytes == dest.bytes &&
                       ((type == gl::UNSIGNED_BYTE && dest.kind == 'u') || (type == 0x8367 && dest.bytes == 1) || (type == 0x140B && dest.kind == 'h') ||
                        (type == gl::FLOAT && dest.kind == 'f') || (type == 0x1403 && dest.kind == 'u') || (type == 0x1402 && dest.kind == 's') || dest.kind == 'i');
    const bool integerSource = format == 0x8D94 || format == 0x8228 || format == 0x8D98 || format == 0x8D99;

    beforeTransfer();
    const std::size_t dstRow = static_cast<std::size_t>(w) * dstPixel;
    const std::size_t total = dstRow * static_cast<std::size_t>(h) * static_cast<std::size_t>(d);
    const HostSlice staging = frame().arena.allocate(total, 16);
    auto* out = static_cast<unsigned char*>(staging.ptr);
    const auto* in = static_cast<const unsigned char*>(data);
    for (int slice = 0; slice < d; ++slice) {
        for (int row = 0; row < h; ++row) {
            const unsigned char* src = in + (static_cast<std::size_t>(slice) * static_cast<std::size_t>(h) + static_cast<std::size_t>(row)) * srcRowBytes;
            unsigned char* dst = out + (static_cast<std::size_t>(slice) * static_cast<std::size_t>(h) + static_cast<std::size_t>(row)) * dstRow;
            if (plain) {
                std::memcpy(dst, src, dstRow);
                continue;
            }
            for (int x0 = 0; x0 < w; ++x0) {
                double value[4] = {0.0, 0.0, 0.0, 1.0};
                for (std::uint32_t c = 0; c < comps; ++c) {
                    const unsigned char* at = src + static_cast<std::size_t>(x0) * srcPixel + c * srcBytes;
                    value[c] = sourceValue(at, type, integerSource);
                }
                if (swapped) std::swap(value[0], value[2]);
                for (std::uint32_t c = 0; c < dest.channels; ++c) putValue(dst + static_cast<std::size_t>(x0) * dstPixel + c * dest.bytes, dest, value[c]);
            }
        }
    }

    VkCommandBuffer cb = cmd();
    if (t.layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        transitionRange(cb, t.image.image, t.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, t.levels, t.layers);
        t.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    }
    VkBufferImageCopy region{};
    region.bufferOffset = staging.offset;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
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
        t->format = formatOf(newFormat).format;
        t->depthFormat = formatOf(newFormat).kind == 'd';
    }
    t->levelsDefined = std::max(t->levelsDefined, static_cast<int>(level) + 1);
    if (data != nullptr) {
        upload(*t, level, 0, 0, kind == TexCube ? face : 0, w, h, kind == Tex2D || kind == TexCube ? 1 : depth, format, type, data);
    } else if (kind == Tex2D && level == 0) {
        t->attachable = true;  // (made empty: the game draws into it)
    }
}

}  // namespace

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
    // (A texture that is drawn into gets its whole chain at once: glGenerateMipmap may follow, and the picture must outlive it.)
    const int defined = t.attachable && !t.depthFormat && t.kind == Tex2D ? full : t.levelsDefined;
    t.levels = static_cast<std::uint32_t>(std::clamp(defined, 1, std::min(full, std::max(t.maxLevel, 0) + 1)));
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
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormatProperties properties{};
    api::vkGetPhysicalDeviceFormatProperties(core().physical, t.format, &properties);
    const bool draws = (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0;
    if (t.attachable && !t.depthFormat && !draws) {  // (a card that will not draw into this one: half floats hold what it would)
        t.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        t.internalFormat = gl::RGBA16F;
        info.format = t.format;
    }
    if (t.depthFormat) info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (t.attachable) info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (t.kind == TexCube) info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!createImage(info, t.image)) throw std::runtime_error("Vulkan: no memory on the graphics card for a texture of " + std::to_string(t.width) + "x" + std::to_string(t.height));

    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = t.image.image;
    vi.viewType = t.kind == Tex3D ? VK_IMAGE_VIEW_TYPE_3D : (t.kind == Tex2DArray ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : (t.kind == TexCube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D));
    vi.format = t.format;
    vi.subresourceRange = {static_cast<VkImageAspectFlags>(t.depthFormat ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, t.levels, 0, t.layers};
    if (threeChannel(t.internalFormat)) vi.components.a = VK_COMPONENT_SWIZZLE_ONE;
    if (api::vkCreateImageView(core().device, &vi, nullptr, &t.view) != VK_SUCCESS) throw std::runtime_error("Vulkan: vkCreateImageView failed");
    if (t.attachable && t.kind == Tex2D) {
        vi.components = {};
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.aspectMask = t.depthFormat ? core().depthAspect : VkImageAspectFlags{VK_IMAGE_ASPECT_COLOR_BIT};
        if (api::vkCreateImageView(core().device, &vi, nullptr, &t.targetView) != VK_SUCCESS) throw std::runtime_error("Vulkan: vkCreateImageView failed");
    }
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
    if (t->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        endRendering();
        transitionRange(cmd(), t->image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, t->levels, t->layers,
                        t->depthFormat ? core().depthAspect : VkImageAspectFlags{VK_IMAGE_ASPECT_COLOR_BIT});
        t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    view = t->view;
    const bool mipmapped = t->minFilter >= 0x2700 && t->minFilter <= 0x2703;
    const VkFilter minFilter = filterOf(t->minFilter);
    const VkSamplerMipmapMode mipMode = (t->minFilter == 0x2702 || t->minFilter == 0x2703) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    const float maxLod = mipmapped ? static_cast<float>(std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(t->maxLevel, 0)), t->levels - 1)) : 0.0f;
    const int compare = t->depthFormat && t->compareMode != 0 ? std::clamp(static_cast<int>(t->compareFunc) - 0x0200, 0, 7) : -1;
    sampler = samplerFor(minFilter, filterOf(t->magFilter), mipMode, wrapOf(t->wrapS), wrapOf(t->wrapT), wrapOf(t->wrapR), maxLod, compare);
}

bool targetOf(GLuint framebuffer, Target& out) {
    out = Target{};
    if (framebuffer == 0) {
        if (backbuffer().color.image == VK_NULL_HANDLE) ensureBackbuffer();
        Backbuffer& bb = backbuffer();
        out.isBackbuffer = true;
        out.color[0] = {nullptr, bb.color.image, bb.colorView, VK_FORMAT_R8G8B8A8_UNORM, &bb.colorLayout, &bb.colorValid, &bb.clear};
        out.colorCount = 1;
        out.depth = {nullptr, bb.depth.image, bb.depthView, core().depthFormat, &bb.depthLayout, &bb.depthValid, &bb.clear};
        out.width = bb.width;
        out.height = bb.height;
        return true;
    }
    GlState& s = gls();
    if (framebuffer >= s.framebuffers.size() || !s.framebuffers[framebuffer].exists) return false;
    const GlFramebuffer& fb = s.framebuffers[framebuffer];
    out.isBackbuffer = false;
    const auto attach = [&](GLuint id, Attachment& a) {
        GlTexture* t = texturePtr(id);
        if (t == nullptr || !t->attachable || !ensureTextureImage(*t) || t->targetView == VK_NULL_HANDLE) return;
        a = {t, t->image.image, t->targetView, t->format, &t->layout, &t->targetValid, &t->clear};
        const auto w = static_cast<std::uint32_t>(t->width), h = static_cast<std::uint32_t>(t->height);
        out.width = out.width == 0 ? w : std::min(out.width, w);
        out.height = out.height == 0 ? h : std::min(out.height, h);
    };
    for (int i = 0; i < kMaxColorTargets; ++i) {
        const int from = static_cast<int>(fb.drawBuffers[i]) - static_cast<int>(gl::COLOR_ATTACHMENT0);
        if (from < 0 || from >= kMaxColorTargets) continue;
        attach(fb.color[from], out.color[i]);
        if (out.color[i].image != VK_NULL_HANDLE) out.colorCount = static_cast<std::uint32_t>(i) + 1;
    }
    attach(fb.depth, out.depth);
    return out.width > 0 && out.height > 0;
}

void flushTransfers() {
    GlState& s = gls();
    for (const GLuint id : s.dirtyTextures) {
        GlTexture* t = texturePtr(id);
        if (t == nullptr) continue;
        t->dirty = false;
        if (t->created && t->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            transitionRange(cmd(), t->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, t->levels, t->layers,
                            t->depthFormat ? core().depthAspect : VkImageAspectFlags{VK_IMAGE_ASPECT_COLOR_BIT});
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
            for (GLenum face = 0; face < 6; ++face) glemu::TexImage2D(kCubeFirstFace + face, 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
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
        if (t.targetView != VK_NULL_HANDLE) api::vkDestroyImageView(c.device, t.targetView, nullptr);
        t.view = VK_NULL_HANDLE;
        t.targetView = VK_NULL_HANDLE;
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
        endRendering();
        destroyTextureImage(*t);
        for (GlFramebuffer& fb : s.framebuffers) {
            for (GLuint& attached : fb.color) {
                if (attached == ids[i]) attached = 0;
            }
            if (fb.depth == ids[i]) fb.depth = 0;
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
    if (index >= 0 && index < 32) gls().activeUnit = index;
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
        case 0x884C: t->compareMode = v; break;
        case 0x884D: t->compareFunc = v; break;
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
        if (ids[i] != 0 && ids[i] < s.framebuffers.size()) s.framebuffers[ids[i]] = GlFramebuffer{};
        if (s.framebuffer == ids[i]) s.framebuffer = 0;
        if (s.readFramebuffer == ids[i]) s.readFramebuffer = 0;
    }
}

void BindFramebuffer(GLenum target, GLuint id) {
    GlState& s = gls();
    if (id != 0 && (id >= s.framebuffers.size() || !s.framebuffers[id].exists)) return;
    if (target != 0x8CA9) s.readFramebuffer = id;  // (DRAW_FRAMEBUFFER leaves what is read)
    if (target == 0x8CA8) return;                  // (READ_FRAMEBUFFER)
    if (s.framebuffer != id) endRendering();
    s.framebuffer = id;
    s.viewportKnown = false;
    s.scissorKnown = false;
}

void FramebufferTexture2D(GLenum, GLenum attachment, GLenum, GLuint texture, GLint) {
    GlState& s = gls();
    if (s.framebuffer == 0) return;
    GlFramebuffer& fb = s.framebuffers[s.framebuffer];
    const int color = static_cast<int>(attachment) - static_cast<int>(gl::COLOR_ATTACHMENT0);
    GLuint* slot = nullptr;
    if (color >= 0 && color < kMaxColorTargets) slot = &fb.color[color];
    else if (attachment == 0x8D00 || attachment == 0x821A) slot = &fb.depth;  // DEPTH_ATTACHMENT, DEPTH_STENCIL_ATTACHMENT
    if (slot == nullptr || *slot == texture) return;
    endRendering();
    *slot = texture;
    if (GlTexture* t = texturePtr(texture)) {
        if (!t->attachable && t->created) {  // (given pixels before it was known to be a target: made again, its contents lost)
            destroyTextureImage(*t);
        }
        t->attachable = true;
        (void)ensureTextureImage(*t);
    }
}

// The read framebuffer's depth (or colour) into the draw framebuffer's, whole pictures of one size: what the pipeline copies depth with.
void BlitFramebuffer(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield mask, GLenum) {
    GlState& s = gls();
    prepareFrame();
    endRendering();
    Target from, to;
    if (!targetOf(s.readFramebuffer, from) || !targetOf(s.framebuffer, to)) return;
    const bool depth = (mask & 0x0100) != 0;
    const Attachment& a = depth ? from.depth : from.color[0];
    const Attachment& b = depth ? to.depth : to.color[0];
    if (a.image == VK_NULL_HANDLE || b.image == VK_NULL_HANDLE || a.image == b.image || a.format != b.format) return;
    beforeTransfer();
    flushTransfers();
    VkCommandBuffer cb = cmd();
    const VkImageAspectFlags aspect = depth ? core().depthAspect : VkImageAspectFlags{VK_IMAGE_ASPECT_COLOR_BIT};
    transitionImage(cb, a.image, aspect, *a.valid ? *a.layout : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transitionImage(cb, b.image, aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy region{};
    region.srcSubresource = {aspect, 0, 0, 1};
    region.dstSubresource = {aspect, 0, 0, 1};
    region.extent = {std::min(from.width, to.width), std::min(from.height, to.height), 1};
    api::vkCmdCopyImage(cb, a.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    const VkImageLayout after = from.isBackbuffer ? VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    transitionImage(cb, a.image, aspect, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, after);
    *a.layout = after;
    const VkImageLayout end = to.isBackbuffer ? VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    transitionImage(cb, b.image, aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, end);
    *b.layout = end;
    *b.valid = true;
    if (b.clear != nullptr) {
        if (depth) b.clear->depth = false;
        else b.clear->color = false;
    }
}

GLenum CheckFramebufferStatus(GLenum) {
    GlState& s = gls();
    if (s.framebuffer == 0) return gl::FRAMEBUFFER_COMPLETE;
    Target t;
    return targetOf(s.framebuffer, t) ? gl::FRAMEBUFFER_COMPLETE : kFramebufferIncompleteAttachment;
}

}  // namespace glemu

}  // namespace falcon::vulkan
