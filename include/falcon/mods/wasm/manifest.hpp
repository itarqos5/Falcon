#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A WebAssembly mod's manifest: what it says about itself and what it is allowed to do. It is a JSON document kept in a custom section of the .wasm file (the section's
// name is "falcon.mod"), which is read without executing a single instruction of the module: the bytes of a section are inert.
//
// docs/mods/getting-started.md has the shape of the JSON and how to put it in a module (C: `__attribute__((section("falcon.mod")))`; Rust: `#[link_section]`).
namespace falcon::wasm {

struct Manifest {
    std::string id;  // "examplemod": the namespace of everything the mod registers, so two mods cannot collide
    std::string name, version, author, description;
    int apiVersion = 0;                  // the version of the API it was written for (api::kApiVersion)
    std::vector<std::string> permissions;  // as the manifest names them ("world", "hud", ...)
    std::vector<std::string> depends;      // other mods' ids, loaded first
    std::uint32_t permissionBits = 0;      // the permissions above, as api.hpp's bits (unknown names are left out)
    std::vector<std::string> unknownPermissions;  // names this client does not know (the mod asked for something newer)
};

// The text of a manifest, or nothing and `error` saying what is wrong with it. A manifest with no id, or with an id that is not a legal namespace, is refused: the id is
// what everything the mod registers is named after.
[[nodiscard]] std::optional<Manifest> parseManifest(const std::string& json, std::string& error);

// The manifest in this .wasm file (no module is loaded or run), or nothing and `error`.
[[nodiscard]] std::optional<Manifest> readManifestFromFile(const std::filesystem::path& file, std::string& error);

// "world" -> api::kPermWorld, 0 for a name this client does not know.
[[nodiscard]] std::uint32_t permissionBit(std::string_view name);
// The names of the permissions in `bits`, in the order they are declared in api.hpp (for the Mods screen).
[[nodiscard]] std::vector<std::string> permissionNames(std::uint32_t bits);

// Whether a string is a legal mod id and namespace: lower case letters, digits, '_', '-' and '.', at most 64 of them.
[[nodiscard]] bool isValidModId(std::string_view id);

}  // namespace falcon::wasm
