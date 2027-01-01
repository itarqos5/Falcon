// The compute side of an Iris pack (needs OpenGL 4.3): its .csh programs, the images they and the other programs write
// (colorimgN, shadowcolorimgN and the image.* of shaders.properties) and its storage buffers (bufferObject.N).
#include "falcon/gfx/iris_pipeline.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace falcon {
namespace {

constexpr gl::GLenum kShaderStorageBuffer = 0x90D2;
constexpr gl::GLenum kDynamicCopy = 0x88EA;
constexpr gl::GLenum kReadWrite = 0x88BA;
constexpr gl::GLbitfield kAllBarriers = 0xFFFFFFFFu;
constexpr std::size_t kImageBudget = 384u << 20;  // (a pack may ask for a gigabyte of voxels: what is past this stays a blank texel)
constexpr std::size_t kBufferBudget = 256u << 20;

struct ImageFormat {
    const char* name;
    gl::GLenum internal, format, type;
    int bytes;
    bool integer;
};
// The formats an image may have (GL has no three-channel ones but R11F_G11F_B10F).
constexpr ImageFormat kImageFormats[] = {
    {"R8", 0x8229, 0x1903, 0x1401, 1, false},        {"RG8", 0x822B, 0x8227, 0x1401, 2, false},      {"RGBA8", 0x8058, 0x1908, 0x1401, 4, false},
    {"RGBA8_SNORM", 0x8F97, 0x1908, 0x1400, 4, false}, {"R16", 0x822A, 0x1903, 0x1403, 2, false},    {"RG16", 0x822C, 0x8227, 0x1403, 4, false},
    {"RGBA16", 0x805B, 0x1908, 0x1403, 8, false},    {"R16F", 0x822D, 0x1903, 0x140B, 2, false},     {"RG16F", 0x822F, 0x8227, 0x140B, 4, false},
    {"RGBA16F", 0x881A, 0x1908, 0x140B, 8, false},   {"R32F", 0x822E, 0x1903, 0x1406, 4, false},     {"RG32F", 0x8230, 0x8227, 0x1406, 8, false},
    {"RGBA32F", 0x8814, 0x1908, 0x1406, 16, false},  {"R11F_G11F_B10F", 0x8C3A, 0x1907, 0x1406, 4, false},
    {"RGB10_A2", 0x8059, 0x1908, 0x1401, 4, false},  {"R8UI", 0x8232, 0x8D94, 0x1401, 1, true},      {"R16UI", 0x8234, 0x8D94, 0x1403, 2, true},
    {"R32UI", 0x8236, 0x8D94, 0x1405, 4, true},      {"R8I", 0x8231, 0x8D94, 0x1400, 1, true},       {"R32I", 0x8235, 0x8D94, 0x1404, 4, true},
    {"RG32UI", 0x823C, 0x8228, 0x1405, 8, true},     {"RGBA8UI", 0x8D7C, 0x8D99, 0x1401, 4, true},   {"RGBA16UI", 0x8D76, 0x8D99, 0x1403, 8, true},
    {"RGBA32UI", 0x8D70, 0x8D99, 0x1405, 16, true},
};

const ImageFormat* imageFormat(std::string name) {
    for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));  // (packs write them "r8ui", "rgba16f")
    for (const ImageFormat& f : kImageFormats) {
        if (name == f.name) return &f;
    }
    return nullptr;
}
const ImageFormat* imageFormat(gl::GLenum internal) {
    for (const ImageFormat& f : kImageFormats) {
        if (f.internal == internal) return &f;
    }
    return nullptr;
}

// The sum a work group count is written as, once the preprocessor has put the numbers in ("128 / 8 + 1").
double term(const char*& p);
double sum(const char*& p) {
    const auto skip = [&p] {
        while (std::isspace(static_cast<unsigned char>(*p)) != 0) ++p;
    };
    double value = term(p);
    for (skip(); *p == '+' || *p == '-'; skip()) {
        const char op = *p++;
        const double other = term(p);
        value = op == '+' ? value + other : value - other;
    }
    return value;
}
double factor(const char*& p) {
    while (std::isspace(static_cast<unsigned char>(*p)) != 0 || std::isalpha(static_cast<unsigned char>(*p)) != 0) ++p;  // (int(...), 8u)
    if (*p == '-') return -factor(++p);
    if (*p == '(') {
        const double value = sum(++p);
        if (*p == ')') ++p;
        return value;
    }
    char* end = nullptr;
    const double value = std::strtod(p, &end);
    p = end == p && *p != '\0' ? p + 1 : end;
    while (*p == 'u' || *p == 'f' || *p == 'F') ++p;
    return value;
}
double term(const char*& p) {
    double value = factor(p);
    for (;;) {
        while (std::isspace(static_cast<unsigned char>(*p)) != 0) ++p;
        if (*p != '*' && *p != '/') return value;
        const char op = *p++;
        const double other = factor(p);
        value = op == '*' ? value * other : (other != 0.0 ? value / other : 0.0);
    }
}

