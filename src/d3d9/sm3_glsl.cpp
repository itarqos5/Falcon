// The GLSL side of the D3D9 (Shader Model 3.0) shader-pack translator: the source fix-ups of translate.py, ported to C++.
// Every pass here changes a pack's GLSL into something glslang/SPIRV-Cross turn into SM3-compatible HLSL.

#include "sm3_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace falcon::sm3::detail {

static const std::string FRAGDATA = "layout(location = 0) out vec4 irisFragData[8];";

namespace {

// Python's `$` (no MULTILINE) also matches just before a final newline; std::regex only matches at the very end.
bool searchEndAnchor(const std::string& src, const std::regex& re) {
    std::size_t at = 0;
    while (at <= src.size()) {
        Match m;
        if (!searchRe(src, re, &m, at)) return false;
        const std::size_t end = m.pos + m.len;
        if (end == src.size() || (end + 1 == src.size() && src.back() == '\n')) return true;
        at = m.pos + 1;
    }
    return false;
}

bool isWordOrDotChar(char c) { return c == '.' || std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// First match of `re` whose start has no `.`/word char before it (the prototype's `(?<![.\w])`).
bool searchLBOne(const std::string& src, const std::regex& re, Match* out = nullptr, std::size_t start = 0) {
    std::size_t at = start;
    while (at <= src.size()) {
        Match m;
        if (!searchRe(src, re, &m, at)) return false;
        if (m.pos == 0 || !isWordOrDotChar(src[m.pos - 1])) {
            if (out != nullptr) *out = m;
            return true;
        }
        at = m.pos + 1;
    }
    return false;
}

// Python re.sub for a pattern of the form `(?<![.\w])...` with a callback.
template <class F>
std::string subLB(const std::string& src, const std::regex& re, F&& f) {
    std::string out;
    std::size_t last = 0;
    std::size_t at = 0;
    while (at <= src.size()) {
        Match m;
        if (!searchRe(src, re, &m, at)) break;
        if (m.pos == 0 || !isWordOrDotChar(src[m.pos - 1])) {
            out.append(src, last, m.pos - last);
            out += f(m);
            last = m.pos + m.len;
            at = (m.len == 0) ? m.pos + 1 : m.pos + m.len;
            if (m.len == 0 && m.pos >= src.size()) break;
        } else {
            at = m.pos + 1;
        }
    }
    out.append(src, last, std::string::npos);
    return out;
}

std::vector<std::string> findallLBWord(const std::string& src, const std::regex& re) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at <= src.size()) {
        Match m;
        if (!searchRe(src, re, &m, at)) break;
        if (m.pos == 0 || !isWordOrDotChar(src[m.pos - 1])) out.push_back(m.str(0));
        at = (m.len == 0) ? m.pos + 1 : m.pos + m.len;
        if (m.len == 0 && m.pos >= src.size()) break;
    }
    return out;
}

std::string replaceIndexed(const std::string& srcIn, const std::string& name,
                           const std::function<std::string(const std::string&)>& make) {
    std::string src = srcIn;
    const std::regex pattern = compileRe(escapeRe(name) + R"rx(\s*\[)rx");
    std::string out;
    std::size_t at = 0;
    while (true) {
        Match m;
        if (!searchLBOne(src, pattern, &m, at)) {
            out.append(src, at, std::string::npos);
            return out;
        }
        const std::size_t openAt = m.end() - 1;
        const std::size_t end = closingBrace(src, openAt);
        out.append(src, at, m.pos - at);
        out += make(src.substr(openAt + 1, end - openAt - 1));
        at = end + 1;
    }
}

bool hasUniform(const std::string& src, const std::string& name) {
    const std::regex re = compileRe(R"rx(\buniform\b[^;{}]*\b)rx" + escapeRe(name) + R"rx(\b)rx");
    return anyMatch(src, re);
}

}  // namespace

// ---- small source helpers ----------------------------------------------------------------------

std::string stripComments(const std::string& src) {
    static const std::regex re = compileRe(R"rx(//[^\n]*|/\*[\s\S]*?\*/)rx");
    return subRe(src, re, [](const Match&) { return std::string(" "); });
}

bool needsFragDepth(const std::string& src) {
    static const std::regex re = compileRe(R"rx(\bgl_FragCoord\b(?!\s*\.\s*(?:xy|st|x|y)\b))rx");
    return anyMatch(stripComments(src), re);
}

std::size_t closingBrace(const std::string& src, std::size_t openAt) {
    int depth = 0;
    for (std::size_t i = openAt; i < src.size(); ++i) {
        switch (src[i]) {
            case '(': case '{': case '[': ++depth; break;
            case ')': case '}': case ']': --depth; break;
            default: break;
        }
        if (depth == 0) return i;
    }
    return src.empty() ? 0 : src.size() - 1;
}

std::vector<std::string> splitArgs(const std::string& text) {
    std::vector<std::string> parts;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '(' || ch == '[') ++depth;
        else if (ch == ')' || ch == ']') --depth;
        if (ch == ',' && depth == 0) {
            parts.push_back(text.substr(start, i - start));
            start = i + 1;
        }
    }
    parts.push_back(text.substr(start));
    return parts;
}

std::string declare(const std::string& src, const std::string& text) {
    static const std::regex re = compileRe(
        R"rx((#version[^\n]*\n(?:[ \t]*(?://[^\n]*|#extension[^\n]*)?\n)*))rx");
    Match m;
    if (!searchRe(src, re, &m)) return src;
    return src.substr(0, m.pos) + m.str(1) + text + src.substr(m.pos + m.len);
}

// Module-level insert_before_main of the prototype (anchored at the start of main's line, adds a newline after text).
std::string insertBeforeMain(const std::string& src, const std::string& text) {
    static const std::regex anchored = compileRe(R"rx(^[ \t]*void\s+main\s*\(\s*(?:void)?\s*\)\s*\{)rx", true);
    Match m;
    if (!searchRe(src, anchored, &m)) {
        static const std::regex mainRe = compileRe(R"rx(\bvoid\s+main\s*\(\s*(?:void)?\s*\))rx");
        if (!searchRe(src, mainRe, &m)) return src;
    }
    return src.substr(0, m.pos) + text + "\n" + src.substr(m.pos);
}

static const std::regex& mainRe() {
    static const std::regex re = compileRe(R"rx(\bvoid\s+main\s*\(\s*(?:void)?\s*\))rx");
    return re;
}

std::string wrapMain(const std::string& src, const std::string& before, const std::string& after) {
    auto [replaced, n] = subnRe(src, mainRe(), "void falconMain()");
    if (n == 0) return src;
    return replaced + "\nvoid main() { " + before + "falconMain(); " + after + "}\n";
}

// ---- pass_texel_sizes --------------------------------------------------------------------------

static const std::regex& functionRe() {
    static const std::regex re =
        compileRe(R"rx(\b(?!(?:if|for|while|switch|else|return|do)\b)[A-Za-z_]\w*\s+(\w+)\s*\(([^()]*)\)\s*\{)rx");
    return re;
}

static std::string passTexelSizes(std::string src, const UniformMap& uniforms, StringSet& fetched,
                                  StringSet& params) {
    std::vector<std::string> forwarding;
    StringSet forwardingSet;
    while (true) {
        std::set<std::string> found;
        for (const Match& m : finditer(src, functionRe())) {
            const std::string args = m.str(2);
            const std::size_t openAt = m.end() - 1;
            const std::string body = src.substr(openAt, closingBrace(src, openAt) - openAt + 1);
            Match p;
            if (!searchRe(args, compileRe(R"rx(\bsampler[23]D\s+(\w+))rx"), &p)) continue;
            std::vector<std::string> names = {"texelFetch", "textureSize"};
            names.insert(names.end(), forwarding.begin(), forwarding.end());
            const std::string pat = R"rx(\b(?:)rx" + join(names, "|") + R"rx()\s*\(\s*)rx" + p.str(1) + R"rx(\s*,)rx";
            if (searchRe(body, compileRe(pat))) found.insert(m.str(1));
        }
        bool added = false;
        for (const std::string& n : found)
            if (forwardingSet.insert(n).second) {
                forwarding.push_back(n);
                added = true;
            }
        if (!added) break;
    }

    std::unordered_map<std::string, std::map<std::size_t, std::pair<std::string, std::string>>> functions;
    std::vector<std::string> functionOrder;
    const auto funcs = finditer(src, functionRe());
    for (auto it = funcs.rbegin(); it != funcs.rend(); ++it) {
        const Match& m = *it;
        const std::size_t openAt = m.end() - 1;
        const std::string body = src.substr(openAt, closingBrace(src, openAt) - openAt + 1);
        const std::vector<std::string> args = splitArgs(m.str(2));
        std::map<std::size_t, std::pair<std::string, std::string>> needed;
        for (std::size_t i = 0; i < args.size(); ++i) {
            Match p;
            if (!searchRe(args[i], compileRe(R"rx(\bsampler([23])D\s+(\w+)\s*$)rx"), &p)) continue;
            std::vector<std::string> names = {"texelFetch", "textureSize"};
            for (const std::string& f : forwarding) names.push_back(escapeRe(f));
            const std::string pat = R"rx(\b(?:)rx" + join(names, "|") + R"rx()\s*\(\s*)rx" + p.str(2) + R"rx(\s*,)rx";
            if (searchRe(body, compileRe(pat))) needed[i] = {p.str(1), p.str(2)};
        }
        if (!needed.empty()) {
            std::vector<std::string> newArgs = args;
            for (const auto& [i, dn] : needed) {
                newArgs[i] += ", vec" + dn.first + " falconTexel_" + dn.second;
                params.insert(dn.second);
            }
            src = src.substr(0, m.start(2)) + join(newArgs, ",") + src.substr(m.end(2));
            if (!functions.count(m.str(1))) functionOrder.push_back(m.str(1));
            functions[m.str(1)] = needed;
        }
    }
    for (const std::string& fname : functionOrder) {
        const auto& needed = functions[fname];
        const std::regex callRe = compileRe(R"rx(\b)rx" + fname + R"rx(\s*\()rx");
        const auto calls = finditer(src, callRe);
        for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
            const Match& m = *it;
            const std::size_t openAt = m.end() - 1;
            const std::size_t end = closingBrace(src, openAt);
            const std::string argsText = src.substr(m.end(), end - m.end());
            std::vector<std::string> args = splitArgs(argsText);
            if (args[0].find("sampler") != std::string::npos || argsText.find("falconTexel_") != std::string::npos) continue;
            for (const auto& [i, dn] : needed) {
                if (i >= args.size()) continue;
                const std::string aname = trim(args[i]);
                args[i] += ", falconTexel_" + aname;
                if (uniforms.count(aname)) fetched.insert(aname);
            }
            src = src.substr(0, m.end()) + join(args, ",") + src.substr(end);
        }
    }
    return src;
}

// ---- explicit_lod ------------------------------------------------------------------------------

static std::string explicitLod(std::string src) {
    static const std::regex blankRe = compileRe(R"rx(//[^\n]*|/\*(?:.|\n)*?\*/|^[ \t]*#[^\n]*)rx", true);
    const std::string blank = subRe(src, blankRe, [](const Match& m) {
        std::string out = m.str(0);
        for (char& c : out)
            if (c != '\n') c = ' ';
        return out;
    });
    static const std::regex re = compileRe(R"rx((textureProjOffset|textureProj|textureOffset|texture)\s*\()rx");
    const std::map<std::string, std::string> renames = {{"texture", "textureLod"},
                                                        {"textureProj", "textureProjLod"},
                                                        {"textureOffset", "textureLodOffset"},
                                                        {"textureProjOffset", "textureProjLodOffset"}};
    const auto calls = finditerLB(blank, re, 'w');
    for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
        const Match& m = *it;
        const std::string name = m.str(1);
        const std::size_t openAt = m.end() - 1;
        const std::size_t end = closingBrace(blank, openAt);
        std::vector<std::string> args = splitArgs(src.substr(openAt + 1, end - openAt - 1));
        for (auto& a : args) a = trim(a);
        std::string repl;
        if (name == "texture" || name == "textureProj") {
            if (args.size() != 2 && args.size() != 3) continue;
            repl = renames.at(name) + "(" + args[0] + ", " + args[1] + ", 0.0)";
        } else {
            if (args.size() != 3) continue;
            repl = renames.at(name) + "(" + args[0] + ", " + args[1] + ", 0.0, " + args[2] + ")";
        }
        src = src.substr(0, m.pos) + repl + src.substr(end + 1);
    }
    return src;
}

// ---- compare_shadows ---------------------------------------------------------------------------

