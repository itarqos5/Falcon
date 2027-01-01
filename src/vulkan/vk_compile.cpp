#include "vk_compile.hpp"

#include "falcon/gfx/shader_build.hpp"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"  // (glslang's own headers)
#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#pragma GCC diagnostic pop

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>

namespace falcon::vulkan {
namespace {

namespace fs = std::filesystem;
using Words = std::vector<std::uint32_t>;

// SPIR-V: the instructions and numbers the joining reads.
enum : std::uint32_t {
    OpName = 5, OpTypeInt = 21, OpTypeVector = 23, OpTypeMatrix = 24, OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeStruct = 30,
    OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpAccessChain = 65,
    OpDecorate = 71, OpMemberDecorate = 72,
};
enum : std::uint32_t { DecBuiltIn = 11, DecLocation = 30, DecBinding = 33, DecDescriptorSet = 34 };
enum : std::uint32_t { ScUniformConstant = 0, ScInput = 1, ScOutput = 3, ScStorageBuffer = 12 };

struct Variable {
    std::uint32_t id = 0;
    std::uint32_t storage = 0;
    std::string name;
    bool sampler = false;
    bool storage_image = false;  // an image the shader reads and writes itself
    bool builtin = false;
    bool used = false;
    std::uint32_t locations = 1;  // how many a varying takes
    std::uint32_t location = 0;   // as glslang gave it
};

std::vector<Variable> variablesOf(const Words& words) {
    std::map<std::uint32_t, std::string> names;
    std::map<std::uint32_t, std::uint32_t> constants, locations;
    std::set<std::uint32_t> builtins, referenced;
    struct Type {
        std::uint32_t op = 0, a = 0, b = 0;
        std::vector<std::uint32_t> members = {};
    };
    std::map<std::uint32_t, Type> types;
    std::vector<Variable> out;
    std::vector<std::uint32_t> typeOfVariable;
    bool inFunctions = false;
    for (std::size_t at = 5; at < words.size();) {
        const std::uint32_t op = words[at] & 0xFFFFu, length = words[at] >> 16;
        if (length == 0 || at + length > words.size()) break;
        const std::uint32_t* w = words.data() + at;
        switch (op) {
            case OpName: names[w[1]] = reinterpret_cast<const char*>(w + 2); break;
            case OpDecorate:
                if (w[2] == DecBuiltIn) builtins.insert(w[1]);
                else if (w[2] == DecLocation) locations[w[1]] = w[3];
                break;
            case OpMemberDecorate:
                if (w[3] == DecBuiltIn) builtins.insert(w[1]);
                break;
            case OpTypeInt: types[w[1]] = {op, 0, 0}; break;
            case OpTypeStruct: types[w[1]] = {op, 0, 0, std::vector<std::uint32_t>(w + 2, w + length)}; break;
            case OpTypeSampledImage: types[w[1]] = {op, 0, 0}; break;
            case OpTypeImage: types[w[1]] = {op, w[7], 0}; break;  // (a: 2 for a storage image)
            case OpTypeVector: case OpTypeMatrix: case OpTypeArray: types[w[1]] = {op, w[2], w[3]}; break;
            case OpTypePointer: types[w[1]] = {op, w[3], 0}; break;
            case OpConstant: constants[w[2]] = w[3]; break;
            case OpFunction: inFunctions = true; break;
            case OpVariable:
                if (!inFunctions) {
                    out.emplace_back().id = w[2];
                    out.back().storage = w[3];
                    typeOfVariable.push_back(w[1]);
                }
                break;
            case OpLoad: case OpAccessChain: referenced.insert(w[3]); break;
            case OpFunctionCall:
                for (std::uint32_t i = 4; i < length; ++i) referenced.insert(w[i]);
                break;
            default: break;
        }
        at += length;
    }
    // How many locations a varying of a type takes: a matrix one per column, an array and a struct all of their parts'.
    const auto taken = [&](auto&& self, std::uint32_t id) -> std::uint32_t {
        const Type& t = types[id];
        if (t.op == OpTypeMatrix) return t.b;
        if (t.op == OpTypeArray) return std::max(1u, constants[t.b]) * self(self, t.a);
        if (t.op != OpTypeStruct) return 1;
        std::uint32_t sum = 0;
        for (const std::uint32_t member : t.members) sum += self(self, member);
        return sum;
    };
    for (std::size_t i = 0; i < out.size(); ++i) {
        Variable& v = out[i];
        std::uint32_t type = types[typeOfVariable[i]].a;
        v.locations = taken(taken, type);
        while (types[type].op == OpTypeArray) type = types[type].a;
        v.sampler = types[type].op == OpTypeSampledImage;
        v.storage_image = types[type].op == OpTypeImage && types[type].a == 2;
        v.name = names[v.id];
        v.builtin = builtins.contains(v.id) || builtins.contains(type) || v.name.rfind("gl_", 0) == 0;
        v.used = referenced.contains(v.id);
        v.location = locations[v.id];
    }
    return out;
}

struct Places {
    std::map<std::uint32_t, std::uint32_t> locations;  // by variable
    std::map<std::uint32_t, std::uint32_t> samplers;   // by variable: the binding in set 1
};

// The module with those variables' places replaced.
Words placed(const Words& words, const Places& places) {
    Words added;
    const auto decorate = [&](std::uint32_t id, std::uint32_t what, std::uint32_t value) {
        added.insert(added.end(), {(4u << 16) | OpDecorate, id, what, value});
    };
    for (const auto& [id, location] : places.locations) decorate(id, DecLocation, location);
    for (const auto& [id, binding] : places.samplers) {
        decorate(id, DecDescriptorSet, 1);
        decorate(id, DecBinding, binding);
    }
    Words out(words.begin(), words.begin() + 5);
    out.reserve(words.size() + added.size());
    bool put = false;
    for (std::size_t at = 5; at < words.size();) {
        const std::uint32_t op = words[at] & 0xFFFFu, length = words[at] >> 16;
        if (length == 0 || at + length > words.size()) break;
        bool drop = false;
        if (op == OpDecorate) {
            const std::uint32_t id = words[at + 1], what = words[at + 2];
            drop = (what == DecLocation && places.locations.contains(id)) || ((what == DecBinding || what == DecDescriptorSet) && places.samplers.contains(id));
        }
        // (annotations sit together, before the first type: ours go at their head)
        if (!put && (op == OpDecorate || op == OpMemberDecorate)) {
            out.insert(out.end(), added.begin(), added.end());
            put = true;
        }
        if (!drop) out.insert(out.end(), words.begin() + static_cast<std::ptrdiff_t>(at), words.begin() + static_cast<std::ptrdiff_t>(at + length));
        at += length;
    }
    return out;
}

bool join(CompiledPair& pair, std::string& error) {
    const std::vector<Variable> vertex = variablesOf(pair.vertex), fragment = variablesOf(pair.fragment);
    Places vs, fsPlaces;
    std::map<std::string, std::uint32_t> varyings, samplers;
    std::uint32_t nextVarying = 0, freeAttribute = 8;
    for (const Variable& v : vertex) {
        if (v.storage == ScOutput && !v.builtin) {
            varyings[v.name] = nextVarying;
            vs.locations[v.id] = nextVarying;
            nextVarying += v.locations;
        } else if (v.storage == ScInput && !v.builtin && v.name.rfind("falcon", 0) != 0 && v.name.rfind("at_", 0) != 0) {
            vs.locations[v.id] = freeAttribute++;  // (a pack's own attribute, where nothing is bound: it reads zero, as on OpenGL)
        }
    }
    for (const Variable& v : fragment) {
        if (v.storage != ScInput || v.builtin) continue;
        const auto it = varyings.find(v.name);
        if (it != varyings.end()) {
            fsPlaces.locations[v.id] = it->second;
        } else {
            fsPlaces.locations[v.id] = nextVarying;  // (nothing writes it)
            nextVarying += v.locations;
        }
    }
    if (nextVarying > 32) {
        error = "more varyings than Vulkan is sure to take";
        return false;
    }
    for (const auto* stage : {&vertex, &fragment}) {
        Places& places = stage == &vertex ? vs : fsPlaces;
        for (const Variable& v : *stage) {
            if (v.storage == ScUniformConstant && v.storage_image && v.used) {
                error = "it writes an image of its own ('" + v.name + "'), which the Vulkan renderer does not do";
                return false;
            }
            if (v.storage == ScStorageBuffer && v.used) {
                error = "it keeps data in a buffer of its own (an SSBO), which the Vulkan renderer does not do";
                return false;
            }
            if (v.storage != ScUniformConstant || !v.sampler) continue;
            if (!v.used) {
                places.samplers[v.id] = 0;  // (never read: it needs a number, not a texture)
                continue;
            }
            const auto [it, fresh] = samplers.try_emplace(v.name, static_cast<std::uint32_t>(samplers.size()));
            places.samplers[v.id] = it->second;
        }
    }
    pair.vertex = placed(pair.vertex, vs);
    pair.fragment = placed(pair.fragment, fsPlaces);
    return true;
}

bool compileStage(EShLanguage language, const std::string& source, const char* what, Words& out, std::string& error, int version) {
    glslang::TShader shader(language);
    glslang::TProgram program;
    std::string text = source;
    if (const std::size_t at = text.find("#version 330"); at != std::string::npos) text.replace(at + 9, 3, std::to_string(version));
    const char* pointer = text.c_str();
    shader.setStrings(&pointer, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    shader.setEnvInputVulkanRulesRelaxed();
    shader.setGlobalUniformBlockName(language == EShLangVertex ? "FalconVertexGlobals" : "FalconFragmentGlobals");
    shader.setGlobalUniformSet(0);
    shader.setGlobalUniformBinding(language == EShLangVertex ? 0 : 1);
    shader.setAutoMapBindings(true);
    shader.setAutoMapLocations(true);
    const EShMessages messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader.parse(GetDefaultResources(), version, false, messages)) {
        error = std::string(what) + ": " + shader.getInfoLog();
        if (const char* folder = std::getenv("FALCON_SHADER_DUMP")) std::ofstream(fs::path(folder) / (std::string("failed-") + what + ".glsl"), std::ios::binary) << text;
        return false;
    }
    program.addShader(&shader);
    if (!program.link(messages) || !program.mapIO()) {
        error = std::string(what) + ": link: " + program.getInfoLog();
        return false;
    }
    glslang::GlslangToSpv(*program.getIntermediate(language), out);
    return !out.empty();
}

std::uint64_t hashOf(const std::string& vertex, const std::string& fragment) {
    std::uint64_t h = 14695981039346656037ull;  // FNV-1a
    for (const std::string* text : {&vertex, &fragment}) {
        for (const char c : *text) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        h = (h ^ 0xFF) * 1099511628211ull;
    }
    return h;
}

constexpr std::uint32_t kFileVersion = 7;  // (raised when what is made of the same source changes)

fs::path fileOf(std::uint64_t key) {
    const fs::path folder = shader_build::cacheDirectory();
    if (folder.empty()) return {};
    char name[40];
    std::snprintf(name, sizeof name, "vk%u-%016llx.spv", static_cast<unsigned>(kFileVersion), static_cast<unsigned long long>(key));
    return folder / name;
}

bool load(const fs::path& file, CompiledPair& out) {
    std::ifstream in(file, std::ios::binary);
    if (file.empty() || !in) return false;
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 8 || bytes.size() % 4 != 0) return false;
    std::uint32_t first = 0;
    std::memcpy(&first, bytes.data(), 4);
    const std::size_t words = bytes.size() / 4 - 1;
    if (first == 0 || first >= words) return false;
    out.vertex.resize(first);
    out.fragment.resize(words - first);
    std::memcpy(out.vertex.data(), bytes.data() + 4, out.vertex.size() * 4);
    std::memcpy(out.fragment.data(), bytes.data() + 4 + out.vertex.size() * 4, out.fragment.size() * 4);
    return out.vertex[0] == 0x07230203 && out.fragment[0] == 0x07230203;
}

void store(const fs::path& file, const CompiledPair& pair) {
    if (file.empty()) return;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    const std::uint32_t first = static_cast<std::uint32_t>(pair.vertex.size());
    out.write(reinterpret_cast<const char*>(&first), 4);
    out.write(reinterpret_cast<const char*>(pair.vertex.data()), static_cast<std::streamsize>(pair.vertex.size() * 4));
    out.write(reinterpret_cast<const char*>(pair.fragment.data()), static_cast<std::streamsize>(pair.fragment.size() * 4));
}

// What desktop OpenGL takes and Vulkan GLSL does not: "sampler" as a name (a type of its own there, and packs call their parameters
// that), and precision qualifiers that differ between overloads (they mean nothing on a desktop card, so they go).
std::string forVulkan(std::string source) {
    for (const char* word : {"highp ", "mediump ", "lowp "}) {
        const std::size_t length = std::strlen(word);
        for (std::size_t at = source.find(word); at != std::string::npos; at = source.find(word, at + 1)) {
            const bool whole = at == 0 || (std::isalnum(static_cast<unsigned char>(source[at - 1])) == 0 && source[at - 1] != '_');
            if (whole && !(at >= 10 && source.compare(at - 10, 10, "precision ") == 0)) source.replace(at, length, length, ' ');
        }
    }
    std::string defines = "#define sampler falconSamplerName\n";
    // A pack's own version of a function later GLSL has built in (fma, tanh, round...): desktop OpenGL takes it, Vulkan's front end
    // will not have two precisions of one name, so the pack's gets another.
    for (const char* name : {"fma", "tanh", "sinh", "cosh", "asinh", "acosh", "atanh", "round", "roundEven", "trunc", "isnan", "isinf", "inverse", "determinant",
                             "transpose", "outerProduct", "modf", "bitCount", "findLSB", "findMSB", "bitfieldReverse", "packHalf2x16", "unpackHalf2x16",
                             "packUnorm2x16", "unpackUnorm2x16", "packUnorm4x8", "unpackUnorm4x8", "packSnorm2x16", "unpackSnorm2x16"}) {
        bool declared = false;
        for (const char* type : {"float ", "vec2 ", "vec3 ", "vec4 ", "int ", "uint ", "ivec2 ", "uvec2 ", "mat2 ", "mat3 ", "mat4 ", "bool "}) {
            declared = declared || source.find(std::string(type) + name + "(") != std::string::npos;
        }
        if (declared) defines += std::string("#define ") + name + " falcon_" + name + "\n";
    }
    if (const std::size_t line = source.find('\n'); line != std::string::npos) source.insert(line + 1, defines);
    return source;
}

}  // namespace

