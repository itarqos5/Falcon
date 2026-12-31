// The D3D9 (Shader Model 3.0) shader-pack translator: GLSL -> SPIR-V (glslang) -> HLSL (SPIRV-Cross) -> the SM3
// fix-ups (src/d3d9/sm3_glsl.cpp, sm3_hlsl.cpp, sm3_patches.cpp) -> compile checks and the fallback ladders of
// tools/sm3/translate.py, now in this program. The compile check runs in a helper process (this executable started
// again with --falcon-sm3-check) so a shader that makes the compiler hang or crash cannot take the game down.

#include "falcon/d3d9/sm3_translate.hpp"

#include "falcon/platform/dirs.hpp"
#include "sm3_internal.hpp"

#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <spirv_hlsl.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <d3d9.h>
#include <d3dcompiler.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace falcon::sm3 {

namespace {

namespace fs = std::filesystem;
using detail::CutGroup;
using detail::XformOp;

std::string hexLower(int value) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%x", static_cast<unsigned>(value));
    return buf;
}

bool readFileBinary(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool writeFileBinary(const fs::path& path, const std::string& data) {
    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

// Python's text mode read (universal newlines): CRLF and lone CR become LF.
std::string normalizeNewlinesText(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\r') {
            out += '\n';
            if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
        } else {
            out += raw[i];
        }
    }
    return out;
}

// Python str.splitlines() for the ASCII line ends that appear in compiler logs.
std::vector<std::string> splitLogLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string cur;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r' || c == '\n') {
            lines.push_back(cur);
            cur.clear();
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

std::string firstErrorLine(const std::string& log) {
    for (const std::string& line : splitLogLines(log)) {
        if (line.find("ERROR") != std::string::npos) return line;
    }
    return log.substr(0, 150);
}

std::string trimCr(const std::string& s) {
    std::string out = s;
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) out.pop_back();
    return out;
}

// ---- GLSL -> HLSL ------------------------------------------------------------------------------------------------

struct HlslOutcome {
    bool ok = false;
    std::string body;
    std::string kind;
    std::string detail;
};

HlslOutcome toHlsl(const std::string& source, const std::string& name, bool vertex) {
    const EShLanguage lang = vertex ? EShLangVertex : EShLangFragment;
    static std::once_flag glslangOnce;
    std::call_once(glslangOnce, [] { glslang::InitializeProcess(); });

    // The flags of `glslangValidator -G --auto-map-locations --auto-map-bindings`: OpenGL semantics, automatic
    // location/binding assignment, SPIR-V 1.0, the default (ES 100) version when the source has no #version.
    const EShMessages messages = EShMsgSpvRules;
    const char* strings[1] = {source.c_str()};
    const char* names[1] = {name.c_str()};
    glslang::TShader shader(lang);
    shader.setStringsWithLengthsAndNames(strings, nullptr, names, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientOpenGL, 100);
    shader.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    shader.setAutoMapBindings(true);
    shader.setAutoMapLocations(true);
    if (!shader.parse(GetDefaultResources(), 100, false, messages)) {
        const std::string log = std::string(shader.getInfoLog()) + shader.getInfoDebugLog();
        return {false, {}, "1-glslang", firstErrorLine(log)};
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages)) {
        const std::string log = std::string(program.getInfoLog()) + program.getInfoDebugLog();
        return {false, {}, "1-glslang", firstErrorLine(log)};
    }
    std::vector<unsigned int> spirv;
    spv::SpvBuildLogger logger;
    glslang::SpvOptions options;
    glslang::GlslangToSpv(*program.getIntermediate(lang), spirv, &logger, &options);
    if (spirv.empty()) return {false, {}, "1-glslang", firstErrorLine(logger.getAllMessages())};

    // The flags of `spirv-cross --hlsl --shader-model 30 --fixup-clipspace`: HLSL for SM 3.0 (which enables the
    // dummy sampler and combined image-samplers), clip-space Z fixed up, combined samplers named as it names them.
    try {
        spirv_cross::CompilerHLSL compiler(spirv);
        auto common = compiler.get_common_options();
        common.vertex.fixup_clipspace = true;
        compiler.set_common_options(common);
        auto hlslOptions = compiler.get_hlsl_options();
        hlslOptions.shader_model = 30;
        compiler.set_hlsl_options(hlslOptions);
        const uint32_t dummy = compiler.build_dummy_sampler_for_combined_images();
        if (dummy != 0) {
            compiler.set_decoration(dummy, spv::DecorationDescriptorSet, 0);
            compiler.set_decoration(dummy, spv::DecorationBinding, 0);
        }
        compiler.build_combined_image_samplers();
        for (const auto& remap : compiler.get_combined_image_samplers()) {
            compiler.set_name(remap.combined_id, "SPIRV_Cross_Combined" + compiler.get_name(remap.image_id) +
                                                       compiler.get_name(remap.sampler_id));
        }
        compiler.remap_num_workgroups_builtin();
        std::string hlsl = compiler.compile();
        hlsl = detail::sm3LoopBounds(detail::zeroLocals(hlsl));
        return {true, std::move(hlsl), "OK", ""};
    } catch (const std::exception& e) {
        return {false, {}, "2-spirv-cross", std::string("SPIRV-Cross threw an exception: ") + e.what()};
    }
}

// ---- compile checks (helper process, or directly in this one) -----------------------------------------------------

#ifdef _WIN32

struct LoadedCompiler {
    pD3DCompile compile = nullptr;
};

