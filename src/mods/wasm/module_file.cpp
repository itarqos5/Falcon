#include "falcon/mods/wasm/module_file.hpp"

#include <fstream>
#include <iterator>

// Reading a .wasm file's structure without a VM: the magic and the version, then each section's id, size and (for the few sections the sandbox cares about) its
// contents. Everything here works on bytes only, so it can be done on a mod that will never be run, and a malformed file is an error string rather than a crash
// inside a parser (there is no parser: section boundaries are checked against the end of the file before a section is read at all).

namespace falcon::wasm {
namespace {

struct Cursor {
    const std::uint8_t* p = nullptr;
    const std::uint8_t* end = nullptr;
    bool ok = true;

    [[nodiscard]] std::size_t left() const { return static_cast<std::size_t>(end - p); }

    std::uint8_t u8() {
        if (p >= end) {
            ok = false;
            return 0;
        }
        return *p++;
    }
    std::uint32_t uleb() {
        std::uint32_t value = 0;
        int shift = 0;
        while (true) {
            if (p >= end || shift > 28) {  // (a LEB that long is not a section count or a length)
                ok = false;
                return 0;
            }
            const std::uint8_t byte = *p++;
            value |= static_cast<std::uint32_t>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0) break;
            shift += 7;
        }
        return value;
    }
    std::string str() {  // a length-prefixed UTF-8 string
        const std::uint32_t length = uleb();
        if (!ok || left() < length) {
            ok = false;
            return {};
        }
        std::string out(reinterpret_cast<const char*>(p), length);
        p += length;
        return out;
    }
    void skip(std::size_t bytes) {
        if (left() < bytes) {
            ok = false;
            return;
        }
        p += bytes;
    }
};

// The limits of a memory or a table: a flags byte (bit 0: it has a maximum, bit 1: shared), then the minimum and, if it says so, the maximum.
void readLimits(Cursor& c, std::uint32_t& min, std::uint32_t& max, bool& hasMax) {
    const std::uint8_t flags = c.u8();
    min = c.uleb();
    hasMax = (flags & 1u) != 0;
    if (hasMax) max = c.uleb();
}

}  // namespace

bool usableIcon(const std::vector<std::uint8_t>& png) {
    static constexpr std::uint8_t kHead[16] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (png.size() < 24 || png.size() > kMaxIconBytes) return false;
    for (std::size_t i = 0; i < 16; ++i) {
        if (png[i] != kHead[i]) return false;
    }
    const auto side = [&](std::size_t at) {
        return (static_cast<std::uint32_t>(png[at]) << 24) | (static_cast<std::uint32_t>(png[at + 1]) << 16) | (static_cast<std::uint32_t>(png[at + 2]) << 8) | png[at + 3];
    };
    const std::uint32_t width = side(16), height = side(20);
    return width > 0 && height > 0 && width <= kMaxIconSide && height <= kMaxIconSide;
}

