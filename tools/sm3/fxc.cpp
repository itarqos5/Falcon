#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <fstream>
#include <sstream>
#include <vector>

// fxc <list file of "path.hlsl profile"> [flags hex]:
// one result line per shader ("path\tOK\t<flags hex>" or "path\tFAIL\terror").
// Each shader is compiled with d3dcompiler_47 and then handed to a real Direct3D 9 device, because
// CreateVertexShader/CreatePixelShader enforce limits D3DCompile does not (64 KB of code, flow control).
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: sm3check <listfile> [flags-hex]\n"); return 1; }
    const bool fixedFlags = argc > 2;
    const DWORD onlyFlags = fixedFlags ? static_cast<DWORD>(std::strtoul(argv[2], nullptr, 16)) : 0;

    HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
    auto compile = compiler ? (pD3DCompile)GetProcAddress(compiler, "D3DCompile") : nullptr;
    if (!compile) { std::printf("cannot load d3dcompiler_47.dll\n"); return 1; }

    IDirect3DDevice9* dev = nullptr;
    IDirect3D9* d3d = nullptr;
    HMODULE d9 = LoadLibraryA("d3d9.dll");
    typedef IDirect3D9* (WINAPI *Create9Fn)(UINT);
    auto create9 = d9 ? (Create9Fn)GetProcAddress(d9, "Direct3DCreate9") : nullptr;
    if (create9) {
        d3d = create9(D3D_SDK_VERSION);
        if (d3d) {
            WNDCLASSA wc{};
            wc.lpfnWndProc = wndproc;
            wc.hInstance = GetModuleHandleA(nullptr);
            wc.lpszClassName = "falcon_sm3check";
            RegisterClassA(&wc);
            HWND hwnd = CreateWindowA("falcon_sm3check", "x", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
            D3DPRESENT_PARAMETERS pp{};
            pp.Windowed = TRUE;
            pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
            pp.BackBufferFormat = D3DFMT_UNKNOWN;
            pp.BackBufferWidth = 16;
            pp.BackBufferHeight = 16;
            if (FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev))) dev = nullptr;
        }
    }

    // Default order for a manual run, and the runtime's fallback order.
    const DWORD strategies[] = {0, D3DCOMPILE_PREFER_FLOW_CONTROL, D3DCOMPILE_SKIP_OPTIMIZATION,
                                D3DCOMPILE_OPTIMIZATION_LEVEL0, D3DCOMPILE_OPTIMIZATION_LEVEL0 | D3DCOMPILE_PREFER_FLOW_CONTROL,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3};
    std::ifstream list(argv[1]);
    std::string path, profile;
    while (list >> path >> profile) {
        std::ifstream in(path, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string src = ss.str();
        const bool vertex = profile.rfind("vs_", 0) == 0;
        std::string firstError;
        bool ok = false;
        DWORD used = onlyFlags;
        const int n = static_cast<int>(sizeof(strategies) / sizeof(strategies[0]));
        const int attempts = fixedFlags ? 1 : n;
        for (int i = 0; i < attempts && !ok; ++i) {
            const DWORD flags = fixedFlags ? onlyFlags : strategies[i];
            ID3DBlob* code = nullptr;
            ID3DBlob* err = nullptr;
            const HRESULT hr = compile(src.data(), src.size(), path.c_str(), nullptr, nullptr, "main", profile.c_str(),
                                       D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY | flags, 0, &code, &err);
            if (err) {
                const char* text = static_cast<const char*>(err->GetBufferPointer());
                std::istringstream es(std::string(text, err->GetBufferSize()));
                for (std::string line; std::getline(es, line);) {
                    if (line.find("error") != std::string::npos) {
                        if (firstError.empty()) firstError = line;
                        break;
                    }
                }
                err->Release();
            }
            if (SUCCEEDED(hr) && code) {
                const DWORD* dw = static_cast<const DWORD*>(code->GetBufferPointer());
                const std::size_t bytes = code->GetBufferSize();
                HRESULT made = E_FAIL;
                if (dev) {
                    if (vertex) {
                        IDirect3DVertexShader9* sh = nullptr;
                        made = dev->CreateVertexShader(dw, &sh);
                        if (SUCCEEDED(made) && sh) sh->Release();
                    } else {
                        IDirect3DPixelShader9* sh = nullptr;
                        made = dev->CreatePixelShader(dw, &sh);
                        if (SUCCEEDED(made) && sh) sh->Release();
                    }
                } else {
                    made = S_OK;  // no device available: compile check only
                }
                if (SUCCEEDED(made)) {
                    ok = true;
                    used = flags;
                    code->Release();
                    break;
                }
                if (firstError.empty()) {
                    char msg[160];
                    std::snprintf(msg, sizeof msg, "create refused: Direct3D rejected the %zu-byte %s shader",
                                  bytes, vertex ? "vertex" : "pixel");
                    firstError = msg;
                }
                code->Release();
            }
            if (code) code->Release();
        }
        if (ok) {
            char hex[16];
            std::snprintf(hex, sizeof hex, "%x", static_cast<unsigned>(used));
            std::printf("%s\tOK\t%s\n", path.c_str(), hex);
        } else {
            if (firstError.empty()) firstError = "compile failed";
            // one line only (the caller reads tab separated fields)
            for (char& ch : firstError) if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
            std::printf("%s\tFAIL\t%s\n", path.c_str(), firstError.c_str());
        }
        std::fflush(stdout);
    }
    if (dev) dev->Release();
    if (d3d) d3d->Release();
    return 0;
}
