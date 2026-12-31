// The HLSL side of the D3D9 (Shader Model 3.0) shader-pack translator: SPIRV-Cross output fix-ups and the generic
// pressure-reducing transforms of translate.py, ported to C++.

#include "sm3_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>

namespace falcon::sm3::detail {

namespace {

bool searchLBWord(const std::string& src, const std::regex& re, Match* out = nullptr, std::size_t start = 0) {
    return searchLB(src, re, 'w', out, start);
}

std::string codeOf(const std::string& raw) {
    const std::size_t at = raw.find("//");
    return at == std::string::npos ? raw : raw.substr(0, at);
}

std::vector<std::string> splitLinesKeepEnds(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < s.size()) {
        const std::size_t nl = s.find('\n', start);
        if (nl == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, nl - start + 1));
        start = nl + 1;
    }
    return out;
}

}  // namespace

// ---- zero_locals --------------------------------------------------------------------------------

std::string zeroLocals(const std::string& hlsl) {
    std::string types = R"rx((?:(?:float|int|uint|bool|half)(?:[1-4](?:x[1-4])?)?)rx";
    for (const std::string& s : findall(hlsl, compileRe(R"rx(^struct (\w+))rx", true), 1)) types += "|" + s;
    types += ")";
    const std::regex local = compileRe(R"rx(^(\s+)()rx" + types + R"rx() (\w+)((?:\[\d+\])*);$)rx");
    std::vector<std::string> out;
    bool inStruct = false;
    for (const std::string& line : splitLines(hlsl)) {
        if (startsWith(line, "struct ")) {
            inStruct = true;
        } else if (inStruct && startsWith(line, "};")) {
            inStruct = false;
        } else if (!inStruct) {
            Match m;
            if (searchRe(line, local, &m) && m.pos == 0 && m.len == line.size()) {
                out.push_back(m.str(1) + m.str(2) + " " + m.str(3) + m.str(4) + " = (" + m.str(2) + m.str(4) + ")0;");
                continue;
            }
        }
        out.push_back(line);
    }
    return join(out, "\n");
}

std::string sm3LoopBounds(const std::string& hlsl) {
    const std::regex forRe = compileRe(R"rx(for\s*\([^{};]*;[^;{}]*;[^{}]*\))rx");
    const std::regex condRe = compileRe(R"rx(\(\s*[^()?:;]+?\?\s*(\d+)\s*:\s*(\d+)\s*\))rx");
    return subRe(hlsl, forRe, [&](const Match& m) {
        return subRe(m.str(0), condRe, [](const Match& t) {
            return std::to_string(std::min(std::atoi(t.str(1).c_str()), std::atoi(t.str(2).c_str())));
        });
    });
}

// ---- link ---------------------------------------------------------------------------------------

namespace {

const std::regex& fieldRe() {
    static const std::regex re = compileRe(
        R"rx(^\s*(?:(?:nointerpolation|linear|centroid|noperspective)\s+)*(\w+) (\w+)((?:\[\d+\])?) : TEXCOORD\d+;\n)rx",
        true);
    return re;
}

std::string structBody(const std::string& hlsl, const std::string& name) {
    Match m;
    if (!searchRe(hlsl, compileRe(R"rx(^struct )rx" + name + R"rx(\n\{\n([\s\S]*?)^\};)rx", true), &m))
        return {};
    return m.str(1);
}

struct Piece {
    std::string lvalue;
    int width;
    bool integer;
};

std::vector<Piece> pieces(const std::string& kind, const std::string& name, const std::string& dims) {
    const std::regex pieceRe = compileRe(R"rx((float|int|uint|bool|half)([1-4])?(?:x[1-4])?)rx");
    if (!fullMatch(kind, pieceRe)) return {};
    Match m;
    searchRe(kind, pieceRe, &m);
    const std::string base = m.str(1);
    const bool hasRows = m.has(2);
    bool hasCols = false;
    const std::size_t xpos = kind.find('x');
    if (xpos != std::string::npos) hasCols = true;
    std::vector<std::string> names;
    if (!dims.empty()) {
        const int count = std::atoi(dims.substr(1, dims.size() - 2).c_str());
        for (int i = 0; i < count; ++i) names.push_back(name + "[" + std::to_string(i) + "]");
    } else {
        names.push_back(name);
    }
    int width = 1;
    if (hasCols) {
        const int rows = hasRows ? std::atoi(m.str(2).c_str()) : 1;
        const int cols = std::atoi(kind.substr(xpos + 1).c_str());
        std::vector<std::string> expanded;
        for (const std::string& n : names)
            for (int r = 0; r < rows; ++r) expanded.push_back(n + "[" + std::to_string(r) + "]");
        names = std::move(expanded);
        width = cols;
    } else {
        width = hasRows ? std::atoi(m.str(2).c_str()) : 1;
    }
    const bool integer = base == "int" || base == "uint" || base == "bool";
    std::vector<Piece> out;
    for (const std::string& n : names) out.push_back({n, width, integer});
    return out;
}

}  // namespace

