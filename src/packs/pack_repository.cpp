#include "falcon/packs/pack_repository.hpp"

#include "falcon/assets/zip_archive.hpp"
#include "falcon/packs/mod_packs.hpp"
#include "falcon/packs/server_packs.hpp"
#include "falcon/util/text_util.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <iterator>
#include <set>
#include <system_error>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::uint32_t kBuiltInDescriptionColor = 0xFFAAAAAAu;  // ChatFormatting.GRAY
constexpr std::uint32_t kPackDescriptionColor = 0xFF808080u;

std::optional<std::string> readFileText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::optional<Image> readIcon(const std::optional<std::vector<unsigned char>>& bytes) {
    if (!bytes) return std::nullopt;
    return decodePng(*bytes);
}

std::optional<std::vector<unsigned char>> readFileBytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    return std::vector<unsigned char>(std::istreambuf_iterator<char>(in),
                                      std::istreambuf_iterator<char>());
}

}  // namespace

namespace {

// A pack format: a major number, and a minor one ("97.1" is 26.3). A plain number in pack.mcmeta names only the major
// format, and takes any minor of it (a pack written as "pack_format": 97 is for 97.x).
struct PackFormat {
    int major = 0;
    int minor = -1;  // -1: any
};

// "97", or "[major, minor]".
std::optional<PackFormat> formatOf(const json& value) {
    if (value.is_number_integer()) return PackFormat{value.get<int>(), -1};
    if (value.is_array() && value.size() == 2 && value[0].is_number_integer() && value[1].is_number_integer()) {
        return PackFormat{value[0].get<int>(), value[1].get<int>()};
    }
    return std::nullopt;
}

struct FormatRange {
    PackFormat min, max;
    [[nodiscard]] bool contains(int major, int minor) const {
        const bool above = major > min.major || (major == min.major && (min.minor < 0 || minor >= min.minor));
        const bool below = major < max.major || (major == max.major && (max.minor < 0 || minor <= max.minor));
        return above && below;
    }
};

// The ranges a "formats" field names: a number, [min, max], [[major, minor], [major, minor]] (a range), a list of any of
// those (any of them matches), or {min_inclusive, max_inclusive} (what supported_formats used to be).
std::vector<FormatRange> rangesOf(const json& value) {
    std::vector<FormatRange> ranges;
    if (value.is_number_integer()) {
        const PackFormat one{value.get<int>(), -1};
        ranges.push_back({one, one});
        return ranges;
    }
    if (value.is_array()) {
        // Two formats are the ends of a range: [min, max], with "97" or "[major, minor]" written for either end.
        if (value.size() == 2) {
            if (const auto low = formatOf(value[0]), high = formatOf(value[1]); low && high) {
                ranges.push_back({*low, *high});
                return ranges;
            }
        }
        for (const json& entry : value) {
            for (const FormatRange& range : rangesOf(entry)) ranges.push_back(range);
        }
        return ranges;
    }
    if (value.is_object()) {
        if (value.contains("min_inclusive") || value.contains("max_inclusive")) {
            const auto low = value.contains("min_inclusive") ? formatOf(value["min_inclusive"]) : std::nullopt;
            const auto high = value.contains("max_inclusive") ? formatOf(value["max_inclusive"]) : std::nullopt;
            if (low) ranges.push_back({*low, high.value_or(*low)});
            return ranges;
        }
        if (value.contains("min_format") || value.contains("max_format")) {
            const auto low = value.contains("min_format") ? formatOf(value["min_format"]) : std::nullopt;
            const auto high = value.contains("max_format") ? formatOf(value["max_format"]) : low;
            if (low) ranges.push_back({*low, high.value_or(*low)});
        }
    }
    return ranges;
}

bool matchesThisGame(const json& formats) {
    for (const FormatRange& range : rangesOf(formats)) {
        if (range.contains(PackRepository::kResourcePackFormat, PackRepository::kResourcePackFormatMinor)) return true;
    }
    return false;
}

}  // namespace

PackCompatibility PackRepository::checkFormat(const std::string& mcmetaJson) {
    const json root = json::parse(mcmetaJson, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object() || !root.contains("pack") || !root["pack"].is_object()) {
        return PackCompatibility::Broken;
    }
    const json& pack = root["pack"];
    std::vector<FormatRange> ranges;
    if (pack.contains("min_format") || pack.contains("max_format")) {
        const auto low = pack.contains("min_format") ? formatOf(pack["min_format"]) : std::nullopt;
        const auto high = pack.contains("max_format") ? formatOf(pack["max_format"]) : low;
        if (low) ranges.push_back({*low, high.value_or(*low)});
    } else if (pack.contains("supported_formats")) {
        ranges = rangesOf(pack["supported_formats"]);
    } else if (pack.contains("pack_format")) {
        if (const auto one = formatOf(pack["pack_format"])) ranges.push_back({*one, *one});
    }
    if (ranges.empty()) return PackCompatibility::Broken;
    for (const FormatRange& range : ranges) {
        if (range.contains(kResourcePackFormat, kResourcePackFormatMinor)) return PackCompatibility::Compatible;
    }
    // Which side: older than every range of the pack (the pack needs a newer game), or newer than all of them.
    bool olderThanAll = true;
    for (const FormatRange& range : ranges) {
        const bool older = kResourcePackFormat < range.min.major ||
                           (kResourcePackFormat == range.min.major && range.min.minor >= 0 && kResourcePackFormatMinor < range.min.minor);
        if (!older) olderThanAll = false;
    }
    return olderThanAll ? PackCompatibility::TooNew : PackCompatibility::TooOld;
}

