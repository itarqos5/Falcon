#include "falcon/render/post_effect.hpp"

#include "falcon/assets/resource_manager.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <cstdio>

namespace falcon {

namespace {

constexpr gl::GLenum kReadFramebuffer = 0x8CA8, kDrawFramebuffer = 0x8CA9;

// The game writes its shaders for a Vulkan-style compiler: desktop GL 3.3 spells the vertex index differently, and wants loose uniforms here rather than blocks.
std::string forOpenGl(std::string source) {
    const auto replaceAll = [&](const std::string& from, const std::string& to) {
        for (std::size_t at = source.find(from); at != std::string::npos; at = source.find(from, at + to.size())) source.replace(at, from.size(), to);
    };
    replaceAll("gl_VertexIndex", "gl_VertexID");
    replaceAll("#include <minecraft:globals.glsl>", "uniform int MenuBlurRadius;");
    for (std::size_t at = source.find("layout(std140) uniform"); at != std::string::npos; at = source.find("layout(std140) uniform", at)) {
        const std::size_t open = source.find('{', at), close = source.find("};", at);
        if (open == std::string::npos || close == std::string::npos) break;
        std::string members;
        for (std::size_t from = open + 1, end = source.find(';', from); end != std::string::npos && end < close; from = end + 1, end = source.find(';', from)) {
            members += "uniform " + source.substr(from, end - from) + ";\n";
        }
        source.replace(at, close + 2 - at, members);
        at += members.size();
    }
    return source;
}

}  // namespace

PostEffects::~PostEffects() {
    freeTargets();
    if (vertexArray_ != 0) gl::DeleteVertexArrays(1, &vertexArray_);
}

void PostEffects::freeTargets() {
    for (auto& [name, t] : targets_) {
        gl::DeleteFramebuffers(1, &t.framebuffer);
        gl::DeleteTextures(1, &t.texture);
    }
    targets_.clear();
}

const PostEffects::Target& PostEffects::target(const std::string& name) {
    const auto found = targets_.find(name);
    if (found != targets_.end()) return found->second;
    Target t;
    gl::GenTextures(1, &t.texture);
    gl::BindTexture(gl::TEXTURE_2D, t.texture);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), width_, height_, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::GenFramebuffers(1, &t.framebuffer);
    gl::BindFramebuffer(gl::FRAMEBUFFER, t.framebuffer);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, t.texture, 0);
    return targets_.emplace(name, t).first->second;
}

const std::vector<PostEffects::Pass>& PostEffects::chain(const std::string& id) {
    const auto found = chains_.find(id);
    if (found != chains_.end()) return found->second;
    std::vector<Pass>& passes = chains_[id];
    try {
        const ResourceLocation at = ResourceLocation::parse(id);
        const auto text = resources_.readText(ResourceLocation(at.ns, "post_effect/" + at.path + ".json"));
        if (!text) {
            log::line("post effect %s: not found\n", id.c_str());
            return passes;
        }
        const auto shader = [&](const std::string& name, const char* extension) -> std::string {
            const ResourceLocation file = ResourceLocation::parse(name);
            return forOpenGl(resources_.readText(ResourceLocation(file.ns, "shaders/" + file.path + extension)).value_or(std::string()));
        };
        for (const nlohmann::json& p : nlohmann::json::parse(*text).at("passes")) {
            Pass pass;
            const std::string vertex = shader(p.at("vertex_shader").get<std::string>(), ".vsh"), fragment = shader(p.at("fragment_shader").get<std::string>(), ".fsh");
            pass.program = std::make_unique<ShaderProgram>(id.c_str(), vertex.c_str(), fragment.c_str());
            for (const nlohmann::json& in : p.value("inputs", nlohmann::json::array())) {
                if (!in.contains("target")) continue;
                pass.inputs.push_back({in.at("sampler_name").get<std::string>(), in.at("target").get<std::string>(), in.value("bilinear", false)});
            }
            pass.output = p.at("output").get<std::string>();
            for (const auto& [block, members] : p.value("uniforms", nlohmann::json::object()).items()) {
                for (const nlohmann::json& u : members) {
                    const nlohmann::json& v = u.at("value");
                    pass.uniforms.push_back({u.at("name").get<std::string>(), v.is_array() ? v.get<std::vector<float>>() : std::vector<float>{v.get<float>()}});
                }
            }
            passes.push_back(std::move(pass));
        }
    } catch (const std::exception& error) {
        log::line("post effect %s: %s\n", id.c_str(), error.what());
        passes.clear();
    }
    return passes;
}

