#pragma once

// Iris shader packs on Direct3D 9 (Shader Model 3.0): translation of a pack's GLSL to HLSL, in this program.
//
// The pipeline is the one tools/sm3/translate.py prototyped, now in C++ with glslang and SPIRV-Cross linked in:
//   GLSL -> SPIR-V (glslang, OpenGL semantics, automatic locations/bindings) -> HLSL (SPIRV-Cross, SM 3.0, fixup clipspace)
//   -> the SM3 fix-ups (explicit LOD lookups, integer/bitwise lowering, varyings packed into float4s, ...) -> checked with
//   Microsoft's compiler and a real Direct3D 9 device. When a shader does not fit SM3's limits, generic fallbacks (material
//   cuts, uniform packing, getter inlining, dispatch pruning) are tried until it compiles.
//
// The compile check runs in a helper process: the game executable is started again with --falcon-sm3-check, so a shader that
// makes the compiler hang or crash (some do) can be timed out and killed like the prototype's fxc runner, and the translation
// itself runs on worker threads without blocking the frame.

#include <functional>
#include <string>
#include <vector>

namespace falcon::sm3 {

// One compile attempt's answer. `message` is the compiler's first error line (empty when ok); `flags` are the
// D3DCOMPILE_* flags the attempt used (the caller's flags; a Checker may report another set that did compile).
struct CompileAnswer {
    bool ok = false;
    bool noAnswer = false;  // the helper gave no answer in time (slow or crashed)
    int flags = 0;          // the flags that were actually used (D3DCOMPILE_*)
    std::string message;    // the first error line, or "" when ok
};

// A compile check: (stage "vert"/"frag", HLSL source, flags, timeout in seconds). The renderer passes compileCheck.
using Checker = std::function<CompileAnswer(const std::string& stage, const std::string& hlsl, int flags, int timeoutSeconds)>;

// The production checker: runs the executable again with --falcon-sm3-check (runCheckHelper) and waits at most timeoutSeconds.
// When `exePath` is empty, the current executable is used.
CompileAnswer compileCheck(const std::string& stage, const std::string& hlsl, int flags, int timeoutSeconds, const std::string& exePath = {});

// The helper process's entry: main() calls this when argv[1] is --falcon-sm3-check. Returns the exit code.
// Usage: Falcon.exe --falcon-sm3-check <request file> <answer file>
//   request: line 1 = flags (hex), line 2 = profile (vs_3_0/ps_3_0), line 3 = the source name shown in compiler
//            messages, then the HLSL source
//   answer:  line 1 = OK <flags hex> | FAIL <message> | NOANSWER
int runCheckHelper(int argc, char** argv);

// Direct compile check in this process (same compiler and device as the helper): used by the offline tool.
CompileAnswer compileCheckLocal(const std::string& stage, const std::string& hlsl, int flags);

// Result of translating one program (both stages) with the full fallback ladder.
struct ProgramTranslation {
    bool ok = false;          // both stages compile
    bool vertexOk = false;
    bool fragmentOk = false;
    std::string vertexHlsl;   // final HLSL including the "// falcon-hlsl" first line (empty when the stage failed to translate)
    std::string fragmentHlsl;
    std::string vertexKind = "OK";    // "OK", "1-glslang", "2-spirv-cross" or "3-d3dcompile"
    std::string fragmentKind = "OK";
    std::string vertexDetail;         // what status.txt records as the second column ("" or "flags 4000", ...)
    std::string fragmentDetail;
    std::vector<std::string> notes;   // "<program>: ..." notes, as notes.txt
};

// Translates one program's GLSL vertex + fragment pair and checks it with `checker` (compileCheck when empty).
// Each compile attempt is capped at `timeoutSeconds` (and, when nothing answers at all, that is the time named in
// the failure).
ProgramTranslation translateProgram(const std::string& program, const std::string& vertexSource, const std::string& fragmentSource,
                                    const Checker& checker = {}, int timeoutSeconds = 600);

// FNV-1a name of a (vertex, fragment) GLSL pair, as the shader cache stores it: <name>.vert.hlsl / <name>.frag.hlsl.
std::string cacheName(const std::string& vertex, const std::string& fragment);

// The directory the game keeps its D3D9 shader cache in (%LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9),
// created if missing; empty when there is no such place.
std::string shaderCacheDir();

// Batch translation of a dumped pack folder (the dev tool falcon_sm3_translate, the C++ replacement of translate.py):
// reads <dumpDir>/<program>.vert|.frag (newlines as text mode does), writes <outDir>/<program>.<stage>.hlsl,
// status.txt and notes.txt; with cacheDir also writes the complete programs as <hash>.<stage>.hlsl like the game's
// cache. Translates on `threads` threads. `fxcRunner`, when set, is the sm3check.exe of the prototype (run with the
// list/result files in outDir, exactly as translate.py did); otherwise `selfExe` (current executable when empty) is
// started with --falcon-sm3-check.
int translateDumpFolder(const std::string& dumpDir, const std::string& outDir, const std::string& cacheDir, int threads,
                        const std::string& selfExe, const std::string& fxcRunner, int timeoutSeconds = 600);

// The falcon_sm3_translate command line:
//   <dump dir> <out dir> [--cache <dir>] [-j N] [--timeout S] [--exe <helper exe>] [--fxc <sm3check>]
int translateCli(int argc, char** argv);

}  // namespace falcon::sm3
