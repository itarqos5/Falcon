#include "falcon/world/structure_block_files.hpp"

#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace falcon {
namespace {

// Identifier.tryParse: "ns:path" is its own namespace, and a name without one is the game's ("minecraft"). Returns the namespace and the path.
std::pair<std::string, std::string> splitName(std::string_view name) {
    const std::size_t colon = name.find(':');
    if (colon == std::string_view::npos) return {"minecraft", std::string(name)};
    return {std::string(name.substr(0, colon)), std::string(name.substr(colon + 1))};
}

// A name is a path of letters, digits, "_", "-", "." and "/" (no "..", no leading "/"): what a file name may be, and what the game accepts.
bool validPath(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.find("..") != std::string_view::npos) return false;
    for (const char c : path) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '/';
        if (!ok) return false;
    }
    return true;
}

std::string stripMinecraft(std::string_view id) {
    constexpr std::string_view kPrefix = "minecraft:";
    if (id.substr(0, kPrefix.size()) == kPrefix) return std::string(id.substr(kPrefix.size()));
    return std::string(id);
}

}  // namespace

std::optional<std::filesystem::path> structureFilePath(const std::filesystem::path& worldDir, std::string_view name) {
    const auto [space, path] = splitName(name);
    if (!validPath(space) || !validPath(path)) return std::nullopt;
    return worldDir / "generated" / space / "structure" / (path + ".nbt");
}

NbtTag structureTemplateNbt(const BlockRegistry& registry, const std::function<Block(int, int, int)>& blockAt, std::array<int, 3> origin,
                            std::array<int, 3> size, const std::string& author, const std::vector<std::string>& ignoredIds,
                            const std::function<std::optional<NbtTag>(int, int, int)>& blockEntityAt) {
    // A box with an empty side has no blocks (fillFromWorld does nothing for it).
    std::vector<NbtTag> palette;
    std::vector<NbtTag> blocks;
    std::map<std::uint16_t, int> paletteIndex;  // Block -> its place in the palette
    if (size[0] >= 1 && size[1] >= 1 && size[2] >= 1) {
        for (int y = 0; y < size[1]; ++y) {
            for (int z = 0; z < size[2]; ++z) {
                for (int x = 0; x < size[0]; ++x) {
                    const Block block = blockAt(origin[0] + x, origin[1] + y, origin[2] + z);
                    const BlockType& type = registry.type(block);
                    const std::string bare = stripMinecraft(type.name);
                    bool ignored = false;
                    for (const std::string& id : ignoredIds) ignored = ignored || stripMinecraft(id) == bare;
                    if (ignored) continue;
                    const auto key = static_cast<std::uint16_t>(block);
                    auto it = paletteIndex.find(key);
                    if (it == paletteIndex.end()) {
                        // {id, properties}: the state's id with its namespace (a mod's block keeps its own), and each property's value as the game writes it.
                        NbtTag entry = NbtTag::compound();
                        entry.put("id", NbtTag::ofString(type.name.find(':') == std::string::npos ? "minecraft:" + type.name : type.name));
                        if (!type.properties.empty()) {
                            NbtTag properties = NbtTag::compound();
                            for (const BlockProperty& property : type.properties) {
                                properties.put(property.name, NbtTag::ofString(std::string(registry.get(block, property.name))));
                            }
                            entry.put("properties", std::move(properties));
                        }
                        palette.push_back(std::move(entry));
                        it = paletteIndex.emplace(key, static_cast<int>(palette.size()) - 1).first;
                    }
                    NbtTag pos = NbtTag::ofList({NbtTag::ofInteger(NbtTag::Type::Int, x), NbtTag::ofInteger(NbtTag::Type::Int, y),
                                                 NbtTag::ofInteger(NbtTag::Type::Int, z)});
                    NbtTag info = NbtTag::compound();
                    info.put("pos", std::move(pos));
                    info.put("state", NbtTag::ofInteger(NbtTag::Type::Int, it->second));
                    if (blockEntityAt) {
                        if (std::optional<NbtTag> entity = blockEntityAt(origin[0] + x, origin[1] + y, origin[2] + z)) info.put("nbt", std::move(*entity));
                    }
                    blocks.push_back(std::move(info));
                }
            }
        }
    }

    NbtTag root = NbtTag::compound();
    root.put("DataVersion", NbtTag::ofInteger(NbtTag::Type::Int, 5023));  // the 26.3 world version (version.json)
    root.put("size", NbtTag::ofList({NbtTag::ofInteger(NbtTag::Type::Int, size[0]), NbtTag::ofInteger(NbtTag::Type::Int, size[1]),
                                     NbtTag::ofInteger(NbtTag::Type::Int, size[2])}));
    root.put("palette", NbtTag::ofList(std::move(palette)));
    root.put("blocks", NbtTag::ofList(std::move(blocks)));
    root.put("entities", NbtTag::ofList({}));
    root.put("author", NbtTag::ofString(author));
    return root;
}

bool writeStructureFile(const std::filesystem::path& file, const NbtTag& tag) {
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    if (error) return false;
    const std::vector<unsigned char> bytes = gzipStored(serializeNbt(tag));
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

}  // namespace falcon