// The overlay folders of a pack that are for this game's format, in the order the pack lists them (OverlayMetadata).
std::vector<std::string> PackRepository::overlaysOf(const std::string& mcmetaJson) {
    std::vector<std::string> directories;
    const json root = json::parse(mcmetaJson, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object() || !root.contains("overlays") || !root["overlays"].is_object()) return directories;
    const json& overlays = root["overlays"];
    if (!overlays.contains("entries") || !overlays["entries"].is_array()) return directories;
    for (const json& entry : overlays["entries"]) {
        if (!entry.is_object() || !entry.contains("directory") || !entry["directory"].is_string()) continue;
        if (!entry.contains("formats") || !matchesThisGame(entry["formats"])) continue;
        directories.push_back(entry["directory"].get<std::string>());
    }
    return directories;
}
std::string PackRepository::readDescription(const std::string& mcmetaJson) {
    const json root = json::parse(mcmetaJson, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object() || !root.contains("pack") || !root["pack"].is_object()) return {};
    const json& d = root["pack"].value("description", json());
    if (d.is_string()) return d.get<std::string>();
    if (d.is_object() && d.contains("text") && d["text"].is_string()) return d["text"].get<std::string>();
    return {};
}

PackRepository PackRepository::load(const Language& language, const fs::path& assetsRoot,
                                    const fs::path& gameDir, std::vector<fs::path> extraPackDirectories) {
    PackRepository repo;
    repo.assetsRoot_ = assetsRoot;
    repo.gameDir_ = gameDir;
    repo.extraDirectories_ = std::move(extraPackDirectories);
    repo.nameAndSource_ = language.get("pack.nameAndSource");
    repo.serverSource_ = language.get("pack.source.server");
    repo.serverPackName_ = language.get("resourcePack.server.name");
    // The packs a server sends are kept in the game's own folder (as Minecraft keeps them); the store is told where it is here because the
    // connection that fills it (net/multiplayer_client.cpp) knows nothing of folders.
    ServerPackStore::instance().setDirectory(gameDir / "server-resource-packs");

    const auto builtInDescription = [&](const std::string& text) {
        return formatLanguageString(language.get("pack.nameAndSource"),
                                    {text, language.get("pack.source.builtin")});
    };

    // Default: the game's own resources. Its icon is the pack.png that sits next to "assets".
    {
        PackInfo p;
        p.id = "vanilla";
        p.title = language.get("resourcePack.vanilla.name");
        p.description = builtInDescription(language.get("resourcePack.vanilla.description"));
        p.descriptionColor = kBuiltInDescriptionColor;
        p.required = true;
        p.builtIn = true;
        p.icon = readIcon(readFileBytes(assetsRoot.parent_path() / "pack.png"));
        repo.packs_.emplace(p.id, std::move(p));
    }

    // High Contrast and Programmer Art ship as zips inside the assets.
    for (const char* id : {"high_contrast", "programmer_art"}) {
        const auto zip = ZipArchive::open(assetsRoot / "minecraft" / "resourcepacks" / (std::string(id) + ".zip"));
        if (!zip) continue;
        PackInfo p;
        p.id = id;
        p.title = language.get(std::string("resourcePack.") + id + ".name");
        const auto mcmeta = zip->readText("pack.mcmeta");
        p.description = builtInDescription(mcmeta ? readDescription(*mcmeta) : std::string());
        p.descriptionColor = kBuiltInDescriptionColor;
        p.builtIn = true;
        p.compatibility = mcmeta ? checkFormat(*mcmeta) : PackCompatibility::Broken;
        p.icon = readIcon(zip->read("pack.png"));
        repo.packs_.emplace(p.id, std::move(p));
    }

    repo.scanFolders();
    repo.syncModPacks();     // (the packs the mods that are switched on ship, under every pack the player selects)
    repo.syncServerPacks();  // (none at start-up: a server's packs come with the connection)
    return repo;
}