void linkHlsl(std::string& vs, std::string& ps, std::vector<std::string>& notes) {
    std::vector<std::string> outputOrder;
    std::map<std::string, std::pair<std::string, std::string>> outputs;
    for (const Match& m : finditer(structBody(vs, "SPIRV_Cross_Output"), fieldRe())) {
        if (!outputs.count(m.str(2))) outputOrder.push_back(m.str(2));
        outputs[m.str(2)] = {m.str(1), m.str(3)};
    }
    struct Input {
        std::string kind, name, dims;
    };
    std::vector<Input> inputs;
    for (const Match& m : finditer(structBody(ps, "SPIRV_Cross_Input"), fieldRe()))
        inputs.push_back({m.str(1), m.str(2), m.str(3)});
    const std::regex structRe = compileRe(R"rx(^struct [\s\S]*?^\};)rx", true);
    const std::string code = subRe(ps, structRe, "");

    std::set<std::string> taken;
    for (const Input& in : inputs)
        if (outputs.count(in.name)) taken.insert(in.name);
    std::map<std::string, std::string> lowered;
    for (const std::string& o : outputOrder) lowered[toLower(o)] = o;
    std::map<std::string, std::string> alias;
    for (const Input& in : inputs) {
        if (outputs.count(in.name)) continue;
        bool matched = false;
        std::vector<std::string> cands;
        if (!in.name.empty())
            cands.push_back("v" + std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(in.name[0])))) +
                            in.name.substr(1));
        cands.push_back("v" + in.name);
        for (const std::string& rawCand : cands) {
            const auto it = lowered.find(toLower(rawCand));
            if (it == lowered.end()) continue;
            const std::string& cand = it->second;
            if (!taken.count(cand) && outputs[cand].first == in.kind && outputs[cand].second == in.dims) {
                alias[in.name] = cand;
                taken.insert(cand);
                matched = true;
                break;
            }
        }
        if (matched) continue;
        if (!in.dims.empty()) continue;
        std::vector<std::string> same;
        for (const std::string& o : outputOrder)
            if (outputs[o].first == in.kind && outputs[o].second == in.dims && !taken.count(o)) same.push_back(o);
        if (same.size() == 1 && !fullMatch(in.kind, compileRe(R"rx((?:float|int|uint|bool|half))rx"))) {
            alias[in.name] = same[0];
            taken.insert(same[0]);
        }
    }

    struct Used {
        std::string kind, name, target, dims;
    };
    std::vector<Used> used;
    for (const Input& in : inputs) {
        const std::string name = in.name;
        const std::string pat = R"rx(^static .*\b)rx" + name + R"rx((?:\[\d+\])?;$|^\s*)rx" + name +
                                R"rx((?:\[\d+\])? = stage_input\.)rx" + name + R"rx((?:\[\d+\])?;$)rx";
        const std::string rest = subRe(code, compileRe(pat, true), "");
        if (searchLBWord(rest, compileRe(name + R"rx(\b)rx"))) {
            const auto it = alias.find(name);
            const std::string target = it != alias.end() ? it->second : name;
            if (outputs.count(target)) used.push_back({in.kind, name, target, in.dims});
        }
        if (!outputs.count(name) && !alias.count(name))
            notes.push_back("varying " + name + " is not written by the vertex shader");
    }

    auto readComponents = [&](const std::string& lvalue, int width, const std::string& name) {
        const std::string pat = R"rx(^static .*\b)rx" + escapeRe(name) + R"rx((?:\[\d+\])?;$|^\s*)rx" + escapeRe(name) +
                                R"rx((?:\[\d+\])? = stage_input\.)rx" + escapeRe(name) + R"rx((?:\[\d+\])?;$)rx";
        const std::string rest = subRe(code, compileRe(pat, true), "");
        if (lvalue != name) {
            if (searchLBWord(rest, compileRe(escapeRe(name) + R"rx((?!\s*\[))rx")))
                return std::string("xyzw").substr(0, static_cast<std::size_t>(width));
            if (searchLBWord(rest, compileRe(escapeRe(name) + R"rx(\s*\[\s*(?!\d+\s*\]))rx")))
                return std::string("xyzw").substr(0, static_cast<std::size_t>(width));
        }
        std::set<char> found;
        for (const Match& m :
             finditerLB(rest, compileRe(escapeRe(lvalue) + R"rx((?!\w)(\.[xyzw]+)?)rx"), 'w')) {
            if (!m.has(1) || m.str(1).empty()) return std::string("xyzw").substr(0, static_cast<std::size_t>(width));
            for (std::size_t i = 1; i < m.str(1).size(); ++i) found.insert(m.str(1)[i]);
        }
        std::string out;
        for (char c : std::string("xyzw").substr(0, static_cast<std::size_t>(width)))
            if (found.count(c)) out += c;
        return out;
    };

    struct LayoutEntry {
        std::string fragment, vertex, mask;
        int slot;
        bool integer;
    };
    std::vector<LayoutEntry> layout;
    int at = 0;
    for (const Used& u : used) {
        const std::vector<Piece> frag = pieces(u.kind, u.name, u.dims);
        const std::vector<Piece> vert = pieces(u.kind, u.target, u.dims);
        const std::size_t n = std::min(frag.size(), vert.size());
        for (std::size_t pi = 0; pi < n; ++pi) {
            const std::string comps = readComponents(frag[pi].lvalue, frag[pi].width, u.name);
            const int width = frag[pi].width;
            int done = 0;
            while (done < static_cast<int>(comps.size())) {
                const int count = std::min(static_cast<int>(comps.size()) - done, 4 - at % 4);
                const std::string suffix =
                    count == width ? std::string() : "." + comps.substr(static_cast<std::size_t>(done),
                                                                        static_cast<std::size_t>(count));
                layout.push_back({frag[pi].lvalue + suffix, vert[pi].lvalue + suffix,
                                  std::string("xyzw").substr(static_cast<std::size_t>(at % 4), static_cast<std::size_t>(count)),
                                  at / 4, frag[pi].integer});
                done += count;
                at += count;
            }
        }
    }
    const int slots = (at + 3) / 4;
    if (slots > 10) notes.push_back(std::to_string(slots) + " packed varyings, ps_3_0 has 10");
    std::string fields;
    for (int i = 0; i < slots; ++i) fields += "    float4 falconV" + std::to_string(i) + " : TEXCOORD" + std::to_string(i) + ";\n";

    auto rewrite = [&](std::string hlsl, const std::string& structName, const std::string& variable) {
        const std::string pat = R"rx((^struct )rx" + structName + R"rx(\n\{\n)([\s\S]*?)(^\};))rx";
        bool done = false;
        hlsl = subRe(hlsl, compileRe(pat, true), [&](const Match& m) {
            if (done) return m.str(0);
            done = true;
            return m.str(1) + fields + subRe(m.str(2), fieldRe(), "") + m.str(3);
        }, 1);
        std::vector<std::string> names;
        if (variable == "stage_output") names = outputOrder;
        else
            for (const Input& in : inputs) names.push_back(in.name);
        if (names.empty()) return hlsl;
        std::vector<std::string> escaped;
        for (const std::string& n : names) escaped.push_back(escapeRe(n));
        const std::string alt = join(escaped, "|");
        if (variable == "stage_output")
            return subRe(hlsl, compileRe(R"rx(^\s*stage_output\.(?:)rx" + alt + R"rx()\b[^\n]*;\n)rx", true), "");
        return subRe(hlsl, compileRe(R"rx(^\s*[^\n;]*\bstage_input\.(?:)rx" + alt + R"rx()\b[^\n]*;\n)rx", true), "");
    };

    vs = rewrite(vs, "SPIRV_Cross_Output", "stage_output");
    ps = rewrite(ps, "SPIRV_Cross_Input", "stage_input");
    for (const Input& in : inputs) {
        if (!outputs.count(in.name) && !alias.count(in.name) && in.dims.empty()) {
            ps = subRe(ps,
                       compileRe(R"rx(^static )rx" + escapeRe(in.kind) + R"rx( )rx" + escapeRe(in.name) + R"rx(;$)rx", true),
                       "static " + in.kind + " " + in.name + " = (" + in.kind + ")0;");
        }
    }

    std::string store;
    for (int i = 0; i < slots; ++i)
        store += "    stage_output.falconV" + std::to_string(i) + " = (float4)0;\n";
    for (const LayoutEntry& e : layout)
        store += "    stage_output.falconV" + std::to_string(e.slot) + "." + e.mask + " = " + e.vertex + ";\n";
    std::string load;
    for (const LayoutEntry& e : layout)
        load += "    " + e.fragment + " = " + (e.integer ? "round" : "") + "(stage_input.falconV" +
                std::to_string(e.slot) + "." + e.mask + ");\n";
    vs = replaceAll(vs, "    return stage_output;", store + "    return stage_output;");
    ps = subRe(ps, compileRe(R"rx(^(    frag_main\(\);))rx", true), [&](const Match& m) { return load + m.str(1); });
}

