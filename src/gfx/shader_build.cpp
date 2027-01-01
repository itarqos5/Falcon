#include "falcon/gfx/shader_build.hpp"

#include "falcon/gfx/gl.hpp"
#include "falcon/util/log.hpp"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"  // (glslang's own headers)
#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#pragma GCC diagnostic pop
#include <spirv_glsl.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace falcon::shader_build {
namespace {

namespace fs = std::filesystem;

fs::path gCache;
Precompile gPrecompile = nullptr;

struct Pending {
    gl::GLuint program = 0;
    gl::GLuint vertex = 0;
    gl::GLuint fragment = 0;
    bool fromCache = false;
    std::string error;  // (the translation's, when it failed)
};
std::map<std::uint64_t, Pending> gPending;

std::uint64_t hashOf(std::uint64_t h, const char* text) {  // FNV-1a
    for (; text != nullptr && *text != '\0'; ++text) {
        h ^= static_cast<unsigned char>(*text);
        h *= 1099511628211ull;
    }
    h ^= 0xFF;  // (so "ab" + "c" and "a" + "bc" differ)
    return h * 1099511628211ull;
}

// A driver's binary is only good for the driver that made it: its name and version are part of the key.
std::uint64_t keyOf(const std::string& vertex, const std::string& fragment) {
    std::uint64_t h = 14695981039346656037ull;
    for (const gl::GLenum what : {gl::VENDOR, gl::RENDERER, gl::VERSION}) h = hashOf(h, reinterpret_cast<const char*>(gl::GetString(what)));
    h = hashOf(h, vertex.c_str());
    return hashOf(h, fragment.c_str());
}

bool binariesUsable() { return !gCache.empty() && gl::GetProgramBinary != nullptr && gl::ProgramBinary != nullptr && gl::ProgramParameteri != nullptr; }

fs::path fileOf(std::uint64_t key) {
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.bin", static_cast<unsigned long long>(key));
    return gCache / name;
}

gl::GLuint loadBinary(std::uint64_t key) {
    if (!binariesUsable()) return 0;
    std::ifstream in(fileOf(key), std::ios::binary);
    if (!in) return 0;
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() <= 4) return 0;
    std::uint32_t format = 0;
    std::memcpy(&format, bytes.data(), 4);
    const gl::GLuint program = gl::CreateProgram();
    gl::ProgramBinary(program, format, bytes.data() + 4, static_cast<gl::GLsizei>(bytes.size() - 4));
    gl::GLint linked = 0;
    gl::GetProgramiv(program, gl::LINK_STATUS, &linked);
    if (linked != 0) return program;
    gl::DeleteProgram(program);  // (a driver that has changed under the same name refuses it: built again and written over)
    return 0;
}

void storeBinary(std::uint64_t key, gl::GLuint program) {
    if (!binariesUsable()) return;
    gl::GLint length = 0;
    gl::GetProgramiv(program, gl::PROGRAM_BINARY_LENGTH, &length);
    if (length <= 0) return;
    std::vector<char> bytes(static_cast<std::size_t>(length) + 4);
    gl::GLsizei written = 0;
    gl::GLenum format = 0;
    gl::GetProgramBinary(program, length, &written, &format, bytes.data() + 4);
    if (written <= 0) return;
    const std::uint32_t head = format;
    std::memcpy(bytes.data(), &head, 4);
    std::error_code ec;
    fs::create_directories(gCache, ec);
    std::ofstream out(fileOf(key), std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(written) + 4);
}

std::string strippedDefaults(std::string source) {
    for (std::size_t at = source.find("\nuniform "); at != std::string::npos; at = source.find("\nuniform ", at + 1)) {
        const std::size_t end = source.find_first_of("\n{", at + 1);
        const std::size_t equals = source.find(" = ", at);
        const std::size_t semicolon = source.find(';', at);
        if (equals < end && semicolon < end) source.erase(equals, semicolon - equals);
    }
    return source;
}

