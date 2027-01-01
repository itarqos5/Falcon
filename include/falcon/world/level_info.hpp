#pragma once

#include "falcon/world/terrain.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// What Play needs to know about a world folder, read from its level.dat.
struct LevelInfo {
    std::string folder;       // the folder's name inside saves/
    std::string name;         // the name the player gave it
    std::int64_t seed = 0;
    TerrainStyle style = TerrainStyle::Hills;
    std::string flatSettings;  // Superflat's preset text (FlatSettings); empty: the classic flat world
    std::string singleBiome;   // Single Biome's biome; empty: the world preset's own
    int gameType = 0;         // 0 survival, 1 creative, 2 adventure, 3 spectator
    bool hardcore = false;
    bool allowCommands = false;  // cheats: the game mode switcher and the commands need them (Create New World: "Allow Cheats")
    // Whether Falcon made this world (Create New World leaves its own note in level.dat). A world made by
    // Minecraft has real terrain in region files that Falcon cannot read: it can only show a generated stand-in.
    bool madeByFalcon = false;
    bool remote = false;  // not a world of this computer: the session plays on a server (nothing is generated or saved)
    // The world's game rules as level.dat keeps them (Data.GameRules, a compound of strings). A rule missing here has never
    // been changed since the world was made; the save file's own rules (from /gamerule) are applied over these.
    std::map<std::string, std::string> gameRules;
    // The data packs the world has on (Data.DataPacks.Enabled, the game's own tag): "vanilla" first, then the packs by the
    // id they are known by ("file/MyPack.zip"). Empty for a world made before it had any.
    std::vector<std::string> dataPacks;
    std::vector<std::string> disabledDataPacks;  // (Data.DataPacks.Disabled: turned off, so not taken up again)
};

// Reads <worldDir>/level.dat; nullopt if it is missing or damaged.
[[nodiscard]] std::optional<LevelInfo> readLevelInfo(const std::filesystem::path& worldDir);

}  // namespace falcon