// ---- alias_texture / sm3_pixel / emit_depth_output ---------------------------------------------

std::string aliasTexture(std::string hlsl) {
    hlsl = subRe(hlsl, compileRe(R"rx(\b_texture\b)rx"), "gtexture");
    hlsl = subRe(hlsl, compileRe(R"rx(\bfalconTexel_texture\b)rx"), "falconTexel_gtexture");
    std::set<std::string> seen;
    std::string out;
    const std::regex re = compileRe(R"rx(\s*uniform\s+(sampler2D\s+gtexture|float2\s+falconTexel_gtexture)\s*;\s*)rx");
    for (const std::string& line : splitLinesKeepEnds(hlsl)) {
        Match m;
        if (fullMatch(line, re)) {
            searchRe(line, re, &m);
            if (seen.count(m.str(1))) continue;
            seen.insert(m.str(1));
        }
        out += line;
    }
    return out;
}

std::string sm3Pixel(std::string hlsl) {
    hlsl = subRe(hlsl, compileRe(R"rx(\bdiscard;)rx"), "clip(-1.0);");
    hlsl = subRe(hlsl, compileRe(R"rx(\bbool gl_FrontFacing : SV_IsFrontFace;)rx"), "float gl_FrontFacing : VFACE;");
    return subRe(hlsl, compileRe(R"rx(= stage_input\.gl_FrontFacing;)rx"), "= stage_input.gl_FrontFacing > 0.0;");
}

std::string emitDepthOutput(std::string hlsl) {
    if (hlsl.find("falconFragCoord") == std::string::npos ||
        searchRe(hlsl, compileRe(R"rx(:\s*(?:SV_)?DEPTH\b)rx")))
        return hlsl;
    const std::regex pattern = compileRe(R"rx(^(struct SPIRV_Cross_Output\n\{\n)([\s\S]*?)(^\};))rx", true);
    int n = 0;
    hlsl = subRe(hlsl, pattern, [&](const Match& m) {
        ++n;
        return m.str(1) + m.str(2) + "    float falconDepth : DEPTH;\n" + m.str(3);
    }, 1);
    if (!n) return hlsl;
    const std::size_t at = hlsl.rfind("return stage_output;");
    if (at == std::string::npos) return hlsl;
    const std::size_t nl = hlsl.rfind('\n', at);
    const std::size_t start = nl == std::string::npos ? 0 : nl + 1;
    const std::string indent = hlsl.substr(start, at - start);
    return hlsl.substr(0, start) + indent + "stage_output.falconDepth = falconFragCoord.z;\n" + hlsl.substr(start);
}

// ---- guard / getters ----------------------------------------------------------------------------

std::string guardZeroDenominators(const std::string& hlsl) {
    return subRe(hlsl, compileRe(R"rx(/\s*float\(([^()]+)\))rx"),
                 [](const Match& m) { return "/ max(float(" + m.str(1) + "), 1.0f)"; });
}

