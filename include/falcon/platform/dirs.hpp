#pragma once

#include <filesystem>
#include <optional>

namespace falcon {

// The folders Falcon looks in, by the rules of the system it runs on.
//
//   Windows   game folder  %APPDATA%\.minecraft              Falcon's own  %LOCALAPPDATA%\Falcon (%APPDATA%\Falcon on XP)
//   Linux     game folder  ~/.minecraft                      Falcon's own  $XDG_DATA_HOME/Falcon (~/.local/share/Falcon)
//
// Both are empty when the system gives no place for them (no home folder, no environment).

// The folder of the Minecraft Java Edition game (".minecraft").
[[nodiscard]] std::optional<std::filesystem::path> minecraftDir();

// Falcon's own folder for what it keeps: the launcher's downloads, resource packs, the chat keys.
[[nodiscard]] std::optional<std::filesystem::path> falconDataDir();

// Where the files a player may want to get at are kept (mods, the downloaded game files): FALCON_SHARED_DIR when set (Android, a folder in shared
// storage), else falconDataDir(). Sign-ins and other secrets never go here.
[[nodiscard]] std::optional<std::filesystem::path> falconSharedDir();

}  // namespace falcon