static std::string compareShadows(std::string src, std::vector<std::string>& notes) {
    if (!searchRe(src, compileRe(R"rx(\bsampler2DShadow\b)rx"))) return src;
    const std::map<std::string, std::string> helpers = {
        {"texture", "falconShadow"}, {"textureLod", "falconShadow"}, {"textureProj", "falconShadowProj"}};

    auto rewrite = [&](const std::string& textIn, const std::string& name) {
        std::string text = textIn;
        const std::regex re =
            compileRe(R"rx(\b(textureLod|textureProj|texture)\s*(\()\s*)rx" + name + R"rx(\s*,)rx");
        const auto calls = finditer(text, re);
        for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
            const Match& m = *it;
            const std::size_t openAt = m.start(2);
            const std::size_t end = closingBrace(text, openAt);
            const std::vector<std::string> args = splitArgs(text.substr(openAt + 1, end - openAt - 1));
            const std::string call = helpers.at(m.str(1)) + "(" + name + ", " + trim(args[1]);
            text = text.substr(0, m.pos) + call + text.substr(end);
        }
        return text;
    };

    src = subRe(src, compileRe(R"rx(^vec4 irisShadow2D(?:Proj)?\(sampler2D s, [^\n]*\n)rx", true), "");
    {
        const auto protos =
            finditer(src, compileRe(R"rx(\b(?:void|[iu]?vec[234]|float|int)\s+\w+\s*\(([^()]*\bsampler2DShadow\b[^()]*)\)\s*\{)rx"));
        for (auto it = protos.rbegin(); it != protos.rend(); ++it) {
            const Match& m = *it;
            const std::size_t openAt = m.end() - 1;
            const std::size_t end = closingBrace(src, openAt);
            std::string body = src.substr(openAt, end - openAt + 1);
            for (const std::string& name : findall(m.str(1), compileRe(R"rx(\bsampler2DShadow\s+(\w+))rx"), 1))
                body = rewrite(body, name);
            src = src.substr(0, openAt) + body + src.substr(end + 1);
        }
    }
    for (const std::string& name : findall(
             src, compileRe(R"rx(\buniform\s+(?:(?:lowp|mediump|highp)\s+)?sampler2DShadow\s+(\w+))rx"), 1))
        src = rewrite(src, name);
    if (searchRe(src, compileRe(R"rx(\b(?:textureGrad|textureOffset|textureGather)\w*\s*\(\s*shadow)rx")))
        notes.push_back("a shadow lookup other than texture/textureLod/textureProj was not rewritten");
    src = subRe(src, compileRe(R"rx(\bsampler2DShadow\b)rx"), "sampler2D");
    return declare(src,
                   "float falconShadow(sampler2D s, vec3 c) { return step(c.z, textureLod(s, c.xy, 0.0).r); }\n"
                   "float falconShadowProj(sampler2D s, vec4 c) { return falconShadow(s, c.xyz / c.w); }\n");
}

// ---- hoist_constants ---------------------------------------------------------------------------

static const StringSet& builtins() {
    static const StringSet set = [] {
        StringSet s;
        for (const char* w :
             {"float", "int", "uint", "bool", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4", "uvec2", "uvec3",
              "uvec4", "bvec2", "bvec3", "bvec4", "mat2", "mat3", "mat4", "mat2x3", "mat3x2", "mat2x4", "mat4x2",
              "mat3x4", "mat4x3", "true", "false", "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh",
              "tanh", "asinh", "acosh", "atanh", "pow", "exp", "log", "exp2", "log2", "sqrt", "inversesqrt", "abs",
              "sign", "floor", "ceil", "trunc", "round", "roundEven", "fract", "mod", "modf", "min", "max", "clamp",
              "mix", "step", "smoothstep", "length", "distance", "dot", "cross", "normalize", "faceforward",
              "reflect", "refract", "transpose", "inverse", "greaterThan", "lessThan", "greaterThanEqual",
              "lessThanEqual", "equal", "notEqual", "any", "all", "isnan", "isinf", "radians", "degrees",
              "texelFetch", "texelFetch2D", "texelFetch3D", "texture", "texture2D", "texture3D", "textureCube",
              "textureLod", "texture2DLod", "texture3DLod", "textureCubeLod", "textureProj", "textureProjLod",
              "textureSize", "textureQueryLevels", "bitfieldExtract", "bitfieldInsert"})
            s.insert(w);
        return s;
    }();
    return set;
}

static UniformMap declaredUniforms(const std::string& code) {
    UniformMap out;
    for (const Match& m : finditer(code, compileRe(R"rx(\buniform\s+(\w+)\s+([\w\s,]+);)rx")))
        for (const std::string& n : splitChar(m.str(2), ',')) out[trim(n)] = m.str(1);
    return out;
}

std::string hoistConstants(const std::string& vert, const std::string& fragIn) {
    const std::string code = stripComments(vert);
    Match mainM;
    if (!searchRe(code, mainRe(), &mainM)) return fragIn;
    const std::size_t start = code.find('{', mainM.end());
    if (start == std::string::npos) return fragIn;
    const std::string body = code.substr(start + 1, closingBrace(code, start) - start - 1);
    const UniformMap uniforms = declaredUniforms(code);
    const UniformMap pixelUniforms = declaredUniforms(stripComments(fragIn));
    std::string frag = fragIn;

    std::unordered_map<std::string, std::string> consts;
    for (const Match& m : finditer(code, compileRe(R"rx(^[ \t]*const\s+\w+\s+(\w+)\s*=[^;{]*;)rx", true))) {
        const std::string before = code.substr(0, m.pos);
        if (std::count(before.begin(), before.end(), '{') != std::count(before.begin(), before.end(), '}')) continue;
        consts[m.str(1)] = trim(m.str(0));
    }

    std::function<std::vector<std::pair<std::string, std::string>>(const std::string&)> constantFn;
    constantFn = [&](const std::string& word) {
        std::vector<std::pair<std::string, std::string>> lines;
        const std::string& decl = consts.at(word);
        const std::string expr = decl.substr(decl.find('=') + 1);
        for (const std::string& other : findallLBWord(expr, compileRe(R"rx([A-Za-z_]\w*)rx"))) {
            if (consts.count(other) && other != word) {
                auto sub = constantFn(other);
                lines.insert(lines.end(), sub.begin(), sub.end());
            }
        }
        lines.push_back({"const", word});
        return lines;
    };

    std::unordered_map<std::string, std::vector<std::string>> functions;
    std::vector<std::string> functionOrder;
    for (const Match& m : finditer(code, functionRe())) {
        if (m.str(1) != "main") {
            const std::size_t openAt = m.end() - 1;
            const std::string text = code.substr(m.pos, closingBrace(code, openAt) - m.pos + 1);
            if (!functions.count(m.str(1))) functionOrder.push_back(m.str(1));
            functions[m.str(1)].push_back(text);
        }
    }

    std::function<std::optional<std::vector<std::pair<std::string, std::string>>>(const std::string&, StringSet)> pure;
    pure = [&](const std::string& word, StringSet seen)
        -> std::optional<std::vector<std::pair<std::string, std::string>>> {
        std::vector<std::pair<std::string, std::string>> lines;
        for (const std::string& text : functions[word]) {
            StringSet local;
            for (const std::string& n :
                 findall(text, compileRe(R"rx(\b(?:float|int|bool|vec[234]|mat[34])\s+(\w+))rx"), 1))
                local.insert(n);
            if (searchRe(text, compileRe(R"rx(\b(?:out|inout)\b)rx"))) return std::nullopt;
            for (const std::string& other : findallLBWord(text, compileRe(R"rx([A-Za-z_]\w*)rx"))) {
                if (builtins().count(other) || local.count(other) || other == word || other == "return" ||
                    other == "if" || other == "else" || other == "for" || other == "const" || other == "in")
                    continue;
                if (uniforms.count(other)) {
                    lines.push_back({"uniform", other});
                } else if (consts.count(other)) {
                    auto c = constantFn(other);
                    lines.insert(lines.end(), c.begin(), c.end());
                } else if (functions.count(other) && !seen.count(other)) {
                    StringSet next = seen;
                    next.insert(word);
                    auto inner = pure(other, next);
                    if (!inner) return std::nullopt;
                    lines.insert(lines.end(), inner->begin(), inner->end());
                } else {
                    return std::nullopt;
                }
            }
        }
        lines.push_back({"function", word});
        return lines;
    };

    std::function<std::optional<std::vector<std::pair<std::string, std::string>>>(const std::string&, StringSet)> resolve;
    resolve = [&](const std::string& name, StringSet seen)
        -> std::optional<std::vector<std::pair<std::string, std::string>>> {
        auto fail = [](const char*) -> std::optional<std::vector<std::pair<std::string, std::string>>> {
            return std::nullopt;
        };
        const auto found = [&] {
            std::vector<Match> out;
            std::size_t at = 0;
            const std::regex re =
                compileRe(name + R"rx(\s*(?:\.\w+\s*)?(?:[-+*/]?=(?!=)|\+\+|--))rx");
            while (at <= body.size()) {
                Match m;
                if (!searchRe(body, re, &m, at)) break;
                if (m.pos == 0 || !isWordOrDotChar(body[m.pos - 1])) out.push_back(m);
                at = (m.len == 0) ? m.pos + 1 : m.pos + m.len;
                if (m.len == 0 && m.pos >= body.size()) break;
            }
            return out;
        }();
        if (found.empty()) return fail("no assignment found");
        std::vector<std::pair<std::string, std::string>> lines, own;
        int n = 0;
        for (const Match& at : found) {
            const std::string before = body.substr(0, at.pos);
            if (std::count(before.begin(), before.end(), '{') != std::count(before.begin(), before.end(), '}'))
                return fail("inside a block");
            if (searchEndAnchor(before, compileRe(R"rx(\b(?:if|else|for|while)\s*\([^;{}]*\)\s*(?:\w+\s+)?)rx")))
                return fail("conditional");
            const std::size_t semi = body.find(';', at.pos);
            const std::string statement =
                body.substr(at.pos, semi == std::string::npos ? std::string::npos : semi - at.pos);
            Match op;
            const bool hasOp =
                matchStart(statement, compileRe(name + R"rx(\s*(?:\.\w+\s*)?([-+*/]?=))rx"), &op);
            if (!hasOp || (n == 0 && !matchStart(statement, compileRe(name + R"rx(\s*=)rx"))))
                return fail("bad operator");
            const std::string expression = statement.substr(op.end());
            for (const std::string& word : findallLBWord(expression, compileRe(R"rx([A-Za-z_]\w*)rx"))) {
                if (builtins().count(word) || word == name || seen.count(word)) continue;
                if (uniforms.count(word)) {
                    lines.push_back({"uniform", word});
                } else if (functions.count(word)) {
                    StringSet next;
                    next.insert(word);
                    auto needed = pure(word, next);
                    if (!needed) return fail(("impure function " + word).c_str());
                    lines.insert(lines.end(), needed->begin(), needed->end());
                } else if (consts.count(word)) {
                    auto c = constantFn(word);
                    lines.insert(lines.end(), c.begin(), c.end());
                } else {
                    Match declared;
                    const bool isDeclared =
                        searchRe(body, compileRe(R"rx(\b(float|vec[234]|int|mat[34])\s+)rx" + word + R"rx(\s*=)rx"),
                                 &declared);
                    const bool shared =
                        !isDeclared &&
                        searchRe(code, compileRe(R"rx(\b(?:out|varying)\s+(?:float|vec[234]|int|mat[34])\s+)rx" +
                                                 word + R"rx(\s*;)rx")) &&
                        searchRe(frag, compileRe(R"rx(\b(?:in|varying)\s+(?:float|vec[234]|int|mat[34])\s+)rx" +
                                                 word + R"rx(\s*;)rx"));
                    std::optional<std::vector<std::pair<std::string, std::string>>> inner;
                    if (isDeclared || shared) {
                        StringSet next = seen;
                        next.insert(name);
                        inner = resolve(word, next);
                    }
                    if (!inner) {
                        std::string why = "unknown word " + word;
                        if (isDeclared) why += " (declared local)";
                        if (shared) why += " (shared varying)";
                        return fail(why.c_str());
                    }
                    lines.insert(lines.end(), inner->begin(), inner->end());
                    if (!shared) lines.push_back({"local", declared.str(1) + " " + word});
                }
                seen.insert(word);
            }
            own.push_back({"value", join(pythonSplit(statement), " ") + ";"});
            ++n;
        }
        lines.insert(lines.end(), own.begin(), own.end());
        return lines;
    };

    // one name per declaration ("varying vec3 sunVec, upVec;")
    frag = subRe(
        frag,
        compileRe(
            R"rx(^([ \t]*(?:(?:flat|smooth|noperspective)\s+)?(?:in|varying)\s+(?:float|vec[234]|mat[34])\s+)(\w+(?:\s*,\s*\w+)+)\s*;)rx",
            true),
        [](const Match& m) {
            std::vector<std::string> parts;
            for (const std::string& n : splitChar(m.str(2), ',')) parts.push_back(trim(m.str(1)) + " " + trim(n) + ";");
            return join(parts, " ");
        });

    StringSet seen;
    std::vector<std::string> extra, setup;
    const std::regex declStartRe =
        compileRe(R"rx([ \t]*(?:(?:flat|smooth|noperspective)\s+)?(?:in|varying)\s+(float|vec[234]|mat[34])\s+(\w+)\s*;)rx",
                  true);
    struct VaryingDecl {
        std::string kind, name, text;
    };
    std::vector<VaryingDecl> decls;
    for (const Match& m : finditer(frag, declStartRe)) {
        const bool accepted = m.pos == 0 || frag[m.pos - 1] == ';' || frag[m.pos - 1] == '\n';
        if (accepted) decls.push_back({m.str(1), m.str(2), m.str(0)});
    }
    // (the matches are all taken on the source as it was: replacing one shorter shifts the positions after it)
    for (const VaryingDecl& decl : decls) {
        const std::string& kind = decl.kind;
        const std::string& name = decl.name;
        StringSet next = seen;
        next.insert(name);
        auto lines = resolve(name, next);
        if (!lines) continue;
        for (const auto& [what, value] : *lines) {
            if (what == "uniform" && !pixelUniforms.count(value)) {
                extra.push_back("uniform " + uniforms.at(value) + " " + value + ";");
            } else if (what == "const") {
                if (!searchRe(frag, compileRe(R"rx(\bconst\s+\w+\s+)rx" + value + R"rx(\b)rx")))
                    extra.push_back(consts.at(value));
            } else if (what == "function") {
                if (!searchRe(frag, compileRe(R"rx(\b(?:float|int|bool|vec[234]|mat[34])\s+)rx" + value +
                                              R"rx(\s*\([^;{]*\)\s*\{)rx"))) {
                    for (const std::string& f : functions.at(value)) extra.push_back(f);
                }
            } else if (what == "local") {
                if (std::find(setup.begin(), setup.end(), value + ";") == setup.end()) setup.push_back(value + ";");
            } else if (what == "value") {
                setup.push_back(value);
            }
        }
        const std::size_t at = frag.find(decl.text);
        if (at != std::string::npos) frag.replace(at, decl.text.size(), kind + " " + name + ";");
    }
    if (setup.empty()) return frag;

    // names the setup block assigns: their declaration must become an ordinary global
    std::vector<std::string> assignNames;
    for (const std::string& line : setup) {
        Match m;
        if (matchStart(line, compileRe(R"rx((\w+)\s*(?:\.\w+\s*)?[-+*/]?=)rx"), &m)) {
            if (std::find(assignNames.begin(), assignNames.end(), m.str(1)) == assignNames.end())
                assignNames.push_back(m.str(1));
        }
    }
    for (const std::string& name : assignNames) {
        // Python: ((?:(?<=;)|^)[ \t]*)...(?:in|varying)\s+(type)\s+name\s*;  ->  \1\2 name;
        const std::regex declRe =
            compileRe(R"rx(([ \t]*)(?:(?:flat|smooth|noperspective)\s+)?(?:in|varying)\s+(float|vec[234]|mat[34])\s+)rx" +
                          name + R"rx(\s*;)rx",
                      true);
        std::string out;
        std::size_t last = 0;
        for (const Match& m : finditer(frag, declRe)) {
            if (!(m.pos == 0 || frag[m.pos - 1] == ';' || frag[m.pos - 1] == '\n')) continue;
            out.append(frag, last, m.pos - last);
            out += m.str(1) + m.str(2) + " " + name + ";";
            last = m.pos + m.len;
        }
        out.append(frag, last, std::string::npos);
        frag = out;
    }

    {
        std::vector<std::string> uniq;
        for (const std::string& line : extra)
            if (std::find(uniq.begin(), uniq.end(), line) == uniq.end()) uniq.push_back(line);
        std::string text;
        for (const std::string& line : uniq) text += line + "\n";
        frag = insertBeforeMain(frag, text);
    }
    Match mainM2;
    if (!searchRe(frag, mainRe(), &mainM2)) return frag;
    const std::size_t open = frag.find('{', mainM2.end());
    if (open == std::string::npos) return frag;
    const std::size_t at = open + 1;
    std::vector<std::string> declared;
    for (const std::string& line : setup)
        if (line.find('=') == std::string::npos && std::find(declared.begin(), declared.end(), line) == declared.end())
            declared.push_back(line);
    std::vector<std::string> blockParts = declared;
    for (const std::string& line : setup)
        if (line.find('=') != std::string::npos) blockParts.push_back(line);
    std::string block = join(blockParts, " ");
    for (const std::string& line : declared) {
        const auto words = splitWhitespace(line);
        if (words.size() < 2) continue;
        std::string name = words[1];
        while (!name.empty() && name.back() == ';') name.pop_back();
        std::string out;
        std::size_t last = 0;
        const std::regex re = compileRe(name + R"rx(\b)rx");
        std::size_t pos = 0;
        while (pos <= block.size()) {
            Match m;
            if (!searchRe(block, re, &m, pos)) break;
            if (m.pos == 0 || !isWordOrDotChar(block[m.pos - 1])) {
                out.append(block, last, m.pos - last);
                out += "falconH_" + name;
                last = m.pos + m.len;
            }
            pos = (m.len == 0) ? m.pos + 1 : m.pos + m.len;
            if (m.len == 0 && m.pos >= block.size()) break;
        }
        out.append(block, last, std::string::npos);
        block = out;
    }
    return frag.substr(0, at) + " " + block + frag.substr(at);
}