namespace {

const std::vector<std::string>& allVecTypes() {
    static const std::vector<std::string> types = {
        "float", "int", "uint", "bool",
        "float2", "float3", "float4", "int2", "int3", "int4", "uint2", "uint3", "uint4", "bool2", "bool3", "bool4"};
    return types;
}

const std::set<std::string>& hlslBuiltins() {
    static const std::set<std::string> s = {
        "float", "int", "uint", "bool", "float2", "float3", "float4", "int2", "int3", "int4", "uint2", "uint3", "uint4",
        "bool2", "bool3", "bool4", "float2x2", "float3x3", "float4x4", "true", "false", "abs", "acos", "all", "any",
        "asin", "atan", "atan2", "ceil", "clamp", "cos", "cosh", "cross", "degrees", "determinant", "distance", "dot",
        "exp", "exp2", "faceforward", "floor", "fmod", "frac", "isfinite", "isinf", "isnan", "ldexp", "length", "lerp",
        "log", "log10", "log2", "max", "min", "mod", "mul", "normalize", "pow", "radians", "reflect", "refract", "round",
        "rsqrt", "saturate", "sign", "sin", "sincos", "sinh", "smoothstep", "sqrt", "step", "tan", "tanh", "transposed",
        "trunc", "asfloat", "asint", "asuint", "f32tof16", "f16tof32", "countbits", "firstbithigh", "firstbitlow",
        "reversebits", "mix", "fract", "inversesqrt", "ddx", "ddy", "fwidth", "tex2D", "tex2Dlod", "tex2Dproj", "tex2Dgrad",
        "tex2Dbias"};
    return s;
}

struct FuncSpan {
    std::string name;
    int sigLine, openLine, closeLine;
};

std::vector<FuncSpan> hlslFunctionSpans(const std::vector<std::string>& lines) {
    std::vector<FuncSpan> result;
    int depth = 0;
    std::string currentName, pendingName;
    int currentSig = -1, currentOpen = -1, pendingSig = -1;
    bool hasCurrent = false, hasPending = false;
    const std::regex sigRe = compileRe(R"rx(^(?:static\s+)?(?:[\w]+(?:\s*<[^>]*>)?)\s+(\w+)\s*\([^;]*\)\s*$)rx");
    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        const std::string code = codeOf(lines[static_cast<std::size_t>(i)]);
        if (!hasCurrent && !hasPending && depth == 0) {
            const std::string stripped = trim(code);
            Match m;
            if (fullMatch(stripped, sigRe) && searchRe(stripped, sigRe, &m) &&
                m.str(1) != "if" && m.str(1) != "for" && m.str(1) != "while" && m.str(1) != "switch" &&
                m.str(1) != "return") {
                const std::string name = m.str(1);
                if (code.find('{') != std::string::npos) {
                    depth = static_cast<int>(std::count(code.begin(), code.end(), '{') -
                                             std::count(code.begin(), code.end(), '}'));
                    if (depth == 0) result.push_back({name, i, i, i});
                    else {
                        currentName = name;
                        currentSig = i;
                        currentOpen = i;
                        hasCurrent = true;
                    }
                    continue;
                }
                pendingName = name;
                pendingSig = i;
                hasPending = true;
                continue;
            }
        }
        if (hasPending) {
            if (trim(code).empty()) continue;
            if (ltrim(code).rfind("{", 0) == 0) {
                const std::string name = pendingName;
                const int sigI = pendingSig;
                hasPending = false;
                depth = static_cast<int>(std::count(code.begin(), code.end(), '{') -
                                         std::count(code.begin(), code.end(), '}'));
                if (depth == 0) result.push_back({name, sigI, i, i});
                else {
                    currentName = name;
                    currentSig = sigI;
                    currentOpen = i;
                    hasCurrent = true;
                }
                continue;
            }
            hasPending = false;
        }
        if (hasCurrent) {
            depth += static_cast<int>(std::count(code.begin(), code.end(), '{') -
                                      std::count(code.begin(), code.end(), '}'));
            if (depth <= 0) {
                result.push_back({currentName, currentSig, currentOpen, i});
                hasCurrent = false;
            }
        }
    }
    return result;
}

bool hasAssignExpr(const std::string& e) {
    for (std::size_t i = 0; i < e.size(); ++i) {
        if (e[i] != '=') continue;
        const char prev = i > 0 ? e[i - 1] : '\0';
        const char next = i + 1 < e.size() ? e[i + 1] : '\0';
        if (prev != '=' && prev != '!' && prev != '<' && prev != '>' && next != '=') return true;
    }
    return e.find("++") != std::string::npos || e.find("--") != std::string::npos;
}

}  // namespace