// The values the desktop source gives its uniforms. A linked program keeps none set by glUniform, a cached one included, so this runs on every one.
void applyDefaults(gl::GLuint program, const std::string& source) {
    for (std::size_t at = source.find("uniform "); at != std::string::npos; at = source.find("uniform ", at + 8)) {
        const std::size_t before = source.find_last_not_of(" \t", at == 0 ? 0 : at - 1);
        if (at != 0 && before != std::string::npos && source[before] != '\n' && source[before] != ';') continue;  // (in a comment, say)
        const std::size_t semicolon = source.find(';', at), equals = source.find('=', at);
        if (semicolon == std::string::npos || equals >= semicolon || source.find_first_of("\n{", at) < equals) continue;
        std::istringstream declared(source.substr(at + 8, equals - at - 8));
        std::vector<std::string> words;
        for (std::string w; declared >> w;) words.push_back(w);
        if (words.size() < 2) continue;
        const std::string& type = words[words.size() - 2];
        std::string value = source.substr(equals + 1, semicolon - equals - 1);
        if (const std::size_t open = value.find('('); open != std::string::npos) value = value.substr(open + 1, value.rfind(')') - open - 1);
        float v[4] = {0, 0, 0, 0};
        int count = 0;
        std::istringstream parts(value);
        for (std::string part; count < 4 && std::getline(parts, part, ',');) {
            v[count++] = part.find("true") != std::string::npos ? 1.0f : static_cast<float>(std::atof(part.c_str()));
        }
        for (int i = count; count == 1 && i < 4; ++i) v[i] = v[0];  // (vec3(0.5))
        const gl::GLint location = gl::GetUniformLocation(program, words.back().c_str());
        if (location < 0 || count == 0) continue;
        gl::UseProgram(program);
        if (type == "float") gl::Uniform1f(location, v[0]);
        else if (type == "int" || type == "bool") gl::Uniform1i(location, static_cast<gl::GLint>(v[0]));
        else if (type == "vec2") gl::Uniform2f(location, v[0], v[1]);
        else if (type == "vec3") gl::Uniform3f(location, v[0], v[1], v[2]);
        else if (type == "vec4") gl::Uniform4f(location, v[0], v[1], v[2], v[3]);
    }
}

// rethinking-voxels' shadow fragment shader reads "sunVec", which its geometry shader writes: geometry shaders are not run, desktop GL
// links it all the same and ES does not. Such an input becomes a plain variable.
void unwrittenInputs(const std::string& vertex, std::string& fragment) {
    for (std::size_t at = 0; at < fragment.size();) {
        std::size_t end = fragment.find('\n', at);
        if (end == std::string::npos) end = fragment.size();
        std::string line = fragment.substr(at, end - at);
        const bool flat = line.rfind("flat in ", 0) == 0;
        if ((flat || line.rfind("in ", 0) == 0) && line.back() == ';') {
            const std::size_t name = line.rfind(' ') + 1;
            const std::string declared = line.substr(name, line.find_first_of("[;", name) - name);
            bool written = false;
            for (std::size_t found = vertex.find(" " + declared); found != std::string::npos && !written; found = vertex.find(" " + declared, found + 1)) {
                const std::size_t after = found + 1 + declared.size(), start = vertex.rfind('\n', found) + 1;
                written = (vertex[after] == ';' || vertex[after] == '[') && (vertex.compare(start, 4, "out ") == 0 || vertex.compare(start, 9, "flat out ") == 0);
            }
            if (!written) {
                line.erase(0, flat ? 8 : 3);
                fragment.replace(at, end - at, line);
                end = at + line.size();
            }
        }
        at = end + 1;
    }
}

