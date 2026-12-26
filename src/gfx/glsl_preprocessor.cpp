#include "falcon/gfx/glsl_preprocessor.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace falcon {
namespace {

bool identStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool identChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

std::string trim(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// Removes the backslash-newline pairs of a multi-line macro definition, as the preprocessor does
// before it reads any line.
std::string spliceLines(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\') {
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                ++i;
                continue;
            }
            if (i + 2 < text.size() && text[i + 1] == '\r' && text[i + 2] == '\n') {
                i += 2;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

// Comments become spaces (newlines stay), so a #include or a directive after one is still read and
// the text keeps its shape.
std::string stripComments(const std::string& text) {
    std::string out(text.size(), ' ');
    bool line = false;
    bool block = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (line) {
            if (c == '\n') {
                line = false;
                out[i] = '\n';
            }
            continue;
        }
        if (block) {
            if (c == '*' && i + 1 < text.size() && text[i + 1] == '/') {
                block = false;
                ++i;
            } else if (c == '\n') {
                out[i] = '\n';
            }
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            line = true;
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            const std::size_t close = text.find("*/", i + 2);
            if (close != std::string::npos) {
                const std::string comment = text.substr(i, close + 2 - i);
                // (the output list, and the buffers' formats: packs declare those inside a comment, since RGBA16F is no GLSL)
                if (comment.find("DRAWBUFFERS:") != std::string::npos ||
                    comment.find("RENDERTARGETS:") != std::string::npos ||
                    (comment.find("const ") != std::string::npos && (comment.find("Format") != std::string::npos ||
                                                                     comment.find("Clear") != std::string::npos ||
                                                                     comment.find("MipmapEnabled") != std::string::npos))) {
                    for (std::size_t k = i; k < close + 2; ++k) out[k] = text[k];
                    i = close + 1;
                    continue;
                }
            }
            block = true;
            ++i;
            continue;
        }
        out[i] = c;
    }
    return out;
}

// "lib/./common.glsl" and "lib/atmospherics/../common.glsl" as one path, so an include twice says
// the same file.
std::string normalizePath(const std::string& path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t end = path.find('/', start);
        if (end == std::string::npos) end = path.size();
        const std::string part = path.substr(start, end - start);
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        start = end + 1;
    }
    std::string out;
    for (const std::string& part : parts) {
        if (!out.empty()) out.push_back('/');
        out += part;
    }
    return out;
}

// A small integer expression reader for #if: the operators GLSL's preprocessor allows, with the
// precedence C gives them. A name that is not a macro counts as 0. Reading stops at whatever it
// cannot use, and the caller reports the failed condition.
class ConditionReader {
public:
    ConditionReader(const std::string& text, std::string& error) : text_(text), error_(error) {}

