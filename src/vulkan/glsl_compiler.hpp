#pragma once

// Compiles a GLSL 330 vertex/fragment pair to Vulkan SPIR-V while the game runs (shader packs). Plain uniforms in every stage are gathered into one global block at set
// 0, binding 0 (FalconGlobals); samplers are put in set 1 and auto-mapped.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace falcon::vulkan {

struct GlslProgramResult {
    std::vector<std::uint32_t> vertex;
    std::vector<std::uint32_t> fragment;
    std::string log;
};

struct GlslProgramOptions {
    std::map<std::string, std::uint32_t> vertexLocations;    // glBindAttribLocation
    std::map<std::string, std::uint32_t> fragmentLocations;  // glBindFragDataLocation
};

// False (with `error` and `out.log`) when either stage fails to parse, the pair fails to link, or the SPIR-V cannot be generated.
[[nodiscard]] bool compileGlslProgram(const std::string& vertexSource, const std::string& fragmentSource, const GlslProgramOptions& options, GlslProgramResult& out,
                                      std::string& error);

}  // namespace falcon::vulkan
