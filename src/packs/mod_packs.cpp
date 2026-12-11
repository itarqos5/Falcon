#include "falcon/packs/mod_packs.hpp"

#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/manifest.hpp"
#include "falcon/packs/pack_repository.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>
#include <string_view>
#include <system_error>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::string_view kModPrefix = "mod/";

// Reads a file whole, or nothing: the caller has already checked that it is a regular file of a size it is willing to read.
std::optional<std::string> readFileText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Whether the player has this mod switched on: the flag the WebAssembly host writes to <configDir>/<modid>.json (mods/wasm/mod_host.cpp keeps it there, and a scan reads it
// back). It is read here rather than asked of the host because the pack has to come and go even when no host is running (a build without the interpreter, the VM mods' screen),
// and a file that cannot be read means on - a mod the player has just put in the folder is one they installed.
bool modIsEnabled(const fs::path& configDir, const std::string& modId) {
    if (configDir.empty()) return true;
    std::ifstream in(configDir / (modId + ".json"), std::ios::binary);
    if (!in) return true;
    const json settings = json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!settings.is_object()) return true;
    const auto it = settings.find("enabled");
    return it == settings.end() || !it->is_boolean() || it->get<bool>();
}

// What a walk of the folder found.
struct Walked {
    std::size_t files = 0;
    std::uint64_t bytes = 0;
    std::set<std::string> namespaces;  // the folders directly under assets/
};

// Counts the files under <folder>/<relative> and adds their sizes up, stopping at the cap. A link is refused outright: a pack is a folder of plain files, and one that
// links to the player's own files (or into another mod's folder) is exactly how one mod would reach what another one ships.
bool walkFolder(const fs::path& folder, const std::string& relative, int depth, const ModPackLimits& limits, Walked& out, std::string& error) {
    if (depth > limits.maxDepth) {
        error = "a folder of it is nested deeper than " + std::to_string(limits.maxDepth) + " folders";
        return false;
    }
    std::error_code ec;
    const fs::path dir = relative.empty() ? folder : folder / relative;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code statEc;
        const fs::file_status status = fs::symlink_status(it->path(), statEc);
        if (statEc) continue;
        const std::string name = it->path().filename().string();
        const std::string child = relative.empty() ? name : relative + "/" + name;
        if (fs::is_symlink(status)) {
            error = "it holds a link (" + child + "), and a pack is a folder of plain files";
            return false;
        }
        if (fs::is_directory(status)) {
            // assets/<namespace>/...: the names under assets/ are the mods a pack could reach into.
            if (relative == "assets") out.namespaces.insert(name);
            if (!walkFolder(folder, child, depth + 1, limits, out, error)) return false;
            continue;
        }
        if (!fs::is_regular_file(status)) continue;  // (a socket or a device in the folder is not a pack's file)
        if (++out.files > limits.maxFiles) {
            error = "it holds more than " + std::to_string(limits.maxFiles) + " files";
            return false;
        }
        const std::uintmax_t size = fs::file_size(it->path(), statEc);
        if (statEc) continue;
        out.bytes += size;
        if (out.bytes > limits.maxBytes) {
            error = "it holds more than " + std::to_string(limits.maxBytes / (1024u * 1024u)) + " MB";
            return false;
        }
    }
    if (ec) {
        error = "a folder of it could not be read (" + ec.message() + ")";
        return false;
    }
    return true;
}

// The same pack, serving only some namespaces.
class RestrictedPack final : public ResourceSource {
public:
    RestrictedPack(std::shared_ptr<const ResourceSource> pack, std::vector<std::string> namespaces)
        : pack_(std::move(pack)), namespaces_(std::move(namespaces)) {}

    [[nodiscard]] bool contains(const ResourceLocation& loc) const override {
        return allowed(loc.ns) && pack_->contains(loc);
    }
    [[nodiscard]] std::optional<std::vector<unsigned char>> read(const ResourceLocation& loc) const override {
        return allowed(loc.ns) ? pack_->read(loc) : std::nullopt;
    }

private:
    [[nodiscard]] bool allowed(const std::string& ns) const {
        return std::find(namespaces_.begin(), namespaces_.end(), ns) != namespaces_.end();
    }

    std::shared_ptr<const ResourceSource> pack_;
    std::vector<std::string> namespaces_;
};

}  // namespace

std::string modPackId(const std::string& modId) { return std::string(kModPrefix) + modId; }

bool isModPackId(const std::string& id) {
    return id.rfind(kModPrefix, 0) == 0 && id.size() > kModPrefix.size();
}

std::shared_ptr<const ResourceSource> restrictPack(std::shared_ptr<const ResourceSource> pack,
                                                   std::vector<std::string> namespaces) {
    if (!pack) return nullptr;
    return std::make_shared<RestrictedPack>(std::move(pack), std::move(namespaces));
}

