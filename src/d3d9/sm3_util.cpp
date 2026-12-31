#include "sm3_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace falcon::sm3::detail {

std::string escapeRe(const std::string& s) {
    static const char* const special = R"(\.^$|()[]{}*+?)";
    std::string out;
    for (const char c : s) {
        if (std::strchr(special, c) != nullptr) out += '\\';
        out += c;
    }
    return out;
}

std::string ltrim(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}
std::string rtrim(const std::string& s) {
    std::size_t i = s.size();
    while (i > 0 && std::isspace(static_cast<unsigned char>(s[i - 1]))) --i;
    return s.substr(0, i);
}
std::string trim(const std::string& s) { return rtrim(ltrim(s)); }

bool startsWith(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}
bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}
std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    std::size_t at = 0;
    while ((at = s.find(from, at)) != std::string::npos) {
        s.replace(at, from.size(), to);
        at += to.size();
    }
    return s;
}
std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::vector<std::string> splitChar(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == sep) {
            out.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}
std::vector<std::string> splitLines(const std::string& s) { return splitChar(s, '\n'); }
std::vector<std::string> splitWhitespace(const std::string& s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        std::size_t start = i;
        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i > start) out.push_back(s.substr(start, i - start));
    }
    return out;
}
// Python str.split(): no separator splits on runs of whitespace and drops empty pieces at the ends.
std::vector<std::string> pythonSplit(const std::string& s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) break;
        std::size_t start = i;
        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        out.push_back(s.substr(start, i - start));
    }
    return out;
}
std::string join(const std::vector<std::string>& v, const std::string& sep) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}
std::string format(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    const int n = std::vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    std::string out(n > 0 ? static_cast<std::size_t>(n) : 0, '\0');
    if (n > 0) std::vsnprintf(out.data(), out.size() + 1, fmt, ap);
    va_end(ap);
    return out;
}

// ---- regex ------------------------------------------------------------------------------------

const std::regex& compileRe(const std::string& pattern, bool multiline) {
    thread_local std::unordered_map<std::string, std::regex> cache;
    std::string key = multiline ? "m" : "s";
    key += pattern;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    auto flags = std::regex_constants::ECMAScript;
    if (multiline) flags |= std::regex_constants::multiline;
    auto [inserted, added] = cache.emplace(key, std::regex(pattern, flags));
    return inserted->second;
}

std::string expandRepl(const std::string& repl, const Match& m) {
    std::string out;
    for (std::size_t i = 0; i < repl.size(); ++i) {
        const char c = repl[i];
        if (c == '\\' && i + 1 < repl.size()) {
            const char d = repl[++i];
            if (d >= '1' && d <= '9') out += m.str(static_cast<std::size_t>(d - '0'));
            else if (d == 'n') out += '\n';
            else if (d == 't') out += '\t';
            else if (d == 'r') out += '\r';
            else out += d;
        } else if (c == '$' && i + 1 < repl.size() && repl[i + 1] >= '1' && repl[i + 1] <= '9') {
            out += m.str(static_cast<std::size_t>(repl[++i] - '0'));
        } else {
            out += c;
        }
    }
    return out;
}

static Match capture(const std::smatch& m, std::size_t base) {
    Match out;
    out.pos = base + static_cast<std::size_t>(m.position(0));
    out.len = static_cast<std::size_t>(m.length(0));
    const std::size_t n = m.size();
    out.groups.resize(n);
    out.starts.resize(n);
    out.matched.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        out.matched[i] = m[i].matched;
        out.starts[i] = m[i].matched ? base + static_cast<std::size_t>(m.position(i)) : 0;
        out.groups[i] = m[i].matched ? std::string(m[i].first, m[i].second) : std::string();
    }
    return out;
}

// (match_prev_avail makes \b and ^ see the character before the search start, so scanning from the middle behaves as from the front.)
static bool searchFrom(const std::string& src, const std::regex& re, std::size_t at, Match* out, bool prevAvail) {
    std::smatch m;
    auto flags = std::regex_constants::match_default;
    if (prevAvail && at > 0) flags |= std::regex_constants::match_prev_avail;
    if (!std::regex_search(src.cbegin() + static_cast<std::ptrdiff_t>(at), src.cend(), m, re, flags)) return false;
    if (out != nullptr) *out = capture(m, at);
    return true;
}

bool searchRe(const std::string& src, const std::regex& re, Match* out, std::size_t start) {
    return searchFrom(src, re, start, out, true);
}

std::vector<Match> finditer(const std::string& src, const std::regex& re, std::size_t start) {
    std::vector<Match> out;
    std::size_t at = start;
    while (at <= src.size()) {
        Match m;
        if (!searchFrom(src, re, at, &m, true)) break;
        const std::size_t end = m.pos + m.len;
        out.push_back(std::move(m));
        if (out.back().len == 0) {
            if (end >= src.size()) break;
            at = end + 1;
        } else {
            at = end;
        }
    }
    return out;
}

static bool isWordOrDot(char c) {
    return c == '.' || std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::vector<Match> finditerLB(const std::string& src, const std::regex& re, char cls, std::size_t start) {
    std::vector<Match> out;
    std::size_t at = start;
    while (at <= src.size()) {
        Match m;
        if (!searchFrom(src, re, at, &m, true)) break;
        const bool ok = cls == 'w' ? (m.pos == 0 || !isWordOrDot(src[m.pos - 1]))
                                   : (m.pos == 0 || src[m.pos - 1] != cls);
        const std::size_t end = m.pos + m.len;
        if (ok) out.push_back(std::move(m));
        if (end == 0 || (ok && m.len == 0)) {
            if (m.pos >= src.size()) break;
            at = m.pos + 1;
        } else if (!ok) {
            at = m.pos + 1;
        } else {
            at = end;
        }
    }
    return out;
}

bool searchLB(const std::string& src, const std::regex& re, char cls, Match* out, std::size_t start) {
    const auto all = finditerLB(src, re, cls, start);
    if (all.empty()) return false;
    if (out != nullptr) *out = all.front();
    return true;
}

bool anyMatch(const std::string& src, const std::regex& re) {
    Match m;
    return searchRe(src, re, &m);
}
bool fullMatch(const std::string& s, const std::regex& re) { return std::regex_match(s, re); }

bool matchStart(const std::string& s, const std::regex& re, Match* out) {
    std::smatch m;
    if (!std::regex_search(s.cbegin(), s.cend(), m, re, std::regex_constants::match_continuous)) return false;
    if (out != nullptr) *out = capture(m, 0);
    return true;
}

std::vector<std::string> findall(const std::string& src, const std::regex& re, int group) {
    std::vector<std::string> out;
    for (const Match& m : finditer(src, re)) out.push_back(m.str(static_cast<std::size_t>(group)));
    return out;
}
std::vector<std::string> findallLB(const std::string& src, const std::regex& re, char cls, int group) {
    std::vector<std::string> out;
    for (const Match& m : finditerLB(src, re, cls)) out.push_back(m.str(static_cast<std::size_t>(group)));
    return out;
}
bool searchNotClass(const std::string& src, const std::regex& re, const char* cls, Match* out, std::size_t start) {
    const std::string chars(cls);
    std::size_t at = start;
    while (at <= src.size()) {
        Match m;
        if (!searchFrom(src, re, at, &m, true)) return false;
        const bool ok = m.pos == 0 || chars.find(src[m.pos - 1]) == std::string::npos;
        if (ok) {
            if (out != nullptr) *out = m;
            return true;
        }
        at = m.pos + 1;
    }
    return false;
}

}  // namespace falcon::sm3::detail