pD3DCompile localCompiler() {
    static std::once_flag once;
    static LoadedCompiler loaded;
    std::call_once(once, [] {
        const wchar_t* names[2] = {L"d3dcompiler_47.dll", L"d3dcompiler_43.dll"};
        for (const wchar_t* name : names) {
            HMODULE module = LoadLibraryW(name);
            if (module == nullptr) continue;
            const auto fn = reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(module, "D3DCompile")));
            if (fn != nullptr) {
                loaded.compile = fn;  // (the module stays loaded for the life of the process)
                return;
            }
            FreeLibrary(module);
        }
    });
    return loaded.compile;
}

LRESULT CALLBACK checkWndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

std::string sanitizeOneLine(std::string text) {
    for (char& ch : text) {
        if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
    }
    return text;
}

// Compiles one shader with fixed flags and, when a Direct3D 9 device can be made, asks it to create the shader too
// (CreateVertexShader/CreatePixelShader enforce limits D3DCompile does not). Mirrors tools/sm3/fxc.cpp.
CompileAnswer compileCheckLocalProfile(const std::string& profile, const std::string& displayName,
                                       const std::string& hlsl, int flags) {
    CompileAnswer ans;
    ans.flags = flags;
    const pD3DCompile compile = localCompiler();
    if (compile == nullptr) {
        ans.message = "no Direct3D shader compiler (d3dcompiler_47.dll / d3dcompiler_43.dll)";
        return ans;
    }
    ID3DBlob* code = nullptr;
    ID3DBlob* err = nullptr;
    const HRESULT hr = compile(hlsl.data(), hlsl.size(), displayName.c_str(), nullptr, nullptr, "main", profile.c_str(),
                               D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY | static_cast<DWORD>(flags), 0, &code, &err);
    std::string firstError;
    if (err != nullptr) {
        const char* text = static_cast<const char*>(err->GetBufferPointer());
        const std::string message(text, err->GetBufferSize());
        for (const std::string& line : splitLogLines(message)) {
            if (line.find("error") != std::string::npos) {
                firstError = line;
                break;
            }
        }
        err->Release();
    }
    const bool vertex = profile.rfind("vs_", 0) == 0;
    if (SUCCEEDED(hr) && code != nullptr) {
        IDirect3DDevice9* dev = nullptr;
        IDirect3D9* d3d = nullptr;
        HMODULE d9 = LoadLibraryA("d3d9.dll");
        using Create9Fn = IDirect3D9*(WINAPI*)(UINT);
        const auto create9 = d9 != nullptr ? reinterpret_cast<Create9Fn>(reinterpret_cast<void*>(GetProcAddress(d9, "Direct3DCreate9"))) : nullptr;
        d3d = create9 != nullptr ? create9(D3D_SDK_VERSION) : nullptr;
        HWND hwnd = nullptr;
        if (d3d != nullptr) {
            WNDCLASSA wc{};
            wc.lpfnWndProc = checkWndProc;
            wc.hInstance = GetModuleHandleA(nullptr);
            wc.lpszClassName = "falcon_sm3check";
            RegisterClassA(&wc);
            hwnd = CreateWindowA("falcon_sm3check", "x", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
            D3DPRESENT_PARAMETERS pp{};
            pp.Windowed = TRUE;
            pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
            pp.BackBufferFormat = D3DFMT_UNKNOWN;
            pp.BackBufferWidth = 16;
            pp.BackBufferHeight = 16;
            if (hwnd == nullptr ||
                FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev))) {
                dev = nullptr;
            }
        }
        const DWORD* dw = static_cast<const DWORD*>(code->GetBufferPointer());
        const std::size_t bytes = code->GetBufferSize();
        HRESULT made = E_FAIL;
        if (dev != nullptr) {
            if (vertex) {
                IDirect3DVertexShader9* sh = nullptr;
                made = dev->CreateVertexShader(dw, &sh);
                if (SUCCEEDED(made) && sh != nullptr) sh->Release();
            } else {
                IDirect3DPixelShader9* sh = nullptr;
                made = dev->CreatePixelShader(dw, &sh);
                if (SUCCEEDED(made) && sh != nullptr) sh->Release();
            }
        } else {
            made = S_OK;  // no device available: compile check only
        }
        if (SUCCEEDED(made)) {
            ans.ok = true;
        } else if (firstError.empty()) {
            char msg[160];
            std::snprintf(msg, sizeof msg, "create refused: Direct3D rejected the %zu-byte %s shader", bytes,
                          vertex ? "vertex" : "pixel");
            firstError = msg;
        }
        if (dev != nullptr) dev->Release();
        if (d3d != nullptr) d3d->Release();
        if (hwnd != nullptr) DestroyWindow(hwnd);
        code->Release();
    } else if (code != nullptr) {
        code->Release();
    }
    if (!ans.ok) {
        if (firstError.empty()) firstError = "compile failed";
        ans.message = sanitizeOneLine(firstError);
    }
    return ans;
}