std::string essl(const std::vector<unsigned int>& spirv, EShLanguage language) {
    spirv_cross::CompilerGLSL compiler(spirv);
    spirv_cross::CompilerGLSL::Options options = compiler.get_common_options();
    options.version = 320;
    options.es = true;
    options.fragment.default_float_precision = spirv_cross::CompilerGLSL::Options::Highp;
    options.fragment.default_int_precision = spirv_cross::CompilerGLSL::Options::Highp;
    compiler.set_common_options(options);
    // A uniform a stage declares and never reads is left out: ES refuses a program whose stages disagree about one (a pack's vertex shader
    // declares shadowtex0 as a plain sampler, its fragment shader as a shadow sampler). The varyings all stay, read or not.
    auto used = compiler.get_active_interface_variables();
    const spirv_cross::ShaderResources all = compiler.get_shader_resources();
    // (A fragment input that is never read goes too: rethinking-voxels declares one its vertex shader does not write, which ES
    // and glslang's linker both refuse only when it is kept.)
    for (const auto& r : language == EShLangVertex ? all.stage_inputs : all.stage_outputs) used.insert(r.id);
    if (language == EShLangVertex) {
        for (const auto& r : all.stage_outputs) used.insert(r.id);
    }
    const spirv_cross::ShaderResources resources = compiler.get_shader_resources(used);
    compiler.set_enabled_interface_variables(std::move(used));
    // The numbers glslang gave out are dropped where GL goes by name: uniforms are looked up and samplers pointed at their units by the
    // pipeline, and the two stages' varyings meet by name. Vertex inputs and fragment outputs keep the places the source gave them.
    for (const auto& r : resources.gl_plain_uniforms) {
        compiler.unset_decoration(r.id, spv::DecorationLocation);
        compiler.unset_decoration(r.id, spv::DecorationBinding);
    }
    for (const auto& r : resources.sampled_images) {
        compiler.unset_decoration(r.id, spv::DecorationLocation);
        compiler.unset_decoration(r.id, spv::DecorationBinding);
    }
    for (const auto& r : language == EShLangVertex ? resources.stage_outputs : resources.stage_inputs) compiler.unset_decoration(r.id, spv::DecorationLocation);
    // A pack's own attribute with no place of its own (MakeUp's "in int blockEntityId") is given 0 by glslang, on top of the position. The
    // pipeline's are "falcon..." and "at_..."; anything else moves past them, where nothing is bound and it reads zero, as on desktop.
    if (language == EShLangVertex) {
        std::uint32_t free = 8;
        for (const auto& r : resources.stage_inputs) {
            const std::string name = compiler.get_name(r.id);
            if (name.rfind("falcon", 0) != 0 && name.rfind("at_", 0) != 0) compiler.set_decoration(r.id, spv::DecorationLocation, free++);
        }
    }
    return strippedDefaults(compiler.compile());
}

void startGlslang() {
    static std::once_flag once;
    std::call_once(once, [] { glslang::InitializeProcess(); });
}

gl::GLuint stage(gl::GLenum type, const std::string& source) {
    const gl::GLuint shader = gl::CreateShader(type);
    const char* text = source.c_str();
    gl::ShaderSource(shader, 1, &text, nullptr);
    gl::CompileShader(shader);
    return shader;
}

// Compile and link, asked for and not waited on.
Pending submit(const std::string& vertex, const std::string& fragment) {
    Pending p;
    p.vertex = stage(gl::VERTEX_SHADER, vertex);
    p.fragment = stage(gl::FRAGMENT_SHADER, fragment);
    p.program = gl::CreateProgram();
    gl::AttachShader(p.program, p.vertex);
    gl::AttachShader(p.program, p.fragment);
    if (binariesUsable()) gl::ProgramParameteri(p.program, gl::PROGRAM_BINARY_RETRIEVABLE_HINT, 1);
    gl::LinkProgram(p.program);
    return p;
}

void drop(Pending& p) {
    if (p.vertex != 0) gl::DeleteShader(p.vertex);
    if (p.fragment != 0) gl::DeleteShader(p.fragment);
    if (p.program != 0) gl::DeleteProgram(p.program);
    p = {};
}

