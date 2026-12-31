#include "d3d9_state.hpp"

#include "d3d9_shaders.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace falcon::d3d9 {

namespace {

// D3DCompile is loaded from the runtime compiler DLL: d3dcompiler_47.dll on Windows 8.1 and newer, d3dcompiler_43.dll on Windows 7 and XP (on XP it comes
// with the DirectX End-User Runtime). Nothing is linked against either.
pD3DCompile g_compile = nullptr;
HMODULE g_compilerModule = nullptr;

int kindWidth(UniformKind kind) {
    switch (kind) {
        case kFloat: return 1;
        case kVec2: return 2;
        case kVec3: return 3;
        case kVec4: return 4;
        case kMat4: return 16;
        default: return 0;
    }
}

bool isSampler(UniformKind kind) { return kind == kSampler2D || kind == kSampler2DArray || kind == kSampler3D || kind == kSamplerCube; }

GlShader* shaderPtr(GLuint id) {
    auto& all = gls().shaders;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

void writeUniform(GlProgram& p, GLint location, const float* data, int count) {
    if (p.translated != nullptr) {
        translatedUniform(p, location, data, count);
        return;
    }
    if (p.pair == nullptr || location < 0 || location >= p.pair->uniformCount) return;
    const UniformDef& def = p.pair->uniforms[location];
    const int width = kindWidth(def.kind);
    if (width <= 0) return;
    const int n = std::min(count, width);
    const int base = def.reg * 4;
    if (base + n > static_cast<int>(p.regs.size())) return;
    const std::size_t bytes = static_cast<std::size_t>(n) * sizeof(float);
    if (std::memcmp(p.regs.data() + base, data, bytes) == 0) return;  // (most uniforms are set to what they already are)
    std::memcpy(p.regs.data() + base, data, bytes);
    if (def.reg >= 0 && def.reg < 64) {
        for (int r = def.reg; r < def.reg + std::max(1, (n + 3) / 4) && r < 64; ++r) p.dirtyRegs |= 1ull << r;
    } else {
        p.dirtyRegs = ~0ull;
    }
}

bool compileShader(const ShaderPair& pair, bool vertex, std::uint32_t specMask, GlShader& sh) {
    Device& d = device();
    if (g_compile == nullptr) {
        sh.log = "no Direct3D shader compiler (d3dcompiler_47.dll / d3dcompiler_43.dll)";
        return false;
    }
    std::string hlsl = stageHlsl(pair, vertex, d.sm2);
    if (vertex && glLayout() && !d.sm2) {
        for (std::size_t at = hlsl.find("return o;"); at != std::string::npos; at = hlsl.find("return o;", at + 60)) {
            hlsl.insert(at, "o.pos.y *= 1.0 - 2.0 * falconFlip.x; ");
        }
        hlsl.insert(0, "float4 falconFlip : register(c255);\n");
        // the blur's compensation for top-down textures: they are bottom-up now
        const std::string topDown = "float2(p.x, 1.0 - p.y)";
        if (const std::size_t at = hlsl.find(topDown); at != std::string::npos) hlsl.replace(at, topDown.size(), "p");
    }
    D3D_SHADER_MACRO macros[4] = {};
    int macroCount = 0;
    if (!vertex && std::strcmp(pair.name, "world") == 0) {
        if ((specMask & 1u) != 0) macros[macroCount++] = {"LIGHT_LUT", "1"};
        if ((specMask & 2u) != 0) macros[macroCount++] = {"FLAT_NORMAL", "1"};
        if ((specMask & 4u) != 0) macros[macroCount++] = {"NO_ALPHA_TEST", "1"};
    }
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    const HRESULT hr = g_compile(hlsl.c_str(), hlsl.size(), pair.name, macros, nullptr, "main", d.sm2 ? (vertex ? "vs_2_0" : "ps_2_0") : (vertex ? "vs_3_0" : "ps_3_0"),
                                 D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &blob, &errors);
    if (FAILED(hr) || blob == nullptr) {
        sh.log = std::string("Direct3D shader '") + pair.name + (vertex ? ".vert" : ".frag") + "' failed to compile";
        if (errors != nullptr) {
            sh.log += ": ";
            sh.log.append(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            errors->Release();
        }
        if (blob != nullptr) blob->Release();
        return false;
    }
    if (errors != nullptr) errors->Release();
    HRESULT created;
    if (vertex) {
        created = d.dev->CreateVertexShader(static_cast<const DWORD*>(blob->GetBufferPointer()), &sh.vs);
    } else {
        created = d.dev->CreatePixelShader(static_cast<const DWORD*>(blob->GetBufferPointer()), &sh.ps);
    }
    blob->Release();
    if (FAILED(created) || (vertex && sh.vs == nullptr) || (!vertex && sh.ps == nullptr)) {
        sh.log = std::string("Direct3D refused the compiled shader '") + pair.name + (vertex ? ".vert" : ".frag") + "'";
        return false;
    }
    return true;
}

void releaseProgram(GlProgram& p) {
    // (a program holds its own reference: glDeleteShader right after glLinkProgram may release the shader object's)
    if (p.vs != nullptr) p.vs->Release();
    if (p.ps != nullptr) p.ps->Release();
    p = GlProgram{};
}

}  // namespace

pD3DCompile shaderCompiler() { return g_compile; }

bool compilerAvailable(std::string* reason) {
    if (g_compile != nullptr) return true;
    const wchar_t* names[2] = {L"d3dcompiler_47.dll", L"d3dcompiler_43.dll"};
    for (const wchar_t* name : names) {
        HMODULE module = LoadLibraryW(name);
        if (module == nullptr) continue;
        const auto fn = reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(module, "D3DCompile")));
        if (fn != nullptr) {
            g_compilerModule = module;
            g_compile = fn;
            return true;
        }
        FreeLibrary(module);
    }
    if (reason != nullptr) *reason = "no Direct3D shader compiler (neither d3dcompiler_47.dll nor d3dcompiler_43.dll could be loaded)";
    return false;
}

