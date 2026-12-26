#include "falcon/shaderpacks/shader_packs.hpp"

#include "falcon/assets/zip_archive.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <system_error>

namespace falcon {
namespace {

// A property file of a pack: "key=value" lines, '#' comments. (Iris and OptiFine both use these.)
std::optional<std::string> propertyOf(const std::string& text, const std::string& key) {
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t eq = line.find('=');
        if (eq != std::string::npos) {
            std::string name = line.substr(0, eq);
            name.erase(name.find_last_not_of(" \t") + 1);
            name.erase(0, name.find_first_not_of(" \t"));
            if (name == key) {
                std::string value = line.substr(eq + 1);
                value.erase(value.find_last_not_of(" \t") + 1);
                value.erase(0, value.find_first_not_of(" \t"));
                return value;
            }
        }
        start = end + 1;
    }
    return std::nullopt;
}

std::string trim(std::string s) {
    s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return c == '\r' || c == '\n'; }), s.end());
    return s;
}

// A name a pack may be stored under: no path separators, no control characters.
std::string safeName(const std::string& name) {
    std::string out;
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c < 32) continue;
        out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    return out;
}

bool isZipFile(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".zip";
}

std::optional<std::string> readTextFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text;
}

std::optional<std::vector<unsigned char>> readBinaryFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// A zip may hold the pack at its root (shaders/ in the first entry) or inside a folder, which is
// what "Compress the folder" makes. The prefix before shaders/ is where the pack starts.
std::string zipRoot(const ZipArchive& zip) {
    const std::vector<std::string> names = zip.entryNames();
    std::string fallback;
    bool foundFallback = false;
    for (const std::string& name : names) {
        if (name == "shaders/shaders.properties" || name == "shaders/falcon.frag" || name == "shaders/final.fsh" ||
            name == "shaders/composite1.fsh" || name == "shaders/program/composite.glsl") {
            return {};
        }
        const std::size_t at = name.find("shaders/");
        if (at == std::string::npos || (at != 0 && name[at - 1] != '/')) continue;
        const std::string prefix = name.substr(0, at);
        if (!foundFallback || prefix.size() < fallback.size()) {
            fallback = prefix;
            foundFallback = true;
        }
    }
    return foundFallback ? fallback : std::string();
}

// The same for a folder: shaders/ in it, or in the one folder that holds the pack.
std::string folderRoot(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path / "shaders", ec)) return {};
    for (std::filesystem::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code isDir;
        if (it->is_directory(isDir) && std::filesystem::is_directory(it->path() / "shaders", isDir)) {
            return it->path().filename().string() + "/";
        }
    }
    return {};
}

}  // namespace

ShaderPacks::ShaderPacks(std::filesystem::path directory) : directory_(std::move(directory)) { refresh(); }