std::string inlineImmutableGlobals(const std::string& hlsl) {
    if (hlsl.find("void frag_main(") == std::string::npos) return hlsl;
    const std::vector<std::string> lines = splitLines(hlsl);
    const std::vector<FuncSpan> spans = hlslFunctionSpans(lines);
    const FuncSpan* frag = nullptr;
    for (const FuncSpan& s : spans)
        if (s.name == "frag_main") frag = &s;
    if (frag == nullptr) return hlsl;
    const int openLine = frag->openLine, closeLine = frag->closeLine;
    if (ltrim(lines[static_cast<std::size_t>(openLine)]).rfind("{", 0) != 0 || closeLine <= openLine) return hlsl;
    std::vector<std::string> body(lines.begin() + openLine + 1, lines.begin() + closeLine);
    std::set<std::string> userFuncs;
    for (const FuncSpan& s : spans) userFuncs.insert(s.name);
    std::set<std::string> structNames;
    for (const std::string& n : findall(hlsl, compileRe(R"rx(^\s*struct\s+(\w+))rx", true))) structNames.insert(n);
    std::set<std::string> structFields;
    {
        bool inStruct = false;
        int depth = 0;
        const std::regex declRe = compileRe(R"rx(^(?:(?:static|const)\s+)*(?:[\w]+)\s+(\w+)\s*(?:\[[^\]]*\])?\s*(?:[:=].*)?;)rx");
        const std::regex structRe = compileRe(R"rx(^struct\s+\w+)rx");
        for (const std::string& raw : lines) {
            const std::string line = trim(codeOf(raw));
            if (!inStruct && matchStart(line, structRe)) {
                inStruct = true;
                depth = 0;
            }
            if (inStruct) {
                depth += static_cast<int>(std::count(line.begin(), line.end(), '{') -
                                           std::count(line.begin(), line.end(), '}'));
                Match m;
                if (matchStart(line, declRe, &m)) structFields.insert(m.str(1));
                if (depth <= 0 && line.find('}') != std::string::npos) inStruct = false;
            }
        }
    }
    std::set<std::string> blocked = structFields;
    for (const std::string& n : userFuncs) blocked.insert(n);
    for (const FuncSpan& s : spans) {
        const std::string sig = codeOf(lines[static_cast<std::size_t>(s.sigLine)]);
        const std::size_t p0 = sig.find('('), p1 = sig.rfind(')');
        if (p0 != std::string::npos && p1 > p0) {
            for (const std::string& p : splitChar(sig.substr(p0 + 1, p1 - p0 - 1), ',')) {
                std::vector<std::string> toks = pythonSplit(p);
                if (toks.size() >= 2) {
                    std::string name = toks.back();
                    while (!name.empty() && (name[0] == '*' || name[0] == '&')) name.erase(name.begin());
                    blocked.insert(name);
                }
            }
        }
    }
    {
        std::vector<std::string> declTypes = allVecTypes();
        for (const std::string& s : structNames) declTypes.push_back(s);
        std::stable_sort(declTypes.begin(), declTypes.end(),
                         [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        std::vector<std::string> esc;
        for (const std::string& t : declTypes) esc.push_back(escapeRe(t));
        const std::regex declInBody = compileRe(R"rx(\b(?:)rx" + join(esc, "|") +
                                                R"rx()\s+(\w+)\s*(?:\[[^\]]*\])?\s*(?:[=;,)\[]|\s*:))rx");
        const std::regex forDecl = compileRe(R"rx(\bfor\s*\(\s*(?:int|uint|float|bool)\s+(\w+))rx");
        for (const std::string& raw : body) {
            const std::string code = codeOf(raw);
            for (const Match& m : finditer(code, declInBody)) blocked.insert(m.str(1));
            for (const Match& m : finditer(code, forDecl)) blocked.insert(m.str(1));
        }
    }
    std::set<std::string> uniformNames;
    for (const std::string& raw : lines) {
        Match m;
        if (matchStart(raw, compileRe(R"rx(^\s*uniform\s+(?!sampler)([A-Za-z_]\w*)\s+(\w+)\s*(?:\[[^\]]*\])?\s*;)rx"), &m))
            uniformNames.insert(m.str(2));
    }
    std::vector<std::string> typeAlt = allVecTypes();
    const std::regex declRe = compileRe(R"rx(^static\s+()rx" + join(typeAlt, "|") + R"rx()\s+(\w+)\s*;\s*$)rx");
    struct Decl {
        int line;
        std::string type;
    };
    std::map<std::string, Decl> decls;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        const std::string stripped = trim(lines[static_cast<std::size_t>(i)]);
        Match m;
        if (fullMatch(stripped, declRe) && searchRe(stripped, declRe, &m)) decls[m.str(2)] = {i, m.str(1)};
    }
    if (decls.empty()) return hlsl;

    struct Assign {
        std::string name, expr;
        int line;
    };
    std::vector<Assign> assignOrder;
    std::map<std::string, std::vector<int>> assigns;
    int depth = 0;
    const std::regex assignRe = compileRe(R"rx(^\s*(\w+)\s*=\s*([^;]+);\s*$)rx");
    for (int j = openLine + 1; j < closeLine; ++j) {
        const std::string code = codeOf(lines[static_cast<std::size_t>(j)]);
        const int d0 = depth;
        depth += static_cast<int>(std::count(code.begin(), code.end(), '{') -
                                  std::count(code.begin(), code.end(), '}'));
        if (d0 != 0 || depth != 0) continue;
        Match m;
        if (matchStart(code, assignRe, &m)) {
            const std::string expr = m.str(2);
            if (!(ltrim(expr).rfind("if ", 0) == 0 || ltrim(expr).rfind("for ", 0) == 0 ||
                  ltrim(expr).rfind("while ", 0) == 0)) {
                assignOrder.push_back({m.str(1), expr, j});
                assigns[m.str(1)].push_back(j);
            }
        }
    }
    std::map<std::string, int> countCache;
    auto stable = [&](const std::string& name) {
        auto it = countCache.find(name);
        if (it == countCache.end()) {
            const std::regex pat = compileRe(escapeRe(name) +
                                             R"rx(\s*(?:[-+*/%]?=|<<=|>>=|\+\+|--)(?!=))rx");
            const int declLine = decls.count(name) ? decls[name].line : -1;
            int count = 0;
            for (int idx = 0; idx < static_cast<int>(lines.size()); ++idx) {
                if (idx == declLine) continue;
                if (searchLBWord(codeOf(lines[static_cast<std::size_t>(idx)]), pat)) ++count;
            }
            it = countCache.emplace(name, count).first;
        }
        return it->second == 1;
    };
    struct Conv {
        std::string typ, expr;
        int lineIdx, declLine;
    };
    std::vector<std::string> convOrder;
    std::map<std::string, Conv> converted;
    int firstFunc = static_cast<int>(lines.size());
    for (const FuncSpan& s : spans) firstFunc = std::min(firstFunc, s.sigLine);
    const std::regex nonPure = compileRe(R"rx(\b(?:tex2D\w*|ddx|ddy|fwidth)\w*\s*\()rx");
    const std::regex exprDeclRe = compileRe(
        R"rx(\b(?:)rx" + join(typeAlt, "|") + R"rx()\s+(\w+)\s*(?:\[[^\]]*\])?\s*(?:[=;,)\[]|\s*:))rx");
    for (const Assign& a : assignOrder) {
        const std::string& name = a.name;
        if (!decls.count(name) || converted.count(name) || blocked.count(name) || uniformNames.count(name)) continue;
        if (decls[name].line >= firstFunc || assigns[name].size() != 1 || !stable(name)) continue;
        if (searchRe(a.expr, nonPure) || hasAssignExpr(a.expr)) continue;
        std::set<std::string> toks;
        for (const Match& m : finditerLB(a.expr, compileRe(R"rx([A-Za-z_]\w*)rx"), 'w')) toks.insert(m.str(0));
        bool bad = false;
        for (const std::string& tok : toks) {
            if (tok == name || blocked.count(tok) || userFuncs.count(tok)) {
                bad = true;
                break;
            }
            if (uniformNames.count(tok) || hlslBuiltins().count(tok)) continue;
            if (decls.count(tok)) {
                if (!stable(tok) || decls[tok].line >= firstFunc) {
                    bad = true;
                    break;
                }
                continue;
            }
            bad = true;
            break;
        }
        if (bad) continue;
        const std::regex namePat = compileRe(escapeRe(name) + R"rx((?!\w))rx");
        bool earlier = false;
        for (int j = openLine + 1; j < a.line; ++j) {
            if (searchLBWord(codeOf(lines[static_cast<std::size_t>(j)]), namePat)) {
                earlier = true;
                break;
            }
        }
        if (earlier) continue;
        converted[name] = {decls[name].type, a.expr, a.line, decls[name].line};
        convOrder.push_back(name);
    }
    if (converted.empty()) return hlsl;

    auto depNames = [&](const std::string& expr) {
        std::set<std::string> out;
        for (const Match& m : finditerLB(expr, compileRe(R"rx([A-Za-z_]\w*)rx"), 'w'))
            if (converted.count(m.str(0))) out.insert(m.str(0));
        return out;
    };
    std::vector<std::string> order;
    std::set<std::string> remaining;
    for (const std::string& n : convOrder) remaining.insert(n);
    while (!remaining.empty()) {
        std::vector<std::string> ready;
        for (const std::string& n : remaining) {
            std::set<std::string> deps = depNames(converted[n].expr);
            deps.erase(n);
            bool ok = true;
            for (const std::string& d : deps)
                if (remaining.count(d)) {
                    ok = false;
                    break;
                }
            if (ok) ready.push_back(n);
        }
        if (ready.empty()) {
            std::string victim;
            int bestLine = 0;
            for (const std::string& n : remaining) {
                if (victim.empty() || converted[n].lineIdx < bestLine) {
                    victim = n;
                    bestLine = converted[n].lineIdx;
                }
            }
            converted.erase(victim);
            remaining.erase(victim);
            convOrder.erase(std::find(convOrder.begin(), convOrder.end(), victim));
            if (converted.empty()) return hlsl;
            order.erase(std::remove_if(order.begin(), order.end(),
                                       [&](const std::string& n) { return !converted.count(n); }),
                        order.end());
            continue;
        }
        std::sort(ready.begin(), ready.end(),
                  [&](const std::string& x, const std::string& y) { return converted[x].lineIdx < converted[y].lineIdx; });
        for (const std::string& n : ready) {
            order.push_back(n);
            remaining.erase(n);
        }
    }
    auto rewrite = [&](std::string text) {
        for (const std::string& n : convOrder) {
            const std::regex pat = compileRe(escapeRe(n) + R"rx((?!\w))rx");
            text = subLB(text, pat, 'w', "falconG_" + n + "()");
        }
        return text;
    };
    std::vector<std::string> defs;
    for (const std::string& n : order) {
        const Conv& c = converted[n];
        defs.push_back(c.typ + " falconG_" + n + "()\n{\n    return (" + rewrite(c.expr) + ");\n}\n");
    }
    std::set<int> remove;
    for (const std::string& n : convOrder) {
        remove.insert(converted[n].lineIdx);
        remove.insert(converted[n].declLine);
    }
    std::vector<std::string> out;
    bool inserted = false;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        if (!inserted && i == firstFunc) {
            out.push_back(join(defs, "\n"));
            inserted = true;
        }
        if (remove.count(i)) continue;
        std::string raw = lines[static_cast<std::size_t>(i)];
        if (ltrim(raw).rfind("#", 0) == 0) {
            out.push_back(raw);
            continue;
        }
        const std::size_t cmt = raw.find("//");
        const std::string comment = cmt == std::string::npos ? std::string() : raw.substr(cmt);
        raw = rewrite(codeOf(raw)) + comment;
        out.push_back(raw);
    }
    if (!inserted)
        for (const std::string& d : defs) out.push_back(d);
    return join(out, "\n");
}

