#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The file a structure name is kept in: <world>/generated/<namespace>/structure/<path>.nbt (StructureTemplateManager's generated folder, singular
// "structure" as the game writes it). "house" is "minecraft:house". Nullopt when the name has no path, or a character that a file name cannot hold.
[[nodiscard]] std::optional<std::filesystem::path> structureFilePath(const std::filesystem::path& worldDir, std::string_view name);

// StructureTemplate.fillFromWorld and StructureTemplate.save: the template of the box that starts at `origin` and is `size` blocks on each axis, as the
// game's NBT: DataVersion, size, the palette (each state as {id, properties}, the way 26.3 writes it), the blocks (pos relative to the corner, and the
// palette index), author and an empty entity list. Every block of the box is kept except those with the ignored ids (the game always leaves out
// structure voids). `blockEntityAt`, when set, gives the block entity's NBT of a block (without its position), which the block's entry keeps as "nbt"
// (StructureTemplate.fillFromWorld: a block entity's saveWithoutMetadata). The entities are not written yet.
[[nodiscard]] NbtTag structureTemplateNbt(const BlockRegistry& registry, const std::function<Block(int, int, int)>& blockAt, std::array<int, 3> origin,
                                          std::array<int, 3> size, const std::string& author, const std::vector<std::string>& ignoredIds,
                                          const std::function<std::optional<NbtTag>(int, int, int)>& blockEntityAt = {});

// Writes `tag` to `file` as a gzip'd NBT document (the game's file form), making the folders. False when the file cannot be written.
[[nodiscard]] bool writeStructureFile(const std::filesystem::path& file, const NbtTag& tag);

}  // namespace falcon