ModPackCheck checkModPackFolder(const fs::path& folder, const std::string& modId, const ModPackLimits& limits) {
    ModPackCheck check;
    // The folder's name is the namespace everything the mod registers lives in, so it has to be a legal one before anything else about the folder is believed.
    if (!wasm::isValidModId(modId)) {
        check.error = "'" + modId + "' is not a legal mod id (lower case letters, digits, '_', '-' and '.', at most 64 of them)";
        return check;
    }
    std::error_code ec;
    const fs::file_status root = fs::symlink_status(folder, ec);
    if (ec || !fs::exists(root)) {
        check.error = "there is no folder " + folder.string();
        return check;
    }
    if (fs::is_symlink(root)) {
        check.error = "it is a link, and a pack has to be a folder of its own";
        return check;
    }
    if (!fs::is_directory(root)) {
        check.error = "it is not a folder";
        return check;
    }
    // The metadata: read only once it is known to be a small regular file (a pack.mcmeta is a few lines, and a huge one is a mistake at best).
    const fs::path mcmetaPath = folder / "pack.mcmeta";
    const fs::file_status mcmetaStatus = fs::symlink_status(mcmetaPath, ec);
    if (ec || !fs::is_regular_file(mcmetaStatus)) {
        check.error = "it has no pack.mcmeta";
        return check;
    }
    const std::uintmax_t mcmetaSize = fs::file_size(mcmetaPath, ec);
    if (ec) {
        check.error = "its pack.mcmeta cannot be read";
        return check;
    }
    if (mcmetaSize > limits.maxMcmetaBytes) {
        check.error = "its pack.mcmeta is larger than " + std::to_string(limits.maxMcmetaBytes) + " bytes";
        return check;
    }
    const std::optional<std::string> mcmeta = readFileText(mcmetaPath);
    if (!mcmeta) {
        check.error = "its pack.mcmeta cannot be read";
        return check;
    }
    // A pack this build cannot take is refused with what is wrong with it, instead of being loaded and then asked for files by readers that skip a format they were not
    // written for (a pack for another version changes some of the game's files and not others, which is worse than not loading it).
    switch (PackRepository::checkFormat(*mcmeta)) {
        case PackCompatibility::Compatible: break;
        case PackCompatibility::TooOld:
            check.error = "it is for an older game than this one (its pack format stops below " + std::to_string(PackRepository::kResourcePackFormat) + ")";
            return check;
        case PackCompatibility::TooNew:
            check.error = "it wants a newer game than this one (its pack format starts above " + std::to_string(PackRepository::kResourcePackFormat) + ")";
            return check;
        case PackCompatibility::Broken: check.error = "its pack.mcmeta has no pack format this client understands"; return check;
    }
    if (!fs::is_directory(folder / "assets", ec)) {
        check.error = "it has no assets folder, so it changes nothing";
        return check;
    }
    Walked walked;
    std::string error;
    if (!walkFolder(folder, {}, 0, limits, walked, error)) {
        check.error = std::move(error);
        return check;
    }
    for (const std::string& ns : walked.namespaces) {
        if (ns != "minecraft" && ns != modId) check.foreignNamespaces.push_back(ns);
    }
    check.description = PackRepository::readDescription(*mcmeta);
    check.files = walked.files;
    check.bytes = walked.bytes;
    check.ok = true;
    return check;
}

ModPackStore& ModPackStore::instance() {
    static ModPackStore store;  // (one client, one set of mods folders: the store is told where they are at start-up)
    return store;
}

void ModPackStore::setFolders(std::vector<fs::path> folders, fs::path configDir) {
    std::lock_guard<std::mutex> lock(mutex_);
    folders_ = std::move(folders);
    configDir_ = std::move(configDir);
}

std::vector<fs::path> ModPackStore::folders() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return folders_;
}

void ModPackStore::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    refusals_.clear();
    if (packs_.empty()) return;
    packs_.clear();
    ++revision_;  // (a revision only goes up when there was something to take away)
}