fs::path currentExecutablePath() {
    std::wstring buf(512, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return fs::path(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

std::wstring quoteArg(const std::wstring& arg) { return L"\"" + arg + L"\""; }

struct ChildResult {
    bool started = false;
    bool timedOut = false;
};

// Starts a process with optional stdout/stderr redirected to a file, waits at most timeoutSeconds and kills it on
// timeout. `args` is the argument part of the command line (already quoted).
ChildResult runChildProcess(const fs::path& exe, const std::wstring& args, int timeoutSeconds, const fs::path* stdoutFile,
                            const fs::path* cwd) {
    ChildResult result;
    std::wstring commandLine = quoteArg(exe.wstring()) + L" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    HANDLE outHandle = INVALID_HANDLE_VALUE;
    HANDLE nulIn = INVALID_HANDLE_VALUE;
    HANDLE nulErr = INVALID_HANDLE_VALUE;
    if (stdoutFile != nullptr) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof sa;
        sa.bInheritHandle = TRUE;
        outHandle = CreateFileW(stdoutFile->wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        nulIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        nulErr = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (outHandle == INVALID_HANDLE_VALUE || nulIn == INVALID_HANDLE_VALUE || nulErr == INVALID_HANDLE_VALUE) {
            if (outHandle != INVALID_HANDLE_VALUE) CloseHandle(outHandle);
            if (nulIn != INVALID_HANDLE_VALUE) CloseHandle(nulIn);
            if (nulErr != INVALID_HANDLE_VALUE) CloseHandle(nulErr);
            return result;
        }
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdOutput = outHandle;
        si.hStdError = nulErr;
        si.hStdInput = nulIn;
    }
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exe.wstring().c_str(), commandLine.data(), nullptr, nullptr, stdoutFile != nullptr ? TRUE : FALSE,
                                   CREATE_NO_WINDOW, nullptr, cwd != nullptr ? cwd->wstring().c_str() : nullptr, &si, &pi);
    if (outHandle != INVALID_HANDLE_VALUE) CloseHandle(outHandle);
    if (nulIn != INVALID_HANDLE_VALUE) CloseHandle(nulIn);
    if (nulErr != INVALID_HANDLE_VALUE) CloseHandle(nulErr);
    if (!ok) return result;
    result.started = true;
    const DWORD waitMs = timeoutSeconds > 0 ? static_cast<DWORD>(timeoutSeconds) * 1000u : INFINITE;
    const DWORD waited = WaitForSingleObject(pi.hProcess, waitMs);
    if (waited == WAIT_TIMEOUT) {
        result.timedOut = true;
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return result;
}

#endif  // _WIN32

}  // namespace

CompileAnswer compileCheckLocal(const std::string& stage, const std::string& hlsl, int flags) {
#ifdef _WIN32
    const bool vertex = stage == "vert";
    return compileCheckLocalProfile(vertex ? "vs_3_0" : "ps_3_0", vertex ? "shader.vert.hlsl" : "shader.frag.hlsl", hlsl, flags);
#else
    (void)stage;
    (void)hlsl;
    (void)flags;
    CompileAnswer ans;
    ans.message = "Direct3D 9 is not available on this platform";
    return ans;
#endif
}

int runCheckHelper(int argc, char** argv) {
    (void)argc;
    (void)argv;
#ifdef _WIN32
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr || wargc < 4) {
        if (wargv != nullptr) LocalFree(wargv);
        return 2;
    }
    const fs::path requestPath(wargv[2]);
    const fs::path answerPath(wargv[3]);
    LocalFree(wargv);
    std::string text;
    if (!readFileBinary(requestPath, text)) return 1;
    const std::size_t n1 = text.find('\n');
    const std::size_t n2 = n1 == std::string::npos ? std::string::npos : text.find('\n', n1 + 1);
    const std::size_t n3 = n2 == std::string::npos ? std::string::npos : text.find('\n', n2 + 1);
    if (n3 == std::string::npos) return 1;
    const std::string flagsHex = trimCr(text.substr(0, n1));
    const std::string profile = trimCr(text.substr(n1 + 1, n2 - n1 - 1));
    const std::string displayName = trimCr(text.substr(n2 + 1, n3 - n2 - 1));
    const std::string source = text.substr(n3 + 1);
    const int flags = static_cast<int>(std::strtoul(flagsHex.c_str(), nullptr, 16));
    const CompileAnswer answer = compileCheckLocalProfile(profile, displayName, source, flags);
    std::string answerText;
    if (answer.ok) answerText = "OK " + hexLower(answer.flags) + "\n";
    else if (answer.noAnswer) answerText = "NOANSWER\n";
    else answerText = "FAIL " + answer.message + "\n";
    return writeFileBinary(answerPath, answerText) ? 0 : 1;
#else
    return 2;
#endif
}

CompileAnswer compileCheck(const std::string& stage, const std::string& hlsl, int flags, int timeoutSeconds,
                           const std::string& exePath) {
    CompileAnswer failed;
    failed.flags = flags;
    failed.noAnswer = true;
#ifdef _WIN32
    const fs::path exe = exePath.empty() ? currentExecutablePath() : fs::absolute(fs::path(exePath));
    if (exe.empty()) return failed;
    static std::atomic<unsigned long long> sequence{0};
    const unsigned long long id = ++sequence;
    std::error_code ec;
    const fs::path tempDir = fs::temp_directory_path(ec) / "falcon_sm3_check";
    if (ec) return failed;
    fs::create_directories(tempDir, ec);
    const std::string stem = "check_" + std::to_string(static_cast<unsigned long>(GetCurrentProcessId())) + "_" + std::to_string(id);
    const fs::path requestPath = tempDir / (stem + ".req");
    const fs::path answerPath = tempDir / (stem + ".ans");
    std::error_code ignored;
    fs::remove(answerPath, ignored);
    const bool vertex = stage == "vert";
    const std::string profile = vertex ? "vs_3_0" : "ps_3_0";
    const std::string displayName = vertex ? "shader.vert.hlsl" : "shader.frag.hlsl";
    const std::string request = hexLower(flags) + "\n" + profile + "\n" + displayName + "\n" + hlsl;
    if (!writeFileBinary(requestPath, request)) {
        fs::remove(requestPath, ignored);
        return failed;
    }
    const std::wstring args = L"--falcon-sm3-check " + quoteArg(requestPath.wstring()) + L" " + quoteArg(answerPath.wstring());
    const ChildResult child = runChildProcess(exe, args, timeoutSeconds, nullptr, nullptr);
    std::string answerText;
    const bool haveAnswer = child.started && !child.timedOut && readFileBinary(answerPath, answerText);
    fs::remove(requestPath, ignored);
    fs::remove(answerPath, ignored);
    if (!haveAnswer) return failed;
    std::string line = answerText.substr(0, answerText.find('\n'));
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("OK ", 0) == 0) {
        CompileAnswer answer;
        answer.ok = true;
        answer.flags = static_cast<int>(std::strtoul(line.c_str() + 3, nullptr, 16));
        return answer;
    }
    if (line.rfind("FAIL", 0) == 0) {
        CompileAnswer answer;
        answer.ok = false;
        answer.noAnswer = false;
        answer.flags = flags;
        answer.message = line.size() > 5 ? line.substr(5) : std::string();
        if (answer.message.empty()) answer.message = "compile failed";
        return answer;
    }
    return failed;
#else
    (void)stage;
    (void)hlsl;
    (void)flags;
    (void)timeoutSeconds;
    (void)exePath;
    return failed;
#endif
}