void ShaderPacks::refresh() {
    packs_.clear();
    std::error_code ec;
    std::filesystem::create_directories(directory_, ec);
    for (std::filesystem::directory_iterator it(directory_, ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path& path = it->path();
        const std::string id = path.filename().string();
        if (id.empty() || id[0] == '.') continue;
        ShaderPackInfo pack;
        pack.id = id;
        pack.path = path;
        std::error_code typeError;
        if (it->is_directory(typeError)) {
            pack.root = folderRoot(path);
            if (pack.root.empty() && !std::filesystem::exists(path / "shaders", typeError) &&
                !std::filesystem::exists(path / "falcon.frag", typeError)) {
                continue;
            }
        } else if (it->is_regular_file(typeError) && isZipFile(path)) {
            pack.isZip = true;
            if (const auto zip = ZipArchive::open(path)) pack.root = zipRoot(*zip);
        } else {
            continue;
        }
        readInfo(pack);
        packs_.push_back(std::move(pack));
    }
    std::sort(packs_.begin(), packs_.end(), [](const ShaderPackInfo& a, const ShaderPackInfo& b) {
        return a.name < b.name;
    });
}

const ShaderPackInfo* ShaderPacks::find(const std::string& id) const {
    for (const ShaderPackInfo& pack : packs_) {
        if (pack.id == id) return &pack;
    }
    return nullptr;
}

std::vector<std::string> ShaderPacks::shaderFiles(const ShaderPackInfo& pack) const {
    std::vector<std::string> out;
    const std::string prefix = pack.root + "shaders/";
    if (pack.isZip) {
        if (const auto zip = ZipArchive::open(pack.path)) {
            for (const std::string& name : zip->names()) {
                if (name.starts_with(prefix) && !name.ends_with('/')) out.push_back(name.substr(pack.root.size()));
            }
        }
    } else {
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(pack.path / prefix, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file(ec)) out.push_back("shaders/" + it->path().lexically_relative(pack.path / prefix).generic_string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool ShaderPacks::has(const ShaderPackInfo& pack, const std::string& entry) const {
    const std::string inside = pack.root + entry;
    std::error_code ec;
    if (!pack.isZip) return std::filesystem::is_regular_file(pack.path / inside, ec);
    const auto zip = ZipArchive::open(pack.path);
    return zip && zip->contains(inside);
}

std::optional<std::string> ShaderPacks::readText(const ShaderPackInfo& pack, const std::string& entry) const {
    const std::string inside = pack.root + entry;
    std::error_code ec;
    if (!pack.isZip) {
        if (!std::filesystem::is_regular_file(pack.path / inside, ec)) return std::nullopt;
        return readTextFile(pack.path / inside);
    }
    const auto zip = ZipArchive::open(pack.path);
    if (!zip) return std::nullopt;
    return zip->readText(inside);
}

std::optional<std::vector<unsigned char>> ShaderPacks::readBytes(const ShaderPackInfo& pack, const std::string& entry) const {
    const std::string inside = pack.root + entry;
    std::error_code ec;
    if (!pack.isZip) {
        if (!std::filesystem::is_regular_file(pack.path / inside, ec)) return std::nullopt;
        return readBinaryFile(pack.path / inside);
    }
    const auto zip = ZipArchive::open(pack.path);
    if (!zip) return std::nullopt;
    return zip->read(inside);
}

void ShaderPacks::readInfo(ShaderPackInfo& pack) const {
    // A pack's own manifest first (shaders/falcon.properties), then the Iris properties, then its name.
    std::string manifest;
    for (const char* entry : {"shaders/falcon.properties", "falcon.properties"}) {
        if (const auto text = readText(pack, entry)) {
            manifest = *text;
            break;
        }
    }
    if (!manifest.empty()) {
        if (const auto value = propertyOf(manifest, "name")) pack.name = trim(*value);
        if (const auto value = propertyOf(manifest, "description")) pack.description = trim(*value);
        if (const auto value = propertyOf(manifest, "author")) pack.author = trim(*value);
        if (const auto value = propertyOf(manifest, "version")) pack.version = trim(*value);
    }
    pack.native = has(pack, "shaders/falcon.frag") || has(pack, "falcon.frag");
    pack.iris = has(pack, "shaders/shaders.properties") || has(pack, "shaders/final.fsh") ||
                    has(pack, "shaders/composite1.fsh") || has(pack, "shaders/gbuffers_basic.vsh") ||
                    has(pack, "shaders/program/composite.glsl") || has(pack, "shaders/program/final.glsl");
    if (pack.name.empty()) {
        pack.name = pack.id;
        if (pack.isZip && pack.name.size() > 4) pack.name.erase(pack.name.size() - 4);
    }
    if (pack.description.empty()) {
        pack.description = pack.native ? "Falcon shader pack." : pack.iris ? "Iris/OptiFine shader pack." : "Shader pack.";
    }
}

std::optional<std::string> ShaderPacks::shaderSource(const ShaderPackInfo& pack) const {
    if (!pack.native) return std::nullopt;
    if (auto text = readText(pack, "shaders/falcon.frag")) return text;
    return readText(pack, "falcon.frag");
}

std::optional<Image> ShaderPacks::icon(const ShaderPackInfo& pack) const {
    for (const char* entry : {"shaders/icon.png", "icon.png", "pack.png"}) {
        if (const auto bytes = readBytes(pack, entry)) {
            if (auto image = decodePng(*bytes)) return image;
        }
    }
    return std::nullopt;
}

std::optional<Image> ShaderPacks::banner(const ShaderPackInfo& pack) const {
    for (const char* entry : {"shaders/banner.png", "banner.png"}) {
        if (const auto bytes = readBytes(pack, entry)) {
            if (auto image = decodePng(*bytes)) return image;
        }
    }
    return std::nullopt;
}

std::optional<Image> ShaderPacks::readShaderImage(const ShaderPackInfo& pack, const std::string& path) const {
    std::string clean = path;
    while (!clean.empty() && clean.front() == '/') clean.erase(clean.begin());
    if (const auto bytes = readBytes(pack, "shaders/" + clean)) {
        if (auto image = decodePng(*bytes)) return image;
    }
    if (const auto bytes = readBytes(pack, clean)) {
        if (auto image = decodePng(*bytes)) return image;
    }
    return std::nullopt;
}

std::string ShaderPacks::install(const std::filesystem::path& source, std::string& error) {
    error.clear();
    std::error_code ec;
    if (!std::filesystem::exists(source, ec)) {
        error = "there is no file called " + source.filename().string();
        return {};
    }
    std::string name = safeName(source.filename().string());
    if (name.empty()) {
        error = "that name cannot be used for a pack";
        return {};
    }
    std::filesystem::create_directories(directory_, ec);
    const std::filesystem::path target = directory_ / name;
    if (std::filesystem::exists(target, ec)) {
        // A second copy of the same pack: keep both (the Engine's own naming of duplicates is ugly, "name (2)").
        const std::filesystem::path stem = target.stem();
        const std::string ext = target.extension().string();
        for (int n = 2; n < 100; ++n) {
            const std::filesystem::path candidate = directory_ / (stem.string() + " (" + std::to_string(n) + ")" + ext);
            if (!std::filesystem::exists(candidate, ec)) {
                std::filesystem::copy(source, candidate, std::filesystem::copy_options::recursive, ec);
                if (ec) {
                    error = ec.message();
                    return {};
                }
                refresh();
                return candidate.filename().string();
            }
        }
        error = "there are too many copies of " + name;
        return {};
    }
    std::filesystem::copy(source, target, std::filesystem::copy_options::recursive, ec);
    if (ec) {
        error = ec.message();
        return {};
    }
    refresh();
    return target.filename().string();
}

bool ShaderPacks::remove(const std::string& id, std::string& error) {
    error.clear();
    const ShaderPackInfo* pack = find(id);
    if (pack == nullptr) {
        error = "no shader pack called " + id;
        return false;
    }
    std::error_code ec;
    std::filesystem::remove_all(pack->path, ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    refresh();
    return true;
}

std::optional<std::string> ShaderPacks::readShaderFile(const ShaderPackInfo& pack, const std::string& path) const {
    if (auto text = readText(pack, path)) return text;
    return std::nullopt;
}

}  // namespace falcon