void ModPackStore::scan() {
    std::vector<ModPack> found;
    std::vector<ModPackRefusal> refusals;
    std::set<std::string> seen;  // the mod ids already taken (from an earlier folder), refused ones included
    std::vector<fs::path> folders;
    fs::path configDir;
    ModPackLimits limits;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        folders = folders_;
        configDir = configDir_;
        limits = limits_;
    }

    std::error_code ec;
    for (const fs::path& root : folders) {
        if (!fs::is_directory(root, ec)) {  // (a mods folder that is not there yet has no mods)
            ec.clear();
            continue;
        }
        std::vector<fs::path> candidates;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code statEc;
            const fs::file_status status = fs::symlink_status(it->path(), statEc);
            if (statEc) continue;
            if (!fs::is_directory(status) || fs::is_symlink(status)) continue;
            candidates.push_back(it->path());
        }
        if (ec) {
            falcon::log::line("mods: the folder %s cannot be read (%s)\n", root.string().c_str(), ec.message().c_str());
            ec.clear();
            continue;
        }
        std::sort(candidates.begin(), candidates.end());
        for (const fs::path& folder : candidates) {
            const std::string modId = folder.filename().string();
            if (seen.count(modId) != 0) continue;  // (a mod id found in an earlier folder wins, as a pack of the same name does)
            std::error_code statEc;
            if (!fs::is_regular_file(folder / "pack.mcmeta", statEc)) continue;  // a mod's own folder without a pack: there is nothing to load
            seen.insert(modId);
            // A folder that has a pack.mcmeta and is not taken is logged and kept (ModPackRefusal): a scan that finds nothing must be able to say why, instead of a mod's
            // resources silently not being there.
            const auto refuse = [&refusals, &modId](std::string reason) {
                falcon::log::line("mods: %s/pack.mcmeta: refused, %s\n", modId.c_str(), reason.c_str());
                refusals.push_back({modId, std::move(reason)});
            };
            // The pack belongs to a mod, so it is only taken when the module it sits beside says the same name and this client can run that module: a folder that
            // calls itself something else would be a pack under another mod's name, which is how one mod would ride on another.
            std::string manifestError;
            const std::optional<wasm::Manifest> manifest = wasm::readManifestFromFile(root / (modId + ".wasm"), manifestError);
            if (!manifest) {
                refuse("there is no usable " + modId + ".wasm beside it (" + manifestError + ")");
                continue;
            }
            if (manifest->id != modId) {
                refuse("the mod in " + modId + ".wasm calls itself '" + manifest->id + "', which is not its folder's name");
                continue;
            }
            if (manifest->apiVersion > wasm::kApiVersion) {
                refuse("it is for api version " + std::to_string(manifest->apiVersion) + ", and this client speaks " + std::to_string(wasm::kApiVersion));
                continue;
            }
            if (!modIsEnabled(configDir, modId)) {
                // Not a refusal: the folder is fine, the player turned the mod off (so it is not in refusals()).
                falcon::log::line("mods: %s: its resource pack is not loaded, the mod is switched off\n", modId.c_str());
                continue;
            }
            const ModPackCheck check = checkModPackFolder(folder, modId, limits);
            if (!check.ok) {
                refuse(check.error);
                continue;
            }
            if (!check.foreignNamespaces.empty()) {
                std::string list;
                for (const std::string& ns : check.foreignNamespaces) list += (list.empty() ? "" : ", ") + ns;
                falcon::log::line("mods: %s: its assets for %s are not served - a mod may change the game's files and its own, never another mod's\n", modId.c_str(), list.c_str());
            }
            ModPack pack;
            pack.modId = modId;
            pack.title = manifest->name.empty() ? modId : manifest->name;
            pack.description = check.description.empty() ? pack.title : check.description;
            pack.folder = folder;
            pack.files = check.files;
            pack.bytes = check.bytes;
            found.push_back(std::move(pack));
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        refusals_ = std::move(refusals);
        if (found != packs_) {
            packs_ = std::move(found);
            ++revision_;  // (the resource reloader builds the pack stack again between two frames)
        }
    }
    const std::vector<ModPack> list = packs();
    std::string names;
    for (const ModPack& pack : list) names += (names.empty() ? "" : ", ") + pack.modId;
    falcon::log::line("mod resource packs: %zu%s%s%s\n", list.size(), names.empty() ? "" : " (", names.c_str(), names.empty() ? "" : ")");
}

std::vector<ModPack> ModPackStore::packs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return packs_;
}

std::optional<ModPack> ModPackStore::find(const std::string& modId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const ModPack& pack : packs_) {
        if (pack.modId == modId) return pack;
    }
    return std::nullopt;
}

std::vector<ModPackRefusal> ModPackStore::refusals() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return refusals_;
}

std::vector<std::string> ModPackStore::ids() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.reserve(packs_.size());
    for (const ModPack& pack : packs_) out.push_back(modPackId(pack.modId));
    return out;
}

std::vector<std::string> ModPackStore::namespaces() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.reserve(packs_.size());
    for (const ModPack& pack : packs_) out.push_back(pack.modId);
    return out;
}

std::uint64_t ModPackStore::revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

std::shared_ptr<const ResourceSource> ModPackStore::openSource(const std::string& id) const {
    if (!isModPackId(id)) return nullptr;
    const std::string modId = id.substr(kModPrefix.size());
    fs::path folder;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = std::find_if(packs_.begin(), packs_.end(), [&modId](const ModPack& pack) { return pack.modId == modId; });
        if (it == packs_.end()) return nullptr;
        folder = it->folder;  // (the folder is copied: the source is built without the lock held)
    }
    // A folder pack, with the overlays its pack.mcmeta names for this game's format over it - the shape PackRepository::openSource gives a pack of the player's.
    std::error_code ec;
    std::vector<std::shared_ptr<const ResourceSource>> layers;
    if (const std::optional<std::string> mcmeta = readFileText(folder / "pack.mcmeta")) {
        for (const std::string& dir : PackRepository::overlaysOf(*mcmeta)) {
            if (fs::is_directory(folder / dir / "assets", ec)) layers.push_back(makeDirectoryPack(folder / dir));
            ec.clear();
        }
    }
    // Only the game's files and the mod's own: this is what keeps two mods' packs from changing each other, whatever their order would have been.
    return restrictPack(makeOverlayPack(std::move(layers), makeDirectoryPack(folder)), {"minecraft", modId});
}

}  // namespace falcon
