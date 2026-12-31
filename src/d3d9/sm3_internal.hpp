#pragma once

// Internal helpers shared by the SM3 translator's source files (src/d3d9/sm3_*.cpp).

#include <functional>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon::sm3::detail {

// ---- strings --------------------------------------------------------------------------------
std::string escapeRe(const std::string& s);
std::string trim(const std::string& s);
std::string ltrim(const std::string& s);
std::string rtrim(const std::string& s);
bool startsWith(const std::string& s, const std::string& prefix);
bool endsWith(const std::string& s, const std::string& suffix);
std::string replaceAll(std::string s, const std::string& from, const std::string& to);
std::string toLower(std::string s);
std::vector<std::string> splitChar(const std::string& s, char sep);  // like Python s.split(sep)
std::vector<std::string> splitLines(const std::string& s);           // Python s.split('\n')
std::vector<std::string> splitWhitespace(const std::string& s);      // splits on one or more spaces/tabs
std::vector<std::string> pythonSplit(const std::string& s);          // Python s.split() (any whitespace)
std::string join(const std::vector<std::string>& v, const std::string& sep);
std::string format(const char* fmt, ...);

// ---- regular expressions (ECMAScript; the Python prototype's fixed-width lookbehinds are done by the LB helpers) ----
struct Match {
    std::size_t pos = 0;
    std::size_t len = 0;
    std::vector<std::string> groups;  // 0 = whole match
    std::vector<std::size_t> starts;  // byte offset of each group in the source (relative to search start)
    std::vector<bool> matched;
    std::string str(std::size_t i = 0) const { return i < groups.size() ? groups[i] : std::string(); }
    bool has(std::size_t i) const { return i < matched.size() && matched[i]; }
    std::size_t start(std::size_t i = 0) const { return i < starts.size() ? starts[i] : 0; }
    std::size_t end(std::size_t i = 0) const { return start(i) + (i < groups.size() ? groups[i].size() : 0); }
    std::string prefix(const std::string& src, std::size_t i = 0) const { return src.substr(0, start(i)); }
};

const std::regex& compileRe(const std::string& pattern, bool multiline = false);
std::string expandRepl(const std::string& repl, const Match& m);

// Match iteration with real previous-character context at every position.
std::vector<Match> finditer(const std::string& src, const std::regex& re, std::size_t start = 0);
std::vector<Match> finditerLB(const std::string& src, const std::regex& re, char cls, std::size_t start = 0);  // pos==0 || prev not in cls
bool searchRe(const std::string& src, const std::regex& re, Match* out = nullptr, std::size_t start = 0);
bool searchLB(const std::string& src, const std::regex& re, char cls, Match* out = nullptr, std::size_t start = 0);
bool anyMatch(const std::string& src, const std::regex& re);
bool fullMatch(const std::string& s, const std::regex& re);
bool matchStart(const std::string& s, const std::regex& re, Match* out = nullptr);  // Python re.match (anchored at 0)
std::vector<std::string> findall(const std::string& src, const std::regex& re, int group = 0);
std::vector<std::string> findallLB(const std::string& src, const std::regex& re, char cls, int group = 0);

template <class F>
    requires (!std::is_convertible_v<F, std::string>)
std::string subRe(const std::string& src, const std::regex& re, F&& f, int count = 0) {
    std::string out;
    std::size_t last = 0;
    int done = 0;
    const auto matches = finditer(src, re);
    for (const Match& m : matches) {
        if (count && done >= count) break;
        out.append(src, last, m.pos - last);
        out += f(m);
        last = m.pos + m.len;
        ++done;
    }
    out.append(src, last, std::string::npos);
    return out;
}
inline std::string subRe(const std::string& src, const std::regex& re, const std::string& repl, int count = 0) {
    return subRe(src, re, [&](const Match& m) { return expandRepl(repl, m); }, count);
}
inline std::string subRe(const std::string& src, const std::regex& re, const char* repl, int count = 0) {
    return subRe(src, re, std::string(repl), count);
}
inline std::pair<std::string, int> subnRe(const std::string& src, const std::regex& re, const std::string& repl, int count = 0) {
    int done = 0;
    std::string out = subRe(src, re, [&](const Match& m) { ++done; return expandRepl(repl, m); }, count);
    return {out, done};
}
template <class F>
    requires (!std::is_convertible_v<F, std::string>)