// ---- stray_semicolons / drop_twins -------------------------------------------------------------

std::string straySemicolons(std::string src) {
    static const std::regex blankRe = compileRe(R"rx(//[^\n]*|/\*(?:.|\n)*?\*/|^[ \t]*#[^\n]*)rx", true);
    const std::string blank = subRe(src, blankRe, [](const Match& m) {
        std::string out = m.str(0);
        for (char& c : out)
            if (c != '\n') c = ' ';
        return out;
    });
    int depth = 0;
    char last = ';';
    bool function = false;
    std::vector<std::size_t> drop;
    std::vector<bool> stack;
    for (std::size_t i = 0; i < blank.size(); ++i) {
        const char ch = blank[i];
        if (std::isspace(static_cast<unsigned char>(ch))) continue;
        if (ch == '{') {
            stack.push_back(last == ')');
            ++depth;
        } else if (ch == '}') {
            --depth;
            function = !stack.empty() ? stack.back() : false;
            if (!stack.empty()) stack.pop_back();
        } else if (ch == ';' && depth == 0 && (last == ';' || (last == '}' && function))) {
            drop.push_back(i);
        }
        last = ch;
    }
    for (auto it = drop.rbegin(); it != drop.rend(); ++it) src[*it] = ' ';
    return src;
}

static std::string dropTwins(std::string src) {
    static const std::regex re =
        compileRe(R"rx(^[ \t]*(?:void|float|int|bool|[ib]?vec[234]|mat[234])\s+(\w+)\s*\(([^()]*)\)\s*\{)rx", true);
    StringSet seen;
    std::vector<std::pair<std::size_t, std::size_t>> doubled;
    for (const Match& m : finditer(src, re)) {
        std::vector<std::string> types;
        for (const std::string& a : splitChar(m.str(2), ',')) {
            if (trim(a).empty()) continue;
            const auto words = pythonSplit(a);
            std::vector<std::string> head(words.begin(), words.size() > 1 ? words.end() - 1 : words.begin());
            std::string t = join(head, " ");
            t = replaceAll(t, "const ", "");
            t = replaceAll(t, "in ", "");
            types.push_back(t);
        }
        const std::string key = m.str(1) + "|" + join(types, "|");
        if (seen.count(key)) doubled.push_back({m.pos, closingBrace(src, m.end() - 1) + 1});
        seen.insert(key);
    }
    for (auto it = doubled.rbegin(); it != doubled.rend(); ++it) src.erase(it->first, it->second - it->first);
    return src;
}

// ---- lower_bitwise -----------------------------------------------------------------------------

namespace {

struct BitTok {
    std::string kind, text, pre;
    BitTok() = default;
    BitTok(std::string k, std::string t, std::string p = {}) : kind(std::move(k)), text(std::move(t)), pre(std::move(p)) {}
};

const std::unordered_map<std::string, int>& bitPrec() {
    static const std::unordered_map<std::string, int> m = {
        {"||", 2}, {"^^", 3}, {"&&", 4}, {"|", 5}, {"^", 6}, {"&", 7}, {"==", 8}, {"!=", 8},
        {"<", 9}, {">", 9}, {"<=", 9}, {">=", 9}, {"<<", 10}, {">>", 10}, {"+", 11}, {"-", 11},
        {"*", 12}, {"/", 12}, {"%", 12}};
    return m;
}
const StringSet& bitStopKw() {
    static const StringSet s = {"return", "if", "else", "for", "while", "do", "switch", "case",
                                "default", "break", "continue", "discard", "struct"};
    return s;
}

std::string bitRender(const std::vector<BitTok>& tokens, bool allPre = false) {
    if (tokens.empty()) return {};
    std::string out = (allPre ? tokens[0].pre : std::string()) + tokens[0].text;
    for (std::size_t i = 1; i < tokens.size(); ++i) out += tokens[i].pre + tokens[i].text;
    return out;
}

std::vector<BitTok> bitLex(const std::string& src, std::string& tail) {
    std::vector<BitTok> tokens;
    std::string pre;
    std::size_t i = 0;
    bool lineStart = true;
    static const std::regex numRe =
        compileRe(R"rx(0[xX][0-9a-fA-F]+[uUlL]*|(?:\d+\.\d*|\.\d+)(?:[eE][+-]?\d+)?[fF]?|\d+(?:[eE][+-]?\d+)?[uUlLfF]*)rx");
    static const std::regex idRe = compileRe(R"rx([A-Za-z_][A-Za-z0-9_]*)rx");
    static const std::regex opRe =
        compileRe(R"rx(<<=|>>=|<<|>>|<=|>=|==|!=|&&|\|\||\^\^|\+\+|--|\+=|-=|\*=|/=|%=|&=|\|=|\^=|[&|^~<>=+\-*/%!?:])rx");
    static const std::regex punctRe = compileRe(R"rx([()\[\]{},;.])rx");
    static const std::regex otherRe = compileRe(R"rx([\s\S])rx");
    while (i < src.size()) {
        if (lineStart) {
            std::size_t j = i;
            while (j < src.size() && (src[j] == ' ' || src[j] == '\t')) ++j;
            if (j < src.size() && src[j] == '#') {
                std::size_t k = j;
                while (k < src.size() && src[k] != '\n') ++k;
                if (k < src.size()) ++k;
                tokens.emplace_back("pp", src.substr(i, k - i), pre);
                pre.clear();
                i = k;
                continue;
            }
        }
        const char c = src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            std::size_t j = i;
            while (j < src.size() && (src[j] == ' ' || src[j] == '\t' || src[j] == '\r' || src[j] == '\n')) ++j;
            const std::string chunk = src.substr(i, j - i);
            pre += chunk;
            if (chunk.find('\n') != std::string::npos) lineStart = true;
            i = j;
            continue;
        }
        if (src.compare(i, 2, "//") == 0) {
            std::size_t j = src.find('\n', i);
            if (j == std::string::npos) j = src.size();
            pre += src.substr(i, j - i);
            lineStart = false;
            i = j;
            continue;
        }
        if (src.compare(i, 2, "/*") == 0) {
            std::size_t j = src.find("*/", i + 2);
            j = j == std::string::npos ? src.size() : j + 2;
            const std::string chunk = src.substr(i, j - i);
            pre += chunk;
            if (chunk.find('\n') != std::string::npos) lineStart = true;
            i = j;
            continue;
        }
        std::string kind, text;
        Match m;
        const std::string rest = src.substr(i);
        if (matchStart(rest, numRe, &m)) {
            kind = "num";
            text = m.str(0);
        } else if (matchStart(rest, idRe, &m)) {
            kind = "id";
            text = m.str(0);
        } else if (matchStart(rest, opRe, &m)) {
            kind = "op";
            text = m.str(0);
        } else if (matchStart(rest, punctRe, &m)) {
            kind = "punct";
            text = m.str(0);
        } else {
            matchStart(rest, otherRe, &m);
            kind = "op";
            text = m.str(0);
        }
        tokens.emplace_back(kind, text, pre);
        pre.clear();
        i += text.size();
        lineStart = false;
    }
    tail = pre;
    return tokens;
}

std::optional<std::size_t> bitMatch(const std::vector<BitTok>& tokens, std::size_t start) {
    const std::string& opening = tokens[start].text;
    const char closingCh = opening == "(" ? ')' : opening == "[" ? ']' : '}';
    int depth = 0;
    for (std::size_t j = start; j < tokens.size(); ++j) {
        if (tokens[j].kind == "punct") {
            if (tokens[j].text == opening) ++depth;
            else if (tokens[j].text.size() == 1 && tokens[j].text[0] == closingCh) {
                --depth;
                if (depth == 0) return j;
            }
        }
    }
    return std::nullopt;
}

