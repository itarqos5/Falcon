#include "falcon/mods/wasm/manifest.hpp"

#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/module_file.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>

namespace falcon::wasm {
namespace {

struct Permission {
    const char* name;
    std::uint32_t bit;
};

// The permission names a manifest may ask for. They are in the same order as api.hpp declares the bits, which is the order the Mods screen shows them in.
constexpr std::array<Permission, 16> kPermissions{{
    {"registry", kPermRegistry},
    {"hud", kPermHud},
    {"keys", kPermKeys},
    {"world", kPermWorld},
    {"chat", kPermChat},
    {"events", kPermEvents},
    {"storage", kPermStorage},
    {"commands", kPermCommands},
    {"sound", kPermSound},
    {"particles", kPermParticles},
    {"displays", kPermDisplays},
    {"overlays", kPermOverlays},
    {"player", kPermPlayer},      // (version 2)
    {"entities", kPermEntities},  // (version 2)
    {"mods", kPermMods},          // (version 3)
    {"screens", kPermScreens},    // (version 3)
}};

std::string field(const nlohmann::json& json, const char* name, const std::string& fallback = {}) {
    const auto it = json.find(name);
    if (it == json.end() || !it->is_string()) return fallback;
    return it->get<std::string>();
}

std::vector<std::string> stringArray(const nlohmann::json& json, const char* name) {
    std::vector<std::string> out;
    const auto it = json.find(name);
    if (it == json.end() || !it->is_array()) return out;
    for (const nlohmann::json& value : *it) {
        if (value.is_string()) out.push_back(value.get<std::string>());
    }
    return out;
}

}  // namespace

bool isValidModId(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return id.front() != '.' && id.back() != '.';
}

std::uint32_t permissionBit(std::string_view name) {
    for (const Permission& permission : kPermissions) {
        if (name == permission.name) return permission.bit;
    }
    return 0;
}

std::vector<std::string> permissionNames(std::uint32_t bits) {
    std::vector<std::string> out;
    for (const Permission& permission : kPermissions) {
        if ((bits & permission.bit) != 0) out.emplace_back(permission.name);
    }
    return out;
}

std::optional<Manifest> parseManifest(const std::string& text, std::string& error) {
    const nlohmann::json json = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (json.is_discarded()) {
        error = "its falcon.mod section is not JSON";
        return std::nullopt;
    }
    if (!json.is_object()) {
        error = "its falcon.mod section is not a JSON object";
        return std::nullopt;
    }
    Manifest manifest;
    manifest.id = field(json, "id");
    if (!isValidModId(manifest.id)) {
        error = "its id is missing or not a legal name (" + (manifest.id.empty() ? std::string("empty") : manifest.id) + ")";
        return std::nullopt;
    }
    manifest.name = field(json, "name", manifest.id);
    manifest.version = field(json, "version");
    manifest.author = field(json, "author");
    manifest.description = field(json, "description");
    if (const auto it = json.find("api_version"); it != json.end() && it->is_number_integer()) manifest.apiVersion = it->get<int>();
    if (manifest.apiVersion <= 0) {
        error = "it does not say which api_version it is for";
        return std::nullopt;
    }
    manifest.permissions = stringArray(json, "permissions");
    manifest.depends = stringArray(json, "depends");
    for (const std::string& name : manifest.permissions) {
        const std::uint32_t bit = permissionBit(name);
        if (bit == 0) manifest.unknownPermissions.push_back(name);
        manifest.permissionBits |= bit;
    }
    return manifest;
}

std::optional<Manifest> readManifestFromFile(const std::filesystem::path& file, std::string& error) {
    const SandboxLimits limits;
    const auto bytes = readModuleBytes(file, limits, error);
    if (!bytes) return std::nullopt;
    const ModuleFile module = inspectModule(*bytes);
    if (!module.error.empty()) {
        error = module.error;
        return std::nullopt;
    }
    if (module.manifestJson.empty()) {
        error = "it has no falcon.mod manifest section";
        return std::nullopt;
    }
    return parseManifest(module.manifestJson, error);
}

}  // namespace falcon::wasm