std::string cacheName(const std::string& vertex, const std::string& fragment) {
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (const std::string* source : {&vertex, &fragment}) {
        for (const char ch : *source) {
            if (ch != '\r') hash = (hash ^ static_cast<unsigned char>(ch)) * 0x100000001B3ull;
        }
        hash = (hash ^ 0xFFu) * 0x100000001B3ull;
    }
    char name[17];
    std::snprintf(name, sizeof name, "%016llx", static_cast<unsigned long long>(hash));
    return name;
}

std::string shaderCacheDir() {
    const auto base = falcon::falconDataDir();
    if (!base) return {};
    const fs::path dir = *base / "game" / "26.4" / "shaders_cache" / "d3d9";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return {};
    return dir.string();
}

// ---- the translation pipeline (translate.py's translate()) -------------------------------------------------------

namespace {

struct RawStage {
    bool translated = false;
    std::string body;
    std::string kind;
    std::string detail;
};

struct RawTranslation {
    RawStage vert;
    RawStage frag;
    std::vector<std::string> notes;  // unprefixed
};

RawTranslation translateOnce(const std::string& program, const std::string& vertexSource, const std::string& fragmentSource,
                             bool hoist, const std::vector<const CutGroup*>& cuts, const std::vector<XformOp>& xform) {
    std::string vsrc = vertexSource;
    std::string fsrc = fragmentSource;
    for (const CutGroup* group : cuts) fsrc = detail::cutSource(fsrc, group->functions);
    fsrc = detail::structuralPatches(fsrc);
    if (hoist) fsrc = detail::hoistConstants(vsrc, fsrc);
    const bool clip = detail::needsFragDepth(fsrc);

    RawTranslation result;
    std::vector<std::string> notes;
    const std::string* sources[2] = {&vsrc, &fsrc};
    const bool isVertex[2] = {true, false};
    RawStage* stages[2] = {&result.vert, &result.frag};
    for (int i = 0; i < 2; ++i) {
        const std::string fixed = detail::fixGlsl(*sources[i], isVertex[i] ? "vert" : "frag", clip, notes);
        const std::string name = program + (isVertex[i] ? ".vert" : ".frag");
        HlslOutcome outcome = toHlsl(fixed, name, isVertex[i]);
        RawStage& stage = *stages[i];
        if (!outcome.ok) {
            stage.translated = false;
            stage.kind = outcome.kind;
            stage.detail = outcome.detail;
            continue;
        }
        std::string body = std::move(outcome.body);
        if (detail::searchRe(*sources[i], detail::compileRe(R"rx(^\s*uniform\s+sampler2D\s+texture\s*;)rx", true))) {
            body = detail::aliasTexture(body);
        }
        stage.translated = true;
        stage.body = std::move(body);
    }
    if (result.vert.translated && result.frag.translated) {
        detail::linkHlsl(result.vert.body, result.frag.body, notes);
        bool packedTooMany = false;
        for (const std::string& note : notes)
            if (note.find("packed varyings") != std::string::npos) packedTooMany = true;
        if (!hoist && packedTooMany) {
            return translateOnce(program, vertexSource, fragmentSource, true, cuts, xform);
        }
    }
    if (clip && result.frag.translated) result.frag.body = detail::emitDepthOutput(result.frag.body);
    for (int i = 0; i < 2; ++i) {
        RawStage& stage = *stages[i];
        if (!stage.translated) continue;
        if (isVertex[i]) {
            // The renderer draws upside down into textures, to lay them out as OpenGL does.
            const std::string flipped = detail::replaceAll(stage.body, "gl_Position.y = gl_Position.y + gl_HalfPixel.y",
                                                           "gl_Position.y = gl_Position.y * falconFlipY + gl_HalfPixel.y");
            if (flipped != stage.body) stage.body = "uniform float falconFlipY;\n" + flipped;
        } else {
            std::string text = detail::sm3Pixel(stage.body);
            if (!xform.empty()) {
                text = detail::applyHlslTransforms(text, xform);
                notes.push_back("hlsl transforms " + detail::xformLabel(xform));
            }
            stage.body = std::move(text);
        }
    }
    result.notes = std::move(notes);
    return result;
}

// Python's line for the flags marker: strip any old marker lines, and put "// falcon-flags <hex>" under
// "// falcon-hlsl" when the chosen flags are not 0.
std::string withFlagsMarker(const std::string& input, int chosen) {
    std::string text = input;
    if (text.find("// falcon-flags ") != std::string::npos) {
        std::vector<std::string> kept;
        for (const std::string& line : detail::splitLines(text)) {
            if (line.rfind("// falcon-flags ", 0) != 0) kept.push_back(line);
        }
        text = detail::join(kept, "\n");
    }
    if (chosen != 0) {
        const std::size_t nl = text.find('\n');
        if (nl == std::string::npos) return text + "\n// falcon-flags " + hexLower(chosen) + "\n";
        return text.substr(0, nl) + "\n// falcon-flags " + hexLower(chosen) + "\n" + text.substr(nl + 1);
    }
    return text;
}

// One stage's check (translate.py's check(name)): compile attempts with the flag order for the size of the HLSL,
// heavy shaders writing DEPTH keeping the older order; writes the chosen flags into `content` when one passes.
std::pair<std::string, std::string> checkStage(const std::string& stage, std::string& content, const std::vector<int>& onlyFlags,
                                               int timeoutSeconds, const Checker& checker) {
    struct Attempt {
        int flags;
        int limit;
    };
    std::vector<Attempt> attempts;
    // translate.py stats the .hlsl file it wrote with write_text: on Windows every LF is CRLF on disk. Keep the same
    // size for the heavy/light threshold.
    const std::size_t fileSize =
        content.size() + static_cast<std::size_t>(std::count(content.begin(), content.end(), '\n'));
    if (!onlyFlags.empty()) {
        for (const int flags : onlyFlags) attempts.push_back({flags, 60});
    } else if (fileSize > 40000) {
        if (stage == "frag" && content.find("float falconDepth : DEPTH;") != std::string::npos) {
            attempts = {{0x4000, 30}, {0x4400, 30}, {0x8000, 60}, {0, 30}, {0x400, 20}, {4, 20}};
        } else {
            attempts = {{0, 30}, {0x400, 20}, {0x8000, 60}, {4, 20}, {0x4000, 25}, {0x4400, 25}};
        }
    } else {
        attempts = {{0, 15}, {0x400, 15}, {0x8000, 30}, {0x4000, 25}, {0x4400, 25}, {4, 20}};
    }
    std::optional<CompileAnswer> answer;
    for (const Attempt& attempt : attempts) {
        const int limit = timeoutSeconds > 0 ? std::min(attempt.limit, timeoutSeconds) : attempt.limit;
        CompileAnswer got = checker(stage, content, attempt.flags, limit);
        if (got.noAnswer) continue;
        if (got.ok) {
            answer = got;
            break;
        }
        if (!answer) answer = got;
    }
    if (answer && answer->ok) {
        const int chosen = answer->flags;
        content = withFlagsMarker(content, chosen);
        return {"OK", chosen == 0 ? std::string() : "flags " + hexLower(chosen)};
    }
    if (!answer) return {"3-d3dcompile", "error: no result after " + std::to_string(timeoutSeconds) + " s"};
    return {"3-d3dcompile", answer->message};
}

constexpr const char* kPs3Limits[] = {"temp register", "constant register", "create refused", "instruction slot"};

bool hasPs3Limit(const std::string& lower) {
    for (const char* key : kPs3Limits)
        if (lower.find(key) != std::string::npos) return true;
    return false;
}

XformOp makeOp(XformOp::Kind kind, int threshold = 0) {
    XformOp op;
    op.kind = kind;
    op.threshold = threshold;
    return op;
}

using Tier = std::pair<std::vector<XformOp>, std::string>;

std::vector<Tier> tiersFor(const std::string& error) {
    constexpr int kPruneOrder[] = {30, 16, 8, 12, 24, 10, 6, 4};
    std::vector<Tier> ladderConst;
    ladderConst.push_back({{makeOp(XformOp::Pack)}, "pack"});
    for (const int t : kPruneOrder)
        ladderConst.push_back({{makeOp(XformOp::Pack), makeOp(XformOp::Prune, t)}, "pack+prune" + std::to_string(t)});
    std::vector<Tier> ladderTemp;
    ladderTemp.push_back({{makeOp(XformOp::Getters)}, "getters"});
    ladderTemp.push_back({{makeOp(XformOp::Getters), makeOp(XformOp::Pack)}, "getters+pack"});
    ladderTemp.push_back({{makeOp(XformOp::Pack)}, "pack"});
    for (const int t : kPruneOrder)
        ladderTemp.push_back({{makeOp(XformOp::Getters), makeOp(XformOp::Pack), makeOp(XformOp::Prune, t)},
                              "getters+pack+prune" + std::to_string(t)});
    for (const int t : kPruneOrder)
        ladderTemp.push_back({{makeOp(XformOp::Pack), makeOp(XformOp::Prune, t)}, "pack+prune" + std::to_string(t)});
    std::vector<Tier> ladderOther;
    ladderOther.push_back({{makeOp(XformOp::Guard)}, "guard"});
    for (const Tier& tier : ladderConst) ladderOther.push_back(tier);

    const std::string msg = detail::toLower(error);
    if (msg.find("x4579") != std::string::npos) return ladderOther;
    if (msg.find("x4505") != std::string::npos || msg.find("temp register") != std::string::npos) return ladderTemp;
    if (msg.find("x4507") != std::string::npos || msg.find("constant register") != std::string::npos ||
        msg.find("create refused") != std::string::npos || msg.find("instruction slot") != std::string::npos) {
        return ladderConst;
    }
    return ladderOther;
}

}  // namespace