    [[nodiscard]] long long read() {
        const long long value = ternary();
        skip();
        if (pos_ < text_.size() && !failed_) {
            failed_ = true;
            error_ = "unexpected '" + text_.substr(pos_) + "' in the condition";
        }
        return failed_ ? 0 : value;
    }

private:
    void skip() {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_])) != 0) ++pos_;
    }

    [[nodiscard]] bool take(const char* what) {
        skip();
        const std::size_t length = std::char_traits<char>::length(what);
        if (text_.compare(pos_, length, what) != 0) return false;
        pos_ += length;
        return true;
    }

    [[nodiscard]] long long ternary() {
        const long long condition = binary(0);
        skip();
        if (pos_ < text_.size() && text_[pos_] == '?') {
            ++pos_;
            const long long whenTrue = ternary();
            if (!take(":")) {
                failed_ = true;
                error_ = "a ':' is missing in the condition";
                return 0;
            }
            const long long whenFalse = ternary();
            return condition != 0 ? whenTrue : whenFalse;
        }
        return condition;
    }

    [[nodiscard]] long long binary(int level) {
        // (the operators, weakest first; a longer one that starts the same way comes first at its
        // own level, so '<' never eats the '<' of '<<')
        static const char* const kOps[] = {"||", "&&", "|", "^", "&", "==", "!=", "<<", ">>",
                                            "<=", ">=", "<", ">", "+", "-", "*", "/", "%"};
        constexpr int kLevelCount = static_cast<int>(sizeof(kOps) / sizeof(kOps[0]));
        if (level == kLevelCount) return unary();

        long long value = binary(level + 1);
        while (!failed_) {
            skip();
            const char* op = kOps[level];
            const std::size_t length = std::char_traits<char>::length(op);
            if (text_.compare(pos_, length, op) != 0) break;
            if (length == 1) {
                // A single character must not take the first half of the longer operator it begins
                // (the '&' of '&&', the '<' of '<<' or '<=').
                const char next = pos_ + 1 < text_.size() ? text_[pos_ + 1] : '\0';
                if ((op[0] == '|' || op[0] == '&') && next == op[0]) break;
                if ((op[0] == '<' || op[0] == '>') && (next == '=' || next == op[0])) break;
                if ((op[0] == '+' && next == '+') || (op[0] == '-' && (next == '-' || next == '>'))) break;
            }
            pos_ += length;
            const long long right = binary(level + 1);
            switch (level) {
                case 0: value = (value != 0 || right != 0) ? 1 : 0; break;
                case 1: value = (value != 0 && right != 0) ? 1 : 0; break;
                case 2: value = value | right; break;
                case 3: value = value ^ right; break;
                case 4: value = value & right; break;
                case 5: value = value == right ? 1 : 0; break;
                case 6: value = value != right ? 1 : 0; break;
                case 7: value = value << right; break;
                case 8: value = value >> right; break;
                case 9: value = value <= right ? 1 : 0; break;
                case 10: value = value >= right ? 1 : 0; break;
                case 11: value = value < right ? 1 : 0; break;
                case 12: value = value > right ? 1 : 0; break;
                case 13: value += right; break;
                case 14: value -= right; break;
                case 15: value *= right; break;
                case 16: value = right == 0 ? 0 : value / right; break;
                default: value = right == 0 ? 0 : value % right; break;
            }
        }
        return value;
    }

    [[nodiscard]] long long unary() {
        skip();
        if (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == '!' || c == '-' || c == '+' || c == '~') {
                ++pos_;
                const long long value = unary();
                if (c == '!') return value == 0 ? 1 : 0;
                if (c == '-') return -value;
                if (c == '~') return ~value;
                return value;
            }
        }
        return primary();
    }

    [[nodiscard]] long long primary() {
        skip();
        if (pos_ >= text_.size()) {
            failed_ = true;
            error_ = "the condition ends too early";
            return 0;
        }
        if (text_[pos_] == '(') {
            ++pos_;
            const long long value = ternary();
            if (!take(")")) {
                failed_ = true;
                error_ = "a ')' is missing in the condition";
            }
            return value;
        }
        if (std::isdigit(static_cast<unsigned char>(text_[pos_])) != 0) {
            const char* begin = text_.c_str() + pos_;
            char* end = nullptr;
            const long long value = std::strtoll(begin, &end, 0);
            if (end == begin) {
                failed_ = true;
                error_ = "a number in the condition cannot be read";
                return 0;
            }
            pos_ = static_cast<std::size_t>(end - text_.c_str());
            // The u/U/l/L suffixes.
            while (pos_ < text_.size() && (text_[pos_] == 'u' || text_[pos_] == 'U' || text_[pos_] == 'l' || text_[pos_] == 'L')) ++pos_;
            return value;
        }
        if (identStart(text_[pos_])) {
            while (pos_ < text_.size() && identChar(text_[pos_])) ++pos_;  // (a name that is no macro is 0)
            return 0;
        }
        failed_ = true;
        error_ = std::string("unexpected '") + text_[pos_] + "' in the condition";
        return 0;
    }

    const std::string& text_;
    std::string& error_;
    std::size_t pos_ = 0;
    bool failed_ = false;
};