GlProgram* programPtr(GLuint id) {
    auto& all = gls().programs;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

void releaseShaderObjects() {
    for (GlShader& sh : gls().shaders) {
        if (sh.vs != nullptr) sh.vs->Release();
        if (sh.ps != nullptr) sh.ps->Release();
        sh.vs = nullptr;
        sh.ps = nullptr;
    }
    for (GlProgram& p : gls().programs) releaseProgram(p);
}

namespace glemu {

GLuint CreateShader(GLenum type) {
    auto& all = gls().shaders;
    all.emplace_back();
    all.back().exists = true;
    all.back().type = type;
    return static_cast<GLuint>(all.size() - 1);
}

void ShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr) return;
    sh->source.clear();
    for (GLsizei i = 0; i < count; ++i) {
        if (lengths != nullptr && lengths[i] >= 0) sh->source.append(strings[i], static_cast<std::size_t>(lengths[i]));
        else sh->source.append(strings[i]);
    }
}

void CompileShader(GLuint shader) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr) return;
    const bool vertex = sh->type == gl::VERTEX_SHADER;
    sh->translated = isTranslatedSource(sh->source);
    if (sh->translated) {
        sh->pair = nullptr;
        sh->compiled = g_compile != nullptr && compileTranslated(*sh, g_compile);
        return;
    }
    std::string why;
    sh->pair = findShaderPair(sh->source, vertex, sh->specMask, why);
    if (sh->pair == nullptr) {
        // With a cache of translated packs, a pack's own GLSL is looked up there when the program is linked.
        sh->compiled = translatedCacheDir() != nullptr;
        sh->log = why;
        return;
    }
    sh->compiled = compileShader(*sh->pair, vertex, sh->specMask, *sh);
}

void GetShaderiv(GLuint shader, GLenum name, GLint* out) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr || out == nullptr) return;
    if (name == gl::COMPILE_STATUS) *out = sh->compiled ? 1 : 0;
    else if (name == gl::INFO_LOG_LENGTH) *out = static_cast<GLint>(sh->log.size() + 1);
}

