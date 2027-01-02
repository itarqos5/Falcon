#pragma once

#include "falcon/assets/nbt.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace falcon {

// StructureMode: what a structure block does. DATA (the default for a file that names no mode) only keeps its settings; SAVE writes the area it
// marks into a structure file; LOAD places the file's structure at its offset; CORNER marks one corner of a SAVE area (the two corners of the same
// name give the box, see StructureBlockEntity.getEnclosingBoundingBox).
enum class StructureMode { Save, Load, Corner, Data };

// The mode's name in the file ("save", "load", "corner", "data"): the game's Codec names. Any other name reads as DATA.
[[nodiscard]] const char* structureModeName(StructureMode mode);
[[nodiscard]] StructureMode structureModeByName(std::string_view name);

// The structure block's settings (StructureBlockEntity, with the keys of its saveAdditional). Rotation and mirror are the ints placeTemplate takes:
// rotation 0 none, 1 a quarter turn clockwise, 2 half a turn, 3 a quarter turn counterclockwise (Rotation's ordinals); mirror 0 none, 1 left and right
// (Mirror.LEFT_RIGHT), 2 front and back (Mirror.FRONT_BACK). The offset is kept within 48 blocks each way and the size within 48 on each axis, as the
// game clamps them on load.
struct StructureBlockData {
    static constexpr int kMaxOffset = 48;  // StructureBlockEntity.MAX_OFFSET_PER_AXIS
    static constexpr int kMaxSize = 48;    // StructureBlockEntity.MAX_SIZE_PER_AXIS

    std::string name;       // the structure's name ("minecraft:house", or "house" for the game's own namespace); empty for none
    std::string author;
    std::string metadata;
    std::array<int, 3> offset{0, 1, 0};  // posX, posY, posZ: where the structure's corner is, from the block
    std::array<int, 3> size{0, 0, 0};    // sizeX, sizeY, sizeZ
    int rotation = 0;
    int mirror = 0;
    StructureMode mode = StructureMode::Data;
    bool ignoreEntities = true;
    bool strict = false;
    bool powered = false;           // what the block saw of redstone last (a rising edge runs it)
    bool showAir = false;
    bool showBoundingBox = true;
    float integrity = 1.0f;         // below 1, a share of the blocks is left out, chosen by the seed
    std::int64_t seed = 0;          // 0 means a random one (StructureBlockEntity.createRandom)

    // The compound the game saves: name, author, metadata, posX..posZ, sizeX..sizeZ, rotation, mirror, mode, ignoreEntities, strict, powered,
    // showair, showboundingbox, integrity and seed.
    [[nodiscard]] NbtTag toNbt() const;
    // Reads a compound written by toNbt (or the game's): a missing key keeps the game's default, and the offset and size are clamped.
    [[nodiscard]] static StructureBlockData fromNbt(const NbtTag& tag);
    bool operator==(const StructureBlockData&) const = default;
};

// Every structure block of one dimension, by position (what the game keeps as its block entities). Set replaces the entry.
class StructureBlocks {
public:
    using Pos = std::array<int, 3>;
    [[nodiscard]] const StructureBlockData* find(const Pos& pos) const;
    [[nodiscard]] StructureBlockData* find(const Pos& pos);
    void set(const Pos& pos, StructureBlockData data);
    void erase(const Pos& pos) { entries_.erase(pos); }
    void eraseChunk(int chunkX, int chunkZ);
    void clear() { entries_.clear(); }
    [[nodiscard]] const std::map<Pos, StructureBlockData>& all() const { return entries_; }
    // A list of the compounds above, each with x, y and z. fromNbt replaces everything.
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& list);

private:
    std::map<Pos, StructureBlockData> entries_;
};

}  // namespace falcon