// Python integer expression evaluation for `const int/uint` folding (| ^ & << >> + - * // % and unary ~ + -).
struct PyExprParser {
    const std::string& s;
    std::size_t i = 0;
    bool ok = true;
    void ws() {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    }
    long long parseExpr() { return bitOr(); }
    long long bitOr() {
        long long v = bitxor();
        for (;;) {
            ws();
            if (i < s.size() && s[i] == '|') { ++i; v |= bitxor(); } else break;
        }
        return v;
    }
    long long bitxor() {
        long long v = bitand_();
        for (;;) {
            ws();
            if (i < s.size() && s[i] == '^') { ++i; v ^= bitand_(); } else break;
        }
        return v;
    }
    long long bitand_() {
        long long v = shift();
        for (;;) {
            ws();
            if (i < s.size() && s[i] == '&') { ++i; v &= shift(); } else break;
        }
        return v;
    }
    long long shift() {
        long long v = add();
        for (;;) {
            ws();
            if (s.compare(i, 2, "<<") == 0) {
                i += 2;
                const long long r = add();
                if (r < 0 || r > 62) { ok = false; return 0; }
                v = static_cast<long long>(static_cast<unsigned long long>(v) << r);
            } else if (s.compare(i, 2, ">>") == 0) {
                i += 2;
                const long long r = add();
                if (r < 0 || r > 62) { ok = false; return 0; }
                v = v >> r;
            } else break;
        }
        return v;
    }
    long long add() {
        long long v = mul();
        for (;;) {
            ws();
            if (i < s.size() && s[i] == '+') { ++i; v += mul(); }
            else if (i < s.size() && s[i] == '-') { ++i; v -= mul(); }
            else break;
        }
        return v;
    }
    long long mul() {
        long long v = unary();
        for (;;) {
            ws();
            if (s.compare(i, 2, "//") == 0) {
                i += 2;
                const long long r = unary();
                if (r == 0) { ok = false; return 0; }
                long long q = v / r;
                if ((v % r != 0) && ((v < 0) != (r < 0))) --q;
                v = q;
            } else if (i < s.size() && s[i] == '*') { ++i; v *= unary(); }
            else if (i < s.size() && s[i] == '%') {
                ++i;
                const long long r = unary();
                if (r == 0) { ok = false; return 0; }
                long long m = v % r;
                if (m != 0 && ((m < 0) != (r < 0))) m += r;
                v = m;
            } else break;
        }
        return v;
    }
    long long unary() {
        ws();
        if (i < s.size() && s[i] == '+') { ++i; return unary(); }
        if (i < s.size() && s[i] == '-') { ++i; return -unary(); }
        if (i < s.size() && s[i] == '~') { ++i; return ~unary(); }
        return atom();
    }
    long long atom() {
        ws();
        if (i < s.size() && s[i] == '(') {
            ++i;
            const long long v = parseExpr();
            ws();
            if (i < s.size() && s[i] == ')') ++i; else ok = false;
            return v;
        }
        const std::size_t start = i;
        if (i + 1 < s.size() && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
            i += 2;
            while (i < s.size() && std::isxdigit(static_cast<unsigned char>(s[i]))) ++i;
        } else {
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        }
        if (i == start) { ok = false; return 0; }
        const std::string num = s.substr(start, i - start);
        errno = 0;
        char* end = nullptr;
        const long long v = std::strtoll(num.c_str(), &end, 0);
        if (end == nullptr || *end != '\0') { ok = false; return 0; }
        return v;
    }
};

bool evalPyExpr(const std::string& e, long long& out) {
    PyExprParser p{e, 0, true};
    const long long v = p.parseExpr();
    p.ws();
    if (!p.ok || p.i != e.size()) return false;
    out = v;
    return true;
}

}  // namespace

static std::string lowerBitwise(const std::string& srcIn) {
    StringSet used;
    auto operandBack = [&](const BitTok& tok, int prec) -> bool {
        if (tok.kind == "op") {
            if (tok.text == "!" || tok.text == "++" || tok.text == "--" || tok.text == "~") return true;
            const auto it = bitPrec().find(tok.text);
            return (it == bitPrec().end() ? -1 : it->second) > prec;
        }
        if (tok.kind == "punct") return tok.text == ".";
        if (tok.kind == "id") return !bitStopKw().count(tok.text);
        return tok.kind == "num" || tok.kind == "atom";
    };
    auto consumePostfix = [&](const std::vector<BitTok>& tokens, std::size_t j) -> long long {
        if (j >= tokens.size()) return static_cast<long long>(j);
        while (j < tokens.size() && tokens[j].kind == "op" &&
               (tokens[j].text == "-" || tokens[j].text == "+" || tokens[j].text == "!"))
            ++j;
        if (j >= tokens.size() ||
            (tokens[j].kind != "id" && tokens[j].kind != "num" && tokens[j].kind != "atom"))
            return -1;
        ++j;
        while (j < tokens.size()) {
            const BitTok& tok = tokens[j];
            if (tok.kind == "punct" && tok.text == ".") {
                if (j + 1 < tokens.size() && tokens[j + 1].kind == "id") {
                    j += 2;
                    continue;
                }
                break;
            }
            if (tok.kind == "atom" || (tok.kind == "op" && (tok.text == "++" || tok.text == "--"))) {
                ++j;
                continue;
            }
            break;
        }
        return static_cast<long long>(j);
    };
    auto parseLiteralText = [](const std::string& text) -> std::optional<long long> {
        static const std::regex full = compileRe(R"rx((?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*)rx");
        if (!fullMatch(text, full)) return std::nullopt;
        std::string t = text;
        while (!t.empty() && (t.back() == 'u' || t.back() == 'U' || t.back() == 'l' || t.back() == 'L')) t.pop_back();
        if (t.size() > 1 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
            char* end = nullptr;
            errno = 0;
            const long long v = std::strtoll(t.c_str() + 2, &end, 16);
            if (end == nullptr || *end != '\0') return std::nullopt;
            return v;
        }
        if (t.size() > 1 && t[0] == '0') return std::nullopt;  // Python int('010', 0) raises
        char* end = nullptr;
        errno = 0;
        const long long v = std::strtoll(t.c_str(), &end, 10);
        if (end == nullptr || *end != '\0') return std::nullopt;
        return v;
    };
    auto literal = [&](const std::vector<BitTok>& tokens) -> std::optional<long long> {
        if (tokens.size() == 1 && tokens[0].kind == "num") return parseLiteralText(tokens[0].text);
        return std::nullopt;
    };

    std::unordered_map<std::string, long long> consts;
    for (int iter = 0; iter < 8; ++iter) {
        bool changed = false;
        for (const Match& m : finditer(srcIn, compileRe(R"rx(\bconst\s+(?:int|uint)\s+(\w+)\s*=\s*([^;]+);)rx"))) {
            const std::string name = m.str(1), expr = m.str(2);
            if (consts.count(name)) continue;
            std::string e = subRe(trim(expr), compileRe(R"rx(\b(0[xX][0-9a-fA-F]+|\d+)[uU]\b)rx"), R"(\1)");
            e = subRe(e, compileRe(R"rx(\b(?:int|uint)\s*\()rx"), "(");
            bool ok = true;
            for (const std::string& ident : findall(e, compileRe(R"rx([A-Za-z_]\w*)rx"))) {
                const auto it = consts.find(ident);
                if (it != consts.end()) {
                    e = subRe(e, compileRe(R"rx(\b)rx" + ident + R"rx(\b)rx"), std::to_string(it->second));
                } else {
                    ok = false;
                    break;
                }
            }
            if (!ok || !fullMatch(e, compileRe(R"rx([\d\s()+\-*/%<>&|^~xXa-fA-F]+)rx"))) continue;
            const std::string replaced = replaceAll(e, "/", "//");
            long long v = 0;
            if (!evalPyExpr(replaced, v)) continue;
            consts[name] = v;
            changed = true;
        }
        if (!changed) break;
    }
    auto signed32 = [](long long v) -> long long {
        const unsigned long long u = static_cast<unsigned long long>(v) & 0xFFFFFFFFULL;
        return u >= 0x80000000ULL ? static_cast<long long>(u) - 0x100000000LL : static_cast<long long>(u);
    };
    auto intOf = [&](const std::vector<BitTok>& tokens) -> std::optional<long long> {
        if (tokens.size() != 1) return std::nullopt;
        const BitTok& tok = tokens[0];
        if (tok.kind == "num") return parseLiteralText(tok.text);
        if (tok.kind == "id") {
            const auto it = consts.find(tok.text);
            if (it != consts.end()) return it->second;
            return std::nullopt;
        }
        if (tok.kind == "atom") {
            std::string text = trim(tok.text);
            while (startsWith(text, "(") && endsWith(text, ")")) text = trim(text.substr(1, text.size() - 2));
            static const std::regex dec = compileRe(R"rx(-?\d+)rx");
            if (fullMatch(text, dec)) {
                try {
                    return std::stoll(text);
                } catch (...) {
                    return std::nullopt;
                }
            }
            const auto it = consts.find(text);
            if (it != consts.end()) return it->second;
            return std::nullopt;
        }
        return std::nullopt;
    };
    auto makeBinary = [&](const std::string& kind, const std::string& lhs, const std::string& rhs,
                          const std::vector<BitTok>& lhsTokens,
                          const std::vector<BitTok>& rhsTokens) -> std::string {
        const auto lvo = intOf(lhsTokens), rvo = intOf(rhsTokens);
        if (lvo && rvo) {
            const long long lv = *lvo, rv = *rvo;
            if (kind == "and") return "(" + std::to_string(signed32(lv & rv)) + ")";
            if (kind == "or") return "(" + std::to_string(signed32(lv | rv)) + ")";
            if (kind == "xor") return "(" + std::to_string(signed32(lv ^ rv)) + ")";
            if (kind == "shl") {
                if (rv >= 0 && rv < 32)
                    return "(" + std::to_string(signed32(static_cast<long long>(
                               static_cast<unsigned long long>(lv) << rv))) + ")";
                return "(0)";
            }
            if (kind == "shr") {
                if (rv >= 0 && rv < 32) return "(" + std::to_string(signed32(lv >> rv)) + ")";
                return "(0)";
            }
        }
        if (kind == "and") {
            const auto mask = literal(rhsTokens);
            if (mask) {
                if (*mask >= 0xFFFFFF) return "(" + lhs + ")";
                if (*mask == 0) return "(0)";
                if (((*mask) & (*mask + 1)) == 0) return "(" + lhs + " % " + std::to_string(*mask + 1) + ")";
                used.insert("and");
                return "(falconBitAnd(" + lhs + ", " + std::to_string(*mask) + "))";
            }
            used.insert("and");
            return "(falconBitAnd(" + lhs + ", " + rhs + "))";
        }
        if (kind == "or") {
            used.insert("or");
            return "(falconBitOr(" + lhs + ", " + rhs + "))";
        }
        if (kind == "xor") {
            used.insert("xor");
            return "(falconBitXor(" + lhs + ", " + rhs + "))";
        }
        if (kind == "shl") {
            const auto n = literal(rhsTokens);
            if (n) {
                if (*n < 24) return "(" + lhs + " * " + std::to_string(1LL << *n) + ")";
                return "(0)";
            }
            used.insert("shl");
            return "(falconShiftL(" + lhs + ", " + rhs + "))";
        }
        if (kind == "shr") {
            const auto n = literal(rhsTokens);
            if (n) {
                if (*n > 0 && *n < 24) return "(" + lhs + " / " + std::to_string(1LL << *n) + ")";
                return *n == 0 ? "(" + lhs + ")" : std::string("(0)");
            }
            used.insert("shr");
            return "(falconShiftR(" + lhs + ", " + rhs + "))";
        }
        return rhs;
    };

    std::function<std::vector<BitTok>(std::vector<BitTok>)> lowerList =
        [&](std::vector<BitTok> tokens) -> std::vector<BitTok> {
        std::vector<BitTok> out;
        std::size_t i = 0;
        while (i < tokens.size()) {
            const BitTok tok = tokens[i];
            if (tok.kind == "punct" && (tok.text == "(" || tok.text == "[")) {
                const auto j = bitMatch(tokens, i);
                if (j) {
                    std::vector<BitTok> inner(tokens.begin() + static_cast<std::ptrdiff_t>(i + 1),
                                              tokens.begin() + static_cast<std::ptrdiff_t>(*j));
                    inner = lowerList(std::move(inner));
                    const std::string text = tok.text + bitRender(inner, true) + tokens[*j].pre + tokens[*j].text;
                    out.emplace_back("atom", text, tok.pre);
                    i = *j + 1;
                    continue;
                }
            }
            if (tok.kind == "punct" && tok.text == "{") {
                const auto j = bitMatch(tokens, i);
                if (j) {
                    std::vector<BitTok> inner(tokens.begin() + static_cast<std::ptrdiff_t>(i + 1),
                                              tokens.begin() + static_cast<std::ptrdiff_t>(*j));
                    inner = lowerList(std::move(inner));
                    const std::string text = "{" + bitRender(inner, true) + tokens[*j].pre + "}";
                    out.emplace_back("block", text, tok.pre);
                    i = *j + 1;
                    continue;
                }
            }
            out.push_back(tok);
            ++i;
        }
        tokens = std::move(out);

        // compound assignments
        while (true) {
            long long idx = -1;
            for (std::size_t k = 0; k < tokens.size(); ++k)
                if (tokens[k].kind == "op" &&
                    (tokens[k].text == "|=" || tokens[k].text == "&=" || tokens[k].text == "^=" ||
                     tokens[k].text == "<<=" || tokens[k].text == ">>=")) {
                    idx = static_cast<long long>(k);
                    break;
                }
            if (idx < 0) break;
            long long l = idx;
            while (l > 0) {
                const BitTok& prev = tokens[static_cast<std::size_t>(l - 1)];
                if (prev.kind == "id" && !bitStopKw().count(prev.text)) --l;
                else if (prev.kind == "punct" && prev.text == ".") --l;
                else if (prev.kind == "atom" && startsWith(prev.text, "[")) --l;
                else break;
            }
            std::size_t r = static_cast<std::size_t>(idx) + 1;
            while (r < tokens.size() && operandBack(tokens[r], 0)) ++r;
            if (l == idx || r == static_cast<std::size_t>(idx) + 1) {
                tokens[static_cast<std::size_t>(idx)] =
                    BitTok("id", tokens[static_cast<std::size_t>(idx)].text, tokens[static_cast<std::size_t>(idx)].pre);
                continue;
            }
            static const std::unordered_map<std::string, std::string> opText = {
                {"|=", "|"}, {"&=", "&"}, {"^=", "^"}, {"<<=", "<<"}, {">>=", ">>"}};
            const std::string ot = opText.at(tokens[static_cast<std::size_t>(idx)].text);
            std::vector<BitTok> lhs, copy, middle;
            for (std::size_t k = static_cast<std::size_t>(l); k < static_cast<std::size_t>(idx); ++k) {
                const std::size_t rel = k - static_cast<std::size_t>(l);
                lhs.emplace_back(tokens[k].kind, tokens[k].text, rel == 0 ? tokens[k].pre : std::string());
                copy.emplace_back(tokens[k].kind, tokens[k].text, rel == 0 ? std::string(" ") : tokens[k].pre);
            }
            middle.emplace_back("op", "=", " ");
            middle.insert(middle.end(), copy.begin(), copy.end());
            middle.emplace_back("op", ot, " ");
            for (std::size_t k = static_cast<std::size_t>(idx) + 1; k < r; ++k) middle.push_back(tokens[k]);
            std::vector<BitTok> replacement = lhs;
            replacement.insert(replacement.end(), middle.begin(), middle.end());
            tokens.erase(tokens.begin() + l, tokens.begin() + static_cast<std::ptrdiff_t>(r));
            tokens.insert(tokens.begin() + l, replacement.begin(), replacement.end());
        }

        // ~
        while (true) {
            long long idx = -1;
            for (long long k = static_cast<long long>(tokens.size()) - 1; k >= 0; --k)
                if (tokens[static_cast<std::size_t>(k)].kind == "op" &&
                    tokens[static_cast<std::size_t>(k)].text == "~") {
                    idx = k;
                    break;
                }
            if (idx < 0) break;
            const long long end = consumePostfix(tokens, static_cast<std::size_t>(idx) + 1);
            if (end <= idx + 1) {
                tokens[static_cast<std::size_t>(idx)] =
                    BitTok("id", "~", tokens[static_cast<std::size_t>(idx)].pre);
                continue;
            }
            std::vector<BitTok> operandToks(tokens.begin() + idx + 1, tokens.begin() + static_cast<std::ptrdiff_t>(end));
            const std::string operand = bitRender(operandToks);
            const auto cv = intOf(operandToks);
            BitTok repl =
                cv ? BitTok("atom", "(" + std::to_string(signed32(~*cv)) + ")", tokens[static_cast<std::size_t>(idx)].pre)
                   : BitTok("atom", "(falconBitNot(" + operand + "))", tokens[static_cast<std::size_t>(idx)].pre);
            if (!cv) used.insert("not");
            tokens.erase(tokens.begin() + idx, tokens.begin() + static_cast<std::ptrdiff_t>(end));
            tokens.insert(tokens.begin() + idx, repl);
        }

        struct Pass {
            const char* kind;
            std::vector<std::string> ops;
            int prec;
        };
        const std::vector<Pass> passes = {
            {"shift", {"<<", ">>"}, 10}, {"and", {"&"}, 7}, {"xor", {"^"}, 6}, {"or", {"|"}, 5}};
        for (const Pass& pass : passes) {
            while (true) {
                long long idx = -1;
                for (std::size_t k = 0; k < tokens.size(); ++k) {
                    if (tokens[k].kind == "op" &&
                        std::find(pass.ops.begin(), pass.ops.end(), tokens[k].text) != pass.ops.end()) {
                        idx = static_cast<long long>(k);
                        break;
                    }
                }
                if (idx < 0) break;
                long long l = idx;
                while (l > 0 && operandBack(tokens[static_cast<std::size_t>(l - 1)], pass.prec)) --l;
                std::size_t r = static_cast<std::size_t>(idx) + 1;
                while (r < tokens.size() && operandBack(tokens[r], pass.prec)) ++r;
                if (l == idx || r == static_cast<std::size_t>(idx) + 1) {
                    tokens[static_cast<std::size_t>(idx)] = BitTok(
                        "id", tokens[static_cast<std::size_t>(idx)].text, tokens[static_cast<std::size_t>(idx)].pre);
                    continue;
                }
                std::vector<BitTok> lhsToks(tokens.begin() + l, tokens.begin() + idx);
                std::vector<BitTok> rhsToks(tokens.begin() + idx + 1, tokens.begin() + static_cast<std::ptrdiff_t>(r));
                const std::string lhs = bitRender(lhsToks);
                const std::string rhs = bitRender(rhsToks);
                const std::string opKind =
                    std::string(pass.kind) == "shift"
                        ? (tokens[static_cast<std::size_t>(idx)].text == "<<" ? "shl" : "shr")
                        : pass.kind;
                const std::string repl = makeBinary(opKind, lhs, rhs, lhsToks, rhsToks);
                const BitTok atom("atom", repl, tokens[static_cast<std::size_t>(l)].pre);
                tokens.erase(tokens.begin() + l, tokens.begin() + static_cast<std::ptrdiff_t>(r));
                tokens.insert(tokens.begin() + l, atom);
            }
        }
        return tokens;
    };

    std::string tail;
    std::vector<BitTok> tokens = bitLex(srcIn, tail);
    const std::vector<BitTok> lowered = lowerList(std::move(tokens));
    const std::string result = bitRender(lowered, true) + tail;
    if (used.empty()) return result;

    auto overloads = [](const std::string& name, const std::string& scalar) {
        std::string text = "int " + name + "(int a, int b) { " + scalar + " }\n";
        for (int w = 2; w <= 4; ++w) {
            const std::string wd = std::to_string(w);
            const std::string cs = std::string("xyzw").substr(0, static_cast<std::size_t>(w));
            auto callCC = [&](const std::string& av, const std::string& bv, bool bIsVec, bool aIsVec) {
                std::vector<std::string> parts;
                for (char c : cs) {
                    const std::string a = aIsVec ? av + "." + c : av;
                    const std::string b = bIsVec ? bv + "." + c : bv;
                    parts.push_back(name + "(" + a + ", " + b + ")");
                }
                return join(parts, ", ");
            };
            text += "ivec" + wd + " " + name + "(ivec" + wd + " a, ivec" + wd + " b) { return ivec" + wd + "(" +
                    callCC("a", "b", true, true) + "); }\n";
            text += "ivec" + wd + " " + name + "(ivec" + wd + " a, int b) { return ivec" + wd + "(" +
                    callCC("a", "b", false, true) + "); }\n";
            text += "ivec" + wd + " " + name + "(int a, ivec" + wd + " b) { return ivec" + wd + "(" +
                    callCC("a", "b", true, false) + "); }\n";
        }
        return text;
    };

    std::string helpers;
    if (used.count("and"))
        helpers += overloads("falconBitAnd",
                             "int r = 0; int p = 1; for (int i = 0; i < 24; ++i) { "
                             "r += ((a - (a / 2) * 2) * (b - (b / 2) * 2)) * p; a = a / 2; b = b / 2; p = p * 2; } return r;");
    if (used.count("or"))
        helpers += overloads("falconBitOr",
                             "int r = 0; int p = 1; for (int i = 0; i < 24; ++i) { "
                             "int aa = a - (a / 2) * 2; int bb = b - (b / 2) * 2; if (aa + bb > 0) r += p; "
                             "a = a / 2; b = b / 2; p = p * 2; } return r;");
    if (used.count("xor"))
        helpers += overloads("falconBitXor",
                             "int r = 0; int p = 1; for (int i = 0; i < 24; ++i) { "
                             "int aa = a - (a / 2) * 2; int bb = b - (b / 2) * 2; if (aa != bb) r += p; "
                             "a = a / 2; b = b / 2; p = p * 2; } return r;");
    if (used.count("shl")) helpers += overloads("falconShiftL", "return int(float(a) * exp2(float(b)));");
    if (used.count("shr")) helpers += overloads("falconShiftR", "return int(floor(float(a) / exp2(float(b))));");
    if (used.count("not")) {
        helpers += "int falconBitNot(int a) { return 16777215 - (a % 16777216); }\n";
        for (int w = 2; w <= 4; ++w) {
            const std::string wd = std::to_string(w);
            const std::string cs = std::string("xyzw").substr(0, static_cast<std::size_t>(w));
            std::vector<std::string> parts;
            for (char c : cs) parts.push_back("falconBitNot(a." + std::string(1, c) + ")");
            helpers += "ivec" + wd + " falconBitNot(ivec" + wd + " a) { return ivec" + wd + "(" + join(parts, ", ") +
                       "); }\n";
        }
    }
    return declare(result, helpers);
}

