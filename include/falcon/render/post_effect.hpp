#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "falcon/gfx/shader.hpp"

namespace falcon {

class ResourceManager;

// The game's post effects (PostChain): assets/<ns>/post_effect/<name>.json and the shaders it names, run as they are over the finished world. OpenGL only: the other
// backends have no twin of a shader that comes from the assets.
class PostEffects {
public:
    explicit PostEffects(const ResourceManager& resources) : resources_(resources) {}
    ~PostEffects();
    PostEffects(const PostEffects&) = delete;
    PostEffects& operator=(const PostEffects&) = delete;

    // Runs each effect in turn over the window's framebuffer. One that cannot be read or compiled is logged once and skipped.
    void apply(const std::vector<std::string>& effects, int width, int height, int menuBlurRadius);
    // The resource packs changed: read everything again.
    void reload() { chains_.clear(); }

private:
    struct Uniform {
        std::string name;
        std::vector<float> value;
    };
    struct Input {
        std::string sampler, target;
        bool bilinear = false;
    };
    struct Pass {
        std::unique_ptr<ShaderProgram> program;
        std::vector<Input> inputs;
        std::string output;
        std::vector<Uniform> uniforms;
    };
    struct Target {
        unsigned texture = 0, framebuffer = 0;
    };

    [[nodiscard]] const std::vector<Pass>& chain(const std::string& id);
    [[nodiscard]] const Target& target(const std::string& name);
    void freeTargets();

    const ResourceManager& resources_;
    std::map<std::string, std::vector<Pass>> chains_;  // empty: the effect could not be made
    std::map<std::string, Target> targets_;
    unsigned vertexArray_ = 0;
    int width_ = 0, height_ = 0;
};

}  // namespace falcon
