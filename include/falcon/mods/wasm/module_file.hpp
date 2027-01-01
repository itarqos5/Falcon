#pragma once

#include "falcon/mods/wasm/api.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// What a .wasm file says about itself, read from its bytes alone: no module is parsed by a VM and no instruction is run. This is where the sandbox is decided
// (docs/mods/sandbox.md): the imports it asks for, the memory it declares, whether it wants a start function, and the manifest's custom section.
namespace falcon::wasm {

inline constexpr const char* kManifestSection = "falcon.mod";

// A mod's icon: the PNG in its "falcon.icon" custom section, or else pack.png in its assets folder.
inline constexpr const char* kIconSection = "falcon.icon";
inline constexpr std::size_t kMaxIconBytes = 256 * 1024;
inline constexpr std::uint32_t kMaxIconSide = 512;

// Whether these bytes may be shown as an icon: a PNG no larger than the above. Read from the header alone, so a small file that would unpack
// into a huge picture is turned away before anything decodes it.
[[nodiscard]] bool usableIcon(const std::vector<std::uint8_t>& png);

struct ModuleImport {
    std::string module, name;  // "falcon", "hud_text"
    unsigned kind = 0;         // 0 function, 1 table, 2 memory, 3 global
    std::uint32_t typeIndex = 0;  // for a function: the type it was declared with
};

struct ModuleFile {
    std::string error;  // not a module this client can read at all (bad magic, a section running past the end, ...)
    std::vector<ModuleImport> imports;
    std::string manifestJson;  // the bytes of the "falcon.mod" custom section, empty when it has none
    std::vector<std::string> exports;
    std::vector<std::uint8_t> icon;  // the "falcon.icon" custom section, empty when it has none or it is not usable
    bool hasMemory = false;
    std::uint32_t memoryPagesMin = 0;  // linear memory declared (64 KiB pages)
    std::uint32_t memoryPagesMax = 0;  // 0 when the module sets no maximum: it could ask for all the machine's memory
    bool hasStart = false;             // a start function runs at load, before any check of the budget
    std::size_t codeFunctions = 0;     // how many functions it defines (a rough size guard)
};

// Everything the checks need, read in one pass over the file.
[[nodiscard]] ModuleFile inspectModule(const std::uint8_t* data, std::size_t size);
[[nodiscard]] inline ModuleFile inspectModule(const std::vector<std::uint8_t>& bytes) { return inspectModule(bytes.data(), bytes.size()); }

// The file, or nothing and `error` (missing, too big for the sandbox, or unreadable).
[[nodiscard]] std::optional<std::vector<std::uint8_t>> readModuleBytes(const std::filesystem::path& file, const SandboxLimits& limits, std::string& error);

// Empty when the module may run; otherwise the reason it is refused, in the words the log and the Mods screen show. `hostFunctions` is every import the client provides
// (the names of api.hpp's host functions): a module importing anything else - WASI, libc, another module of its own - is refused here, before it is ever loaded.
[[nodiscard]] std::string checkSandbox(const ModuleFile& module, const SandboxLimits& limits, const std::vector<std::string>& hostFunctions);

}  // namespace falcon::wasm
