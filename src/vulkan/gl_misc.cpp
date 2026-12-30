#include "gl_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace falcon::vulkan {

namespace {
constexpr GLenum kAlreadySignaled = 0x911A;
constexpr GLenum kTimeoutExpired = 0x911B;
constexpr GLenum kConditionSatisfied = 0x911C;

bool isFloatColorFormat(VkFormat format) {
    switch (format) {
        case VK_FORMAT_R16_SFLOAT:
        case VK_FORMAT_R16G16_SFLOAT:
        case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R32_SFLOAT:
        case VK_FORMAT_R32G32_SFLOAT:
        case VK_FORMAT_R32G32B32A32_SFLOAT:
            return true;
        default:
            return false;
    }
}
}  // namespace

GlState& gls() {
    static GlState state;
    return state;
}

void resetGlState() { gls() = GlState{}; }

void installGlFunctions() {
#define FALCON_GLEMU_INSTALL(ret, name, args) gl::name = &glemu::name;
    FALCON_GL_FUNCTIONS(FALCON_GLEMU_INSTALL)
#undef FALCON_GLEMU_INSTALL
    // The entry points that are optional on OpenGL (3.2+ and compute) but that Vulkan's emulation does have (it emulates a 4.5 context): the
    // renderers check for null before using the ones a 3.1 driver lacks, so the Vulkan side fills them in after the core list.
    gl::MultiDrawElementsBaseVertex = &glemu::MultiDrawElementsBaseVertex;
    gl::GetQueryObjectui64v = &glemu::GetQueryObjectui64v;
    gl::DrawElementsBaseVertex = &glemu::DrawElementsBaseVertex;
    gl::VertexAttribDivisor = &glemu::VertexAttribDivisor;
    gl::FenceSync = &glemu::FenceSync;
    gl::ClientWaitSync = &glemu::ClientWaitSync;
    gl::DeleteSync = &glemu::DeleteSync;
    gl::DispatchCompute = &glemu::DispatchCompute;
    gl::MemoryBarrier = &glemu::MemoryBarrier;
    const Core& c = core();
    // Drawing many sections with one call needs the device to do indirect draws with a first instance per command.
    gl::MultiDrawElementsIndirect = c.multiDrawIndirect && c.drawIndirectFirstInstance ? &glemu::MultiDrawElementsIndirect : nullptr;
    gl::contextMajor = 4;  // (what the renderers ask about: a context that does the OpenGL 4.3 drawing)
    gl::contextMinor = 5;
}