// Turns `defined NAME` and `defined(NAME)` into 1 and 0 before the macros are expanded.
std::string resolveDefined(const std::string& text, const std::unordered_map<std::string, int>& defined) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (text.compare(i, 7, "defined") == 0 && (i == 0 || !identChar(text[i - 1]))) {
            std::size_t j = i + 7;
            while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j])) != 0) ++j;
            const bool paren = j < text.size() && text[j] == '(';
            if (paren) {
                ++j;
                while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j])) != 0) ++j;
            }
            if (j < text.size() && identStart(text[j])) {
                const std::size_t start = j;
                while (j < text.size() && identChar(text[j])) ++j;
                const std::string name = text.substr(start, j - start);
                if (paren) {
                    while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j])) != 0) ++j;
                    if (j < text.size() && text[j] == ')') ++j;
                }
                if (j == text.size() || !identChar(text[j])) {
                    out += defined.contains(name) ? "1" : "0";
                    i = j;
                    continue;
                }
            }
        }
        out.push_back(text[i]);
        ++i;
    }
    return out;
}

std::string quoteForError(const std::string& text) {
    std::string out;
    bool spaced = false;
    for (char c : text) {
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            spaced = !out.empty();
            continue;
        }
        if (spaced) {
            out.push_back(' ');
            spaced = false;
        }
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return '"' + out + '"';
}

}  // namespace

GlslPreprocessor::GlslPreprocessor(ReadFile readFile, std::map<std::string, std::string> defines)
    : read_(std::move(readFile)) {
    for (auto& [name, body] : defines) {
        Macro macro;
        macro.body = body.empty() ? "1" : std::move(body);
        macros_.emplace(name, std::move(macro));
    }
}

std::optional<std::string> GlslPreprocessor::readFile(const std::string& path) {
    if (const auto it = fileCache_.find(path); it != fileCache_.end()) return it->second;
    auto text = read_(path);
    if (text) fileCache_.emplace(path, *text);
    return text;
}

void GlslPreprocessor::error(const std::string& where, const std::string& message) {
    result_.errors.push_back(where + ": " + message);
}

GlslPreprocessResult GlslPreprocessor::run(const std::string& entry) {
    result_ = {};
    including_.clear();
    processFile(normalizePath(entry), 0);
    return std::move(result_);
}