ProgramTranslation translateProgram(const std::string& program, const std::string& vertexSource,
                                    const std::string& fragmentSource, const Checker& checkerIn, int timeoutSeconds) {
    Checker checker = checkerIn;
    if (!checker) {
        checker = [](const std::string& stage, const std::string& hlsl, int flags, int timeout) {
            return compileCheck(stage, hlsl, flags, timeout);
        };
    }
    struct Status {
        std::string kind;
        std::string detail;
        Status() = default;
        Status(std::string k, std::string d) : kind(std::move(k)), detail(std::move(d)) {}
        Status(const std::pair<std::string, std::string>& pair) : kind(pair.first), detail(pair.second) {}
    };
    std::map<std::string, Status> status;
    std::string content[2];
    bool hasContent[2] = {false, false};
    const std::string vertKey = program + ".vert";
    const std::string fragKey = program + ".frag";
    std::vector<std::string> notes;

    auto adopt = [&](const RawTranslation& raw) {
        const RawStage* stages[2] = {&raw.vert, &raw.frag};
        for (int i = 0; i < 2; ++i) {
            if (!stages[i]->translated) continue;
            content[i] = "// falcon-hlsl\n" + stages[i]->body;
            hasContent[i] = true;
        }
    };

    // 1. First translation, then a compile check of each translated stage.
    const RawTranslation initial = translateOnce(program, vertexSource, fragmentSource, false, {}, {});
    adopt(initial);
    for (const std::string& note : initial.notes) notes.push_back(program + ": " + note);
    if (!initial.vert.translated) status[vertKey] = {initial.vert.kind, initial.vert.detail};
    if (!initial.frag.translated) status[fragKey] = {initial.frag.kind, initial.frag.detail};
    if (hasContent[0]) status[vertKey] = checkStage("vert", content[0], {}, timeoutSeconds, checker);
    if (hasContent[1]) status[fragKey] = checkStage("frag", content[1], {}, timeoutSeconds, checker);

    // 2. Retranslates with HLSL transforms until one compiles (translate.py's try_tiers).
    struct TierResult {
        Status answer;
        std::string label;
    };
    auto tryTiers = [&](const std::vector<const CutGroup*>& cuts, const std::string& error) -> std::optional<TierResult> {
        std::set<std::string> seen;
        for (const Tier& tier : tiersFor(error)) {
            if (!seen.insert(tier.second).second) continue;
            const RawTranslation raw = translateOnce(program, vertexSource, fragmentSource, false, cuts, tier.first);
            adopt(raw);
            if (!raw.vert.translated || !raw.frag.translated) continue;
            const std::pair<std::string, std::string> answer = checkStage("frag", content[1], {0}, timeoutSeconds, checker);
            if (answer.first == "OK") return TierResult{{answer.first, answer.second}, tier.second};
            const std::string low = detail::toLower(answer.second);
            if (!hasPs3Limit(low) && low.find("x45") == std::string::npos) break;
        }
        return std::nullopt;
    };

    auto currentDetail = [&](const std::string& key) {
        const auto it = status.find(key);
        return it != status.end() ? it->second.detail : std::string();
    };

    // 3. Gives up one effect after another until the pixel shader fits ps_3_0 (translate.py's reduce).
    const bool tooBig = hasPs3Limit(detail::toLower(currentDetail(fragKey)));
    if (tooBig) {
        std::string fragRaw = fragmentSource;
        std::vector<const CutGroup*> applied;
        std::vector<std::string> names;
        for (const CutGroup& group : detail::cutGroups()) {
            bool found = false;
            detail::cutSource(fragRaw, group.functions, &found);
            if (!found) continue;
            applied.push_back(&group);
            names.push_back(group.label);
            const RawTranslation raw = translateOnce(program, vertexSource, fragmentSource, false, applied, {});
            adopt(raw);
            if (!raw.vert.translated || !raw.frag.translated) break;
            const std::pair<std::string, std::string> answer = checkStage("frag", content[1], {}, timeoutSeconds, checker);
            if (answer.first == "OK") {
                status[fragKey] = {answer.first, answer.second};
                status[vertKey] = checkStage("vert", content[0], {}, timeoutSeconds, checker);
                notes.push_back(program + ": reduced to fit ps_3_0, without " + detail::join(names, ", "));
                break;
            }
            status[fragKey] = {answer.first, answer.second};
            const std::string low = detail::toLower(answer.second);
            if (hasPs3Limit(low) || low.find("x45") != std::string::npos) {
                const auto got = tryTiers(applied, answer.second);
                if (got) {
                    status[fragKey] = got->answer;
                    status[vertKey] = checkStage("vert", content[0], {}, timeoutSeconds, checker);
                    notes.push_back(program + ": reduced to fit ps_3_0, without " + detail::join(names, ", ") + " (" +
                                    got->label + ")");
                    break;
                }
            }
            if (!hasPs3Limit(low)) break;
        }
    }

    // 4. Whatever still does not compile gets the transform ladders with no cut applied (translate.py's finish).
    {
        const auto it = status.find(fragKey);
        if (it != status.end() && it->second.kind != "OK") {
            const auto got = tryTiers({}, it->second.detail);
            if (got) {
                status[fragKey] = got->answer;
                status[vertKey] = checkStage("vert", content[0], {}, timeoutSeconds, checker);
                notes.push_back(program + ": transformed to fit ps_3_0 (" + got->label + ")");
            }
        }
    }

    ProgramTranslation result;
    const auto vIt = status.find(vertKey);
    const auto fIt = status.find(fragKey);
    result.vertexKind = vIt != status.end() ? vIt->second.kind : std::string("3-d3dcompile");
    result.vertexDetail = vIt != status.end() ? vIt->second.detail : std::string();
    result.fragmentKind = fIt != status.end() ? fIt->second.kind : std::string("3-d3dcompile");
    result.fragmentDetail = fIt != status.end() ? fIt->second.detail : std::string();
    result.vertexHlsl = hasContent[0] ? content[0] : std::string();
    result.fragmentHlsl = hasContent[1] ? content[1] : std::string();
    result.vertexOk = result.vertexKind == "OK";
    result.fragmentOk = result.fragmentKind == "OK";
    result.ok = result.vertexOk && result.fragmentOk;
    result.notes = std::move(notes);
    return result;
}

