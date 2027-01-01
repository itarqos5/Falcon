#include "falcon/world/flat_settings.hpp"

#include <algorithm>

namespace falcon {
namespace {

constexpr int kWorldHeight = 384;  // the Overworld's: -64 to 320

std::string withNamespace(std::string_view name) {
    return name.find(':') == std::string_view::npos ? "minecraft:" + std::string(name) : std::string(name);
}

}  // namespace

FlatSettings FlatSettings::classic() {
    return {{{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:grass_block", 1}}, "minecraft:plains"};
}

bool FlatSettings::parse(std::string_view text, FlatSettings& out) {
    FlatSettings result;
    const std::size_t semicolon = text.find(';');
    std::string_view layers = text.substr(0, semicolon);
    if (semicolon != std::string_view::npos) {
        std::string_view biome = text.substr(semicolon + 1);
        biome = biome.substr(0, biome.find(';'));
        if (!biome.empty()) result.biome = withNamespace(biome);
    }
    int total = 0;
    while (!layers.empty()) {
        const std::size_t comma = layers.find(',');
        std::string_view entry = layers.substr(0, comma);
        layers = comma == std::string_view::npos ? std::string_view() : layers.substr(comma + 1);
        FlatLayer layer;
        if (const std::size_t star = entry.find('*'); star != std::string_view::npos) {
            int count = 0;
            for (const char c : entry.substr(0, star)) {
                if (c < '0' || c > '9') return false;
                count = std::min(count * 10 + (c - '0'), kWorldHeight);
            }
            if (star == 0) return false;
            layer.height = count;
            entry = entry.substr(star + 1);
        }
        if (entry.empty()) return false;
        layer.block = withNamespace(entry);
        layer.height = std::min(layer.height, kWorldHeight - total);
        total += layer.height;
        if (layer.height > 0) result.layers.push_back(std::move(layer));
    }
    out = std::move(result);
    return true;
}

std::string FlatSettings::toString() const {
    std::string text;
    for (const FlatLayer& layer : layers) {
        if (!text.empty()) text += ',';
        if (layer.height != 1) text += std::to_string(layer.height) + '*';
        text += layer.block;
    }
    return text + ';' + biome;
}

int FlatSettings::totalHeight() const {
    int total = 0;
    for (const FlatLayer& layer : layers) total += layer.height;
    return total;
}

}  // namespace falcon