std::vector<fs::path> PackRepository::packDirectories() const {
    std::vector<fs::path> dirs = {packDirectory()};
    for (const fs::path& extra : extraDirectories_) dirs.push_back(extra);
    return dirs;
}

// Packs the player dropped into the pack folders: folders and .zip files.
void PackRepository::scanFolders() {
    std::error_code ec;
    for (const fs::path& directory : packDirectories()) {
        for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path path = it->path();
            const std::string name = path.filename().string();
            if (packs_.count("file/" + name) != 0) continue;  // (the same name in an earlier folder wins)
            PackInfo p;
            p.id = "file/" + name;
            p.title = name;
            p.descriptionColor = kPackDescriptionColor;
            p.path = path;

            std::optional<std::string> mcmeta;
            std::optional<std::vector<unsigned char>> icon;
            if (it->is_directory(ec)) {
                mcmeta = readFileText(path / "pack.mcmeta");
                icon = readFileBytes(path / "pack.png");
            } else if (path.extension() == ".zip" || path.extension() == ".ZIP") {
                if (const auto zip = ZipArchive::open(path)) {
                    mcmeta = zip->readText("pack.mcmeta");
                    icon = zip->read("pack.png");
                }
            } else {
                continue;  // not a pack
            }
            p.description = mcmeta ? readDescription(*mcmeta) : std::string();
            p.compatibility = mcmeta ? checkFormat(*mcmeta) : PackCompatibility::Broken;
            p.icon = readIcon(icon);
            packs_.emplace(p.id, std::move(p));
        }
        ec.clear();
    }
}

bool PackRepository::refresh() {
    syncServerPacks();  // (a server's pack may have come or gone)
    syncModPacks();     // (and a mod may have been switched on or off)
    // What every pack of a folder or of a mod is, to see afterwards whether the list changed (the built-in ones never do).
    const auto state = [this] {
        std::map<std::string, std::pair<std::filesystem::path, std::string>> packs;
        for (const auto& [id, info] : packs_) {
            if (id.rfind("file/", 0) == 0 || info.mod) packs[id] = {info.path, info.description};
        }
        return packs;
    };
    const auto before = state();
    for (auto it = packs_.begin(); it != packs_.end();) {
        it = it->first.rfind("file/", 0) == 0 || it->second.mod ? packs_.erase(it) : std::next(it);
    }
    scanFolders();
    syncModPacks();
    return before != state();
}

// The packs the server the client is joined to sent (ServerPackStore), as packs of this repository: a pack that came is listed, one the server
// no longer has goes. What they are called and what they hold is read from the pack itself, as it is for a pack of a folder.
void PackRepository::syncServerPacks() {
    const std::vector<ServerPack> sent = ServerPackStore::instance().packs();
    std::set<std::string> present;
    for (const ServerPack& pack : sent) {
        const std::string id = serverPackId(pack.hash);
        present.insert(id);
        if (const auto known = packs_.find(id); known != packs_.end()) {
            known->second.required = pack.required;
            known->second.path = pack.file;
            continue;
        }
        PackInfo p;
        p.id = id;
        p.path = pack.file;
        p.server = true;
        p.required = pack.required;
        p.descriptionColor = kPackDescriptionColor;
        std::optional<std::string> mcmeta;
        std::optional<std::vector<unsigned char>> icon;
        if (const auto zip = ZipArchive::open(pack.file)) {
            mcmeta = zip->readText("pack.mcmeta");
            icon = zip->read("pack.png");
        }
        // The game lists a server's pack under its own name for it (resourcePack.server.name, "World Specific Resources"), with the pack's own
        // description and where it came from under that (Pack.getTitle / Pack.getDescription, with PackSource.SERVER).
        const std::string described = mcmeta ? readDescription(*mcmeta) : std::string();
        p.title = serverPackName_.empty() || serverPackName_ == "resourcePack.server.name" ? std::string("World Specific Resources") : serverPackName_;
        p.description = formatLanguageString(nameAndSource_, {described.empty() ? pack.hash : described, serverSource_.empty() ? std::string("server") : serverSource_});
        p.compatibility = mcmeta ? checkFormat(*mcmeta) : PackCompatibility::Broken;
        p.icon = readIcon(icon);
        packs_.emplace(p.id, std::move(p));
    }
    for (auto it = packs_.begin(); it != packs_.end();) {
        it = it->second.server && !present.contains(it->first) ? packs_.erase(it) : std::next(it);
    }
}