std::string shaderLog(gl::GLuint shader) {
    gl::GLint ok = 0, length = 0;
    gl::GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
    if (ok != 0) return {};
    gl::GetShaderiv(shader, gl::INFO_LOG_LENGTH, &length);
    std::string log(static_cast<std::size_t>(std::max(1, length)), '\0');
    gl::GetShaderInfoLog(shader, length, nullptr, log.data());
    return log;
}

}  // namespace

void setCacheDirectory(const fs::path& directory) { gCache = directory; }
const fs::path& cacheDirectory() { return gCache; }
void setPrecompiler(Precompile precompile) { gPrecompile = precompile; }

// Neither GLSL ES nor Vulkan takes "uniform float x = 1.0;": the value is left out and set on the linked program (applyDefaults).
std::string withoutDefaults(std::string source) { return strippedDefaults(std::move(source)); }

bool translateToEs(const std::string& vertex, const std::string& fragment, std::string& esVertex, std::string& esFragment, std::string& error) {
    startGlslang();
    const EShMessages messages = EShMsgSpvRules;
    // Each stage is its own program: what joins them is decided by name, by the driver, as it is for the desktop source.
    const auto one = [&](EShLanguage language, const std::string& source, const char* what, std::string& out, int version) {
        glslang::TShader shader(language);
        glslang::TProgram program;
        std::string text = source;
        if (const std::size_t at = text.find("#version 330"); at != std::string::npos && version != 330) text.replace(at + 9, 3, std::to_string(version));
        const char* pointer = text.c_str();
        shader.setStrings(&pointer, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientOpenGL, 100);
        shader.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        shader.setAutoMapBindings(true);
        shader.setAutoMapLocations(true);
        if (!shader.parse(GetDefaultResources(), version, false, messages)) {
            error = std::string(what) + ": " + shader.getInfoLog();
            if (const std::size_t at = error.find("ERROR: 0:"); at != std::string::npos) {  // (with the line it is about: the source is made here and nobody else has it)
                int line = std::atoi(error.c_str() + at + 9);
                std::size_t from = 0;
                while (line > 1 && from != std::string::npos) {
                    from = text.find('\n', from);
                    if (from != std::string::npos) ++from;
                    --line;
                }
                if (from != std::string::npos) error = std::string(what) + ": \"" + text.substr(from, text.find('\n', from) - from) + "\" " + error.substr(at);
            }
            return false;
        }
        program.addShader(&shader);
        if (!program.link(messages) || !program.mapIO()) {
            error = std::string(what) + ": link: " + program.getInfoLog();
            return false;
        }
        try {
            std::vector<unsigned int> spirv;
            glslang::GlslangToSpv(*program.getIntermediate(language), spirv);
            out = essl(spirv, language);
        } catch (const std::exception& e) {
            error = std::string(what) + ": translation: " + e.what();
            return false;
        }
        return true;
    };
    // Desktop drivers take "float gaussKernel[2][2]" in a 330 shader (Kappa has one); glslang wants 430 for it, which is only asked
    // for then, as a pack may use one of 430's new words as a name.
    const auto stageOf = [&](EShLanguage language, const std::string& source, const char* what, std::string& out) {
        if (one(language, source, what, out, 330)) return true;
        if (error.find("arrays of arrays") == std::string::npos) return false;
        error.clear();
        return one(language, source, what, out, 430);
    };
    if (!stageOf(EShLangVertex, vertex, "vertex", esVertex) || !stageOf(EShLangFragment, fragment, "fragment", esFragment)) return false;
    unwrittenInputs(esVertex, esFragment);
    return true;
}

