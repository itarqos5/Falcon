#pragma once

// Building a shader pack's programs: on OpenGL ES the pack's desktop GLSL is translated first (glslang makes SPIR-V of it, SPIRV-Cross makes
// GLSL ES 3.20 of that), a linked program is kept on disk as the driver's own binary, and the programs of a pack are handed to the driver all
// at once so one that compiles on several threads can.

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace falcon::shader_build {

// Where linked programs are kept. Empty (the default): nothing is kept.
void setCacheDirectory(const std::filesystem::path& directory);
[[nodiscard]] const std::filesystem::path& cacheDirectory();

// A renderer that compiles sources itself (Vulkan) gives the part of it that needs no context, so prewarm() can run it on several threads.
// With one set, a uniform's initial value is set after linking, as on OpenGL ES.
using Precompile = void (*)(const std::string& vertex, const std::string& fragment);
void setPrecompiler(Precompile precompile);

// The source with "uniform float x = 1.0;" declarations left without their value.
[[nodiscard]] std::string withoutDefaults(std::string source);

// Starts building every (vertex, fragment) pair; program() collects them. Calling it is optional.
void prewarm(const std::vector<std::pair<std::string, std::string>>& sources);

// The linked program of a pair of GLSL sources, or 0 with `error` saying which stage failed and why.
[[nodiscard]] unsigned program(const std::string& vertex, const std::string& fragment, std::string& error);

// Drops what prewarm() started and nothing asked for.
void finish();

// A linked pair of desktop GLSL stages as GLSL ES 3.20. False with `error` when the front end refuses them.
[[nodiscard]] bool translateToEs(const std::string& vertex, const std::string& fragment, std::string& esVertex, std::string& esFragment, std::string& error);

}  // namespace falcon::shader_build
