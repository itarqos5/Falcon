#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// A Superflat world's layers and biome (FlatLevelGeneratorSettings), in the form the game's preset text has:
// "minecraft:bedrock,2*minecraft:dirt,minecraft:grass_block;minecraft:plains", the bottom layer first.
struct FlatLayer {
    std::string block;  // with its namespace
    int height = 1;
};
struct FlatSettings {
    std::vector<FlatLayer> layers;  // from the bottom of the world up
    std::string biome = "minecraft:plains";

    [[nodiscard]] static FlatSettings classic();
    // Reads the preset text; nullopt-like: false when a layer or a number in it makes no sense. A block that does not exist is kept (it generates as air).
    [[nodiscard]] static bool parse(std::string_view text, FlatSettings& out);
    [[nodiscard]] std::string toString() const;
    [[nodiscard]] int totalHeight() const;
};

}  // namespace falcon