bool compilePair(const std::string& vertex, const std::string& fragment, CompiledPair& out, std::string& error) {
    static std::mutex mutex;
    static std::map<std::uint64_t, CompiledPair> made;
    const std::uint64_t key = hashOf(vertex, fragment);
    {
        const std::lock_guard<std::mutex> lock(mutex);
        if (const auto it = made.find(key); it != made.end()) {
            out = it->second;
            return true;
        }
    }
    const fs::path file = fileOf(key);
    if (!load(file, out)) {
        static std::once_flag once;
        std::call_once(once, [] { glslang::InitializeProcess(); });
        // OpenGL's depth runs -1..1, Vulkan's 0..1: the pack's main() is renamed and wrapped, as the twins do it. The LOD programs rename
        // main() themselves, with a macro they end with "#undef main": only what stands after that is the program's own.
        std::string wrapped = vertex;
        const std::size_t undone = wrapped.rfind("#undef main");
        for (std::size_t at = wrapped.find("void main", undone == std::string::npos ? 0 : undone); at != std::string::npos; at = wrapped.find("void main", at + 1)) {
            wrapped.replace(at + 5, 4, "falconPackMain");
        }
        wrapped += "\nvoid main() {\n    falconPackMain();\n    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n}\n";
        const auto stage = [&](EShLanguage language, const std::string& source, const char* what, Words& words) {
            if (compileStage(language, source, what, words, error, 330)) return true;
            if (error.find("arrays of arrays") == std::string::npos) return false;
            error.clear();
            return compileStage(language, source, what, words, error, 430);
        };
        const std::string plainVertex = forVulkan(shader_build::withoutDefaults(wrapped)), plainFragment = forVulkan(shader_build::withoutDefaults(fragment));
        if (!stage(EShLangVertex, plainVertex, "vertex", out.vertex) || !stage(EShLangFragment, plainFragment, "fragment", out.fragment)) return false;
        if (!join(out, error)) return false;
        store(file, out);
    }
    const std::lock_guard<std::mutex> lock(mutex);
    made[key] = out;
    return true;
}

}  // namespace falcon::vulkan
