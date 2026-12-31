// Shader packs on Direct3D 9: HLSL translated from a pack's GLSL (src/d3d9/sm3_translate.cpp) is handed to glShaderSource like any other
// source, recognised by its first line, and compiled at run time. Uniforms are found by name in the constant table the compiler puts in
// the bytecode, so the GL calls of the Iris pipeline work unchanged.
#include "d3d9_shaders.hpp"
#include "falcon/d3d9/sm3_translate.hpp"
#include "falcon/util/log.hpp"
#include "d3d9_state.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <set>
#include <vector>

namespace falcon::d3d9 {

namespace {

constexpr DWORD kCompileStrategies[] = {D3DCOMPILE_OPTIMIZATION_LEVEL1,
                                        D3DCOMPILE_PREFER_FLOW_CONTROL,
                                        D3DCOMPILE_AVOID_FLOW_CONTROL,
                                        D3DCOMPILE_SKIP_OPTIMIZATION,
                                        D3DCOMPILE_OPTIMIZATION_LEVEL0,
                                        D3DCOMPILE_OPTIMIZATION_LEVEL0 | D3DCOMPILE_PREFER_FLOW_CONTROL,
                                        D3DCOMPILE_OPTIMIZATION_LEVEL3};

// The layout of the constant table ('CTAB' comment block) in D3D9 bytecode; d3dx9 would read it, but the game does not ship d3dx9.
struct CtabHeader { DWORD size, creator, version, constants, constantInfo, flags, target; };
struct CtabConstant { DWORD name; WORD registerSet, registerIndex, registerCount, reserved; DWORD typeInfo, defaultValue; };
struct CtabType { WORD klass, type, rows, columns, elements, structMembers; DWORD structMemberInfo; };
struct CtabMember { DWORD name, typeInfo; };
enum : WORD { kSetSampler = 3, kClassMatrixColumns = 3, kClassStruct = 5, kTypeSampler3D = 13, kTypeSamplerCube = 14 };

// Registers one value takes: a matrix has one per row or per column, anything else one.
int registersOf(const CtabType& t) {
    if (t.klass == kClassStruct) return 0;
    const int one = t.klass == kClassMatrixColumns ? t.columns : (t.klass == 2 ? t.rows : 1);
    return one * std::max<int>(1, t.elements);
}

void addConstant(std::vector<TranslatedConstant>& out, const char* base, const std::string& name, const CtabType& type, WORD set, int reg,
                 int count) {
    if (type.klass == kClassStruct) {  // "irisFog.density": a register range per member, in declaration order
        const auto* members = reinterpret_cast<const CtabMember*>(base + type.structMemberInfo);
        int at = reg;
        for (int i = 0; i < type.structMembers; ++i) {
            const auto& memberType = *reinterpret_cast<const CtabType*>(base + members[i].typeInfo);
            const int n = registersOf(memberType);
            if (at < reg + count) addConstant(out, base, name + "." + (base + members[i].name), memberType, set, at, std::min(n, reg + count - at));
            at += n;
        }
        return;
    }
    TranslatedConstant c;
    c.name = name;
    c.reg = reg;
    c.count = count;
    c.columns = type.columns;
    c.columnMajor = type.klass == kClassMatrixColumns;
    c.sampler = set == kSetSampler;
    c.set = set;
    c.volume = type.type == kTypeSampler3D;
    c.cube = type.type == kTypeSamplerCube;
    out.push_back(std::move(c));
}

std::vector<TranslatedConstant> constantsOf(const DWORD* code, std::size_t words) {
    std::vector<TranslatedConstant> out;
    for (std::size_t i = 1; i + 1 < words; ++i) {
        if ((code[i] & 0xFFFF) != 0xFFFE || code[i + 1] != MAKEFOURCC('C', 'T', 'A', 'B')) continue;
        const char* base = reinterpret_cast<const char*>(code + i + 2);
        const auto& header = *reinterpret_cast<const CtabHeader*>(base);
        const auto* info = reinterpret_cast<const CtabConstant*>(base + header.constantInfo);
        for (DWORD c = 0; c < header.constants; ++c) {
            addConstant(out, base, base + info[c].name, *reinterpret_cast<const CtabType*>(base + info[c].typeInfo), info[c].registerSet,
                        info[c].registerIndex, info[c].registerCount);
        }
        break;
    }
    return out;
}

// Where `name` is in a stage's table, or -1.
int find(const std::vector<TranslatedConstant>& table, const std::string& name) {
    for (std::size_t i = 0; i < table.size(); ++i) {
        if (table[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

void store(TranslatedStage& stage, const TranslatedConstant& c, const float* data, int count) {
    std::vector<float>& regs = stage.regs;
    if (c.set == 0) {
        if (c.reg < 16) stage.bools[static_cast<std::size_t>(c.reg)] = data[0] != 0.0f;
        return;
    }
    if (c.set == 1) {
        for (int i = 0; i < std::min(count, 4) && c.reg < 16; ++i) stage.ints[static_cast<std::size_t>(c.reg * 4 + i)] = static_cast<int>(data[i]);
        return;
    }
    if (count == 16) {
        // SPIRV-Cross writes HLSL matrices as the transpose of the GLSL ones: a GLSL column is an HLSL row. So a row_major register gets a
        // GL column as it is, and a column_major register the GL row.
        for (int r = 0; r < std::min(c.count, 4); ++r) {
            for (int k = 0; k < 4; ++k) regs[static_cast<std::size_t>(c.reg + r) * 4 + k] = c.columnMajor ? data[k * 4 + r] : data[r * 4 + k];
        }
        return;
    }
    // A uniform packed into a float4 (the translator's "// falcon-pack") starts at its own component.
    const int slot = c.reg * 4 + c.component;
    const int n = std::max(0, std::min({count, 4 - c.component, static_cast<int>(regs.size()) - slot}));
    if (n > 0) std::memcpy(regs.data() + slot, data, static_cast<std::size_t>(n) * sizeof(float));
}

// Scalar and vector uniforms that the translator packed into a float4 register (to save constant registers): each
// "// falcon-pack <pack> <component> <components> <name>" line makes the original uniform name resolve to part of that register.
void addPackedConstants(std::vector<TranslatedConstant>& table, const std::string& source) {
    const std::string tag = "// falcon-pack ";
    for (std::size_t at = source.find(tag); at != std::string::npos; at = source.find(tag, at + tag.size())) {
        const std::size_t eol = source.find('\n', at);
        std::istringstream line(source.substr(at + tag.size(), eol == std::string::npos ? std::string::npos : eol - at - tag.size()));
        std::string pack, name;
        int component = 0, components = 0;
        if (!(line >> pack >> component >> components >> name) || component < 0 || component + components > 4 || components <= 0) continue;
        const int index = find(table, pack);
        if (index < 0) continue;
        TranslatedConstant c;
        c.name = name;
        c.reg = table[static_cast<std::size_t>(index)].reg;
        c.count = 1;  // shares the pack's register
        c.component = component;
        c.set = 2;
        table.push_back(std::move(c));
    }
}

}  // namespace

const char* translatedCacheDir() {
    static const std::string dir = sm3::shaderCacheDir();  // (%LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9, made if missing)
    return dir.empty() ? nullptr : dir.c_str();
}

bool loadTranslated(const std::string& vertex, const std::string& fragment, GlShader& vs, GlShader& ps, pD3DCompile compile, std::string& log) {
    const char* const cacheDir = translatedCacheDir();
    if (cacheDir == nullptr) {
        log = "no shader cache folder is available";
        return false;
    }
    // FNV-1a over both GLSL sources (line ends aside), the name the translator writes the files under.
    const std::string name = sm3::cacheName(vertex, fragment);
    const char* const extensions[] = {".vert.hlsl", ".frag.hlsl"};
    GlShader* const shaders[] = {&vs, &ps};
    for (int i = 0; i < 2; ++i) {
        const std::filesystem::path cached = std::filesystem::path(cacheDir) / (name + extensions[i]);
        std::ifstream in(cached, std::ios::binary);
        if (!in) {
            log = "the translated shader " + name + extensions[i] + " is not in the shader cache";
            return false;
        }
        std::stringstream text;
        text << in.rdbuf();
        shaders[i]->type = i == 0 ? gl::VERTEX_SHADER : gl::FRAGMENT_SHADER;
        shaders[i]->source = text.str();
        if (!compileTranslated(*shaders[i], compile)) {
            log = shaders[i]->log;
            return false;
        }
    }
    return true;
}

bool isTranslatedSource(const std::string& source) { return source.rfind("// falcon-hlsl", 0) == 0; }

bool compileTranslated(GlShader& sh, pD3DCompile compile) {
    Device& d = device();
    const bool vertex = sh.type == gl::VERTEX_SHADER;
    if (d.sm2) {
        sh.log = "shader packs need shader model 3.0";
        return false;
    }
    std::string why;
    // (some loops with texture reads compile with one flow-control strategy only; heavy shaders may also
    // need optimization level 0 to stay under the 32 temporary registers and the 64 KB code limit)
    // "// falcon-noopt": the optimizer never finishes this one.
    // "// falcon-flags <hex>": the exact D3DCOMPILE_* flags the translator checked with a real device.
    std::vector<DWORD> strategies;
    const auto addStrategy = [&](DWORD flags) {
        if (std::find(strategies.begin(), strategies.end(), flags) == strategies.end()) strategies.push_back(flags);
    };
    const std::size_t marker = sh.source.find("\n// falcon-flags ");
    if (marker != std::string::npos) {
        const char* at = sh.source.c_str() + marker + 17;
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(at, &end, 16);
        if (end != at) addStrategy(static_cast<DWORD>(parsed));
    } else if (sh.source.find("\n// falcon-noopt") != std::string::npos) {
        addStrategy(D3DCOMPILE_SKIP_OPTIMIZATION);
    }
    for (const DWORD strategy : kCompileStrategies) addStrategy(strategy);

    HRESULT made = E_FAIL;
    std::size_t madeBytes = 0;
    for (const DWORD flags : strategies) {
        ID3DBlob* blob = nullptr;
        ID3DBlob* errors = nullptr;
        const HRESULT hr = compile(sh.source.data(), sh.source.size(), "pack", nullptr, nullptr, "main", vertex ? "vs_3_0" : "ps_3_0",
                                   flags | D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY, 0, &blob, &errors);
        if (errors != nullptr) {
            if (why.empty()) why.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            errors->Release();
        }
        if (FAILED(hr) || blob == nullptr) {
            if (blob != nullptr) blob->Release();
            continue;
        }
        const auto* code = static_cast<const DWORD*>(blob->GetBufferPointer());
        const std::size_t bytes = blob->GetBufferSize();
        made = vertex ? d.dev->CreateVertexShader(code, &sh.vs) : d.dev->CreatePixelShader(code, &sh.ps);
        if (SUCCEEDED(made)) {
            sh.constants = constantsOf(code, bytes / sizeof(DWORD));
            addPackedConstants(sh.constants, sh.source);
            blob->Release();
            return true;
        }
        madeBytes = bytes;
        blob->Release();
    }
    if (madeBytes != 0) {
        char refused[200];
        std::snprintf(refused, sizeof refused, "Direct3D refused the compiled translated %s shader (hr=0x%08lX, %zu bytes)",
                      vertex ? "vertex" : "pixel", static_cast<unsigned long>(made), madeBytes);
        sh.log = refused;
    } else if (!why.empty()) {
        sh.log = "translated shader failed to compile: " + why;
    } else {
        sh.log = "translated shader did not compile or was refused by Direct3D";
    }
    return false;
}

bool linkTranslated(GlProgram& p, const GlShader& vs, const GlShader& ps) {
    // The vertex inputs are the TEXCOORDn of the input struct (n: the GL attribute location).
    const std::size_t at = vs.source.find("struct SPIRV_Cross_Input");
    const std::string block = at == std::string::npos ? "" : vs.source.substr(at, vs.source.find("};", at) - at);
    std::string digits;
    for (std::size_t i = block.find(": TEXCOORD"); i != std::string::npos; i = block.find(": TEXCOORD", i + 1)) {
        const int location = std::atoi(block.c_str() + i + 10);
        if (location > 9) {
            p.log = "a translated program reads a vertex attribute location above 9";
            return false;
        }
        digits.push_back(static_cast<char>('0' + location));
    }
    const bool fullscreen = digits == "0" && block.find("falconCorner : TEXCOORD0") != std::string::npos;
    auto t = std::make_shared<TranslatedProgram>();
    t->stage[0].table = vs.constants;
    t->stage[1].table = ps.constants;
    for (TranslatedStage& stage : t->stage) {
        int registers = 0;
        for (const TranslatedConstant& c : stage.table) {
            if (!c.sampler && c.set == 2) registers = std::max(registers, c.reg + c.count);
        }
        stage.regs.assign(static_cast<std::size_t>(registers) * 4, 0.0f);
    }
    for (int s = 0; s < 2; ++s) {
        for (const TranslatedConstant& c : t->stage[s].table) {
            // gl_HalfPixel, falconFlipY and falconTexel_* are the backend's own: it fills them at each draw.
            const bool own = c.name == "gl_HalfPixel" || c.name == "falconFlipY" || c.name.rfind("falconTexel_", 0) == 0;
            if (own) continue;
            auto uniform = std::find_if(t->uniforms.begin(), t->uniforms.end(), [&](const TranslatedUniform& u) { return u.name == c.name; });
            if (uniform == t->uniforms.end()) uniform = t->uniforms.insert(t->uniforms.end(), TranslatedUniform{c.name});
            uniform->at[s] = find(t->stage[s].table, c.name);
        }
    }
    if (!fullscreen) {
        // One ShaderPair per input set, never freed: the declaration and stream caches compare its address.
        static std::map<std::string, ShaderPair> layouts;
        const auto [entry, added] = layouts.try_emplace(digits);
        if (added) {
            entry->second.name = "pack";
            entry->second.inputs = entry->first.c_str();
        }
        t->geometry = &entry->second;
    }
    p.translated = std::move(t);
    return true;
}

GLint translatedLocation(const GlProgram& p, const char* name) {
    for (std::size_t i = 0; i < p.translated->uniforms.size(); ++i) {
        if (p.translated->uniforms[i].name == name) return static_cast<GLint>(i);
    }
    // SPIRV-Cross puts an underscore before a name HLSL reserves ("texture" -> "_texture", "matrix" -> "_matrix").
    const std::string renamed = std::string("_") + name;
    for (std::size_t i = 0; i < p.translated->uniforms.size(); ++i) {
        if (p.translated->uniforms[i].name == renamed) return static_cast<GLint>(i);
    }
    return -1;
}

void translatedUniform(GlProgram& p, GLint location, const float* data, int count) {
    TranslatedProgram& t = *p.translated;
    if (location < 0 || static_cast<std::size_t>(location) >= t.uniforms.size()) return;
    TranslatedUniform& u = t.uniforms[static_cast<std::size_t>(location)];
    for (int s = 0; s < 2; ++s) {
        if (u.at[s] < 0) continue;
        const TranslatedConstant& c = t.stage[s].table[static_cast<std::size_t>(u.at[s])];
        if (c.sampler) u.unit = std::clamp(static_cast<int>(data[0]), 0, 15);
        else store(t.stage[s], c, data, count);
    }
}

namespace {

// Which formats a vertex shader can fetch is the card's choice (some only the 32-bit float ones), and reading another kind gives
// zeros or garbage without an error. Such a texture is copied into a 32-bit float one first. FALCON_D3D9_VTF_COPY=1 always copies.
IDirect3DBaseTexture9* vertexFetchable(Device& d, IDirect3DBaseTexture9* texture) {
    if (texture->GetType() != D3DRTYPE_TEXTURE) return texture;
    D3DSURFACE_DESC desc{};
    D3DDEVICE_CREATION_PARAMETERS made{};
    D3DDISPLAYMODE mode{};
    auto* flat = static_cast<IDirect3DTexture9*>(texture);
    if (FAILED(flat->GetLevelDesc(0, &desc)) || FAILED(d.dev->GetCreationParameters(&made)) ||
        FAILED(d.d3d->GetAdapterDisplayMode(made.AdapterOrdinal, &mode))) {
        return texture;
    }
    static const bool forced = std::getenv("FALCON_D3D9_VTF_COPY") != nullptr;
    const bool fetches = SUCCEEDED(d.d3d->CheckDeviceFormat(made.AdapterOrdinal, made.DeviceType, mode.Format, D3DUSAGE_QUERY_VERTEXTEXTURE,
                                                            D3DRTYPE_TEXTURE, desc.Format));
    if ((fetches && !forced) || (desc.Usage & D3DUSAGE_RENDERTARGET) == 0) return texture;

    IDirect3DTexture9*& copy = d.vertexCopies[texture];
    D3DSURFACE_DESC have{};
    if (copy != nullptr && (FAILED(copy->GetLevelDesc(0, &have)) || have.Width != desc.Width || have.Height != desc.Height)) {
        copy->Release();
        copy = nullptr;
    }
    if (copy == nullptr && FAILED(d.dev->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A32B32G32R32F, D3DPOOL_DEFAULT, &copy, nullptr))) {
        return texture;
    }
    IDirect3DSurface9 *from = nullptr, *to = nullptr;
    HRESULT copied = E_FAIL;
    if (SUCCEEDED(flat->GetSurfaceLevel(0, &from)) && SUCCEEDED(copy->GetSurfaceLevel(0, &to))) {
        copied = d.dev->StretchRect(from, nullptr, to, nullptr, D3DTEXF_POINT);
    }
    if (from != nullptr) from->Release();
    if (to != nullptr) to->Release();
    return SUCCEEDED(copied) ? static_cast<IDirect3DBaseTexture9*>(copy) : texture;
}

}  // namespace

bool bindTranslated(GlProgram& p, bool flip) {
    Device& d = device();
    GlState& s = gls();
    TranslatedProgram& t = *p.translated;
    std::array<bool, 16> used{};
    std::array<bool, 4> usedByVertex{};
    for (int stage = 0; stage < 2; ++stage) {
        for (const TranslatedConstant& c : t.stage[stage].table) {
            if (!c.sampler) continue;
            const GLint location = translatedLocation(p, c.name.c_str());
            const int unit = location < 0 ? 0 : t.uniforms[static_cast<std::size_t>(location)].unit;
            SamplerBinding binding;
            samplerFor(unit, c.cube ? TexCube : (c.volume ? Tex3D : Tex2D), binding);
            if (binding.texture == nullptr) return false;
            // the size a texelFetch of this sampler divides by
            const GlTexture* texture = texturePtr(s.units[unit].texture[c.cube ? TexCube : (c.volume ? Tex3D : Tex2D)]);
            const float texel[4] = {texture != nullptr && texture->width > 0 ? 1.0f / static_cast<float>(texture->width) : 1.0f,
                                    texture != nullptr && texture->height > 0 ? 1.0f / static_cast<float>(texture->height) : 1.0f,
                                    texture != nullptr && texture->depth > 0 ? 1.0f / static_cast<float>(texture->depth) : 1.0f, 0.0f};
            for (TranslatedStage& each : t.stage) {
                const int k = find(each.table, "falconTexel_" + (c.name.starts_with('_') ? c.name.substr(1) : c.name));
                if (k >= 0) store(each, each.table[static_cast<std::size_t>(k)], texel, 4);
            }
            if (stage == 1) {
                if (c.reg >= 16) continue;
                used[static_cast<std::size_t>(c.reg)] = true;
                const auto reg = static_cast<DWORD>(c.reg);
                setTexture(d, reg, binding.texture);
                setSamplerState(d, reg, D3DSAMP_MINFILTER, binding.minFilter);
                setSamplerState(d, reg, D3DSAMP_MAGFILTER, binding.magFilter);
                setSamplerState(d, reg, D3DSAMP_MIPFILTER, binding.mipFilter);
                setSamplerState(d, reg, D3DSAMP_ADDRESSU, binding.addrU);
                setSamplerState(d, reg, D3DSAMP_ADDRESSV, binding.addrV);
                setSamplerState(d, reg, D3DSAMP_ADDRESSW, binding.addrW);
            } else if (c.reg < 4) {
                // Vertex texture fetch: point sampled, and only of the formats the card allows there (float ones, as a rule).
                usedByVertex[static_cast<std::size_t>(c.reg)] = true;
                const DWORD reg = D3DVERTEXTEXTURESAMPLER0 + static_cast<DWORD>(c.reg);
                d.dev->SetTexture(reg, vertexFetchable(d, binding.texture));
                d.dev->SetSamplerState(reg, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                d.dev->SetSamplerState(reg, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                d.dev->SetSamplerState(reg, D3DSAMP_ADDRESSU, binding.addrU);
                d.dev->SetSamplerState(reg, D3DSAMP_ADDRESSV, binding.addrV);
            }
        }
    }
    // A texture left on an unused stage may be the one being drawn into now.
    for (DWORD i = 0; i < 16; ++i) {
        if (!used[i]) setTexture(d, i, nullptr);
    }
    for (DWORD i = 0; i < 4; ++i) {
        if (!usedByVertex[i]) d.dev->SetTexture(D3DVERTEXTEXTURESAMPLER0 + i, nullptr);
    }

    const float halfPixel[4] = {1.0f / static_cast<float>(d.viewportNow.Width), 1.0f / static_cast<float>(d.viewportNow.Height), 0.0f, 0.0f};
    const float flipY[4] = {flip ? -1.0f : 1.0f, 0.0f, 0.0f, 0.0f};
    for (TranslatedStage& stage : t.stage) {
        if (const int k = find(stage.table, "gl_HalfPixel"); k >= 0) store(stage, stage.table[static_cast<std::size_t>(k)], halfPixel, 4);
        if (const int k = find(stage.table, "falconFlipY"); k >= 0) store(stage, stage.table[static_cast<std::size_t>(k)], flipY, 4);
    }

    if (d.boundVS != p.vs) {
        d.dev->SetVertexShader(p.vs);
        d.boundVS = p.vs;
    }
    if (d.boundPS != p.ps) {
        d.dev->SetPixelShader(p.ps);
        d.boundPS = p.ps;
    }
    if (!t.stage[0].regs.empty()) d.dev->SetVertexShaderConstantF(0, t.stage[0].regs.data(), static_cast<UINT>(t.stage[0].regs.size() / 4));
    if (!t.stage[1].regs.empty()) d.dev->SetPixelShaderConstantF(0, t.stage[1].regs.data(), static_cast<UINT>(t.stage[1].regs.size() / 4));

    for (const TranslatedConstant& c : t.stage[0].table) {
        if (c.set == 1 && c.reg < 16) d.dev->SetVertexShaderConstantI(static_cast<UINT>(c.reg), t.stage[0].ints.data() + c.reg * 4, 1);
        if (c.set == 0 && c.reg < 16) d.dev->SetVertexShaderConstantB(static_cast<UINT>(c.reg), t.stage[0].bools.data() + c.reg, 1);
    }
    for (const TranslatedConstant& c : t.stage[1].table) {
        if (c.set == 1 && c.reg < 16) d.dev->SetPixelShaderConstantI(static_cast<UINT>(c.reg), t.stage[1].ints.data() + c.reg * 4, 1);
        if (c.set == 0 && c.reg < 16) d.dev->SetPixelShaderConstantB(static_cast<UINT>(c.reg), t.stage[1].bools.data() + c.reg, 1);
    }

    // The game's own draws remember what they set: none of it holds any more.
    d.sentVsConstants.clear();
    d.sentPsConstants.clear();
    d.lastSamplerKnown = false;
    d.flipSent = -1;  // (the pack's constants may reach c255)

    return true;
}

bool prepareTranslatedDraw(GlProgram& p, GLenum mode, GLsizei count, DrawInfo& out) {
    Device& d = device();
    GlState& s = gls();
    if (mode != gl::TRIANGLES || count < 3) return false;

    RenderTargetInfo target;
    if (!currentRenderTarget(target)) return false;
    bindRenderTarget(target);
    if (!ensureInScene()) return false;
    // Into a texture the picture is drawn upside down, which lays it out as OpenGL would: row 0 is the bottom, so the pack's texture
    // coordinates, gl_FragCoord.y and its own reads of what it drew all hold. The back buffer is drawn the right way up.
    const bool flip = !target.backbuffer;
    applyRenderStates(d, target, s, flip);

    // gl_VertexID is (0,0) (2,0) (0,2): the triangle that covers the screen.
    if (d.translatedVB == nullptr) {
        const float corners[6] = {0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 2.0f};
        void* to = nullptr;
        if (FAILED(d.dev->CreateVertexBuffer(sizeof corners, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &d.translatedVB, nullptr))) return false;
        if (FAILED(d.translatedVB->Lock(0, 0, &to, 0))) return false;
        std::memcpy(to, corners, sizeof corners);
        d.translatedVB->Unlock();
    }
    if (d.translatedDecl == nullptr) {
        const D3DVERTEXELEMENT9 elements[] = {{0, 0, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0}, D3DDECL_END()};
        if (FAILED(d.dev->CreateVertexDeclaration(elements, &d.translatedDecl))) return false;
    }
    if (d.boundDecl != d.translatedDecl) {
        d.dev->SetVertexDeclaration(d.translatedDecl);
        d.boundDecl = d.translatedDecl;
    }
    setStreamSource(d, 0, d.translatedVB, 0, 2 * sizeof(float));

    d.lastStreamKeyKnown = false;
    if (!bindTranslated(p, flip)) return false;

    out.primitive = D3DPT_TRIANGLELIST;
    out.primitiveCount = count / 3;
    out.minVertex = 0;
    out.numVertices = count;
    return true;
}

}  // namespace falcon::d3d9