// ---- batch translation (translate.py's main()) -------------------------------------------------------------------

namespace {

#ifdef _WIN32
// The prototype's checker: writes <name>.hlsl / <name>.list, runs sm3check.exe with the flags, reads <name>.result.
Checker makeFxcChecker(const fs::path& outDir, const std::string& program, const fs::path& fxcRunner) {
    return [outDir, program, fxcRunner](const std::string& stage, const std::string& hlsl, int flags,
                                        int timeoutSeconds) -> CompileAnswer {
        const std::string name = program + "." + stage;
        const bool vertex = stage == "vert";
        const fs::path listPath = outDir / (name + ".list");
        const fs::path resultPath = outDir / (name + ".result");
        writeFileBinary(outDir / (name + ".hlsl"), hlsl);
        writeFileBinary(listPath, name + ".hlsl " + (vertex ? "vs_3_0" : "ps_3_0") + "\n");
        std::error_code ignored;
        fs::remove(resultPath, ignored);
        const std::string flagsHex = hexLower(flags);
        const std::wstring args = quoteArg(fs::path(name + ".list").wstring()) + L" " + std::wstring(flagsHex.begin(), flagsHex.end());
        const ChildResult child = runChildProcess(fxcRunner, args, timeoutSeconds, &resultPath, &outDir);
        CompileAnswer answer;
        answer.flags = flags;
        if (!child.started || child.timedOut) {
            answer.noAnswer = true;
            return answer;
        }
        std::string result;
        if (!readFileBinary(resultPath, result)) {
            answer.noAnswer = true;
            return answer;
        }
        for (const std::string& line : detail::splitLines(result)) {
            std::vector<std::string> parts = detail::splitChar(line, '\t');
            while (parts.size() < 3) parts.push_back(std::string());
            if (trimCr(parts[0]) != name + ".hlsl") continue;
            const std::string kind = trimCr(parts[1]);
            const std::string rest = detail::trim(trimCr(parts[2]));
            if (kind == "OK") {
                answer.ok = true;
                answer.noAnswer = false;
                answer.flags = static_cast<int>(std::strtoul(rest.c_str(), nullptr, 16));
                answer.message.clear();
            } else {
                answer.ok = false;
                answer.noAnswer = false;
                answer.flags = flags;
                answer.message = rest;
            }
            return answer;
        }
        answer.noAnswer = true;
        return answer;
    };
}
#endif

std::string cleanErrorForGroup(const std::string& error) {
    std::string text = error;
    const std::size_t at = text.find("error");
    if (at != std::string::npos) text = text.substr(at);
    text = detail::subRe(text, detail::compileRe(R"rx('[^']*')rx"), "'X'");
    if (text.size() > 140) text.resize(140);
    return text;
}

}  // namespace