// ---- pack_primitive_uniforms --------------------------------------------------------------------

std::string packPrimitiveUniforms(const std::string& hlsl) {
    if (hlsl.find("// falcon-pack ") != std::string::npos) return hlsl;
    const std::vector<std::string> lines = splitLines(hlsl);
    const std::regex declRe = compileRe(
        R"rx(^(\s*)uniform\s+(float|int|uint|bool)([234])?\s+(\w+)(?:\s*=\s*[^;]+)?\s*;\s*$)rx");
    struct Decl {
        int line;
        std::string base, name;
        int n;
    };
    std::vector<Decl> decls;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        Match m;
        if (!matchStart(lines[static_cast<std::size_t>(i)], declRe, &m)) continue;
        const int n = m.has(3) && !m.str(3).empty() ? std::atoi(m.str(3).c_str()) : 1;
        const std::string name = m.str(4);
        if (startsWith(name, "falconPack") || n == 4) continue;
        decls.push_back({i, m.str(2), name, n});
    }
    if (decls.empty()) return hlsl;
    std::set<int> declLines;
    for (const Decl& d : decls) declLines.insert(d.line);
    std::vector<std::string> codeParts;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i)
        if (!declLines.count(i)) codeParts.push_back(codeOf(lines[static_cast<std::size_t>(i)]));
    const std::string codeOnly = join(codeParts, "\n");
    std::vector<Decl> used;
    for (const Decl& d : decls) {
        if (searchLBWord(codeOnly, compileRe(escapeRe(d.name) + R"rx((?!\w))rx"))) used.push_back(d);
    }
    if (used.empty()) return hlsl;
    std::vector<std::string> comments, newDecls;
    std::vector<std::pair<std::string, std::string>> repl;  // insertion order
    const std::vector<std::string> scalarTypes = {"float", "int", "uint", "bool"};
    for (const std::string& base : scalarTypes) {
        std::vector<Decl> group;
        for (const Decl& d : used)
            if (d.base == base) group.push_back(d);
        std::stable_sort(group.begin(), group.end(), [](const Decl& a, const Decl& b) {
            if (a.n != b.n) return a.n > b.n;
            return a.name < b.name;
        });
        struct Pack {
            int used;
            std::vector<std::tuple<std::string, int, int>> items;
        };
        std::vector<Pack> packs;
        for (const Decl& d : group) {
            bool placed = false;
            for (Pack& pack : packs) {
                for (int off = 0; off < 5 - d.n; ++off) {
                    const int mask = ((1 << d.n) - 1) << off;
                    if (pack.used & mask) continue;
                    pack.used |= mask;
                    pack.items.emplace_back(d.name, d.n, off);
                    placed = true;
                    break;
                }
                if (placed) break;
            }
            if (!placed) packs.push_back({(1 << d.n) - 1, {{d.name, d.n, 0}}});
        }
        const std::string prefix = "falconPack" + std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(base[0]))));
        for (std::size_t k = 0; k < packs.size(); ++k) {
            const std::string pname = prefix + std::to_string(k);
            newDecls.push_back("uniform float4 " + pname + ";");
            for (const auto& [name, n, off] : packs[k].items) {
                comments.push_back("// falcon-pack " + pname + " " + std::to_string(off) + " " + std::to_string(n) + " " + name);
                std::string sw;
                for (int j = 0; j < n; ++j) sw += "xyzw"[off + j];
                std::string expr;
                if (base == "float") expr = n == 4 ? pname : pname + "." + sw;
                else if (base == "int") expr = n == 1 ? "int(" + pname + "." + sw + ")" : "int" + std::to_string(n) + "(" + pname + "." + sw + ")";
                else if (base == "uint") expr = n == 1 ? "uint(" + pname + "." + sw + ")" : "uint" + std::to_string(n) + "(" + pname + "." + sw + ")";
                else {
                    if (n == 1) expr = "(" + pname + "." + sw + " != 0.0f)";
                    else {
                        std::vector<std::string> zeros(static_cast<std::size_t>(n), "0.0f");
                        expr = "(" + pname + "." + sw + " != float" + std::to_string(n) + "(" + join(zeros, ", ") + "))";
                    }
                }
                repl.emplace_back(name, expr);
            }
        }
    }
    std::vector<std::string> headerParts = comments;
    headerParts.insert(headerParts.end(), newDecls.begin(), newDecls.end());
    const std::string header = join(headerParts, "\n") + "\n";
    struct Pat {
        std::string name, expr;
        std::regex re;
        Pat(std::string n, std::string e) : name(std::move(n)), expr(std::move(e)), re(compileRe(escapeRe(name) + R"rx((?!\w))rx")) {}
    };
    std::vector<Pat> pats;
    for (const auto& [name, expr] : repl) pats.emplace_back(name, expr);
    std::vector<std::string> out;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        if (declLines.count(i)) continue;
        std::string raw = lines[static_cast<std::size_t>(i)];
        if (ltrim(raw).rfind("#", 0) == 0) {
            out.push_back(raw);
            continue;
        }
        std::string code = codeOf(raw);
        for (const Pat& pat : pats) code = subLB(code, pat.re, 'w', pat.expr);
        const std::size_t cmt = raw.find("//");
        const std::string comment = cmt == std::string::npos ? std::string() : raw.substr(cmt);
        out.push_back(code + comment);
    }
    return header + join(out, "\n");
}

