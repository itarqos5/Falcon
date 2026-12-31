# Iris shader packs on Direct3D 9 (Shader Model 3.0)

Falcon translates a pack's GLSL to Shader Model 3.0 itself, inside the game executable:

    GLSL -> SPIR-V (glslang, linked) -> HLSL (SPIRV-Cross, linked) -> vs_3_0 / ps_3_0

Every candidate shader is compiled with Microsoft's compiler (`d3dcompiler_47.dll`, else
`d3dcompiler_43.dll`) and handed to a real Direct3D 9 device, because `CreateVertexShader` /
`CreatePixelShader` enforce the SM3 limits (`D3DCompile` alone does not). When a shader does not fit,
generic fallbacks are tried until it compiles (material cuts, uniform packing, getter inlining,
dispatch pruning, and the `D3DCOMPILE_*` flag order). The translator lives in `src/d3d9/sm3_*.cpp`
and headers in `include/falcon/d3d9/sm3_translate.hpp`; it links glslang and SPIRV-Cross statically
(see `CMakeLists.txt`), so the game stays one executable with no Python, `glslangValidator`,
`spirv-cross` or `sm3check.exe` beside it.

## In the game

Shader packs are available on the Direct3D 9 renderer as an experimental feature (the Shaders page
says so). The client translates a pack's programs on worker threads before loading it:

* the previous pipeline (the old pack, or none) keeps drawing until the translation is done;
* a progress panel at the bottom left of the screen and the Shaders page show the pack, how many
  programs are done and how many failed;
* complete programs are cached in `%LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9` (the
  directories are created when missing) as `<hash>.vert.hlsl` and `<hash>.frag.hlsl`, where `<hash>`
  is the FNV-1a of both GLSL sources exactly as the pipeline hands them to `glShaderSource`;
* the Shaders page has a **Clear cache** button (Direct3D 9 only) on its tab row. It also cancels
  the translation in progress and removes the cached files;
* a pack's options screen only commits its choices when leaving the menu (Done, Back on the root
  screen, or Escape), and the active pack is translated and reloaded only if a value actually
  changed.

The public interface is `include/falcon/gfx/shader_translation.hpp` (`shaderTranslationBegin`,
`Status`, `Cancel`, `Supported`, `ClearCache`). The Direct3D 9 implementation is
`src/d3d9/sm3_runtime.cpp`; builds without Direct3D 9 link `src/gfx/shader_translation_stub.cpp`.

A compile check runs in a helper process: the game executable is started again with
`--falcon-sm3-check <request> <answer>` (see `src/main.cpp` and `runCheckHelper` in
`src/d3d9/sm3_translate.cpp`). A shader that makes the compiler hang or crash can therefore be
timed out and killed without taking the game down.

## Offline tools (C++)

The batch tool `falcon_sm3_translate` is the C++ replacement for the prototype `translate.py`
(kept in this folder as the reference implementation for comparisons). It links the same translator
and needs no external programs:

    cmake --build <build> --target falcon_sm3_translate
    falcon_sm3_translate <dump dir> <out dir> [--cache <cache dir>] [-j N] [--timeout S]
                         [--exe <helper exe>] [--fxc <sm3check>]

It reads `<dump dir>/<program>.vert` and `.frag` (newlines translated to CRLF as text mode does),
writes `<out dir>/<program>.<stage>.hlsl`, `status.txt` and `notes.txt`, and with `--cache` also
writes complete programs as `<hash>.<stage>.hlsl` in the runtime's cache format. By default it uses
itself as the compile-check helper (the `--falcon-sm3-check` mode of `falcon_sm3_translate`); `--fxc`
takes the old `sm3check.exe` runner instead.

To dump the GLSL exactly as Falcon's pack loader produces it (the cache hashes are over these
sources), build and run `dump_iris.cpp`:

    g++ -std=c++20 -I../../include dump_iris.cpp -o dump_iris <build>/libfalcon_base.a -lz -lssl -lcrypto
    ./dump_iris <shaderpacks folder> <pack.zip> <dump dir>

`fxc.cpp` is the standalone compile checker used by `--fxc` (same logic as the in-game helper
process):

    x86_64-w64-mingw32-g++ -O1 -static fxc.cpp -o sm3check.exe
    ./sm3check.exe <list file of "path.hlsl profile"> [flags hex]

It prints one line per shader (`path\tOK\t<flags hex>` or `path\tFAIL\terror`). `test/` holds the
backend/pipeline test programs (`falcon_d3d9_*_test` targets in `CMakeLists.txt`).

## Renderer notes

`glShaderSource` takes a translated file as it is (its first line, `// falcon-hlsl`, marks it) and
applies the `// falcon-flags <hex>` marker as extra `D3DCOMPILE_*` flags. Uniforms are found by their
GLSL names in the constant table, and `glDrawBuffers` / `COLOR_ATTACHMENTn` give up to four render
targets; HDR formats stay float. The backend supplies the full-screen triangle, `gl_HalfPixel`,
`falconTexel_*` and `falconFlipY`: drawing into a texture is done upside down, which lays it out as
OpenGL would. Depth textures are `INTZ`.

* Numeric render targets are `D3DFMT_A16B16G16R16`; 32-bit float textures are sampled with `POINT`.
* Compute shaders (`.csh`) are ignored; more than four outputs are dropped (see `notes.txt`).
  `uint`/`uvec` are emulated with 24-bit precision.
* Shaders that still exceed ps_3_0 limits get the source fallbacks in `src/d3d9/sm3_hlsl.cpp` and
  `sm3_patches.cpp`; `notes.txt` / the translation log record which cut or transform was applied.