int translateDumpFolder(const std::string& dumpDir, const std::string& outDir, const std::string& cacheDir, int threads,
                        const std::string& selfExe, const std::string& fxcRunner, int timeoutSeconds) {
    std::error_code ec;
    const fs::path dumpPath = fs::absolute(fs::path(dumpDir), ec);
    const fs::path outPath = fs::absolute(fs::path(outDir), ec);
    fs::create_directories(outPath, ec);
    std::error_code ignored;

    std::vector<std::string> programs;
    for (const auto& entry : fs::directory_iterator(dumpPath, ignored)) {
        if (!entry.is_regular_file(ignored)) continue;
        std::string ext = entry.path().extension().string();
        if (detail::toLower(ext) != ".frag") continue;
        programs.push_back(entry.path().stem().string());
    }
    std::sort(programs.begin(), programs.end());

    struct ProgramResult {
        ProgramTranslation translation;
        std::string rawVert;
        std::string rawFrag;
    };
    std::vector<ProgramResult> results(programs.size());
    fs::path fxcPath;
    if (!fxcRunner.empty()) {
        fxcPath = fs::absolute(fs::path(fxcRunner));
    }
    std::atomic<std::size_t> next{0};
    auto worker = [&]() {
        for (;;) {
            const std::size_t i = next.fetch_add(1);
            if (i >= programs.size()) break;
            const std::string& program = programs[i];
            std::string rawVert, rawFrag;
            readFileBinary(dumpPath / (program + ".vert"), rawVert);
            readFileBinary(dumpPath / (program + ".frag"), rawFrag);
            results[i].rawVert = rawVert;
            results[i].rawFrag = rawFrag;
            const std::string vertexSource = normalizeNewlinesText(rawVert);
            const std::string fragmentSource = normalizeNewlinesText(rawFrag);
            Checker checker;
#ifdef _WIN32
            if (!fxcPath.empty()) {
                checker = makeFxcChecker(outPath, program, fxcPath);
            } else
#endif
            {
                checker = [selfExe](const std::string& stage, const std::string& hlsl, int flags, int timeout) {
                    return compileCheck(stage, hlsl, flags, timeout, selfExe);
                };
            }
            results[i].translation = translateProgram(program, vertexSource, fragmentSource, checker, timeoutSeconds);
        }
    };
    const int wanted = std::max(1, threads);
    const int count = std::min<int>(wanted, std::max<int>(1, static_cast<int>(programs.size())));
    std::vector<std::thread> pool;
    for (int t = 0; t < count; ++t) pool.emplace_back(worker);
    for (auto& thread : pool) thread.join();

    std::map<std::string, std::pair<std::string, std::string>> status;
    std::vector<std::string> notes;
    for (std::size_t i = 0; i < programs.size(); ++i) {
        const std::string& program = programs[i];
        const ProgramTranslation& tr = results[i].translation;
        status[program + ".vert"] = {tr.vertexKind, tr.vertexDetail};
        status[program + ".frag"] = {tr.fragmentKind, tr.fragmentDetail};
        for (const std::string& note : tr.notes) notes.push_back(note);
        if (!tr.vertexHlsl.empty()) writeFileBinary(outPath / (program + ".vert.hlsl"), tr.vertexHlsl);
        if (!tr.fragmentHlsl.empty()) writeFileBinary(outPath / (program + ".frag.hlsl"), tr.fragmentHlsl);
    }
    for (std::size_t i = 0; i < programs.size(); ++i) {
        for (const std::string& note : results[i].translation.notes) {
            if (note.find(": reduced to fit ") != std::string::npos || note.find(": transformed to fit ") != std::string::npos)
                std::printf("%s\n", note.c_str());
        }
    }

    int okStages = 0;
    for (const auto& entry : status)
        if (entry.second.first == "OK") ++okStages;
    int complete = 0;
    for (const std::string& program : programs) {
        if (status[program + ".vert"].first == "OK" && status[program + ".frag"].first == "OK") ++complete;
    }
    std::printf("stages OK: %d / %zu; complete programs: %d / %zu\n", okStages, status.size(), complete, programs.size());

    std::map<std::pair<std::string, std::string>, std::vector<std::string>> groups;
    for (const auto& entry : status) {  // sorted by name, as translate.py's sorted(status.items())
        if (entry.second.first == "OK") continue;
        groups[{entry.second.first, cleanErrorForGroup(entry.second.second)}].push_back(entry.first);
    }
    std::vector<std::pair<std::pair<std::string, std::string>, std::vector<std::string>>> grouped(groups.begin(), groups.end());
    std::stable_sort(grouped.begin(), grouped.end(),
                     [](const auto& a, const auto& b) { return a.second.size() > b.second.size(); });
    for (const auto& entry : grouped) {
        std::string firstFew;
        for (std::size_t j = 0; j < entry.second.size() && j < 4; ++j) {
            if (j != 0) firstFew += ", ";
            firstFew += entry.second[j];
        }
        std::printf("  %zu %s | %s | %s\n", entry.second.size(), entry.first.first.c_str(), entry.first.second.c_str(),
                    firstFew.c_str());
    }
    std::fflush(stdout);

    std::string statusText;
    for (const auto& entry : status) {
        statusText += entry.first + "\t" + entry.second.first + "\t" + entry.second.second + "\n";
    }
    writeFileBinary(outPath / "status.txt", statusText);
    std::vector<std::string> sortedNotes = notes;
    std::sort(sortedNotes.begin(), sortedNotes.end());
    std::string notesText;
    for (const std::string& note : sortedNotes) notesText += note + "\n";
    writeFileBinary(outPath / "notes.txt", notesText);

    if (!cacheDir.empty()) {
        const fs::path cachePath(cacheDir);
        std::error_code cacheEc;
        fs::create_directories(cachePath, cacheEc);
        for (std::size_t i = 0; i < programs.size(); ++i) {
            const ProgramTranslation& tr = results[i].translation;
            if (!tr.ok) continue;
            const std::string name = cacheName(results[i].rawVert, results[i].rawFrag);
            writeFileBinary(cachePath / (name + ".vert.hlsl"), tr.vertexHlsl);
            writeFileBinary(cachePath / (name + ".frag.hlsl"), tr.fragmentHlsl);
        }
    }
    return 0;
}