void GetShaderInfoLog(GLuint shader, GLsizei size, GLsizei* length, GLchar* log) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr || log == nullptr || size <= 0) return;
    const std::size_t n = std::min(sh->log.size(), static_cast<std::size_t>(size - 1));
    std::memcpy(log, sh->log.data(), n);
    log[n] = '\0';
    if (length != nullptr) *length = static_cast<GLsizei>(n);
}

void DeleteShader(GLuint shader) {
    if (GlShader* sh = shaderPtr(shader)) {
        if (sh->vs != nullptr) sh->vs->Release();
        if (sh->ps != nullptr) sh->ps->Release();
        *sh = GlShader{};
    }
}

GLuint CreateProgram() {
    auto& all = gls().programs;
    all.emplace_back();
    all.back().exists = true;
    return static_cast<GLuint>(all.size() - 1);
}

void AttachShader(GLuint program, GLuint shader) {
    if (GlProgram* p = programPtr(program)) p->attached.push_back(shader);
}

void BindAttribLocation(GLuint, GLuint, const GLchar*) {}
void BindFragDataLocation(GLuint, GLuint, const GLchar*) {}

void LinkProgram(GLuint program) {
    GlProgram* p = programPtr(program);
    if (p == nullptr) return;
    p->linked = false;
    p->log.clear();
    p->vs = nullptr;
    p->ps = nullptr;
    p->pair = nullptr;
    p->translated.reset();
    const GlShader* translated[2] = {};
    const ShaderPair* pair = nullptr;
    std::uint32_t spec = 0;
    for (const GLuint id : p->attached) {
        GlShader* sh = shaderPtr(id);
        if (sh == nullptr || !sh->compiled) continue;
        if (sh->type == gl::VERTEX_SHADER) p->vs = sh->vs;
        else p->ps = sh->ps;
        if (sh->translated) translated[sh->type == gl::VERTEX_SHADER ? 0 : 1] = sh;
        if (pair == nullptr) pair = sh->pair;
        spec |= sh->specMask;
    }
    if (translatedCacheDir() != nullptr && g_compile != nullptr) {
        const GlShader* glsl[2] = {};
        for (const GLuint id : p->attached) {
            if (const GlShader* sh = shaderPtr(id); sh != nullptr && !sh->translated) glsl[sh->type == gl::VERTEX_SHADER ? 0 : 1] = sh;
        }
        if (glsl[0] != nullptr && glsl[1] != nullptr && (glsl[0]->pair == nullptr || glsl[1]->pair == nullptr)) {
            GlShader vs, ps;
            std::string log;
            p->vs = nullptr;
            p->ps = nullptr;
            if (loadTranslated(glsl[0]->source, glsl[1]->source, vs, ps, g_compile, log)) {
                p->vs = vs.vs;  // (the program takes over the references)
                p->ps = ps.ps;
                p->linked = linkTranslated(*p, vs, ps);
            } else {
                p->log = log;
            }
            if (vs.vs != nullptr && p->vs != vs.vs) vs.vs->Release();
            if (ps.ps != nullptr && p->ps != ps.ps) ps.ps->Release();
            return;
        }
    }
    if (translated[0] != nullptr && translated[1] != nullptr) {
        p->vs->AddRef();
        p->ps->AddRef();
        p->linked = linkTranslated(*p, *translated[0], *translated[1]);
        return;
    }
    if (p->vs == nullptr || p->ps == nullptr || pair == nullptr) {
        p->log = "a program needs a compiled vertex shader and a compiled fragment shader";
        return;
    }
    p->vs->AddRef();
    p->ps->AddRef();
    p->pair = pair;
    p->specMask = spec;
    int maxReg = 0;
    for (int i = 0; i < pair->uniformCount; ++i) {
        const UniformDef& def = pair->uniforms[i];
        if (isSampler(def.kind)) continue;
        maxReg = std::max(maxReg, def.reg + std::max(1, kindWidth(def.kind) / 4));
    }
    p->regCount = std::max(maxReg, 1);
    p->regs.assign(static_cast<std::size_t>(p->regCount) * 4, 0.0f);
    p->dirtyRegs = ~0ull;
    device().lastSamplerKnown = false;  // the cache is keyed on the program address: new registers, new sampler units
    for (int& unit : p->samplerUnit) unit = 0;
    p->linked = true;
}

