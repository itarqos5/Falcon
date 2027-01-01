#pragma once

#include "falcon/assets/nbt.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace falcon {

// The Game Mode button's values, in its order. Hardcore is a game mode of its own in the Create
// New World screen; it is saved as Survival + hardcore + Hard difficulty.
enum class NewWorldMode { Survival, Hardcore, Creative };
enum class NewWorldDifficulty { Peaceful, Easy, Normal, Hard };
// The World Type button's values (the game's world presets), in its order.
enum class NewWorldType { Default, Superflat, LargeBiomes, Amplified, SingleBiome, Debug };

// Everything the Create New World screen lets the player choose.
struct NewWorldSettings {
    std::string name;      // as typed (not trimmed)
    std::string seedText;  // as typed; blank = a random seed
    NewWorldMode mode = NewWorldMode::Survival;
    NewWorldDifficulty difficulty = NewWorldDifficulty::Normal;
    std::optional<bool> allowCommands;  // unset: on only in Creative, until the player touches the button
    bool generateStructures = true;
    bool bonusChest = false;
    NewWorldType type = NewWorldType::Default;
    std::string flatSettings;  // Superflat's preset text (FlatSettings); empty: the classic flat world
    std::string singleBiome;   // Single Biome's biome; empty: the world preset's own
    // The game rules changed in the More tab. The rest of the rules keep their defaults; level.dat is written with all of them.
    std::map<std::string, std::string> gameRules;
    // The data packs chosen in the More tab, by their id ("file/MyPack.zip"); the world starts with the game's own data.
    std::vector<std::string> dataPacks;

    // The values the game really uses (WorldCreationUiState): Hardcore forces Hard difficulty, no
    // cheats and no bonus chest.
    [[nodiscard]] bool hardcore() const { return mode == NewWorldMode::Hardcore; }
    [[nodiscard]] NewWorldDifficulty effectiveDifficulty() const {
        return hardcore() ? NewWorldDifficulty::Hard : difficulty;
    }
    [[nodiscard]] bool effectiveAllowCommands() const {
        return hardcore() ? false : allowCommands.value_or(mode == NewWorldMode::Creative);
    }
    [[nodiscard]] bool effectiveBonusChest() const { return hardcore() ? false : bonusChest; }
};

// The folder a new world called `worldName` would be saved in: the trimmed name (or `defaultName`
// when that is empty) made safe for the file system, with " (1)", " (2)", ... added until no folder in
// `savesDir` has that name (FileUtil.findAvailableName). Only looks; creates nothing.
[[nodiscard]] std::string findAvailableWorldFolder(const std::filesystem::path& savesDir, const std::string& worldName,
                                                   const std::string& defaultName);

// What the Seed box means: blank gives a random seed, a number is that number, anything else is the
// Java hash of the text (WorldOptions.parseSeed).
[[nodiscard]] std::int64_t parseWorldSeed(const std::string& text, std::mt19937_64& rng);

// The settings a world was made with, read back from its level.dat for Re-Create; nullopt when it cannot be read.
[[nodiscard]] std::optional<NewWorldSettings> readNewWorldSettings(const std::filesystem::path& worldDir);

// The contents of level.dat for a world that was just created (a root compound holding `Data`).
[[nodiscard]] NbtTag buildLevelDat(const NewWorldSettings& settings, std::int64_t seed, std::int64_t nowMillis);

// Creates <savesDir>/<folder> with a level.dat and a session.lock, so the world shows up in the
// Singleplayer list. level.dat is written first and session.lock last: the list ignores a folder
// without a lock, so it never shows a half-written world.
//
// This is only the world's description (name, game mode, difficulty, cheats, seed, version). There is no
// world generation or save data in it yet, and it is not a complete save as the game itself writes
// one. Returns false and sets `error` if the folder cannot be created or written; a folder it created is
// removed again in that case.
[[nodiscard]] bool createWorldFolder(const std::filesystem::path& savesDir, const std::string& folder,
                                     const NewWorldSettings& settings, std::int64_t seed, std::int64_t nowMillis,
                                     std::string& error);

// Renames a world the way Edit World does (LevelStorageAccess.renameLevel): when the new name makes a different folder
// the folder is renamed too (a folder that name already has is refused, `error` says why), and the name as typed is
// written into level.dat. `newFolder` is the folder the world is in afterwards (the old one when it did not move).
[[nodiscard]] bool renameWorld(const std::filesystem::path& savesDir, const std::string& folder, const std::string& newName,
                               std::string& newFolder, std::string& error);

}  // namespace falcon