// ---- signed_integers ---------------------------------------------------------------------------

static std::string signedIntegers(std::string src) {
    src = subRe(src, compileRe(R"rx(\buintBitsToFloat\s*\(\s*(?:0[xX]7[fF]800000|2139095040)[uU]?\s*\))rx"),
                "3.402823466e38");
    src = subRe(src, compileRe(R"rx(\buintBitsToFloat\s*\(\s*(?:0[xX][fF][fF]800000|4286578688)[uU]?\s*\))rx"),
                "-3.402823466e38");
    const std::string code = stripComments(src);
    const bool fields = anyMatch(code, compileRe(R"rx(\bbitfield(?:Insert|Extract)\b)rx"));
    std::string helpers;
    if (searchRe(code, compileRe(R"rx(\bfloatBitsToUint\b)rx"))) {
        helpers += "uint falconFloatBitsToUint(float x) { return uint(clamp(floor(x * 8388607.0 + 0.5) + "
                   "8388608.0, 0.0, 16777215.0)); }\n";
        for (int w = 2; w <= 4; ++w) {
            const std::string wd = std::to_string(w);
            const std::string cs = std::string("xyzw").substr(0, static_cast<std::size_t>(w));
            std::vector<std::string> parts;
            for (char c : cs) parts.push_back("falconFloatBitsToUint(x." + std::string(1, c) + ")");
            helpers += "uvec" + wd + " falconFloatBitsToUint(vec" + wd + " x) { return uvec" + wd + "(" +
                       join(parts, ", ") + "); }\n";
        }
        src = subRe(src, compileRe(R"rx(\bfloatBitsToUint\b)rx"), "falconFloatBitsToUint");
    }
    if (searchRe(code, compileRe(R"rx(\buintBitsToFloat\b)rx"))) {
        helpers += "float falconUintBitsToFloat(uint u) { return (float(u) - 8388608.0) / 8388607.0; }\n";
        for (int w = 2; w <= 4; ++w) {
            const std::string wd = std::to_string(w);
            const std::string cs = std::string("xyzw").substr(0, static_cast<std::size_t>(w));
            std::vector<std::string> parts;
            for (char c : cs) parts.push_back("falconUintBitsToFloat(u." + std::string(1, c) + ")");
            helpers += "vec" + wd + " falconUintBitsToFloat(uvec" + wd + " u) { return vec" + wd + "(" +
                       join(parts, ", ") + "); }\n";
        }
        src = subRe(src, compileRe(R"rx(\buintBitsToFloat\b)rx"), "falconUintBitsToFloat");
    }
    const std::vector<std::pair<std::string, std::string>> packs = {
        {"packHalf2x16",
         "uint falconPackHalf2x16(vec2 v) { int a = int(clamp(floor(v.x * 1024.0 + 2048.5), 0.0, 4095.0)); "
         "int b = int(clamp(floor(v.y * 1024.0 + 2048.5), 0.0, 4095.0)); return uint(a * 4096 + b); }\n"},
        {"unpackHalf2x16",
         "vec2 falconUnpackHalf2x16(uint u) { return vec2((float(u / 4096) - 2048.0) / 1024.0, "
         "(float(u % 4096) - 2048.0) / 1024.0); }\n"},
        {"packUnorm2x16",
         "uint falconPackUnorm2x16(vec2 v) { int a = int(floor(clamp(v.x, 0.0, 1.0) * 4095.0 + 0.5)); "
         "int b = int(floor(clamp(v.y, 0.0, 1.0) * 4095.0 + 0.5)); return uint(a * 4096 + b); }\n"},
        {"unpackUnorm2x16",
         "vec2 falconUnpackUnorm2x16(uint u) { return vec2(float(u / 4096), float(u % 4096)) / 4095.0; }\n"},
        {"packUnorm4x8",
         "uint falconPackUnorm4x8(vec4 v) { ivec4 q = ivec4(floor(clamp(v, 0.0, 1.0) * 63.0 + 0.5)); "
         "return uint(q.x * 262144 + q.y * 4096 + q.z * 64 + q.w); }\n"},
        {"unpackUnorm4x8",
         "vec4 falconUnpackUnorm4x8(uint u) { return vec4(float((u / 262144) % 64), float((u / 4096) % 64), "
         "float((u / 64) % 64), float(u % 64)) / 63.0; }\n"},
    };
    for (const auto& [name, body] : packs) {
        if (searchRe(code, compileRe(R"rx(\b)rx" + name + R"rx(\b)rx"))) {
            helpers += body;
            src = subRe(src, compileRe(R"rx(\b)rx" + name + R"rx(\b)rx"),
                        "falcon" + std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])))) +
                            name.substr(1));
        }
    }
    if (!helpers.empty()) src = declare(src, helpers);
    src = subRe(src, compileRe(R"rx(\buint\b)rx"), "int");
    src = subRe(src, compileRe(R"rx(\buvec([234])\b)rx"), "ivec\\1");
    src = subRe(src, compileRe(R"rx(\b(\d+|0x[0-9a-fA-F]+)[uU]\b)rx"), "\\1");
    src = dropTwins(src);
    src = lowerBitwise(src);
    if (!fields) return src;
    helpers = "int falconBfe(int v, int o, int n) { return (v / int(exp2(float(o)) + 0.5)) % int(exp2(float(n)) + 0.5); }\n"
              "int falconBfi(int b, int i, int o, int n) { int p = int(exp2(float(o)) + 0.5); "
              "return b + ((i % int(exp2(float(n)) + 0.5)) - falconBfe(b, o, n)) * p; }\n";
    for (int w = 2; w <= 4; ++w) {
        const std::string wd = std::to_string(w);
        const std::string cs = std::string("xyzw").substr(0, static_cast<std::size_t>(w));
        std::vector<std::string> parts;
        for (char c : cs) parts.push_back("falconBfe(v." + std::string(1, c) + ", o, n)");
        helpers += "ivec" + wd + " falconBfe(ivec" + wd + " v, int o, int n) { return ivec" + wd + "(" + join(parts, ", ") +
                   "); }\n";
    }
    src = subRe(src, compileRe(R"rx(\bbitfieldInsert\b)rx"), "falconBfi");
    src = subRe(src, compileRe(R"rx(\bbitfieldExtract\b)rx"), "falconBfe");
    return declare(src, helpers);
}