// ---- prune_material_dispatch --------------------------------------------------------------------

std::string pruneMaterialDispatch(const std::string& hlsl, int threshold) {
    std::string src = hlsl;
    const std::regex rootRe = compileRe(R"rx(\bif\s*\(\s*([A-Za-z_]\w*)\s*(?:>=|>)\s*\d+\s*\)\s*\{)rx");
    bool hasRoot = false;
    std::size_t rootLen = 0;
    std::string var;
    std::size_t rootOpen = 0, rootClose = 0;
    for (const Match& m : finditer(src, rootRe)) {
        const std::string v = m.str(1);
        const std::size_t openAt = m.end() - 1;
        const std::size_t end = closingBrace(src, openAt);
        if (end <= openAt) continue;
        const std::string body = src.substr(openAt, end - openAt + 1);
        if (body.size() < 2000) continue;
        const auto comps = finditer(body, compileRe(R"rx(\b)rx" + escapeRe(v) + R"rx(\s*(?:<=|>=|<|>|==|!=)\s*\d+)rx"));
        if (comps.size() < 8) continue;
        if (!hasRoot || body.size() > rootLen) {
            hasRoot = true;
            rootLen = body.size();
            var = v;
            rootOpen = openAt;
            rootClose = end;
        }
    }
    if (!hasRoot) return hlsl;

    auto skipWs = [&](std::size_t i) {
        while (i < src.size() && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) ++i;
        return i;
    };
    auto findBlock = [&](std::size_t openAt) {
        int depth = 0;
        for (std::size_t j = openAt; j < src.size(); ++j) {
            if (src[j] == '{') ++depth;
            else if (src[j] == '}') {
                --depth;
                if (depth == 0) return j;
            }
        }
        return src.size() - 1;
    };
    struct Decision {
        std::size_t bb, bend;
        std::optional<std::size_t> eopen, eclose;
    };
    std::vector<std::pair<std::size_t, std::size_t>> leaves;
    const std::regex condRe = compileRe(escapeRe(var) + R"rx(\s*(?:<|>|<=|>=|==|!=)\s*\d+)rx");
    std::function<void(std::size_t, std::size_t)> scan = [&](std::size_t a, std::size_t b) {
        std::size_t i = skipWs(a + 1);
        std::size_t chunkStart = i;
        std::vector<Decision> decisions;
        while (i < b) {
            if (src.compare(i, 2, "if") == 0 &&
                !(i + 2 < src.size() && (std::isalnum(static_cast<unsigned char>(src[i + 2])) != 0 || src[i + 2] == '_'))) {
                const std::size_t p = src.find('(', i);
                if (p == std::string::npos) break;
                int depth = 0;
                std::size_t j = p;
                while (j < src.size()) {
                    if (src[j] == '(') ++depth;
                    else if (src[j] == ')') {
                        --depth;
                        if (depth == 0) break;
                    }
                    ++j;
                }
                const std::string cond = trim(src.substr(p + 1, j - p - 1));
                const std::size_t bb = skipWs(j + 1);
                if (bb < b && src[bb] == '{') {
                    const std::size_t bend = findBlock(bb);
                    const std::size_t k = skipWs(bend + 1);
                    std::optional<std::size_t> eopen, eclose;
                    if (k < b && src.compare(k, 4, "else") == 0) {
                        const std::size_t mm = skipWs(k + 4);
                        if (mm < b && src[mm] == '{') {
                            eopen = mm;
                            eclose = findBlock(mm);
                        }
                    }
                    if (fullMatch(cond, condRe)) {
                        if (i > chunkStart) leaves.emplace_back(chunkStart, i);
                        decisions.push_back({bb, bend, eopen, eclose});
                        const std::size_t endpos = eopen ? *eclose : bend;
                        i = skipWs(endpos + 1);
                        chunkStart = i;
                        continue;
                    }
                    const std::size_t endpos = eopen ? *eclose : bend;
                    i = skipWs(endpos + 1);
                    continue;
                }
            }
            const std::size_t ob = src.find('{', i);
            const std::size_t sc = src.find(';', i);
            if (sc != std::string::npos && (ob == std::string::npos || sc < ob)) {
                i = skipWs(sc + 1);
            } else if (ob != std::string::npos && ob < b) {
                i = skipWs(findBlock(ob) + 1);
            } else {
                break;
            }
        }
        if (i > chunkStart) leaves.emplace_back(chunkStart, b);
        for (const Decision& d : decisions) {
            scan(d.bb, d.bend);
            if (d.eopen) scan(*d.eopen, *d.eclose);
        }
    };
    scan(rootOpen, rootClose);
    {
        const std::size_t k = skipWs(rootClose + 1);
        if (src.compare(k, 4, "else") == 0) {
            const std::size_t mm = skipWs(k + 4);
            if (mm < src.size() && src[mm] == '{') scan(mm, findBlock(mm));
        }
    }
    struct Chosen {
        std::size_t cs, ce;
        int n;
    };
    std::vector<Chosen> chosen;
    for (const auto& [cs, ce] : leaves) {
        const std::string body = src.substr(cs, ce - cs);
        const int n = static_cast<int>(std::count(body.begin(), body.end(), '\n'));
        if (!trim(body).empty() && n > threshold) chosen.push_back({cs, ce, n});
    }
    std::stable_sort(chosen.begin(), chosen.end(), [](const Chosen& a, const Chosen& b) { return a.cs > b.cs; });
    for (const Chosen& c : chosen) src = src.substr(0, c.cs) + std::string(static_cast<std::size_t>(c.n), '\n') + src.substr(c.ce);
    return src;
}

// ---- apply_hlsl_transforms ----------------------------------------------------------------------

std::string applyHlslTransforms(const std::string& hlslIn, const std::vector<XformOp>& ops) {
    std::string hlsl = hlslIn;
    for (const XformOp& op : ops) {
        switch (op.kind) {
            case XformOp::Guard: hlsl = guardZeroDenominators(hlsl); break;
            case XformOp::Getters: hlsl = inlineImmutableGlobals(hlsl); break;
            case XformOp::Pack: hlsl = packPrimitiveUniforms(hlsl); break;
            case XformOp::Prune: hlsl = pruneMaterialDispatch(hlsl, op.threshold); break;
        }
    }
    return hlsl;
}

std::string xformLabel(const std::vector<XformOp>& ops) {
    std::vector<std::string> parts;
    for (const XformOp& op : ops) {
        switch (op.kind) {
            case XformOp::Guard: parts.push_back("guard"); break;
            case XformOp::Getters: parts.push_back("getters"); break;
            case XformOp::Pack: parts.push_back("pack"); break;
            case XformOp::Prune: parts.push_back("prune"); break;
        }
    }
    return join(parts, ", ");
}

}  // namespace falcon::sm3::detail