void prewarm(const std::vector<std::pair<std::string, std::string>>& sources) {
    struct Job {
        std::uint64_t key = 0;
        const std::string* vertex = nullptr;
        const std::string* fragment = nullptr;
        std::string esVertex, esFragment, error;
    };
    std::vector<Job> jobs;
    for (const auto& [vertex, fragment] : sources) {
        const std::uint64_t key = keyOf(vertex, fragment);
        if (gPending.contains(key)) continue;
        if (const gl::GLuint cached = loadBinary(key)) {
            gPending[key] = Pending{cached, 0, 0, true, {}};
            continue;
        }
        gPending[key] = {};
        Job job;
        job.key = key;
        job.vertex = &vertex;
        job.fragment = &fragment;
        jobs.push_back(std::move(job));
    }
    if ((gl::glesMode() || gPrecompile != nullptr) && !jobs.empty()) {  // (no GL in here: the translations can run side by side)
        std::atomic<std::size_t> next{0};
        const auto work = [&] {
            for (std::size_t i = next++; i < jobs.size(); i = next++) {
                Job& job = jobs[i];
                if (gPrecompile != nullptr) {
                    gPrecompile(*job.vertex, *job.fragment);
                    continue;
                }
                (void)translateToEs(*job.vertex, *job.fragment, job.esVertex, job.esFragment, job.error);
            }
        };
        std::vector<std::thread> threads;
        const unsigned count = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);  // (each one holds a whole syntax tree: a phone has not the memory for more)
        for (unsigned i = 1; i < count; ++i) threads.emplace_back(work);
        work();
        for (std::thread& t : threads) t.join();
    }
    if (gl::MaxShaderCompilerThreadsKHR != nullptr) gl::MaxShaderCompilerThreadsKHR(0xFFFFFFFFu);
    for (Job& job : jobs) {
        if (!job.error.empty()) {
            gPending[job.key].error = job.error;
            continue;
        }
        if (const char* folder = std::getenv("FALCON_SHADER_DUMP"); folder != nullptr && gl::glesMode()) {  // (what the translator made, to read when a driver refuses it)
            std::ofstream(fs::path(folder) / (std::to_string(job.key) + ".vert")) << job.esVertex;
            std::ofstream(fs::path(folder) / (std::to_string(job.key) + ".frag")) << job.esFragment;
        }
        gPending[job.key] = gl::glesMode() ? submit(job.esVertex, job.esFragment) : submit(*job.vertex, *job.fragment);
    }
}

unsigned program(const std::string& vertex, const std::string& fragment, std::string& error) {
    const std::uint64_t key = keyOf(vertex, fragment);
    if (!gPending.contains(key)) prewarm({{vertex, fragment}});
    Pending p = std::move(gPending[key]);
    gPending.erase(key);
    if (!p.error.empty()) {
        error = p.error;
        return 0;
    }
    const auto withDefaults = [&](gl::GLuint made) {
        if (gl::glesMode() || gPrecompile != nullptr) {
            applyDefaults(made, vertex);
            applyDefaults(made, fragment);
        }
        return made;
    };
    if (p.fromCache) return withDefaults(p.program);
    gl::GLint linked = 0;
    gl::GetProgramiv(p.program, gl::LINK_STATUS, &linked);
    if (linked == 0) {
        if (const std::string log = shaderLog(p.vertex); !log.empty()) {
            error = "vertex: " + log;
        } else if (const std::string log2 = shaderLog(p.fragment); !log2.empty()) {
            error = "fragment: " + log2;
        } else {
            gl::GLint length = 0;
            gl::GetProgramiv(p.program, gl::INFO_LOG_LENGTH, &length);
            std::string message(static_cast<std::size_t>(std::max(1, length)), '\0');
            gl::GetProgramInfoLog(p.program, length, nullptr, message.data());
            error = "link: " + message;
        }
        drop(p);
        return 0;
    }
    storeBinary(key, p.program);
    const gl::GLuint made = p.program;
    p.program = 0;
    drop(p);
    return withDefaults(made);
}

void finish() {
    for (auto& [key, p] : gPending) drop(p);
    gPending.clear();
}

}  // namespace falcon::shader_build