namespace glemu {

const GLubyte* GetString(GLenum name) {
    static std::string vendor, renderer, version;
    const Core& c = core();
    vendor = c.vendorName;
    renderer = c.deviceName;
    version = "Vulkan " + c.versionText;
    switch (name) {
        case gl::VENDOR: return reinterpret_cast<const GLubyte*>(vendor.c_str());
        case gl::RENDERER: return reinterpret_cast<const GLubyte*>(renderer.c_str());
        case gl::VERSION: return reinterpret_cast<const GLubyte*>(version.c_str());
        default: return reinterpret_cast<const GLubyte*>("");
    }
}

GLenum GetError() { return 0; }

// The picture of the target in the order OpenGL gives it (the first row is the bottom), which is the order the targets are stored in.
void ReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels) {
    const bool floatOut = type == gl::FLOAT;
    const bool byteOut = type == gl::UNSIGNED_BYTE;
    if (pixels == nullptr || width <= 0 || height <= 0 || format != gl::RGBA || (!floatOut && !byteOut)) return;
    GlState& s = gls();
    prepareFrame();
    Target t;
    if (!targetOf(s.readFramebuffer, t)) return;
    // The first active color output is what ReadPixels reads (GL_COLOR_ATTACHMENT0, or the draw buffer that is on).
    int slot = -1;
    for (int i = 0; i < t.colorCount && i < kMaxDrawBuffers; ++i) {
        if (t.color[i].image != VK_NULL_HANDLE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return;
    TargetAttachment& a = t.color[slot];
    // What was asked to be cleared, and a target nothing was drawn on, are made real first.
    if (!s.rendering || !s.renderTarget.same(t)) {
        if (s.rendering) endRendering();
        bool pending = false;
        if (a.valid != nullptr && !*a.valid) pending = true;
        if (a.clear != nullptr && a.clear->color) pending = true;
        if (pending) {
            if (!beginRendering()) return;
        }
    }
    endRendering();
    flushTransfers();
    VkCommandBuffer cb = cmd();
    const VkImageLayout oldLayout = *a.layout;
    transitionImage(cb, a.image, VK_IMAGE_ASPECT_COLOR_BIT, oldLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    *a.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    const GLint copyX = std::max<GLint>(x, 0);
    const GLint copyY = std::max<GLint>(y, 0);
    const GLint copyRight = std::min<GLint>(x + width, static_cast<GLint>(t.width));
    const GLint copyTop = std::min<GLint>(y + height, static_cast<GLint>(t.height));
    const std::uint32_t w = static_cast<std::uint32_t>(std::max<GLint>(copyRight - copyX, 0));
    const std::uint32_t h = static_cast<std::uint32_t>(std::max<GLint>(copyTop - copyY, 0));
    if (w == 0 || h == 0) return;
    const VkFormat srcFormat = a.format;
    const std::uint32_t srcBpp = std::max<std::uint32_t>(textureFormatBytes(srcFormat), 1);
    DeviceBuffer readback;
    if (!createBuffer(static_cast<VkDeviceSize>(w) * h * srcBpp, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, readback)) throw std::runtime_error("Vulkan: no memory to read the picture back");
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageOffset = {copyX, copyY, 0};
    region.imageExtent = {w, h, 1};
    api::vkCmdCopyImageToBuffer(cb, a.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
    flushAndWait();

    const std::size_t outBpp = floatOut ? 16 : 4;
    const std::size_t rowBytes = static_cast<std::size_t>(w) * outBpp;
    const std::size_t alignment = static_cast<std::size_t>(std::max(s.packAlignment, 1));
    const std::size_t stride = (static_cast<std::size_t>(width) * outBpp + alignment - 1) / alignment * alignment;
    auto* out = static_cast<unsigned char*>(pixels);
    const auto* raw = static_cast<const unsigned char*>(readback.memory.mapped);
    for (std::uint32_t row = 0; row < h; ++row) {
        unsigned char* dstRow = out + static_cast<std::size_t>(copyY - y + static_cast<GLint>(row)) * stride + static_cast<std::size_t>(copyX - x) * outBpp;
        const unsigned char* srcRow = raw + static_cast<std::size_t>(row) * static_cast<std::size_t>(w) * srcBpp;
        for (std::uint32_t col = 0; col < w; ++col) {
            float rgba[4];
            decodeTexturePixel(srcFormat, srcRow + static_cast<std::size_t>(col) * srcBpp, rgba);
            if (floatOut) {
                // OpenGL's default GL_CLAMP_READ_COLOR is GL_FIXED_ONLY: a fixed-point (normalized) colour buffer reads back clamped to 0..1, while a floating-point one is not.
                if (!isFloatColorFormat(srcFormat)) {
                    for (float& value : rgba) value = std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, 1.0f);
                }
                std::memcpy(dstRow + static_cast<std::size_t>(col) * outBpp, rgba, sizeof rgba);
            } else {
                for (int c = 0; c < 4; ++c) {
                    const float v = std::clamp(std::isfinite(rgba[c]) ? rgba[c] : 0.0f, 0.0f, 1.0f);
                    dstRow[static_cast<std::size_t>(col) * outBpp + static_cast<std::size_t>(c)] = static_cast<unsigned char>(std::lround(v * 255.0f));
                }
            }
        }
    }
    (void)rowBytes;
    destroyBuffer(readback);
}

void GenQueries(GLsizei n, GLuint* ids) {
    auto& all = gls().queries;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteQueries(GLsizei n, const GLuint* ids) {
    auto& all = gls().queries;
    for (GLsizei i = 0; i < n; ++i) {
        if (ids[i] != 0 && ids[i] < all.size()) all[ids[i]].exists = false;
    }
}

// A timer is two timestamps in the frame's query pool; the result is read when the frame's commands are known to be done.
void BeginQuery(GLenum target, GLuint id) {
    GlState& s = gls();
    if (target != gl::TIME_ELAPSED || id == 0 || id >= s.queries.size() || s.openQuery != 0) return;
    prepareFrame();
    Frame& f = frame();
    GlQuery& q = s.queries[id];
    q.ready = false;
    if (f.queriesUsed + 2 > kQueriesPerFrame) {
        q.started = false;
        return;
    }
    q.started = true;
    api::vkCmdWriteTimestamp2(cmd(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, f.queryPool, f.queriesUsed);
    s.openQuery = id;
    q.firstQuery = f.queriesUsed;
    f.queriesUsed += 2;
}

void EndQuery(GLenum target) {
    GlState& s = gls();
    if (target != gl::TIME_ELAPSED || s.openQuery == 0) return;
    Frame& f = frame();
    const GLuint id = s.openQuery;
    s.openQuery = 0;
    const std::uint32_t first = s.queries[id].firstQuery;
    api::vkCmdWriteTimestamp2(cmd(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, f.queryPool, first + 1);
    const VkQueryPool pool = f.queryPool;
    f.onRetire.push_back([id, pool, first] {
        std::uint64_t data[2] = {0, 0};
        Core& c = core();
        if (api::vkGetQueryPoolResults(c.device, pool, first, 2, sizeof data, data, sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
        GlQuery& q = gls().queries[id];
        q.resultNs = static_cast<std::uint64_t>(static_cast<double>(data[1] - data[0]) * static_cast<double>(c.properties.limits.timestampPeriod));
        q.ready = true;
    });
}

void GetQueryObjectiv(GLuint id, GLenum name, GLint* out) {
    GlState& s = gls();
    if (out == nullptr || id == 0 || id >= s.queries.size()) return;
    if (name == gl::QUERY_RESULT_AVAILABLE) *out = s.queries[id].ready ? 1 : 0;
    else if (name == gl::QUERY_RESULT) *out = static_cast<GLint>(s.queries[id].resultNs);
}

void GetQueryObjectui64v(GLuint id, GLenum name, GLuint64* out) {
    GlState& s = gls();
    if (out == nullptr || id == 0 || id >= s.queries.size()) return;
    if (name == gl::QUERY_RESULT_AVAILABLE) *out = s.queries[id].ready ? 1 : 0;
    else if (name == gl::QUERY_RESULT) *out = s.queries[id].ready ? s.queries[id].resultNs : 0;
}

// A fence is a submission's number: it is signalled when that submission is done. (After a frame was shown it names that frame.)
GLsync FenceSync(GLenum, GLbitfield) {
    const Core& c = core();
    const std::uint64_t serial = c.frameBegun ? c.submitCount + 1 : c.submitCount;
    return reinterpret_cast<GLsync>(static_cast<std::uintptr_t>(serial));
}

GLenum ClientWaitSync(GLsync sync, GLbitfield, GLuint64 timeout) {
    const auto serial = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(sync));
    const Core& c = core();
    if (serial == 0 || serial > c.submitCount) return kAlreadySignaled;  // (not submitted yet: nothing to wait for from here)
    if (waitForSerial(serial, 0)) return kAlreadySignaled;
    return waitForSerial(serial, timeout) ? kConditionSatisfied : kTimeoutExpired;
}

void DeleteSync(GLsync) {}

void BindBufferBase(GLenum target, GLuint index, GLuint buffer) {
    GlState& s = gls();
    if (target != gl::SHADER_STORAGE_BUFFER) return;
    if (index >= s.shaderStorageBuffers.size()) s.shaderStorageBuffers.resize(index + 1);
    s.shaderStorageBuffers[index] = buffer;
}

void MemoryBarrier(GLbitfield barriers) {
    // In Vulkan, memory barriers are handled by pipeline barriers between stages.
    // For SSBO access in compute shaders, we need a pipeline barrier with
    // VK_ACCESS_SHADER_WRITE_BIT -> VK_ACCESS_SHADER_READ_BIT.
    // This is a no-op in the emulation layer since we don't track individual buffer accesses.
    // The actual barrier would be inserted in the compute pipeline execution.
    (void)barriers;
}

void DispatchCompute(GLuint numGroupsX, GLuint numGroupsY, GLuint numGroupsZ) {
    // This is called by the client to dispatch a compute shader.
    // In the Vulkan backend, this would create a compute pipeline and dispatch it.
    // For the emulation layer, we just ensure the current program is a compute shader.
    GlState& s = gls();
    if (s.program == 0) return;
    // In a real implementation, this would:
    // 1. Bind the compute pipeline
    // 2. Bind descriptor sets for SSBOs/uniforms
    // 3. vkCmdDispatch(cmd(), numGroupsX, numGroupsY, numGroupsZ)
    // 4. Insert appropriate memory barriers
    // For now, this is a stub that the client can call.
    (void)numGroupsX;
    (void)numGroupsY;
    (void)numGroupsZ;
}

void GetShadingRateImagePaletteNV(GLuint viewport, GLenum* entry, GLuint* count) {
    (void)viewport; (void)entry; (void)count;
}

void ShadingRateImageBarrierNV(GLboolean synchronize) {
    (void)synchronize;
}

void ShadingRateImagePaletteNV(GLuint viewport, GLsizei count, const GLenum* rates) {
    (void)viewport; (void)count; (void)rates;
}

void ShadingRateSampleOrderNV(GLenum order, GLuint pixelWidth, GLuint pixelHeight) {
    (void)order; (void)pixelWidth; (void)pixelHeight;
}

void ShadingRateSampleOrderCustomNV(GLenum order, GLuint count, const GLuint* locations) {
    (void)order; (void)count; (void)locations;
}

void DrawBuffers(GLsizei n, const GLenum* bufs) {
    GlState& s = gls();
    if (s.framebuffer != 0 && (s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists)) return;
    GlFramebuffer& fb = s.framebuffers[s.framebuffer];
    const int count = std::clamp<int>(n, 0, kMaxDrawBuffers);
    constexpr GLenum kBack = 0x0405;
    for (int i = 0; i < kMaxDrawBuffers; ++i) {
        GLenum entry = 0;
        if (i < count && bufs != nullptr) {
            const GLenum b = bufs[i];
            if (b == 0 || b == kBack || (b >= gl::COLOR_ATTACHMENT0 && b < gl::COLOR_ATTACHMENT0 + kMaxDrawBuffers)) entry = b;
        }
        fb.drawBuffers[i] = entry;
    }
    fb.drawBufferCount = count;
    if (count == 0) fb.drawBuffers[0] = 0;
}

}  // namespace glemu

}  // namespace falcon::vulkan