// The arguments of "const <type> <name> = <type>(a, b, ...);", in `out`. False when the source has no such line.
bool constantOf(const std::string& source, const char* name, double* out, int count) {
    const std::size_t at = source.find(std::string(" ") + name);
    if (at == std::string::npos) return false;
    const std::size_t open = source.find('(', at);
    const std::size_t end = source.find(';', at);
    if (open == std::string::npos || end == std::string::npos || open > end) return false;
    const std::string inside = source.substr(open + 1, end - open - 1);
    const char* p = inside.c_str();
    for (int i = 0; i < count; ++i) {
        out[i] = sum(p);
        while (std::isspace(static_cast<unsigned char>(*p)) != 0) ++p;
        if (*p == ',') ++p;
    }
    return true;
}

// "deferred4_a" -> stage "deferred", number 4.
std::pair<std::string, int> stageOf(const std::string& name) {
    std::size_t letters = 0;
    while (letters < name.size() && std::isalpha(static_cast<unsigned char>(name[letters])) != 0) ++letters;
    return {name.substr(0, letters), std::atoi(name.c_str() + letters)};
}

}  // namespace

bool IrisPipeline::computeAvailable() {
    return gl::DispatchCompute != nullptr && gl::BindImageTexture != nullptr && gl::MemoryBarrier != nullptr && gl::contextMajor * 10 + gl::contextMinor >= 43;
}

void IrisPipeline::setComputes(const std::vector<IrisCompute>& computes) {
    releaseComputes();
    if (!computeAvailable()) {
        if (!computes.empty()) log::line("shaders: '%s' has compute programs, which need OpenGL 4.3: they are not run\n", packName_.c_str());
        return;
    }
    int failed = 0;
    for (const IrisCompute& compute : computes) {
        const gl::GLuint shader = gl::CreateShader(gl::COMPUTE_SHADER);
        const char* text = compute.source.c_str();
        gl::ShaderSource(shader, 1, &text, nullptr);
        gl::CompileShader(shader);
        gl::GLint ok = 0;
        gl::GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
        gl::GLuint program = 0;
        if (ok != 0) {
            program = gl::CreateProgram();
            gl::AttachShader(program, shader);
            gl::LinkProgram(program);
            gl::GetProgramiv(program, gl::LINK_STATUS, &ok);
        }
        if (ok == 0) {
            std::string message(2048, '\0');
            gl::GLsizei length = 0;
            if (program != 0) gl::GetProgramInfoLog(program, 2047, &length, message.data());
            else gl::GetShaderInfoLog(shader, 2047, &length, message.data());
            message.resize(static_cast<std::size_t>(std::max(0, static_cast<int>(length))));
            log::line("shaders: '%s': %s.csh: %s\n", packName_.c_str(), compute.name.c_str(), message.c_str());
            if (program != 0) gl::DeleteProgram(program);
            gl::DeleteShader(shader);
            ++failed;
            continue;
        }
        gl::DeleteShader(shader);

        ComputePass made;
        made.pass.name = compute.base;  // (pack pictures and uniforms go by the pass it belongs to)
        made.pass.program = program;
        scanSource(made.pass, compute.source);
        lookUpUniforms(made.pass);
        const auto [stage, number] = stageOf(compute.name);
        made.stage = stage;
        made.number = number;
        double groups[3] = {1, 1, 1};
        if (constantOf(compute.source, "workGroups ", groups, 3) || constantOf(compute.source, "workGroups=", groups, 3)) {
            for (int i = 0; i < 3; ++i) made.groups[i] = std::clamp(static_cast<int>(groups[i]), 1, 65535);
        } else {
            double render[2] = {1, 1};
            (void)constantOf(compute.source, "workGroupsRender", render, 2);
            made.render = {static_cast<float>(render[0]), static_cast<float>(render[1])};
        }
        gl::GetProgramiv(program, gl::COMPUTE_WORK_GROUP_SIZE, made.localSize);
        computes_.push_back(std::move(made));
    }
    if (!computes.empty()) log::line("shaders: '%s': %zu compute program(s), %d failed\n", packName_.c_str(), computes_.size(), failed);
}

void IrisPipeline::releaseComputes() {
    for (ComputePass& compute : computes_) {
        if (compute.pass.program != 0) gl::DeleteProgram(compute.pass.program);
    }
    computes_.clear();
}

