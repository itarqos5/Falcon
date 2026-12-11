#include "falcon/mods/wasm/runtime.hpp"

#include "falcon/mods/wasm/api.hpp"  // (kHostModule: the one module a mod may import from)

#include <cstdint>

// wasm3 is the only file here that sees its headers. It is an interpreter with no operating system interface of its own: a module can reach nothing but the host
// functions linked into it (src/mods/wasm/host_functions.cpp). WASI is not compiled in (the build sets BUILD_WASI=none), and even if a module imported it, the
// sandbox refuses it before load - see module_file.cpp.

#if defined(FALCON_HAS_WASM3)
#include "wasm3.h"
#endif

namespace falcon::wasm {

#if defined(FALCON_HAS_WASM3)

namespace {
IM3Environment envOf(void* p) { return static_cast<IM3Environment>(p); }
IM3Runtime runtimeOf(void* p) { return static_cast<IM3Runtime>(p); }
IM3Module moduleOf(void* p) { return static_cast<IM3Module>(p); }
}  // namespace

bool Runtime::compiledIn() { return true; }
const char* Runtime::backend() { return "wasm3 " M3_VERSION; }

Runtime::~Runtime() { destroy(); }

bool Runtime::create(void* owner, std::uint32_t stackBytes, std::string& error) {
    destroy();
    IM3Environment environment = m3_NewEnvironment();
    if (environment == nullptr) {
        error = "the WebAssembly environment could not be made";
        return false;
    }
    // The stack is the interpreter's own value stack for the module's calls, not the module's memory (that is the module's, capped by the sandbox).
    IM3Runtime runtime = m3_NewRuntime(environment, stackBytes == 0 ? 64u * 1024u : stackBytes, owner);
    if (runtime == nullptr) {
        m3_FreeEnvironment(environment);
        error = "the WebAssembly runtime could not be made";
        return false;
    }
    env_ = environment;
    runtime_ = runtime;
    return true;
}

void Runtime::destroy() {
    // Freeing the runtime frees the module it owns; the environment is Falcon's own. Both are safe to call on what was never made.
    if (runtime_ != nullptr) m3_FreeRuntime(runtimeOf(runtime_));
    if (env_ != nullptr) m3_FreeEnvironment(envOf(env_));
    env_ = runtime_ = module_ = nullptr;
}

bool Runtime::load(const std::uint8_t* bytes, std::size_t size, std::string& error) {
    if (runtime_ == nullptr || env_ == nullptr) {
        error = "no runtime";
        return false;
    }
    IM3Module module = nullptr;
    M3Result result = m3_ParseModule(envOf(env_), &module, bytes, static_cast<std::uint32_t>(size));
    if (result != m3Err_none) {
        error = std::string("the module could not be parsed: ") + result;
        return false;
    }
    result = m3_LoadModule(runtimeOf(runtime_), module);
    if (result != m3Err_none) {
        m3_FreeModule(module);  // (a module the runtime did not take is still the caller's)
        error = std::string("the module could not be loaded: ") + result;
        return false;
    }
    module_ = module;
    return true;
}

bool Runtime::link(const std::vector<HostFunction>& table, std::string& error) {
    if (module_ == nullptr) {
        error = "the module is not loaded";
        return false;
    }
    for (const HostFunction& entry : table) {
        // The cast is the two spellings of one function pointer type (wasm3's opaque handles against the void* this header uses, so that wasm3.h stays out of
        // every other file). A function the module does not import answers functionLookupFailed, which is not a problem; a wrong signature is.
        const M3Result result = m3_LinkRawFunction(moduleOf(module_), kHostModule, entry.name, entry.signature, reinterpret_cast<M3RawCall>(entry.call));
        if (result != m3Err_none && result != m3Err_functionLookupFailed) {
            error = std::string("falcon.") + entry.name + " could not be linked: " + result;
            return false;
        }
    }
    return true;
}

bool Runtime::hasFunction(const std::string& name) {
    if (runtime_ == nullptr) return false;
    IM3Function function = nullptr;
    // wasm3 compiles a function the first time it is found, so this answers false both for a module that does not export the name and for one whose body does
    // not compile (a stack the module's own code cannot keep, which the sandbox reports as an ordinary missing export: docs/mods/sandbox.md).
    return m3_FindFunction(&function, runtimeOf(runtime_), name.c_str()) == m3Err_none && function != nullptr;
}

bool Runtime::call(const char* name, std::int32_t a0, std::int32_t a1, std::int32_t a2, std::int32_t& result, std::string& error) {
    if (runtime_ == nullptr) {
        error = "no runtime";
        return false;
    }
    IM3Function function = nullptr;
    M3Result status = m3_FindFunction(&function, runtimeOf(runtime_), name);
    if (status != m3Err_none || function == nullptr) {
        error = std::string("no export called ") + name;
        return false;
    }
    m3_ResetErrorInfo(runtimeOf(runtime_));
    status = m3_CallV(function, a0, a1, a2);
    if (status != m3Err_none) {
        M3ErrorInfo info{};
        m3_GetErrorInfo(runtimeOf(runtime_), &info);
        error = status;
        if (info.file != nullptr) error += std::string(" at ") + info.file + ":" + std::to_string(info.line);
        return false;
    }
    std::int32_t value = 0;
    if (m3_GetResultsV(function, &value) != m3Err_none) {
        error = "its answer could not be read";
        return false;
    }
    result = value;
    return true;
}

std::uint8_t* Runtime::memory(std::uint32_t& size) {
    size = 0;
    if (runtime_ == nullptr) return nullptr;
    return m3_GetMemory(runtimeOf(runtime_), &size, 0);
}

#else  // no WebAssembly runtime in this build (-DFALCON_WASM_MODS=OFF)

bool Runtime::compiledIn() { return false; }
const char* Runtime::backend() { return "none"; }

Runtime::~Runtime() = default;

bool Runtime::create(void*, std::uint32_t, std::string& error) {
    error = "this build of Falcon has no WebAssembly runtime, so mods cannot be loaded";
    return false;
}
void Runtime::destroy() {}
bool Runtime::load(const std::uint8_t*, std::size_t, std::string& error) {
    error = "this build of Falcon has no WebAssembly runtime";
    return false;
}
bool Runtime::link(const std::vector<HostFunction>&, std::string& error) {
    error = "this build of Falcon has no WebAssembly runtime";
    return false;
}
bool Runtime::hasFunction(const std::string&) { return false; }
bool Runtime::call(const char*, std::int32_t, std::int32_t, std::int32_t, std::int32_t&, std::string& error) {
    error = "this build of Falcon has no WebAssembly runtime";
    return false;
}
std::uint8_t* Runtime::memory(std::uint32_t& size) {
    size = 0;
    return nullptr;
}

#endif

}  // namespace falcon::wasm
