#include "glsl_compiler.hpp"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>

#include <cstring>
#include <mutex>

namespace falcon::vulkan {

namespace {

constexpr std::uint32_t kOpName = 5;
constexpr std::uint32_t kOpDecorate = 71;
constexpr std::uint32_t kDecLocation = 30;

void ensureGlslang() {
    static std::once_flag once;
    std::call_once(once, [] { glslang::InitializeProcess(); });
}

void configureShader(glslang::TShader& shader) {
    shader.setEnvInput(glslang::EShSourceGlsl, shader.getStage(), glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
    shader.setEnvInputVulkanRulesRelaxed();
    shader.setAutoMapBindings(true);
    shader.setAutoMapLocations(true);
    shader.setGlobalUniformBlockName("FalconGlobals");
    shader.setGlobalUniformSet(0);
    shader.setGlobalUniformBinding(0);
    shader.setResourceSetBinding({"1"});
}

// glBindAttribLocation / glBindFragDataLocation name variables that glslang has already been given locations: change the Location decoration of the named variables.
void applyBoundLocations(std::vector<std::uint32_t>& words, const std::map<std::string, std::uint32_t>& bindings) {
    if (bindings.empty() || words.size() < 5) return;
    std::map<std::uint32_t, std::string> names;
    for (std::size_t at = 5; at < words.size();) {
        const std::uint32_t head = words[at];
        const std::uint32_t op = head & 0xFFFFu;
        const std::size_t length = head >> 16;
        if (length == 0 || at + length > words.size()) break;
        if (op == kOpName && length >= 3) {
            std::string name;
            for (std::size_t i = 0; i < length - 2; ++i) {
                for (int byte = 0; byte < 4; ++byte) {
                    const char ch = static_cast<char>((words[at + 2 + i] >> (8 * byte)) & 0xFF);
                    if (ch == '\0') break;
                    name.push_back(ch);
                }
            }
            names[words[at + 1]] = std::move(name);
        }
        at += length;
    }
    for (std::size_t at = 5; at < words.size();) {
        const std::uint32_t head = words[at];
        const std::uint32_t op = head & 0xFFFFu;
        const std::size_t length = head >> 16;
        if (length == 0 || at + length > words.size()) break;
        if (op == kOpDecorate && length >= 4 && words[at + 2] == kDecLocation) {
            const auto it = names.find(words[at + 1]);
            if (it != names.end()) {
                // glBindFragDataLocation may name the first element of an array output ("name[0]") or the array itself ("name").
                auto bound = bindings.find(it->second);
                if (bound == bindings.end()) {
                    const std::string& name = it->second;
                    if (name.size() > 3 && name.compare(name.size() - 3, 3, "[0]") == 0) bound = bindings.find(name.substr(0, name.size() - 3));
                    else bound = bindings.find(name + "[0]");
                }
                if (bound != bindings.end()) words[at + 3] = bound->second;
            }
        }
        at += length;
    }
}

}  // namespace

bool compileGlslProgram(const std::string& vertexSource, const std::string& fragmentSource, const GlslProgramOptions& options, GlslProgramResult& out, std::string& error) {
    out = GlslProgramResult{};
    error.clear();
    if (vertexSource.empty() || fragmentSource.empty()) {
        error = "a program needs a vertex shader and a fragment shader with source";
        out.log = error;
        return false;
    }
    ensureGlslang();

    glslang::TShader vertex(EShLangVertex);
    glslang::TShader fragment(EShLangFragment);
    const char* vertexStrings[1] = {vertexSource.c_str()};
    const char* fragmentStrings[1] = {fragmentSource.c_str()};
    vertex.setStrings(vertexStrings, 1);
    fragment.setStrings(fragmentStrings, 1);
    configureShader(vertex);
    configureShader(fragment);

    const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    if (!vertex.parse(GetDefaultResources(), 330, false, messages)) {
        error = std::string("vertex: ") + vertex.getInfoLog() + vertex.getInfoDebugLog();
        out.log = error;
        return false;
    }
    if (!fragment.parse(GetDefaultResources(), 330, false, messages)) {
        error = std::string("fragment: ") + fragment.getInfoLog() + fragment.getInfoDebugLog();
        out.log = error;
        return false;
    }

    glslang::TProgram program;
    program.addShader(&vertex);
    program.addShader(&fragment);
    if (!program.link(messages)) {
        error = std::string("link: ") + program.getInfoLog() + program.getInfoDebugLog();
        out.log = error;
        return false;
    }
    if (!program.mapIO()) {
        error = std::string("link: ") + program.getInfoLog() + program.getInfoDebugLog();
        out.log = error;
        return false;
    }

    glslang::SpvOptions spvOptions;
    spv::SpvBuildLogger logger;
    const glslang::TIntermediate* vs = program.getIntermediate(EShLangVertex);
    const glslang::TIntermediate* fs = program.getIntermediate(EShLangFragment);
    if (vs == nullptr || fs == nullptr) {
        error = "the linked program lost one of its stages";
        out.log = error;
        return false;
    }
    glslang::GlslangToSpv(*vs, out.vertex, &logger, &spvOptions);
    glslang::GlslangToSpv(*fs, out.fragment, &logger, &spvOptions);
    out.log = logger.getAllMessages();
    if (out.vertex.empty() || out.fragment.empty()) {
        error = "glslang produced no SPIR-V";
        if (!out.log.empty()) error += ": " + out.log;
        return false;
    }
    applyBoundLocations(out.vertex, options.vertexLocations);
    applyBoundLocations(out.fragment, options.fragmentLocations);
    return true;
}

}  // namespace falcon::vulkan