// The compute programs of one stage up to the pass numbered `upTo` that have not run this frame.
void IrisPipeline::runComputes(const char* stage, int upTo) {
    for (ComputePass& compute : computes_) {
        if (compute.stage != stage || compute.number > upTo) continue;
        // (setup is run once for the pack; everything else once a frame)
        const int frame = compute.stage == "setup" ? -2 : frame_.frameCounter;
        if (compute.ranFrame == frame) continue;
        compute.ranFrame = frame;
        int groups[3] = {compute.groups[0], compute.groups[1], compute.groups[2]};
        if (groups[0] == 0) {
            groups[0] = std::max(1, static_cast<int>(std::ceil(static_cast<float>(width_) * compute.render[0] / static_cast<float>(std::max(1, compute.localSize[0])))));
            groups[1] = std::max(1, static_cast<int>(std::ceil(static_cast<float>(height_) * compute.render[1] / static_cast<float>(std::max(1, compute.localSize[1])))));
            groups[2] = 1;
        }
        gl::UseProgram(compute.pass.program);
        current_ = nullptr;
        setUniforms(compute.pass, frame_);
        bindTextures(compute.pass);
        bindImages(compute.pass);
        gl::MemoryBarrier(kAllBarriers);
        gl::DispatchCompute(static_cast<gl::GLuint>(groups[0]), static_cast<gl::GLuint>(groups[1]), static_cast<gl::GLuint>(groups[2]));
        gl::MemoryBarrier(kAllBarriers);
    }
}

void IrisPipeline::bindImages(Pass& pass) {
    if (!computeAvailable()) return;
    gl::GLuint unit = 0;
    const auto bind = [&](const std::string& name, gl::GLuint texture, gl::GLenum internal) {
        if (texture == 0 || imageFormat(internal) == nullptr || unit >= 8) return;
        auto found = pass.uniforms.find(name);
        if (found == pass.uniforms.end()) found = pass.uniforms.emplace(name, IrisUniformValue{gl::GetUniformLocation(pass.program, name.c_str())}).first;
        if (found->second.location < 0) return;
        gl::Uniform1i(found->second.location, static_cast<gl::GLint>(unit));
        gl::BindImageTexture(unit++, texture, 0, gl::TRUE_, 0, kReadWrite, internal);
    };
    static const char* const kColor[] = {"colorimg0", "colorimg1", "colorimg2",  "colorimg3",  "colorimg4",  "colorimg5",  "colorimg6",  "colorimg7",
                                         "colorimg8", "colorimg9", "colorimg10", "colorimg11", "colorimg12", "colorimg13", "colorimg14", "colorimg15"};
    for (int i = 0; i < 16; ++i) bind(kColor[i], colortex_[static_cast<std::size_t>(i)].texture, colortex_[static_cast<std::size_t>(i)].internal);
    for (int i = 0; i < 2; ++i) {
        bind(i == 0 ? "shadowcolorimg0" : "shadowcolorimg1", textureOf(i == 0 ? "shadowcolor0" : "shadowcolor1"),
             shadowColorFormat_[static_cast<std::size_t>(i)].internal);
    }
    for (const Image3d& image : images_) bind(image.name, image.texture, image.internal);
}