void PostEffects::apply(const std::vector<std::string>& effects, int width, int height, int menuBlurRadius) {
    if (effects.empty() || width <= 0 || height <= 0) return;
    if (width != width_ || height != height_) {
        freeTargets();
        width_ = width;
        height_ = height;
    }
    if (vertexArray_ == 0) gl::GenVertexArrays(1, &vertexArray_);
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::SCISSOR_TEST);
    gl::Viewport(0, 0, width, height);

    const auto copy = [&](gl::GLuint from, gl::GLuint to) {
        gl::BindFramebuffer(kReadFramebuffer, from);
        gl::BindFramebuffer(kDrawFramebuffer, to);
        gl::BlitFramebuffer(0, 0, width, height, 0, 0, width, height, gl::COLOR_BUFFER_BIT, gl::NEAREST);
    };
    for (const std::string& id : effects) {
        const std::vector<Pass>& passes = chain(id);
        bool wanted = !passes.empty();
        for (const Pass& pass : passes) {  // (entity_outline reads the glow's own picture, which there is none of)
            for (const Input& in : pass.inputs) wanted = wanted && in.target != "minecraft:entity_outline";
        }
        if (!wanted) continue;
        const gl::GLuint main = target("minecraft:main").framebuffer;
        copy(0, main);
        for (const Pass& pass : passes) {
            const gl::GLuint into = target(pass.output).framebuffer;
            pass.program->use();
            int unit = 0;
            for (const Input& in : pass.inputs) {
                const gl::GLuint texture = target(in.target).texture;
                gl::ActiveTexture(gl::TEXTURE0 + static_cast<gl::GLenum>(unit));
                gl::BindTexture(gl::TEXTURE_2D, texture);
                const gl::GLint filter = static_cast<gl::GLint>(in.bilinear ? gl::LINEAR : gl::NEAREST);
                gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, filter);
                gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, filter);
                gl::Uniform1i(pass.program->uniform((in.sampler + "Sampler").c_str()), unit++);
                gl::Uniform2f(pass.program->uniform((in.sampler + "Size").c_str()), static_cast<float>(width), static_cast<float>(height));
            }
            gl::Uniform2f(pass.program->uniform("OutSize"), static_cast<float>(width), static_cast<float>(height));
            gl::Uniform1i(pass.program->uniform("MenuBlurRadius"), menuBlurRadius);
            for (const Uniform& u : pass.uniforms) {
                const gl::GLint at = pass.program->uniform(u.name.c_str());
                if (u.value.size() == 1) gl::Uniform1f(at, u.value[0]);
                else if (u.value.size() == 2) gl::Uniform2f(at, u.value[0], u.value[1]);
                else if (u.value.size() == 3) gl::Uniform3f(at, u.value[0], u.value[1], u.value[2]);
                else if (u.value.size() == 4) gl::Uniform4f(at, u.value[0], u.value[1], u.value[2], u.value[3]);
            }
            gl::BindFramebuffer(gl::FRAMEBUFFER, into);
            gl::BindVertexArray(vertexArray_);
            gl::DrawArrays(gl::TRIANGLES, 0, 3);
        }
        copy(main, 0);
    }
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    gl::BindVertexArray(0);
    gl::Enable(gl::DEPTH_TEST);
}

}  // namespace falcon
