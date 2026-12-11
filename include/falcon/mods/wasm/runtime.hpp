#pragma once

#include <cstdint>
#include <string>
#include <vector>

// The WebAssembly virtual machine, behind a small interface so that nothing outside src/mods/wasm/runtime.cpp includes wasm3.h (a C99 header, and the one place that
// has to know which runtime a build uses). The runtime is wasm3 (MIT, ~9k lines): an interpreter with no system interface of its own - it can only reach the host
// through functions the host links into a module, which for a Falcon mod is the "falcon" module and nothing else.
//
// A build configured with -DFALCON_WASM_MODS=OFF has no runtime: compiledIn() is false, every load fails with kErrUnavailable's wording, and the Mods screen says so.
namespace falcon::wasm {

// A host function a mod may import. `signature` is wasm3's: the return type, then the arguments in brackets - "i(i)" i32 f(i32), "i(ifff)" i32 f(i32,f32,f32,f32),
// "f(i)" f32 f(i32). It must match the module's declared type exactly or the link fails (and the mod is refused rather than called with the wrong stack).
struct HostFunction {
    const char* name;
    const char* signature;
    // The raw call: wasm3's M3RawCall, with its opaque pointers spelled out so that this header needs nothing of wasm3. `runtime` is the IM3Runtime (the host functions
    // fetch the mod back from it with m3_GetUserData), `sp` points at the return slot, then the arguments, `mem` at the module's linear memory.
    const void* (*call)(void* runtime, void* importContext, std::uint64_t* sp, void* mem);
};

class Runtime {
public:
    Runtime() = default;
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Whether this build has a WebAssembly runtime, and what it is ("wasm3 0.9.0" or "none").
    [[nodiscard]] static bool compiledIn();
    [[nodiscard]] static const char* backend();

    // An environment and a runtime whose userdata is `owner`: the mod, handed back to every host function. `stackBytes` is the interpreter's own value stack.
    bool create(void* owner, std::uint32_t stackBytes, std::string& error);
    void destroy();
    [[nodiscard]] bool alive() const { return runtime_ != nullptr; }

    // Parses and loads the module. The bytes must stay alive (and unmoved) while it is loaded: the parser keeps pointers into them.
    bool load(const std::uint8_t* bytes, std::size_t size, std::string& error);
    // Links every host function the module imports. A function the module does not import is not an error; a wrong signature is.
    bool link(const std::vector<HostFunction>& table, std::string& error);
    [[nodiscard]] bool hasFunction(const std::string& name);
    // Calls an exported (i32, i32, i32) -> i32 function. False and `error` on a trap: a division by zero, an out-of-bounds access, an `unreachable`, a stack
    // overflow - which is how a broken mod is noticed (its module is then unloaded, and the client keeps running).
    bool call(const char* name, std::int32_t a0, std::int32_t a1, std::int32_t a2, std::int32_t& result, std::string& error);

    // The mod's linear memory and its size in bytes (null before the module is loaded).
    [[nodiscard]] std::uint8_t* memory(std::uint32_t& size);

private:
    void* env_ = nullptr;      // IM3Environment (opaque here on purpose)
    void* runtime_ = nullptr;  // IM3Runtime
    void* module_ = nullptr;   // IM3Module: owned by the runtime once it is loaded, so only borrowed here
};

}  // namespace falcon::wasm