void GetProgramiv(GLuint program, GLenum name, GLint* out) {
    GlProgram* p = programPtr(program);
    if (p == nullptr || out == nullptr) return;
    if (name == gl::LINK_STATUS) *out = p->linked ? 1 : 0;
    else if (name == gl::INFO_LOG_LENGTH) *out = static_cast<GLint>(p->log.size() + 1);
}

void GetProgramInfoLog(GLuint program, GLsizei size, GLsizei* length, GLchar* log) {
    GlProgram* p = programPtr(program);
    if (p == nullptr || log == nullptr || size <= 0) return;
    const std::size_t n = std::min(p->log.size(), static_cast<std::size_t>(size - 1));
    std::memcpy(log, p->log.data(), n);
    log[n] = '\0';
    if (length != nullptr) *length = static_cast<GLsizei>(n);
}

void DeleteProgram(GLuint program) {
    GlState& s = gls();
    if (GlProgram* p = programPtr(program)) releaseProgram(*p);
    if (s.program == program) s.program = 0;
}

void UseProgram(GLuint program) {
    GlProgram* p = programPtr(program);
    if (p != nullptr) p->dirtyRegs = ~0ull;  // the device's registers are shared: a newly bound program must resend its own image
    gls().program = program;
}

GLint GetUniformLocation(GLuint program, const GLchar* name) {
    GlProgram* p = programPtr(program);
    if (p == nullptr || !p->linked || name == nullptr) return -1;
    if (p->translated != nullptr) return translatedLocation(*p, name);
    if (p->pair == nullptr) return -1;
    for (int i = 0; i < p->pair->uniformCount; ++i) {
        const UniformDef& def = p->pair->uniforms[i];
        if (def.kind == kSystemArray) continue;
        if (std::strcmp(def.name, name) == 0) return i;
    }
    return -1;
}

void Uniform1i(GLint location, GLint value) {
    GlProgram* p = programPtr(gls().program);
    if (p != nullptr && p->translated != nullptr) {
        const float v = static_cast<float>(value);
        translatedUniform(*p, location, &v, 1);
        return;
    }
    if (p == nullptr || p->pair == nullptr || location < 0 || location >= p->pair->uniformCount) return;
    const UniformDef& def = p->pair->uniforms[location];
    if (isSampler(def.kind)) {
        if (def.reg >= 0 && def.reg < 8) p->samplerUnit[def.reg] = value, ++samplerGeneration();
        return;
    }
    const float v = static_cast<float>(value);
    writeUniform(*p, location, &v, 1);
}

void Uniform2i(GLint location, GLint x, GLint y) {
    const float v[2] = {static_cast<float>(x), static_cast<float>(y)};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 2);
}
void Uniform3i(GLint location, GLint x, GLint y, GLint z) {
    const float v[3] = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 3);
}

void Uniform1f(GLint location, GLfloat x) {
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, &x, 1);
}

void Uniform2f(GLint location, GLfloat x, GLfloat y) {
    const GLfloat v[2] = {x, y};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 2);
}

void Uniform3f(GLint location, GLfloat x, GLfloat y, GLfloat z) {
    const GLfloat v[3] = {x, y, z};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 3);
}

void Uniform4f(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    const GLfloat v[4] = {x, y, z, w};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 4);
}

void UniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value) {
    if (count < 1 || value == nullptr) return;
    GLfloat m[16];
    std::memcpy(m, value, sizeof m);
    if (transpose != 0) {
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) m[c * 4 + r] = value[r * 4 + c];
        }
    }
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, m, 16);
}

}  // namespace glemu

}  // namespace falcon::d3d9