// ---- rewrite_switches / raw_lightmap / mask_waving ---------------------------------------------

static std::string rewriteSwitches(std::string src) {
    int counter = 0;
    std::size_t at = 0;
    const std::regex pattern = compileRe(R"rx(\bswitch\s*\(([^()]*)\)\s*\{)rx");
    while (true) {
        Match m;
        if (!searchRe(src, pattern, &m, at)) return src;
        const std::size_t start = m.pos;
        const std::size_t openAt = m.end() - 1;
        const std::size_t end = closingBrace(src, openAt);
        const std::string inner = src.substr(openAt + 1, end - openAt - 1);
        const auto labels = finditer(inner, compileRe(R"rx(\b(?:case\s+([^:]+?)\s*:|default\s*:))rx"));
        if (labels.empty()) {
            at = end + 1;
            continue;
        }
        std::vector<std::pair<std::string, std::string>> parts;
        std::string defaultChunk;
        bool hasDefault = false;
        bool ok = true;
        for (std::size_t i = 0; i < labels.size(); ++i) {
            const std::size_t stop = i + 1 < labels.size() ? labels[i + 1].pos : inner.size();
            const std::string chunk = trim(inner.substr(labels[i].pos + labels[i].len, stop - (labels[i].pos + labels[i].len)));
            if (!fullMatch(chunk, compileRe(R"rx(return\b[^;]*;)rx"))) {
                ok = false;
                break;
            }
            if (!labels[i].has(1)) {
                defaultChunk = chunk;
                hasDefault = true;
            } else {
                parts.emplace_back(labels[i].str(1), chunk);
            }
        }
        if (!ok || parts.empty()) {
            at = end + 1;
            continue;
        }
        const std::string name = "falconSwitch" + std::to_string(counter);
        ++counter;
        std::string code = "{ int " + name + " = int(" + m.str(1) + "); ";
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (i) code += " ";
            code += (i == 0 ? "if" : "else if");
            code += " (" + name + " == int(" + parts[i].first + ")) { " + parts[i].second + " }";
        }
        if (hasDefault) code += " else { " + defaultChunk + " }";
        code += " }";
        src = src.substr(0, start) + code + src.substr(end + 1);
        at = start + code.size();
    }
}

static std::string rawLightmap(std::string src) {
    const std::regex re = compileRe(
        R"rx((#define gl_MultiTexCoord1 vec4\()([^\n]*?) \* 0\.9375 \+ 0\.03125(?:, ([^\n]*?) \* 0\.9375 \+ 0\.03125)?(, 0\.0, 1\.0\)))rx");
    int found = 0;
    src = subRe(src, re, [&](const Match& m) {
        ++found;
        return m.str(1) + m.str(2) + " * 240.0" + (m.str(3).empty() ? "" : ", " + m.str(3) + " * 240.0") + m.str(4);
    });
    if (found) {
        const std::string lightmap =
            "mat4(vec4(0.00390625, 0.0, 0.0, 0.0), vec4(0.0, 0.00390625, 0.0, 0.0), "
            "vec4(0.0, 0.0, 0.00390625, 0.0), vec4(0.03125, 0.03125, 0.03125, 1.0))";
        src = replaceAll(src, "mat4[4](mat4(1.0), mat4(1.0),", "mat4[4](mat4(1.0), " + lightmap + ",");
    }
    return src;
}

static std::string maskWaving(std::string src) {
    if (src.find("mc_Entity") == std::string::npos ||
        !searchRe(src, compileRe(R"rx(\bvec3\s+calcMove\w+\s*\()rx")))
        return src;
    std::vector<Match> calls;
    for (const Match& m : finditer(src, compileRe(R"rx(\bcalcMove[A-Z]\w*\s*\()rx"))) {
        const std::string prefix = src.substr(0, m.pos);
        if (!searchRe(prefix, compileRe(R"rx(\bvec3\s+$)rx"))) calls.push_back(m);
    }
    std::set<long long> ids;
    for (const Match& m : calls) {
        bool hasGuard = false;
        std::size_t guardOpen = 0, guardEnd = 0;
        const std::string prefix = src.substr(0, m.pos);
        for (const Match& cond : finditer(prefix, compileRe(R"rx(\bif\s*\()rx"))) {
            const std::size_t openAt = cond.end() - 1;
            const std::size_t end = closingBrace(src, openAt);
            if (end < m.pos) {
                guardOpen = openAt;
                guardEnd = end;
                hasGuard = true;
            }
        }
        if (hasGuard) {
            for (const std::string& n : findall(
                     src.substr(guardOpen, guardEnd + 1 - guardOpen),
                     compileRe(R"rx(\bmc_Entity\s*\.\s*x\s*==\s*(\d+))rx"), 1))
                ids.insert(std::stoll(n));
        }
    }
    if (ids.empty()) return src;
    for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
        const Match& m = *it;
        const std::size_t end = closingBrace(src, m.end() - 1) + 1;
        src = src.substr(0, m.pos) + "(" + src.substr(m.pos, end - m.pos) + " * falconWaveMask(mc_Entity.x))" +
              src.substr(end);
    }
    std::vector<std::string> mask;
    for (long long n : ids) mask.push_back("step(abs(id - " + std::to_string(n) + ".0), 0.5)");
    return declare(src, "float falconWaveMask(float id) { return " + join(mask, " + ") + "; }\n");
}

// ---- lower_ssbo / lower_images / trim_outputs --------------------------------------------------

static std::string lowerSsbo(std::string src, std::vector<std::string>& notes) {
    const std::regex block =
        compileRe(R"rx(layout\s*\(\s*std430[^)]*\)\s*[^;{}]*?\bbuffer\b[^{]*\{([\s\S]*?)\}\s*(?:\w+\s*)?;)rx");
    std::string globals, inits;
    const auto blocks = finditer(src, block);
    for (auto it = blocks.rbegin(); it != blocks.rend(); ++it) {
        const Match& m = *it;
        const std::string body = m.str(1);
        std::vector<std::pair<std::string, std::string>> fields;
        for (const Match& f : finditer(
                 body, compileRe(R"rx(([A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)?)\s+(\w+)\s*(?:\[[^\]]*\])?\s*;)rx")))
            fields.emplace_back(trim(f.str(1)), f.str(2));
        std::vector<std::string> names;
        for (const auto& f : fields) names.push_back(f.second);
        src = src.substr(0, m.pos) + src.substr(m.pos + m.len);
        auto has = [&](const std::string& n) {
            return std::find(names.begin(), names.end(), n) != names.end();
        };
        if (has("frameSunLight")) {
            for (const auto& [typ, name] : fields) globals += typ + " " + name + ";\n";
            auto uni = [&](const std::string& name, const std::string& fallback) {
                return hasUniform(src, name) ? name : fallback;
            };
            const std::string up = uni("upPosition", "vec3(0.0, 1.0, 0.0)");
            const std::string sun = uni("sunPosition", "vec3(0.0, 1.0, 0.0)");
            const std::string moon = uni("moonPosition", "vec3(0.0, -1.0, 0.0)");
            const std::string rain = uni("rainStrength", "0.0");
            inits += "vec3 falconSUp = normalize(" + up + "); vec3 falconSSun = normalize(" + sun +
                     "); vec3 falconSMoon = normalize(" + moon + "); " +
                     "float falconSSunAlt = dot(falconSSun, falconSUp); float falconSRain = " + rain + "; " +
                     "float falconSDay = smoothstep(-0.12, 0.18, falconSSunAlt); " +
                     "frameSunView = vec4(falconSSun, falconSSunAlt); frameMoonView = vec4(falconSMoon, "
                     "dot(falconSMoon, falconSUp)); " +
                     "frameUpView = vec4(falconSUp, max(falconSDay, 0.05)); " +
                     "frameSunLight = vec4(vec3(1.0, 0.94, 0.84) * (0.95 * falconSDay * (1.0 - 0.55 * falconSRain)), "
                     "0.68); " +
                     "frameMoonLight = vec4(vec3(0.06, 0.08, 0.14) * (0.8 * (1.0 - falconSDay)), 0.08); " +
                     "frameSkyAmbient = vec4(mix(vec3(0.03, 0.045, 0.09), vec3(0.34, 0.45, 0.68), falconSDay) * (1.0 - "
                     "0.45 * falconSRain), 0.35); " +
                     "frameShadowSelection = vec4(falconSDay > 0.4 ? 1.0 : 0.0, 1.0, mix(0.10, 1.0, falconSDay), "
                     "mix(0.34, 0.12, falconSDay)); " +
                     "frameWeatherDayA = vec4(0.42, 0.0, 0.35, 0.25); frameWeatherDayB = vec4(1.0, 1.0, 1.0, 1.0); "
                     "frameWeatherDrift = vec4(0.0); ";
        } else if (has("shadowCurve")) {
            src = subRe(src, compileRe(R"rx(\bshadowRows\b)rx"), "mat2(1.0, 0.0, 0.0, 1.0)");
            src = replaceIndexed(src, "shadowCurve", [](const std::string& e) { return "falconSSShadowCurve(" + e + ")"; });
            src = replaceIndexed(src, "shadowShapePrefix", [](const std::string&) { return std::string("0u"); });
            src = replaceIndexed(src, "shadowDemand", [](const std::string&) { return std::string("uvec2(0u)"); });
            src = replaceIndexed(src, "shadowPeaks", [](const std::string&) { return std::string("0u"); });
            globals += "vec2 falconSSShadowCurve(int i) { float k = float(i - (i / 1024) * 1024); return vec2(k / 512.0 - "
                       "1.0, 1.0); }\n";
        } else {
            static const std::unordered_map<std::string, std::string> zeroMap = {
                {"uint", "0u"}, {"int", "0"}, {"uvec2", "uvec2(0u)"}, {"uvec3", "uvec3(0u)"},
                {"uvec4", "uvec4(0u)"}, {"vec2", "vec2(0.0)"}, {"vec3", "vec3(0.0)"}, {"vec4", "vec4(0.0)"}};
            for (const auto& [typ, name] : fields) {
                if (src.find(name) == std::string::npos) continue;
                const std::regex indexedRe = compileRe(escapeRe(name) + R"rx(\s*\[)rx");
                if (searchLBOne(src, indexedRe)) {
                    const std::string zero = zeroMap.count(typ) ? zeroMap.at(typ) : "0";
                    src = replaceIndexed(src, name, [&](const std::string&) { return zero; });
                }
                const std::regex lenRe = compileRe(escapeRe(name) + R"rx(\s*\.\s*length\s*\(\s*\))rx");
                std::string out;
                std::size_t last = 0, at = 0;
                while (at <= src.size()) {
                    Match mm;
                    if (!searchRe(src, lenRe, &mm, at)) break;
                    if (mm.pos == 0 || !isWordOrDotChar(src[mm.pos - 1])) {
                        out.append(src, last, mm.pos - last);
                        out += "0";
                        last = mm.pos + mm.len;
                        at = mm.pos + mm.len;
                    } else {
                        at = mm.pos + 1;
                    }
                }
                out.append(src, last, std::string::npos);
                src = out;
                notes.push_back("SSBO field " + name + " reads fallback zero");
            }
        }
        if (names.empty()) notes.push_back("unparsed SSBO block");
    }
    if (!globals.empty()) src = declare(src, globals);
    if (!inits.empty()) {
        static const std::regex mainOpen =
            compileRe(R"rx(^([ \t]*void\s+main\s*\(\s*(?:void)?\s*\)\s*\{))rx", true);
        src = subRe(
            src, mainOpen, [&](const Match& m) { return m.str(1) + " " + inits; }, 1);
    }
    return src;
}