std::string subLB(const std::string& src, const std::regex& re, char cls, F&& f, int count = 0) {
    std::string out;
    std::size_t last = 0;
    int done = 0;
    const auto matches = finditerLB(src, re, cls);
    for (const Match& m : matches) {
        if (count && done >= count) break;
        out.append(src, last, m.pos - last);
        out += f(m);
        last = m.pos + m.len;
        ++done;
    }
    out.append(src, last, std::string::npos);
    return out;
}
inline std::string subLB(const std::string& src, const std::regex& re, char cls, const std::string& repl, int count = 0) {
    return subLB(src, re, cls, [&](const Match& m) { return expandRepl(repl, m); }, count);
}
// Filtered substitutions for the two other lookbehinds of the prototype: `(?<=;)` and `(?<![=!<>])`.
template <class F>
std::string subAfterSemicolon(const std::string& src, const std::regex& re, F&& f, int count = 0) {
    std::string out;
    std::size_t last = 0;
    int done = 0;
    for (const Match& m : finditer(src, re)) {
        if (count && done >= count) break;
        if (m.pos != 0 && src[m.pos - 1] != ';') continue;
        out.append(src, last, m.pos - last);
        out += f(m);
        last = m.pos + m.len;
        ++done;
    }
    out.append(src, last, std::string::npos);
    return out;
}
bool searchNotClass(const std::string& src, const std::regex& re, const char* cls, Match* out = nullptr, std::size_t start = 0);

// ---- GLSL side (sm3_glsl.cpp) ----------------------------------------------------------------
using UniformMap = std::unordered_map<std::string, std::string>;
using StringSet = std::unordered_set<std::string>;

struct CutSpec {
    std::string kind, name, types;
    std::string body;  // "{0}", "{1}"... are the parameter names
    std::string (*bodyFn)(const std::string& src, const std::vector<std::string>& names) = nullptr;  // callable body instead (flat sky GI)
    std::string label;  // the effect's name for notes
    bool topLevel = false;  // its own CUTS entry
};

struct CutGroup {
    std::string label;
    std::vector<CutSpec> functions;
};

std::string stripComments(const std::string& src);
bool needsFragDepth(const std::string& src);
std::size_t closingBrace(const std::string& src, std::size_t openAt);
std::vector<std::string> splitArgs(const std::string& text);
std::string declare(const std::string& src, const std::string& text);
std::string wrapMain(const std::string& src, const std::string& before = {}, const std::string& after = {});
std::string fixGlsl(const std::string& src, const std::string& stage, bool clipVarying, std::vector<std::string>& notes);
std::string hoistConstants(const std::string& vert, const std::string& frag);
std::string insertBeforeMain(const std::string& src, const std::string& text);
std::string cutSource(const std::string& src, const std::vector<CutSpec>& functions, bool* found = nullptr);
std::string structuralPatches(std::string& frag);
const std::vector<CutGroup>& cutGroups();

// ---- HLSL side (sm3_hlsl.cpp) ----------------------------------------------------------------
std::string aliasTexture(std::string hlsl);
std::string sm3Pixel(std::string hlsl);
std::string emitDepthOutput(std::string hlsl);
std::string zeroLocals(const std::string& hlsl);
std::string sm3LoopBounds(const std::string& hlsl);
void linkHlsl(std::string& vs, std::string& ps, std::vector<std::string>& notes);
std::string guardZeroDenominators(const std::string& hlsl);
std::string inlineImmutableGlobals(const std::string& hlsl);
std::string packPrimitiveUniforms(const std::string& hlsl);
std::string pruneMaterialDispatch(const std::string& hlsl, int threshold);

struct XformOp {
    enum Kind { Guard, Getters, Pack, Prune } kind;
    int threshold = 0;
};
std::string applyHlslTransforms(const std::string& hlsl, const std::vector<XformOp>& ops);
std::string xformLabel(const std::vector<XformOp>& ops);

}  // namespace falcon::sm3::detail
