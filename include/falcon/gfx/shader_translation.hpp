#pragma once

// Translating a shader pack's programs before the pipeline loads them.
//
// The OpenGL renderers hand a pack's GLSL to the driver as it is. The Direct3D 9 renderer has no GLSL
// compiler: its programs are translated to HLSL for Shader Model 3.0 ahead of time (and kept in the
// cache under %LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9). That translation runs on worker
// threads while the game keeps drawing with the pack that was on, and reports its progress here.
//
// One implementation is linked per build: src/d3d9/sm3_runtime.cpp with the Direct3D 9 renderer and
// src/gfx/shader_translation_stub.cpp without it (there Begin does nothing and the status stays idle).

#include <string>
#include <vector>

namespace falcon {

// One program of a pack, with the GLSL vertex and fragment sources exactly as the pipeline will
// compile them (the key of the cache is the pair of sources).
struct ShaderTranslationProgram {
    std::string name;
    std::string vertex;
    std::string fragment;
};

// The pack being translated (or the last one that was): `done` counts the programs already on disk
// or finished, `failed` those that could not be translated (the pack still runs, without those
// passes). `busy` is true while workers still have programs to translate.
struct ShaderTranslationStatus {
    bool busy = false;
    std::string packName;
    int total = 0;
    int done = 0;
    int failed = 0;
};

// Starts (or restarts) the translation of a pack. Programs already complete in the cache are skipped;
// programs that failed earlier in this run are not tried again. A job already running is cancelled:
// workers finish the program they are on and their results are dropped.
void shaderTranslationBegin(const std::string& packName, const std::vector<ShaderTranslationProgram>& programs);

// Cancels the job in progress (nothing new is queued; results of running workers are dropped).
void shaderTranslationCancel();

// What the job in progress, or the last one that finished, did.
[[nodiscard]] ShaderTranslationStatus shaderTranslationStatus();

// Whether this build translates packs at all (the Direct3D 9 renderer: progress bar, Clear cache).
[[nodiscard]] bool shaderTranslationSupported();

// Deletes the translated shader cache from disk and forgets which programs failed.
void shaderTranslationClearCache();

}  // namespace falcon
