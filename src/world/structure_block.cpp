#include "falcon/world/structure_block.hpp"

#include <algorithm>
#include <cctype>
#include <vector>

namespace falcon {
namespace {

// Rotation.getSerializedName and Mirror.getSerializedName: the names the game's codecs write, in the order of the ints above.
constexpr std::string_view kRotationNames[] = {"none", "clockwise_90", "180", "counterclockwise_90"};
constexpr std::string_view kMirrorNames[] = {"none", "left_right", "front_back"};

std::string lowered(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// The index of a name in a table of names (either case), or `fallback` when none is it.
int indexOf(const std::string_view* names, std::size_t count, std::string_view name, int fallback) {
    const std::string wanted = lowered(name);
    for (std::size_t i = 0; i < count; ++i) {
        if (wanted == names[i]) return static_cast<int>(i);
    }
    return fallback;
}

}  // namespace

const char* structureModeName(StructureMode mode) {
    switch (mode) {
        case StructureMode::Save: return "save";
        case StructureMode::Load: return "load";
        case StructureMode::Corner: return "corner";
        case StructureMode::Data: return "data";
    }
    return "data";
}

StructureMode structureModeByName(std::string_view name) {
    const std::string wanted = lowered(name);
    if (wanted == "save") return StructureMode::Save;
    if (wanted == "load") return StructureMode::Load;
    if (wanted == "corner") return StructureMode::Corner;
    return StructureMode::Data;
}

NbtTag StructureBlockData::toNbt() const {
    NbtTag tag = NbtTag::compound();
    tag.put("name", NbtTag::ofString(name));
    tag.put("author", NbtTag::ofString(author));
    tag.put("metadata", NbtTag::ofString(metadata));
    tag.put("posX", NbtTag::ofInteger(NbtTag::Type::Int, offset[0]));
    tag.put("posY", NbtTag::ofInteger(NbtTag::Type::Int, offset[1]));
    tag.put("posZ", NbtTag::ofInteger(NbtTag::Type::Int, offset[2]));
    tag.put("sizeX", NbtTag::ofInteger(NbtTag::Type::Int, size[0]));
    tag.put("sizeY", NbtTag::ofInteger(NbtTag::Type::Int, size[1]));
    tag.put("sizeZ", NbtTag::ofInteger(NbtTag::Type::Int, size[2]));
    tag.put("rotation", NbtTag::ofString(std::string(kRotationNames[std::clamp(rotation, 0, 3)])));
    tag.put("mirror", NbtTag::ofString(std::string(kMirrorNames[std::clamp(mirror, 0, 2)])));
    tag.put("mode", NbtTag::ofString(structureModeName(mode)));
    tag.put("ignoreEntities", NbtTag::ofBool(ignoreEntities));
    tag.put("strict", NbtTag::ofBool(strict));
    tag.put("powered", NbtTag::ofBool(powered));
    tag.put("showair", NbtTag::ofBool(showAir));
    tag.put("showboundingbox", NbtTag::ofBool(showBoundingBox));
    NbtTag floatTag;
    floatTag.type = NbtTag::Type::Float;
    floatTag.real = integrity;
    tag.put("integrity", std::move(floatTag));
    tag.put("seed", NbtTag::ofInteger(NbtTag::Type::Long, seed));
    return tag;
}

StructureBlockData StructureBlockData::fromNbt(const NbtTag& tag) {
    StructureBlockData data;
    data.name = tag.getString("name", "");
    data.author = tag.getString("author", "");
    data.metadata = tag.getString("metadata", "");
    data.offset = {static_cast<int>(std::clamp<std::int64_t>(tag.getInt("posX", data.offset[0]), -kMaxOffset, kMaxOffset)),
                   static_cast<int>(std::clamp<std::int64_t>(tag.getInt("posY", data.offset[1]), -kMaxOffset, kMaxOffset)),
                   static_cast<int>(std::clamp<std::int64_t>(tag.getInt("posZ", data.offset[2]), -kMaxOffset, kMaxOffset))};
    data.size = {static_cast<int>(std::clamp<std::int64_t>(tag.getInt("sizeX", 0), 0, kMaxSize)),
                 static_cast<int>(std::clamp<std::int64_t>(tag.getInt("sizeY", 0), 0, kMaxSize)),
                 static_cast<int>(std::clamp<std::int64_t>(tag.getInt("sizeZ", 0), 0, kMaxSize))};
    // A rotation or mirror name that is none of the game's keeps the default (none), as an unreadable enum does in the game.
    if (const NbtTag* r = tag.get("rotation"); r != nullptr && r->type == NbtTag::Type::String) {
        data.rotation = indexOf(kRotationNames, 4, r->text, 0);
    }
    if (const NbtTag* m = tag.get("mirror"); m != nullptr && m->type == NbtTag::Type::String) {
        data.mirror = indexOf(kMirrorNames, 3, m->text, 0);
    }
    data.mode = structureModeByName(tag.getString("mode", "data"));
    data.ignoreEntities = tag.getBool("ignoreEntities", true);
    data.strict = tag.getBool("strict", false);
    data.powered = tag.getBool("powered", false);
    data.showAir = tag.getBool("showair", false);
    data.showBoundingBox = tag.getBool("showboundingbox", true);
    data.integrity = static_cast<float>(tag.getDouble("integrity", 1.0));
    data.seed = tag.getInt("seed", 0);
    return data;
}

const StructureBlockData* StructureBlocks::find(const Pos& pos) const {
    const auto it = entries_.find(pos);
    return it == entries_.end() ? nullptr : &it->second;
}

StructureBlockData* StructureBlocks::find(const Pos& pos) {
    const auto it = entries_.find(pos);
    return it == entries_.end() ? nullptr : &it->second;
}

void StructureBlocks::set(const Pos& pos, StructureBlockData data) { entries_[pos] = std::move(data); }

void StructureBlocks::eraseChunk(int chunkX, int chunkZ) {
    std::erase_if(entries_, [&](const auto& e) { return (e.first[0] >> 4) == chunkX && (e.first[2] >> 4) == chunkZ; });
}

NbtTag StructureBlocks::toNbt() const {
    std::vector<NbtTag> list;
    for (const auto& [pos, data] : entries_) {
        NbtTag tag = data.toNbt();
        tag.put("x", NbtTag::ofInteger(NbtTag::Type::Int, pos[0]));
        tag.put("y", NbtTag::ofInteger(NbtTag::Type::Int, pos[1]));
        tag.put("z", NbtTag::ofInteger(NbtTag::Type::Int, pos[2]));
        list.push_back(std::move(tag));
    }
    return NbtTag::ofList(std::move(list));
}

void StructureBlocks::fromNbt(const NbtTag& list) {
    entries_.clear();
    if (list.type != NbtTag::Type::List) return;
    for (const NbtTag& tag : list.items) {
        set({static_cast<int>(tag.getInt("x", 0)), static_cast<int>(tag.getInt("y", 0)), static_cast<int>(tag.getInt("z", 0))}, StructureBlockData::fromNbt(tag));
    }
}

}  // namespace falcon