// The image.* textures and the storage buffers, made when the pack is loaded and again when a screen-sized one changes size.
void IrisPipeline::ensureComputeResources(int width, int height) {
    if (!computeAvailable()) return;
    std::size_t used = 0;
    for (Image3d& image : images_) {
        const int w = image.relative ? std::max(1, static_cast<int>(static_cast<float>(width) * image.scaleX)) : image.width;
        const int h = image.relative ? std::max(1, static_cast<int>(static_cast<float>(height) * image.scaleY)) : image.height;
        const ImageFormat* format = imageFormat(image.internal);
        used += static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * static_cast<std::size_t>(std::max(1, image.depth)) * static_cast<std::size_t>(format->bytes);
        if (w == image.madeWidth && h == image.madeHeight) continue;
        image.madeWidth = w;
        image.madeHeight = h;
        const gl::GLenum target = image.depth > 0 ? gl::TEXTURE_3D : gl::TEXTURE_2D;
        gl::BindTexture(target, image.texture);
        if (image.depth > 0) {
            gl::TexImage3D(target, 0, static_cast<gl::GLint>(format->internal), w, h, image.depth, 0, format->format, format->type, nullptr);
        } else {
            gl::TexImage2D(target, 0, static_cast<gl::GLint>(format->internal), w, h, 0, format->format, format->type, nullptr);
        }
        const gl::GLint filter = format->integer ? 0x2600 /* NEAREST */ : 0x2601 /* LINEAR */;
        gl::TexParameteri(target, gl::TEXTURE_MIN_FILTER, filter);
        gl::TexParameteri(target, gl::TEXTURE_MAG_FILTER, filter);
        gl::TexParameteri(target, gl::TEXTURE_WRAP_S, 0x812F /* CLAMP_TO_EDGE */);
        gl::TexParameteri(target, gl::TEXTURE_WRAP_T, 0x812F);
        gl::BindTexture(target, 0);
        if (gl::ClearTexImage != nullptr) gl::ClearTexImage(image.texture, 0, format->format, format->type, nullptr);
    }
    if (gl::BindBufferBase == nullptr) return;
    std::size_t bytesUsed = 0;
    for (const auto& [index, spec] : properties_.buffers) {
        if (index < 0 || index >= 16) continue;
        std::size_t size = spec.size;
        if (spec.relative) {
            size *= static_cast<std::size_t>(std::max(1.0f, static_cast<float>(width) * spec.scaleX)) *
                    static_cast<std::size_t>(std::max(1.0f, static_cast<float>(height) * spec.scaleY));
        }
        if (size == 0 || bytesUsed + size > kBufferBudget) continue;
        bytesUsed += size;
        StorageBuffer& buffer = buffers_[static_cast<std::size_t>(index)];
        if (buffer.size != size) {
            if (buffer.name == 0) gl::GenBuffers(1, &buffer.name);
            const std::vector<unsigned char> zero(size, 0);
            gl::BindBuffer(kShaderStorageBuffer, buffer.name);
            gl::BufferData(kShaderStorageBuffer, static_cast<gl::GLsizeiptr>(size), zero.data(), kDynamicCopy);
            gl::BindBuffer(kShaderStorageBuffer, 0);
            buffer.size = size;
        }
        gl::BindBufferBase(kShaderStorageBuffer, static_cast<gl::GLuint>(index), buffer.name);
    }
}

// An image of shaders.properties: false when it cannot be made (no compute, an unknown format, past the memory budget), and the
// caller then gives its sampler a blank texel.
bool IrisPipeline::addImage(const IrisTexture& t) {
    if (!computeAvailable() || t.imageName.empty()) return false;
    const ImageFormat* format = imageFormat(t.imageFormat);
    if (format == nullptr) return false;
    if (!t.imageRelative && (t.imageWidth <= 0 || t.imageHeight <= 0 || t.imageWidth > 16384 || t.imageHeight > 16384 || t.imageDepth > 2048)) return false;
    const std::size_t bytes = t.imageRelative ? static_cast<std::size_t>(width_ > 0 ? width_ : 1920) * static_cast<std::size_t>(height_ > 0 ? height_ : 1080) *
                                                    static_cast<std::size_t>(format->bytes)
                                              : static_cast<std::size_t>(t.imageWidth) * static_cast<std::size_t>(t.imageHeight) *
                                                    static_cast<std::size_t>(std::max(1, t.imageDepth)) * static_cast<std::size_t>(format->bytes);
    if (imageBytes_ + bytes > kImageBudget) {
        log::line("shaders: '%s': image %s (%zu MB) is past the %zu MB kept for images\n", packName_.c_str(), t.imageName.c_str(), bytes >> 20, kImageBudget >> 20);
        return false;
    }
    imageBytes_ += bytes;
    Image3d image;
    image.name = t.imageName;
    image.internal = format->internal;
    image.width = t.imageWidth;
    image.height = t.imageHeight;
    image.depth = t.imageRelative ? 0 : t.imageDepth;
    image.relative = t.imageRelative;
    image.scaleX = t.imageScaleX;
    image.scaleY = t.imageScaleY;
    image.clear = t.imageClear;
    gl::GenTextures(1, &image.texture);
    if (image.depth > 0) volumes_.insert(image.texture);
    customTextures_.push_back(CustomTexture{"", t.sampler, image.texture, 0});
    images_.push_back(std::move(image));
    ensureComputeResources(width_ > 0 ? width_ : 1280, height_ > 0 ? height_ : 720);  // (something to bind before the first frame)
    return true;
}

// The images the pack asks to have emptied at the start of every frame.
void IrisPipeline::clearImages() {
    if (gl::ClearTexImage == nullptr) return;
    for (const Image3d& image : images_) {
        const ImageFormat* format = imageFormat(image.internal);
        if (image.clear && image.madeWidth > 0) gl::ClearTexImage(image.texture, 0, format->format, format->type, nullptr);
    }
}

}  // namespace falcon
