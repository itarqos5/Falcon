#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

// One GLSL file of an Iris/OptiFine pack after the pack's preprocessor has run: its #includes
// spliced in, its #if/#ifdef branches chosen and its macros expanded. A file that reports errors
// still yields the source written so far, so a caller can show both the code and what stopped it.
struct GlslPreprocessResult {
    std::string source;
    std::vector<std::string> files;   // every file read, in the order they were read
    std::vector<std::string> errors;  // "file:line: what went wrong"
};

// GLSL's preprocessor as OptiFine and Iris run it, which is the part of GLSL plain OpenGL leaves
// out: #include of the pack's own files (a path starting with '/' comes from the shaders folder,
// anything else from the including file's folder), #define/#undef of object- and function-like
// macros (with #, ## and __VA_ARGS__), and #if/#ifdef/#ifndef/#elif/#else/#endif with the usual
// integer arithmetic and defined().
class GlslPreprocessor {
public:
    // Reads a file by its path inside the pack's shaders folder ("lib/common.glsl"); nullopt when
    // the pack has no such file.
    using ReadFile = std::function<std::optional<std::string>(const std::string&)>;

    // `defines` are the macros already defined when the entry file starts (Iris's MC_VERSION,
    // IS_IRIS, VERTEX_SHADER, ...), each with the text it stands for ("1" for a bare define).
    GlslPreprocessor(ReadFile readFile, std::map<std::string, std::string> defines = {});

    // Preprocesses `entry`, a path inside the pack's shaders folder.
    [[nodiscard]] GlslPreprocessResult run(const std::string& entry);

private:
    struct Macro {
        bool functionLike = false;
        bool variadic = false;
        std::vector<std::string> params;  // (the variadic one is "__VA_ARGS__")
        std::string body;
    };

    // Puts a file's text into the result, following its directives.
    void processFile(const std::string& path, int depth);
    // The text of a file, read once and kept for the other programs of the pack.
    [[nodiscard]] std::optional<std::string> readFile(const std::string& path);
    // Replaces the macros of `text`, skipping the ones in `hide` (the ones being expanded).
    [[nodiscard]] std::string expand(const std::string& text, const std::vector<std::string>& hide, int depth);
    // The body of a function-like macro with its arguments in place.
    [[nodiscard]] std::string substitute(const Macro& macro, const std::vector<std::string>& args,
                                        const std::vector<std::string>& hide);
    [[nodiscard]] bool openMacroCall(const std::string& text) const;  // a macro call whose closing bracket is on a later line
    [[nodiscard]] bool isParam(const Macro& macro, const std::string& name) const;
    [[nodiscard]] std::string argFor(const Macro& macro, const std::vector<std::string>& args,
                                     const std::string& param) const;

    void define(const std::string& rest);
    [[nodiscard]] long long evaluate(const std::string& expression, const std::string& where);
    void error(const std::string& where, const std::string& message);

    ReadFile read_;
    std::unordered_map<std::string, Macro> macros_;
    std::unordered_map<std::string, std::string> fileCache_;
    std::vector<std::string> including_;  // to report a recursive #include instead of looping
    GlslPreprocessResult result_;
};

}  // namespace falcon