void GlslPreprocessor::processFile(const std::string& path, int depth) {
    if (depth > 24) {
        error(path, "the #includes go too deep (a file includes itself?)");
        return;
    }
    if (std::find(including_.begin(), including_.end(), path) != including_.end()) {
        error(path, "this file includes itself");
        return;
    }
    const auto text = readFile(path);
    if (!text) {
        error(path, "there is no such file");
        return;
    }
    result_.files.push_back(path);
    including_.push_back(path);

    const std::string source = stripComments(spliceLines(*text));

    struct Branch {
        bool parent = true;   // the #if this one is inside was taken
        bool active = true;   // this branch's own condition holds
        bool taken = false;   // a branch of this #if has been taken already
        bool elseSeen = false;
    };
    std::vector<Branch> stack;
    bool active = true;
    std::size_t lineNumber = 1;

    std::size_t start = 0;
    while (start <= source.size()) {
        std::size_t end = source.find('\n', start);
        if (end == std::string::npos) end = source.size();
        std::string line = source.substr(start, end - start);
        start = end + 1;
        const std::string where = path + ":" + std::to_string(lineNumber);
        ++lineNumber;

        const std::size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) {
            if (active) result_.source.push_back('\n');
            if (end == source.size()) break;
            continue;
        }

        if (line[first] != '#') {
            if (active) {
                // A call of a macro may run over several lines: they are read as one.
                while (end < source.size() && openMacroCall(line)) {
                    std::size_t next = source.find('\n', start);
                    if (next == std::string::npos) next = source.size();
                    const std::string more = source.substr(start, next - start);
                    if (const std::size_t at = more.find_first_not_of(" \t\r"); at != std::string::npos && more[at] == '#') break;
                    line += '\n' + more;
                    end = next;
                    start = end + 1;
                    ++lineNumber;
                }
                result_.source += expand(line, {}, 0);
                result_.source.push_back('\n');
            }
            if (end == source.size()) break;
            continue;
        }

        std::string directive = trim(line.substr(first + 1));
        const std::size_t nameEnd = directive.find_first_of(" \t");
        const std::string name = directive.substr(0, nameEnd);
        const std::string rest = nameEnd == std::string::npos ? std::string() : trim(directive.substr(nameEnd));

        if (name == "if" || name == "ifdef" || name == "ifndef") {
            bool condition = false;
            if (name == "ifdef") {
                condition = macros_.contains(trim(rest));
            } else if (name == "ifndef") {
                condition = !macros_.contains(trim(rest));
            } else {
                condition = evaluate(rest, where) != 0;
            }
            stack.push_back({active, active && condition, condition, false});
            active = stack.back().active;
        } else if (name == "elif") {
            if (stack.empty() || stack.back().elseSeen) {
                error(where, "#elif without an #if");
            } else {
                Branch& branch = stack.back();
                const bool condition = evaluate(rest, where) != 0;
                branch.active = branch.parent && !branch.taken && condition;
                branch.taken = branch.taken || condition;
                active = branch.active;
            }
        } else if (name == "else") {
            if (stack.empty() || stack.back().elseSeen) {
                error(where, "#else without an #if");
            } else {
                Branch& branch = stack.back();
                branch.active = branch.parent && !branch.taken;
                branch.taken = true;
                branch.elseSeen = true;
                active = branch.active;
            }
        } else if (name == "endif") {
            if (stack.empty()) {
                error(where, "#endif without an #if");
            } else {
                stack.pop_back();
                active = stack.empty() ? true : stack.back().active;
            }
        } else if (name == "define") {
            if (active) define(rest);
        } else if (name == "undef") {
            if (active) macros_.erase(trim(rest));
        } else if (name == "include") {
            if (active) {
                std::string spec = rest;
                if (spec.size() >= 2 && (spec.front() == '"' || spec.front() == '<')) {
                    const char close = spec.front() == '"' ? '"' : '>';
                    const std::size_t closeAt = spec.find(close, 1);
                    if (closeAt != std::string::npos) spec = spec.substr(1, closeAt - 1);
                }
                if (spec.empty()) {
                    error(where, "#include without a file name");
                } else {
                    std::string target;
                    if (spec.front() == '/') {
                        target = spec.substr(1);
                    } else {
                        const std::size_t slash = path.find_last_of('/');
                        target = (slash == std::string::npos ? std::string() : path.substr(0, slash + 1)) + spec;
                    }
                    target = normalizePath(target);
                    if (!readFile(target)) {
                        error(where, "#include " + target + ": there is no such file");
                    } else {
                        processFile(target, depth + 1);
                    }
                }
            }
        } else if (name == "error") {
            if (active) error(where, "#error " + rest);
        } else if (name == "version") {
            // (the caller writes the #version line: a pack's own would have to be the first line)
        } else if (active && name != "line") {
            result_.source += "#" + name + (rest.empty() ? std::string() : " " + rest);
            result_.source.push_back('\n');
        }
        if (end == source.size()) break;
    }

    if (!stack.empty()) error(path, "an #if is never closed with #endif");
    including_.pop_back();
}