static std::string lowerImages(std::string src, std::vector<std::string>& notes) {
    const std::regex decl = compileRe(
        R"rx(^[ \t]*layout\s*\([^)]*\)\s*(?:(?:coherent|writeonly|readonly|volatile|uniform)\s+)*([ui]?image2D)\s+(\w+)\s*;[ \t]*\n?)rx",
        true);
    std::vector<std::string> imageNames;
    std::unordered_map<std::string, std::string> images;
    for (const Match& m : finditer(src, decl)) {
        if (!images.count(m.str(2))) imageNames.push_back(m.str(2));
        images[m.str(2)] = m.str(1);
    }
    if (images.empty()) return src;
    StringSet samplers;
    for (const Match& m : finditer(
             src, compileRe(R"rx(\buniform\s+(?:(?:highp|mediump|lowp)\s+)?[ui]?sampler2D\s+([\w\s,]+);)rx")))
        for (const std::string& n : splitChar(m.str(1), ',')) samplers.insert(trim(n));
    src = subRe(src, decl, "");
    std::unordered_map<std::string, std::string> mapped;
    for (const std::string& name : imageNames) {
        const std::string& kind = images.at(name);
        (void)kind;
        std::string cand;
        if (startsWith(name, "img") && name.size() > 3) {
            cand = std::string(1, static_cast<char>(std::tolower(static_cast<unsigned char>(name[3])))) + name.substr(4);
        } else if (startsWith(name, "colorimg")) {
            cand = "colortex" + name.substr(8);
        }
        if (!samplers.count(cand) && startsWith(name, "img") && name.size() > 3) {
            const std::string suffix = toLower(name.substr(3));
            std::vector<std::string> matches;
            for (const std::string& s : samplers)
                if (endsWith(toLower(s), suffix)) matches.push_back(s);
            std::sort(matches.begin(), matches.end());
            if (matches.size() == 1) cand = matches[0];
        }
        if (!cand.empty() && samplers.count(cand)) mapped[name] = cand;
        else notes.push_back("image " + name + " reads fallback zero");
    }
    auto zero = [](const std::string& kind) {
        if (kind == "uimage2D") return std::string("uvec4(0u)");
        if (kind == "iimage2D") return std::string("ivec4(0)");
        return std::string("vec4(0.0)");
    };
    const auto calls = finditer(src, compileRe(R"rx(\b(imageLoad|imageStore|imageAtomic\w*)\s*\()rx"));
    for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
        const Match& m = *it;
        const std::string fn = m.str(1);
        const std::size_t openAt = m.end() - 1;
        const std::size_t end = closingBrace(src, openAt);
        const std::vector<std::string> args = splitArgs(src.substr(openAt + 1, end - openAt - 1));
        const std::string name = args.empty() ? std::string() : trim(args[0]);
        const std::string kind = images.count(name) ? images.at(name) : "image2D";
        std::string repl;
        if (fn == "imageLoad") {
            if (mapped.count(name)) {
                const std::string arg1 = args.size() > 1 ? trim(args[1]) : std::string();
                const std::string fetch = "texelFetch(" + mapped.at(name) + ", " + arg1 + ", 0)";
                if (kind == "uimage2D") repl = "uvec4(" + fetch + ")";
                else if (kind == "iimage2D") repl = "ivec4(" + fetch + ")";
                else repl = fetch;
            } else {
                repl = zero(kind);
            }
        } else if (fn == "imageStore") {
            repl = "falconImageNoop(" + (args.size() > 2 ? trim(args[2]) : std::string()) + ")";
        } else {
            repl = "falconImageNoop(0)";
            notes.push_back(fn + "(" + name + ") dropped");
        }
        src = src.substr(0, m.pos) + repl + src.substr(end + 1);
    }
    if (searchRe(src, compileRe(R"rx(\bimageSize\s*\()rx"))) {
        src = subRe(src, compileRe(R"rx(\bimageSize\s*\(\s*\w+\s*\))rx"), "ivec2(int(viewWidth), int(viewHeight))");
        std::string moved;
        for (const char* vn : {"viewWidth", "viewHeight"}) {
            const std::string name = vn;
            const std::regex d = compileRe(
                R"rx(^[ \t]*uniform\s+(?:(?:lowp|mediump|highp)\s+)?(?:float|int)\s+)rx" + name + R"rx(\s*;[ \t]*\n?)rx",
                true);
            Match m;
            if (searchRe(src, d, &m)) {
                moved += trim(m.str(0)) + "\n";
                src = src.substr(0, m.pos) + src.substr(m.pos + m.len);
            } else {
                moved += "uniform float " + name + ";\n";
            }
        }
        src = declare(src, moved);
    }
    const std::string helpers =
        "void falconImageNoop(vec4 v) {}\nvoid falconImageNoop(ivec4 v) {}\nvoid falconImageNoop(int v) {}\n";
    if (src.find("falconImageNoop") != std::string::npos) src = declare(src, helpers);
    return src;
}

static std::string trimOutputs(const std::string& src) {
    return subRe(
        src, compileRe(R"rx(^([ \t]*)layout\s*\(\s*location\s*=\s*(\d+)\s*\)\s*out\s+)rx", true),
        [](const Match& m) { return std::stoi(m.str(2)) < 4 ? m.str(0) : m.str(1); });
}

static std::string pyList(const std::vector<int>& v) {
    std::vector<std::string> parts;
    for (int i : v) parts.push_back(std::to_string(i));
    return "[" + join(parts, ", ") + "]";
}

// ---- fix_glsl ----------------------------------------------------------------------------------