// The packs the mods that are switched on ship (ModPackStore), as packs of this repository: the mod's own folder, listed under its manifest's name, which cannot be turned off
// or moved (it belongs to the mod, not to the player's look). What is in it has already been checked when the store read it: a folder that is malformed, linked elsewhere, too
// big or not really that mod's never gets here.
void PackRepository::syncModPacks() {
    const std::vector<ModPack> shipped = ModPackStore::instance().packs();
    std::set<std::string> present;
    for (const ModPack& pack : shipped) {
        const std::string id = modPackId(pack.modId);
        present.insert(id);
        if (const auto known = packs_.find(id); known != packs_.end()) {
            known->second.path = pack.folder;
            known->second.title = pack.title;
            known->second.description = pack.description;
            continue;
        }
        PackInfo p;
        p.id = id;
        p.path = pack.folder;
        p.mod = true;
        p.required = true;  // (the Resource Packs screen cannot take it off: it goes with the mod)
        p.title = pack.title;
        p.description = pack.description;
        p.descriptionColor = kPackDescriptionColor;
        std::optional<std::vector<unsigned char>> icon;
        std::ifstream in(pack.folder / "pack.png", std::ios::binary);
        if (in) icon = std::vector<unsigned char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        p.icon = readIcon(icon);
        packs_.emplace(p.id, std::move(p));
    }
    for (auto it = packs_.begin(); it != packs_.end();) {
        it = it->second.mod && !present.contains(it->first) ? packs_.erase(it) : std::next(it);
    }
}

std::vector<std::string> PackRepository::modPackIds() const {
    std::vector<std::string> ids;
    for (const auto& [id, info] : packs_) {
        if (info.mod) ids.push_back(id);
    }
    return ids;  // (in id order; the reloader lays them over the player's own packs, and a server's over them)
}

std::uint64_t PackRepository::modPackRevision() const { return ModPackStore::instance().revision(); }

std::vector<std::string> PackRepository::serverPackIds() const {
    std::vector<std::string> ids;
    for (const auto& [id, info] : packs_) {
        if (info.server) ids.push_back(id);
    }
    return ids;  // (in id order: the store's packs are laid over the player's own, all of them above it)
}

std::uint64_t PackRepository::serverPackRevision() const { return ServerPackStore::instance().revision(); }

std::shared_ptr<const ResourceSource> PackRepository::openSource(const std::string& id) const {
    const PackInfo* info = find(id);
    if (info == nullptr || id == "vanilla") return nullptr;

    const auto openZip = [](const fs::path& file, std::vector<std::string> overlays) -> std::shared_ptr<const ResourceSource> {
        auto zip = ZipArchive::open(file);
        if (!zip) return nullptr;
        std::vector<std::shared_ptr<const ResourceSource>> layers;
        for (const std::string& dir : overlays) {
            const std::string prefix = dir + "/";
            if (zip->contains(prefix + "assets")) layers.push_back(makeZipPack(*zip, prefix));
        }
        return makeOverlayPack(std::move(layers), makeZipPack(std::move(*zip)));
    };
    // The overlays a pack has for this game's format: they are looked at before the pack's own files (PackRepository.readOverlays).
    const auto overlaysFor = [](const auto& readText) {
        const auto mcmeta = readText();
        return mcmeta ? overlaysOf(*mcmeta) : std::vector<std::string>{};
    };
    if (info->builtIn) {
        const fs::path file = assetsRoot_ / "minecraft" / "resourcepacks" / (id + ".zip");
        return openZip(file, overlaysFor([&] {
                            auto zip = ZipArchive::open(file);
                            return zip ? zip->readText("pack.mcmeta") : std::nullopt;
                        }));
    }

    // A mod's pack is a folder the store knows (and keeps to the game's namespace and the mod's own), so it is opened there.
    if (info->mod) return ModPackStore::instance().openSource(id);

    constexpr std::string_view kFilePrefix = "file/";
    // A pack of a pack folder ("file/<name>") or one the server sent ("server/<hash>.zip"): both are where PackInfo says they are.
    if (info->server) {
        if (info->path.empty()) return nullptr;
    } else if (id.rfind(kFilePrefix, 0) != 0) {
        return nullptr;
    }
    const fs::path path = !info->path.empty() ? info->path : packDirectory() / id.substr(kFilePrefix.size());
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        const auto overlays = overlaysFor([&]() -> std::optional<std::string> {
            std::ifstream in(path / "pack.mcmeta", std::ios::binary);
            if (!in) return std::nullopt;
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        });
        std::vector<std::shared_ptr<const ResourceSource>> layers;
        for (const std::string& dir : overlays) {
            if (fs::is_directory(path / dir / "assets", ec)) layers.push_back(makeDirectoryPack(path / dir));
        }
        return makeOverlayPack(std::move(layers), makeDirectoryPack(path));
    }
    return openZip(path, overlaysFor([&] {
                       auto zip = ZipArchive::open(path);
                       return zip ? zip->readText("pack.mcmeta") : std::nullopt;
                   }));
}

const PackInfo* PackRepository::find(const std::string& id) const {
    const auto it = packs_.find(id);
    return it != packs_.end() ? &it->second : nullptr;
}

}  // namespace falcon