int translateCli(int argc, char** argv) {
    std::vector<std::string> positional;
    std::string cacheDir, selfExe, fxcRunner;
    int threads = 2;
    int timeoutSeconds = 600;
    auto usage = []() {
        std::fprintf(stderr,
                     "usage: falcon_sm3_translate <dump dir> <out dir> [--cache <dir>] [-j N] [--timeout S]\n"
                     "                             [--exe <helper exe>] [--fxc <sm3check>]\n");
    };
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cache" && i + 1 < argc) {
            cacheDir = argv[++i];
        } else if (arg == "-j" && i + 1 < argc) {
            threads = std::atoi(argv[++i]);
        } else if (arg == "--timeout" && i + 1 < argc) {
            timeoutSeconds = std::atoi(argv[++i]);
        } else if (arg == "--exe" && i + 1 < argc) {
            selfExe = argv[++i];
        } else if (arg == "--fxc" && i + 1 < argc) {
            fxcRunner = argv[++i];
        } else if (arg == "-h" || arg == "--help") {
            usage();
            return 0;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "unknown option %s\n", arg.c_str());
            usage();
            return 2;
        } else {
            positional.push_back(arg);
        }
    }
    if (positional.size() != 2) {
        usage();
        return 2;
    }
    return translateDumpFolder(positional[0], positional[1], cacheDir, threads, selfExe, fxcRunner, timeoutSeconds);
}

}  // namespace falcon::sm3
