#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// A world saved by Minecraft itself, read only: nothing here writes into its folder.

// The text form of a palette entry of a saved section: "minecraft:oak_stairs[facing=east,half=bottom]".
[[nodiscard]] std::string savedStateText(const NbtTag& entry);

// The region files (region/r.X.Z.mca) of one dimension. Safe to call from several threads at once.
class SavedRegions {
public:
    // The folder of a dimension's region files in this world (26.x: dimensions/minecraft/<name>/region; before: region, DIM-1, DIM1);
    // empty when the world has none. dimension: 0 Overworld, 1 Nether, 2 End.
    [[nodiscard]] static std::filesystem::path regionFolder(const std::filesystem::path& worldDir, int dimension);
    explicit SavedRegions(std::filesystem::path regionDir) : dir_(std::move(regionDir)) {}

    // The chunk's NBT as saved; nullopt when the file has no such chunk or it cannot be read.
    [[nodiscard]] std::optional<NbtTag> readChunk(int chunkX, int chunkZ) const;
    // The chunk as Falcon holds one, or null when the game never finished it (the generator makes it then). `biomeId` gives the
    // generator's id for a biome name, or is empty. Containers and signs go into Chunk::savedBlockEntities.
    [[nodiscard]] std::shared_ptr<Chunk> load(int chunkX, int chunkZ, const BlockRegistry& registry,
                                              const std::function<int(std::string_view)>& biomeId) const;

private:
    std::filesystem::path dir_;
};

// Where the player was when the game last saved, and what they carried.
struct SavedGamePlayer {
    double x = 0.0, y = 0.0, z = 0.0;
    float yaw = 0.0f, pitch = 0.0f;
    float health = 20.0f;
    int food = 20, level = 0, selectedSlot = 0, dimension = 0, gameType = -1;
    float progress = 0.0f;
    std::vector<std::pair<int, NbtTag>> items;  // (Falcon's inventory slot, the stack in the form stackFromNbt reads)
};
[[nodiscard]] std::optional<SavedGamePlayer> readSavedGamePlayer(const std::filesystem::path& worldDir);

// A saved item stack ({id, count, components}) in the form stackFromNbt reads.
[[nodiscard]] NbtTag savedItemStack(const NbtTag& item);

}  // namespace falcon