std::string fixGlsl(const std::string& srcIn, const std::string& stage, bool clipVarying,
                    std::vector<std::string>& notes) {
    std::string src = srcIn;
    if (stage == "frag") src = trimOutputs(src);
    if (searchRe(stripComments(src),
                 compileRe(R"rx(\b(?:gl_VertexID\s*<<|imageSize|imageAtomic\w*|imageLoad|imageStore|\b[A-Za-z_]\w*\s*\[[^\]]+\]\s*\[[^\]]+\]))rx")))
        src = subRe(src, compileRe(R"rx(^#version\s+\d+(?:\s+\w+)?)rx", true), "#version 430 core", 1);
    if (searchRe(stripComments(src), compileRe(R"rx(\bu?n?pack(?:Unorm|Snorm|Half)(?:2x16|4x8)\b)rx")))
        src = subRe(src, compileRe(R"rx(^#version\s+\d+(?:\s+\w+)?)rx", true), "#version 430 core", 1);
    src = lowerSsbo(src, notes);
    src = lowerImages(src, notes);
    StringSet intSamplers;
    for (const Match& m :
         finditer(src, compileRe(R"rx(\buniform\s+(?:lowp\s+|mediump\s+|highp\s+)?([ui])sampler2D\s+([\w\s,]+);)rx"))) {
        (void)m.str(1);
        for (const std::string& n : splitChar(m.str(2), ',')) intSamplers.insert(trim(n));
    }
    if (!intSamplers.empty())
        src = subRe(src, compileRe(R"rx(\b[ui]sampler2D\b)rx"), "sampler2D");
    src = subRe(src, compileRe(R"rx(#define falconCorner [^\n]*)rx"), "layout(location = 0) in vec2 falconCorner;");
    if (stage == "vert") {
        src = rawLightmap(src);
        src = maskWaving(src);
    }
    if (searchRe(src, compileRe(R"rx(\bgl_VertexID\s*%\s*2\b)rx"))) {
        src = declare(subRe(src, compileRe(R"rx(\bgl_VertexID\s*%\s*2\b)rx"), "(int(falconCornerId) % 2)"),
                      "layout(location = 8) in float falconCornerId;\n");
    }
    if (src.find("gl_VertexID & 3") != std::string::npos) {
        src = declare(replaceAll(src, "gl_VertexID & 3", "int(falconCornerId)"),
                      "layout(location = 8) in float falconCornerId;\n");
    }
    {
        const std::regex corner =
            compileRe(R"rx(vec2\(\s*float\(\(gl_VertexID\s*<<\s*1\)\s*&\s*2\),\s*float\(gl_VertexID\s*&\s*2\)\s*\))rx");
        if (searchRe(src, corner))
            src = declare(subRe(src, corner, "falconCorner"), "layout(location = 0) in vec2 falconCorner;\n");
    }
    if (stage == "vert" && searchRe(src, compileRe(R"rx(\bgl_VertexID\b)rx"))) {
        const bool hadCorner = searchRe(src, compileRe(R"rx(\bfalconCornerId\b)rx"));
        src = subRe(src, compileRe(R"rx(\bgl_VertexID\b)rx"), "int(falconCornerId)");
        if (!hadCorner) src = declare(src, "layout(location = 8) in float falconCornerId;\n");
    }
    if (stage == "vert" && searchRe(src, compileRe(R"rx(\bgl_FrontColor\b)rx")) &&
        !searchRe(src, compileRe(R"rx(#define\s+gl_FrontColor\b)rx"))) {
        src = declare(subRe(src, compileRe(R"rx(\bgl_FrontColor\b)rx"), "falconFrontColor"),
                      "vec4 falconFrontColor;\n");
    }
    if (stage == "vert") {
        src = subRe(src,
                    compileRe(R"rx(^([ \t]*)(?:attribute|in)[ \t]+(float|int|vec[234])[ \t]+(\w+)[ \t]*;)rx", true),
                    [](const Match& m) { return m.str(1) + m.str(2) + " " + m.str(3) + " = " + m.str(2) + "(0);"; });
    }
    src = straySemicolons(src);
    src = subRe(src, compileRe(R"rx(\bfrac\b)rx"), "falconFrac");
    if (searchRe(src, compileRe(R"rx(\bfindLSB\s*\()rx"))) {
        src = subRe(src, compileRe(R"rx(\bfindLSB\b)rx"), "falconFindLSB");
        src = declare(src, "int falconFindLSB(int x) { for (int i = 0; i < 24; ++i) { "
                           "if ((x - (x / 2) * 2) != 0) return i; x = x / 2; } return -1; }\n");
    }
    if (searchRe(src, compileRe(R"rx(\bfindMSB\s*\()rx"))) {
        src = subRe(src, compileRe(R"rx(\bfindMSB\b)rx"), "falconFindMSB");
        src = declare(src, "int falconFindMSB(int x) { for (int i = 23; i >= 0; --i) { "
                           "if (floor(float(x) / exp2(float(i))) >= 1.0) return i; } return -1; }\n");
    }
    src = signedIntegers(src);
    src = rewriteSwitches(src);
    src = subRe(src, compileRe(R"rx(/\s*NoL\b(?!\s*[.(\[]))rx"), "/ (NoL == 0.0 ? 0.0001 : NoL)");
    {
        const std::string twoArgument = R"rx(\batan\s*(?=\((?:[^(),]|\((?:[^()]|\([^()]*\))*\))*,))rx";
        if (searchRe(src, compileRe(twoArgument))) {
            src = declare(subRe(src, compileRe(twoArgument), "falconAtan"),
                          "float falconAtan(float y, float x) { return atan(y, x == 0.0 && y == 0.0 ? 1.0 : x); }\n");
        }
    }
    src = subRe(src, compileRe(R"rx((scatterDepth\s*=\s*max\(scatterDepth,\s*pow\(shadows,[^;]*;))rx"),
                [](const Match& m) { return m.str(1) + " scatterDepth = clamp(scatterDepth, 0.0, 1.0);"; });
    src = compareShadows(src, notes);
    if (searchRe(src, compileRe(R"rx(\bshadow2DLod\s*\()rx"))) {
        src = subRe(src, compileRe(R"rx(\bshadow2DLod\b)rx"), "falconShadow2DLod");
        src = declare(src, "vec4 falconShadow2DLod(sampler2D s, vec3 c, float l) { return vec4(step(c.z, "
                           "textureLod(s, c.xy, l).r)); }\n");
    }
    {
        std::string s2 = explicitLod(src);
        // (explicit_lod also runs lower on textureProj/textureOffset rewritten names; keep the same order as the prototype)
        src = std::move(s2);
    }
    if (searchRe(src, compileRe(R"rx(\btextureQueryLevels\s*\()rx"))) {
        src = subRe(src, compileRe(R"rx(\btextureQueryLevels\b)rx"), "falconQueryLevels");
        src = declare(src,
                      "int falconQueryLevels(sampler2D s) { return 1; }\n"
                      "int falconQueryLevels(sampler3D s) { return 1; }\n"
                      "int falconQueryLevels(samplerCube s) { return 1; }\n"
                      "int falconQueryLevels(sampler2DArray s) { return 1; }\n");
    }
    if (searchRe(stripComments(src), compileRe(R"rx(\bnormalize\s*\()rx"))) {
        src = subRe(src, compileRe(R"rx(\bnormalize\b)rx"), "falconNormalize");
        src = declare(src, "#define falconNormalize(x) ((x) / max(length(x), 1e-20))\n");
    }
    for (const std::string& name :
         findall(src, compileRe(R"rx(^[ \t]*const\s+int\s+(\w+)\s*=)rx", true), 1))
        src = subRe(src, compileRe(R"rx(^#define )rx" + name + R"rx( \d+[ \t]*$)rx", true), "");
    if (stage == "frag" && src.find("gbufferModelView") != std::string::npos &&
        searchRe(src, compileRe(R"rx(\bgl_ModelViewMatrix\b)rx")))
        src = subRe(src, compileRe(R"rx(\bgl_ModelViewMatrix\b)rx"), "gbufferModelView");
    src = replaceAll(src, "(f & 1) == 0", "(f % 2) == 0");
    src = subRe(src, compileRe(R"rx(\bnew\b)rx"), "new_");

    for (const std::string& alias :
         findall(src, compileRe(R"rx(^[ \t]*#define[ \t]+(\w+)[ \t]+texelFetch[ \t]*$)rx", true), 1)) {
        src = subRe(src, compileRe(R"rx(^[ \t]*#define[ \t]+)rx" + alias + R"rx([ \t]+texelFetch[ \t]*$)rx", true), "");
        src = subRe(src, compileRe(R"rx(\b)rx" + alias + R"rx(\b)rx"), "texelFetch");
    }
    UniformMap samplers;
    {
        std::vector<std::string> order;
        for (const Match& m : finditer(
                 src, compileRe(R"rx(\buniform\s+(?:(?:lowp|mediump|highp)\s+)?sampler([23])D\s+([\w\s,]+);)rx"))) {
            for (const std::string& n : splitChar(m.str(2), ',')) {
                const std::string nm = trim(n);
                if (!samplers.count(nm)) order.push_back(nm);
                samplers[nm] = m.str(1);
            }
        }
    }
    StringSet fetched;
    StringSet params;
    src = passTexelSizes(src, samplers, fetched, params);
    UniformMap dims;
    for (const Match& m : finditer(src, compileRe(R"rx(\bsampler([23])D\s+(\w+))rx"))) dims[m.str(2)] = m.str(1);

    src = subRe(src, compileRe(R"rx(\btexelFetch\s*\(\s*(\w+)\s*,)rx"), [&](const Match& m) {
        const std::string name = m.str(1);
        if (!samplers.count(name) && !params.count(name)) {
            notes.push_back("texelFetch(" + name + ") not rewritten");
            return m.str(0);
        }
        if (samplers.count(name) && !params.count(name)) fetched.insert(name);
        const std::string fn = intSamplers.count(name) ? "falconFetchU" : "falconFetch";
        return fn + "(" + name + ", falconTexel_" + name + ",";
    });
    bool gathered = false;
    {
        const std::regex gatherRe = compileRe(R"rx(\btextureGather\s*\()rx");
        std::size_t at = 0;
        while (true) {
            Match m;
            if (!searchRe(src, gatherRe, &m, at)) break;
            const std::size_t openAt = m.end() - 1;
            const std::size_t end = closingBrace(src, openAt);
            const std::vector<std::string> args = splitArgs(src.substr(openAt + 1, end - openAt - 1));
            const std::string first = args.empty() ? std::string() : trim(args[0]);
            std::string repl;
            if (samplers.count(first) && samplers.at(first) == "2" && (args.size() == 2 || args.size() == 3)) {
                fetched.insert(first);
                const std::string comp = args.size() == 3 ? trim(args[2]) : "0";
                repl = "falconGatherComp(" + first + ", " + trim(args[1]) + ", falconTexel_" + first + ", " + comp + ")";
                gathered = true;
            } else {
                notes.push_back("textureGather(" + first + ") not rewritten");
                repl = m.str(0);
            }
            src = src.substr(0, m.pos) + repl + src.substr(end + 1);
            at = m.pos + repl.size();
        }
    }
    StringSet sized;
    for (const std::string& alias :
         findall(src, compileRe(R"rx(^[ \t]*#define[ \t]+(\w+)[ \t]+textureSize[ \t]*$)rx", true), 1)) {
        src = subRe(src, compileRe(R"rx(^[ \t]*#define[ \t]+)rx" + alias + R"rx([ \t]+textureSize[ \t]*$)rx", true), "");
        src = subRe(src, compileRe(R"rx(\b)rx" + alias + R"rx(\b)rx"), "textureSize");
    }
    src = subRe(src, compileRe(R"rx(\btextureSize\s*\(\s*(\w+)\s*,[^()]*\))rx"), [&](const Match& m) {
        const std::string name = m.str(1);
        if (!samplers.count(name) && !params.count(name)) {
            notes.push_back("textureSize(" + name + ") not rewritten");
            return m.str(0);
        }
        if (!params.count(name)) fetched.insert(name);
        const std::string d = samplers.count(name) ? samplers.at(name) : dims.at(name);
        sized.insert(d);
        return "falconSize(falconTexel_" + name + ")";
    });
    if (!fetched.empty() || !params.empty()) {
        std::set<std::string> usedDims;
        for (const std::string& n : fetched) usedDims.insert(samplers.at(n));
        for (const std::string& n : params) usedDims.insert(dims.at(n));
        std::string helpers;
        for (const std::string& d : usedDims)
            helpers += "vec4 falconFetch(sampler" + d + "D s, vec" + d + " texel, ivec" + d + " p, int l) { return textureLod(s, (vec" +
                       d + "(p) + 0.5) * texel, float(l)); }\n";
        if (usedDims.count("2"))
            helpers += "ivec4 falconFetchU(sampler2D s, vec2 texel, ivec2 p, int l) { return ivec4(floor(falconFetch(s, texel, "
                       "p, l) + 0.0001)); }\n"
                       "ivec4 falconFetchI(sampler2D s, vec2 texel, ivec2 p, int l) { return ivec4(floor(falconFetch(s, "
                       "texel, p, l) + 0.0001)); }\n";
        if (gathered)
            helpers += "float falconGatherPick(vec4 v, int c) { return c == 1 ? v.y : (c == 2 ? v.z : (c == 3 ? v.w : v.x)); }\n"
                       "vec4 falconGatherComp(sampler2D s, vec2 uv, vec2 texel, int c) {\n"
                       "    vec2 q = uv / texel - vec2(0.5);\n"
                       "    vec2 b = floor(q) + vec2(0.5);\n"
                       "    vec4 t00 = textureLod(s, (b + vec2(0.0, 0.0)) * texel, 0.0);\n"
                       "    vec4 t10 = textureLod(s, (b + vec2(1.0, 0.0)) * texel, 0.0);\n"
                       "    vec4 t01 = textureLod(s, (b + vec2(0.0, 1.0)) * texel, 0.0);\n"
                       "    vec4 t11 = textureLod(s, (b + vec2(1.0, 1.0)) * texel, 0.0);\n"
                       "    return vec4(falconGatherPick(t00, c), falconGatherPick(t10, c), falconGatherPick(t01, c), "
                       "falconGatherPick(t11, c));\n"
                       "}\n";
        for (const std::string& d : sized)
            helpers += "ivec" + d + " falconSize(vec" + d + " texel) { return ivec" + d +
                       "(floor(1.0 / texel + 0.5)); }\n";
        std::string decls;
        for (const std::string& n : fetched)
            decls += "uniform vec" + samplers.at(n) + " falconTexel_" + n + ";\n";
        src = declare(src, decls + helpers);
    }

    std::string before, after;
    if (stage == "vert") {
        if (clipVarying) {
            src = declare(src, "out vec2 falconClipZW;\n");
            after += "falconClipZW = gl_Position.zw; ";
        }
    } else {
        if (clipVarying) {
            src = declare(subRe(src, compileRe(R"rx(\bgl_FragCoord\b)rx"), "falconFragCoord"),
                          "in vec2 falconClipZW;\nvec4 falconFragCoord;\n");
            before += "falconFragCoord = vec4(gl_FragCoord.xy, falconClipZW.x / falconClipZW.y * 0.5 + 0.5, 1.0 / "
                      "falconClipZW.y); ";
        }
        if (src.find(FRAGDATA) != std::string::npos) {
            before += "falconOut0 = vec4(0.0); ";
            const std::string body = replaceAll(src, FRAGDATA, "");
            std::set<int> usedSet;
            for (const std::string& i :
                 findall(stripComments(body), compileRe(R"rx((?:irisFragData|gl_FragData)\[(\d)\])rx"), 1))
                usedSet.insert(std::stoi(i));
            const std::size_t pos = src.find(FRAGDATA);
            if (usedSet.empty() || src.substr(pos + FRAGDATA.size()).find("gl_FragColor") != std::string::npos)
                usedSet.insert(0);
            std::vector<int> used(usedSet.begin(), usedSet.end());
            if (used.size() > 4) {
                std::vector<int> dropped(used.begin() + 4, used.end());
                notes.push_back(std::to_string(used.size()) + " render targets, D3D9 has 4: " + pyList(dropped) +
                                " dropped");
                used.resize(4);
            }
            bool tooBig = false;
            for (int i : used)
                if (i > 3) tooBig = true;
            if (tooBig) {
                notes.push_back("outputs " + pyList(used) + " do not fit the four D3D9 targets");
                std::vector<int> kept;
                for (int i : used)
                    if (i <= 3) kept.push_back(i);
                used = kept;
            }
            int mx = 0;
            for (int i : used) mx = std::max(mx, i);
            used.clear();
            for (int i = 0; i <= mx; ++i) used.push_back(i);
            std::string outs;
            for (int i : used) outs += "layout(location = " + std::to_string(i) + ") out vec4 falconOut" +
                                        std::to_string(i) + ";\n";
            std::vector<std::string> refs;
            for (const std::string& r : findall(
                     stripComments(body), compileRe(R"rx((?:irisFragData|gl_FragData)\s*\[\s*([^\]]+?)\s*\])rx"), 1))
                refs.push_back(r);
            bool direct = !refs.empty();
            for (const std::string& r : refs) {
                if (r.empty()) {
                    direct = false;
                    break;
                }
                for (char ch : r)
                    if (!std::isdigit(static_cast<unsigned char>(ch))) {
                        direct = false;
                        break;
                    }
                if (!direct) break;
                if (std::stoll(r) >= static_cast<long long>(used.size())) {
                    direct = false;
                    break;
                }
            }
            if (direct) {
                src = replaceAll(src, FRAGDATA, outs);
                src = subRe(src, compileRe(R"rx(\b(?:irisFragData|gl_FragData)\s*\[\s*(\d+)\s*\])rx"),
                            [](const Match& m) { return "falconOut" + std::to_string(std::stoi(m.str(1))); });
            } else {
                src = replaceAll(src, FRAGDATA, "vec4 irisFragData[8];\n" + outs);
                for (int i : used)
                    after += "falconOut" + std::to_string(i) + " = irisFragData[" + std::to_string(i) + "]; ";
            }
        } else if (!searchRe(stripComments(src),
                             compileRe(R"rx(^\s*(?:layout\s*\([^)]*\)\s*)?out\s+[A-Za-z_]\w*\s+\w+\s*(?:\[[^\]]*\])?\s*;)rx",
                                       true))) {
            src = declare(src, "layout(location = 0) out vec4 falconOut0;\n");
            before += "falconOut0 = vec4(0.0); ";
        }
    }
    if (stage == "vert" && !searchRe(stripComments(src), compileRe(R"rx(\bgl_Position\b)rx"))) {
        Match main;
        if (searchRe(src, mainRe(), &main)) {
            const std::size_t at = src.find('{', main.end()) + 1;
            std::string position;
            if (searchRe(src, compileRe(R"rx(#define\s+ftransform\b)rx"))) {
                position = "ftransform()";
            } else if (searchRe(src, compileRe(R"rx(\bprojectionMatrix\b)rx")) &&
                       searchRe(src, compileRe(R"rx(\bmodelViewMatrix\b)rx")) &&
                       searchRe(src, compileRe(R"rx(\bgl_Vertex\b)rx"))) {
                position = "projectionMatrix * modelViewMatrix * gl_Vertex";
            } else {
                position = "vec4(0.0, 0.0, 0.0, 1.0)";
            }
            src = src.substr(0, at) + " gl_Position = " + position + "; " + src.substr(at);
        }
    }
    return (!before.empty() || !after.empty()) ? wrapMain(src, before, after) : src;
}

}  // namespace falcon::sm3::detail