ModuleFile inspectModule(const std::uint8_t* data, std::size_t size) {
    ModuleFile module;
    if (data == nullptr || size < 8) {
        module.error = "too short to be a module";
        return module;
    }
    if (!(data[0] == 0x00 && data[1] == 0x61 && data[2] == 0x73 && data[3] == 0x6D)) {  // "\0asm"
        module.error = "no WebAssembly magic";
        return module;
    }
    if (data[4] != 0x01 || data[5] != 0x00 || data[6] != 0x00 || data[7] != 0x00) {
        module.error = "not a WebAssembly 1.0 module";
        return module;
    }
    Cursor body{data + 8, data + size};
    while (body.p < body.end) {
        const std::uint8_t id = body.u8();
        const std::uint32_t length = body.uleb();
        if (!body.ok || body.left() < length) {
            module.error = "a section runs past the end of the file";
            return module;
        }
        Cursor section{body.p, body.p + length};
        switch (id) {
            case 0: {  // custom: a name, then the section's own bytes (the manifest lives here)
                const std::string name = section.str();
                if (section.ok && name == kManifestSection) {
                    module.manifestJson.assign(reinterpret_cast<const char*>(section.p), section.left());
                } else if (section.ok && name == kIconSection && section.left() <= kMaxIconBytes) {
                    std::vector<std::uint8_t> png(section.p, section.end);
                    if (usableIcon(png)) module.icon = std::move(png);
                }
                break;
            }
            case 2: {  // imports: what the module asks of its host, which is where the sandbox is decided
                const std::uint32_t count = section.uleb();
                for (std::uint32_t i = 0; i < count && section.ok; ++i) {
                    ModuleImport entry;
                    entry.module = section.str();
                    entry.name = section.str();
                    entry.kind = section.u8();
                    switch (entry.kind) {
                        case 0:
                            entry.typeIndex = section.uleb();
                            break;
                        case 1: {
                            section.skip(1);  // the element type
                            [[maybe_unused]] std::uint32_t min = 0, max = 0;
                            [[maybe_unused]] bool hasMax = false;
                            readLimits(section, min, max, hasMax);
                            break;
                        }
                        case 2: {
                            std::uint32_t min = 0, max = 0;
                            [[maybe_unused]] bool hasMax = false;
                            readLimits(section, min, max, hasMax);
                            if (min > module.memoryPagesMin) module.memoryPagesMin = min;  // (a module can import its memory instead of declaring one)
                            break;
                        }
                        case 3:
                            section.skip(2);  // the value type and whether it is mutable
                            break;
                        default:
                            section.ok = false;
                            break;
                    }
                    module.imports.push_back(std::move(entry));
                }
                break;
            }
            case 3: {  // the type of each function the module defines
                module.codeFunctions += section.uleb();
                break;
            }
            case 5: {  // its own memory
                const std::uint32_t count = section.uleb();
                if (count > 1) module.error = "more than one memory";
                if (count > 0) {
                    module.hasMemory = true;
                    bool hasMax = false;
                    readLimits(section, module.memoryPagesMin, module.memoryPagesMax, hasMax);
                    if (!hasMax) module.memoryPagesMax = 0;  // (it may grow as far as the host lets it)
                }
                break;
            }
            case 7: {  // exports: which functions the client may call
                const std::uint32_t count = section.uleb();
                for (std::uint32_t i = 0; i < count && section.ok; ++i) {
                    module.exports.push_back(section.str());
                    section.skip(1);      // the kind of thing exported
                    section.uleb();       // its index
                }
                break;
            }
            case 8:  // a start function: it would run at load, before any of the budget checks
                module.hasStart = true;
                break;
            default:
                break;
        }
        if (!section.ok && module.error.empty()) module.error = "a section of the module could not be read";
        body.p += length;
    }
    return module;
}

std::optional<std::vector<std::uint8_t>> readModuleBytes(const std::filesystem::path& file, const SandboxLimits& limits, std::string& error) {
    std::error_code ignored;
    const auto size = std::filesystem::file_size(file, ignored);
    if (ignored) {
        error = "it cannot be read";
        return std::nullopt;
    }
    if (size > limits.maxFileBytes) {
        error = "it is larger than the " + std::to_string(limits.maxFileBytes / 1024) + " KiB a mod may be";
        return std::nullopt;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        error = "it cannot be opened";
        return std::nullopt;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!bytes.empty() && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        error = "it could not be read";
        return std::nullopt;
    }
    return bytes;
}

std::string checkSandbox(const ModuleFile& module, const SandboxLimits& limits, const std::vector<std::string>& hostFunctions) {
    if (!module.error.empty()) return module.error;
    // Only the "falcon" module, and only functions this client really has. Anything else - wasi_snapshot_preview1, env, libc, another module of the mod's own - would be
    // a way out of the sandbox, so the module is refused rather than linked against something that would have to exist to run it.
    for (const ModuleImport& entry : module.imports) {
        if (entry.module == kHostModule && entry.kind == 0) {
            bool known = false;
            for (const std::string& name : hostFunctions) {
                if (name == entry.name) {
                    known = true;
                    break;
                }
            }
            if (!known) return "it imports falcon." + entry.name + ", which this client does not have";
            continue;
        }
        const char* kind = entry.kind == 0 ? "function" : entry.kind == 1 ? "table" : entry.kind == 2 ? "memory" : "global";
        return "it imports " + entry.module + "." + entry.name + " (a " + kind + "), and a mod may import only falcon's functions";
    }
    if (module.hasStart) return "it has a start function, which would run before the sandbox could check its budget";
    if (module.codeFunctions > limits.maxFunctions) return "it defines more than " + std::to_string(limits.maxFunctions) + " functions";
    if (module.hasMemory) {
        if (module.memoryPagesMin > limits.maxMemoryPages) return "it asks for more than " + std::to_string(limits.maxMemoryPages * 64) + " KiB of memory";
        if (module.memoryPagesMax == 0) return "it sets no maximum for its memory, so it could grow without end";
        if (module.memoryPagesMax > limits.maxMemoryPages) return "it may grow its memory past the " + std::to_string(limits.maxMemoryPages * 64) + " KiB a mod may have";
        if (module.memoryPagesMin > module.memoryPagesMax) return "its memory limits are impossible";
    }
    return {};
}

}  // namespace falcon::wasm
