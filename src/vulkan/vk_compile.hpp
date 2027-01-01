#pragma once

// A shader pack's GLSL made into Vulkan SPIR-V while the game runs (the game's own shaders are the twins built ahead of time, spirv_data.cpp).

#include <cstdint>
#include <string>
#include <vector>

namespace falcon::vulkan {

struct CompiledPair {
    std::vector<std::uint32_t> vertex;
    std::vector<std::uint32_t> fragment;
};

// Each stage's plain uniforms end up in a block of its own (set 0: binding 0 the vertex shader's, binding 1 the fragment shader's), the
// samplers of both in set 1 under one numbering by name, and the varyings at locations that agree by name. Safe to call from several
// threads; a pair is compiled once and kept (on disk too, when shader_build has a cache folder).
[[nodiscard]] bool compilePair(const std::string& vertex, const std::string& fragment, CompiledPair& out, std::string& error);

}  // namespace falcon::vulkan