bool GlslPreprocessor::openMacroCall(const std::string& text) const {
    for (std::size_t i = 0; i < text.size();) {
        if (!identStart(text[i])) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && identChar(text[end])) ++end;
        const auto it = macros_.find(text.substr(i, end - i));
        i = end;
        if (it == macros_.end() || !it->second.functionLike) continue;
        std::size_t at = end;
        while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])) != 0) ++at;
        if (at >= text.size() || text[at] != '(') continue;
        int nesting = 0;
        for (; at < text.size(); ++at) {
            nesting += text[at] == '(' ? 1 : (text[at] == ')' ? -1 : 0);
            if (nesting == 0) break;
        }
        if (nesting != 0) return true;
    }
    return false;
}

void GlslPreprocessor::define(const std::string& rest) {
    std::size_t pos = 0;
    while (pos < rest.size() && std::isspace(static_cast<unsigned char>(rest[pos])) != 0) ++pos;
    const std::size_t nameStart = pos;
    while (pos < rest.size() && identChar(rest[pos])) ++pos;
    if (pos == nameStart) return;
    const std::string name = rest.substr(nameStart, pos - nameStart);

    Macro macro;
    if (pos < rest.size() && rest[pos] == '(') {
        macro.functionLike = true;
        ++pos;
        while (pos < rest.size()) {
            while (pos < rest.size() && (std::isspace(static_cast<unsigned char>(rest[pos])) != 0 || rest[pos] == ',')) ++pos;
            if (pos >= rest.size() || rest[pos] == ')') break;
            if (rest.compare(pos, 3, "...") == 0) {
                macro.variadic = true;
                macro.params.push_back("__VA_ARGS__");
                pos += 3;
                continue;
            }
            const std::size_t start = pos;
            while (pos < rest.size() && identChar(rest[pos])) ++pos;
            if (pos == start) {  // (something that is not a name: give up on this definition)
                macro = {};
                break;
            }
            macro.params.push_back(rest.substr(start, pos - start));
        }
        while (pos < rest.size() && rest[pos] != ')') ++pos;
        if (pos < rest.size()) ++pos;
    }
    macro.body = trim(rest.substr(std::min(pos, rest.size())));
    macros_[name] = std::move(macro);
}

bool GlslPreprocessor::isParam(const Macro& macro, const std::string& name) const {
    return std::find(macro.params.begin(), macro.params.end(), name) != macro.params.end();
}

std::string GlslPreprocessor::argFor(const Macro& macro, const std::vector<std::string>& args,
                                     const std::string& param) const {
    if (param == "__VA_ARGS__" && macro.variadic) {
        const std::size_t first = macro.params.empty() ? 0 : macro.params.size() - 1;
        std::string joined;
        for (std::size_t i = first; i < args.size(); ++i) {
            if (!joined.empty()) joined += ", ";
            joined += args[i];
        }
        return joined;
    }
    for (std::size_t i = 0; i < macro.params.size(); ++i) {
        if (macro.params[i] == param) return i < args.size() ? args[i] : std::string();
    }
    return {};
}

std::string GlslPreprocessor::substitute(const Macro& macro, const std::vector<std::string>& args,
                                         const std::vector<std::string>& hide) {
    const std::string& body = macro.body;
    std::string out;
    out.reserve(body.size());
    for (std::size_t i = 0; i < body.size();) {
        if (body[i] == '#' && i + 1 < body.size() && body[i + 1] == '#') {
            out += "##";  // (glued below, after the arguments are in)
            i += 2;
            continue;
        }
        // '#name' is the argument as a string.
        if (body[i] == '#' && i + 1 < body.size() && identStart(body[i + 1])) {
            std::size_t end = i + 1;
            while (end < body.size() && identChar(body[end])) ++end;
            const std::string param = body.substr(i + 1, end - i - 1);
            if (isParam(macro, param)) {
                out += quoteForError(argFor(macro, args, param));
                i = end;
                continue;
            }
        }
        if (identStart(body[i])) {
            std::size_t end = i;
            while (end < body.size() && identChar(body[end])) ++end;
            const std::string param = body.substr(i, end - i);
            if (isParam(macro, param)) {
                // An argument next to ## goes in as it was written; every other one is expanded.
                std::size_t before = i;
                while (before > 0 && std::isspace(static_cast<unsigned char>(body[before - 1])) != 0) --before;
                std::size_t after = end;
                while (after < body.size() && std::isspace(static_cast<unsigned char>(body[after])) != 0) ++after;
                const bool pasted = (before >= 2 && body.compare(before - 2, 2, "##") == 0) ||
                                    (after + 1 < body.size() && body.compare(after, 2, "##") == 0);
                const std::string argument = argFor(macro, args, param);
                out += pasted ? trim(argument) : expand(argument, hide, 0);
            } else {
                out += param;
            }
            i = end;
            continue;
        }
        out.push_back(body[i]);
        ++i;
    }

    // ## glues the two sides together without the spaces around it.
    std::string joined;
    joined.reserve(out.size());
    for (std::size_t i = 0; i < out.size();) {
        if (out[i] == '#' && i + 1 < out.size() && out[i + 1] == '#') {
            while (!joined.empty() && (joined.back() == ' ' || joined.back() == '\t')) joined.pop_back();
            i += 2;
            while (i < out.size() && (out[i] == ' ' || out[i] == '\t')) ++i;
            continue;
        }
        joined.push_back(out[i]);
        ++i;
    }
    return joined;
}

