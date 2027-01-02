#pragma once

// The game's biome tags, asked by name: is this biome in #minecraft:without_zombie_sieges? The members come from the game's own files
// (data/minecraft/tags/worldgen/biome/<tag>.json, read once per tag), a "#" entry is followed into its own file, and a file that is not there is an
// empty tag. A biome is named either way ("plains" or "minecraft:plains"), and a tag either way ("minecraft:x" or "x").

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace falcon {

class BiomeTags {
public:
    explicit BiomeTags(std::filesystem::path dataRoot) : root_(std::move(dataRoot)) {}

    // Holder.is(tag) for a biome: whether the biome is a member of the tag (directly, or through a tag it names).
    [[nodiscard]] bool contains(std::string_view tag, std::string_view biome) {
        std::string name(tag);
        if (!name.empty() && name[0] == '#') name.erase(0, 1);
        name = fullId(name);
        auto found = members_.find(name);
        if (found == members_.end()) {
            std::set<std::string> out;
            collect(name, out, 0);
            found = members_.emplace(name, std::move(out)).first;
        }
        return found->second.count(fullId(biome)) != 0;
    }

private:
    // "plains" and "minecraft:plains" are one id: the game's own files name the vanilla ones with the namespace.
    static std::string fullId(std::string_view id) {
        if (id.find(':') != std::string_view::npos) return std::string(id);
        return "minecraft:" + std::string(id);
    }

    void collect(const std::string& tag, std::set<std::string>& out, int depth) const {
        if (depth > 3) return;  // (a tag that names tags through tags is cut short, as the game's own loader gives up)
        // "minecraft:x" is data/minecraft/tags/worldgen/biome/x.json; another namespace keeps its own folder.
        const auto colon = tag.find(':');
        const std::string space = colon == std::string::npos ? "minecraft" : tag.substr(0, colon);
        const std::string path = colon == std::string::npos ? tag : tag.substr(colon + 1);
        std::ifstream in(root_ / "data" / space / "tags" / "worldgen" / "biome" / (path + ".json"), std::ios::binary);
        if (!in) return;
        nlohmann::json doc = nlohmann::json::parse(in, nullptr, false, true);
        if (doc.is_discarded() || !doc.is_object()) return;
        const auto values = doc.find("values");
        if (values == doc.end() || !values->is_array()) return;
        for (const auto& value : *values) {
            if (!value.is_string()) continue;
            std::string entry = value.get<std::string>();
            if (entry.empty()) continue;
            if (entry[0] == '#') {
                collect(fullId(entry.substr(1)), out, depth + 1);
                continue;
            }
            out.insert(fullId(entry));
        }
    }

    std::filesystem::path root_;  // the folder that holds data/
    std::map<std::string, std::set<std::string>> members_;  // each tag read so far, by its full name
};

}  // namespace falcon