std::string GlslPreprocessor::expand(const std::string& text, const std::vector<std::string>& hide, int depth) {
    if (depth > 64) return text;
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (!identStart(text[i])) {
            out.push_back(text[i]);
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && identChar(text[end])) ++end;
        const std::string name = text.substr(i, end - i);
        i = end;
        const auto it = macros_.find(name);
        if (it == macros_.end() || std::find(hide.begin(), hide.end(), name) != hide.end()) {
            out += name;
            continue;
        }
        const Macro& macro = it->second;
        if (!macro.functionLike) {
            std::vector<std::string> next = hide;
            next.push_back(name);
            out += expand(macro.body, next, depth + 1);
            continue;
        }
        std::size_t open = i;
        while (open < text.size() && std::isspace(static_cast<unsigned char>(text[open])) != 0) ++open;
        if (open >= text.size() || text[open] != '(') {
            out += name;
            continue;
        }
        std::vector<std::string> args;
        std::size_t pos = open + 1;
        std::size_t argumentStart = pos;
        int nesting = 0;
        bool closed = false;
        for (; pos < text.size(); ++pos) {
            const char c = text[pos];
            if (c == '(') {
                ++nesting;
            } else if (c == ')') {
                if (nesting == 0) {
                    args.push_back(text.substr(argumentStart, pos - argumentStart));
                    closed = true;
                    ++pos;
                    break;
                }
                --nesting;
            } else if (c == ',' && nesting == 0) {
                args.push_back(text.substr(argumentStart, pos - argumentStart));
                argumentStart = pos + 1;
            }
        }
        if (!closed) {
            out += name;
            continue;
        }
        if (macro.params.empty()) {
            args.clear();  // (f() is a call with no arguments)
        } else if (macro.params.size() == 1 && args.size() == 1 && trim(args[0]).empty()) {
            args.clear();
        }
        i = pos;
        std::vector<std::string> next = hide;
        next.push_back(name);
        // (the arguments are expanded before this macro is hidden, so clamp01(clamp01(x) * y) works, as in C)
        out += expand(substitute(macro, args, hide), next, depth + 1);
    }
    return out;
}

long long GlslPreprocessor::evaluate(const std::string& expression, const std::string& where) {
    std::unordered_map<std::string, int> defined;
    for (const auto& [name, macro] : macros_) {
        (void)macro;
        defined.emplace(name, 1);
    }
    const std::string withDefined = resolveDefined(expression, defined);
    const std::string expanded = expand(withDefined, {}, 0);
    std::string reason;
    ConditionReader reader(expanded, reason);
    const long long value = reader.read();
    if (!reason.empty()) error(where, "#if " + expression + ": " + reason);
    return value;
}

}  // namespace falcon
