#include "falcon/world/vanilla_world.hpp"

#include "falcon/util/text_util.hpp"

#include <stb_image.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

namespace falcon {
namespace {

namespace fs = std::filesystem;

std::uint32_t bigEndian(const unsigned char* p, int bytes) {
    std::uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value = (value << 8) | p[i];
    return value;
}

std::optional<NbtTag> readNbtFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parseNbt(bytes);
}

// Values of `bits` bits packed into longs, none split across two (SimpleBitStorage).
int packed(const std::vector<std::int64_t>& data, int bits, int index) {
    const int perLong = 64 / bits;
    const std::size_t word = static_cast<std::size_t>(index / perLong);
    if (word >= data.size()) return 0;
    return static_cast<int>((static_cast<std::uint64_t>(data[word]) >> ((index % perLong) * bits)) & ((1ull << bits) - 1));
}

int bitsFor(std::size_t values) {
    int bits = 1;
    while ((std::size_t{1} << bits) < values) ++bits;
    return bits;
}

}  // namespace

std::string savedStateText(const NbtTag& entry) {
    if (entry.type == NbtTag::Type::String) return entry.text;  // (26.x writes a state with no properties as a plain string)
    // 26.3 writes {id, properties}; the older form was {Name, Properties}.
    std::string out = entry.getString("id");
    if (out.empty()) out = entry.getString("Name");
    if (out.empty()) {
        for (const auto& [k, v] : entry.fields) {
            if (v.type == NbtTag::Type::String && !v.text.empty()) {
                out = v.text;
                break;
            }
        }
    }
    const NbtTag* props = entry.get("properties");
    if (props == nullptr) props = entry.get("Properties");
    if (props != nullptr && !props->fields.empty()) {
        out += '[';
        bool first = true;
        for (const auto& [k, v] : props->fields) {
            if (!first) out += ',';
            first = false;
            out += k + "=" + v.text;
        }
        out += ']';
    }
    return out;
}

fs::path SavedRegions::regionFolder(const fs::path& worldDir, int dimension) {
    static const char* const kNames[] = {"overworld", "the_nether", "the_end"};
    static const char* const kOld[] = {"", "DIM-1", "DIM1"};
    if (dimension < 0 || dimension > 2) return {};
    std::error_code ec;
    for (const fs::path& dir : {worldDir / "dimensions" / "minecraft" / kNames[dimension] / "region",
                                dimension == 0 ? worldDir / "region" : worldDir / kOld[dimension] / "region"}) {
        if (fs::is_directory(dir, ec)) return dir;
    }
    return {};
}

namespace {

// The stream lz4-java's LZ4BlockOutputStream writes (region-file-compression=lz4): blocks of "LZ4Block", a byte saying whether the
// block is stored or packed, its two lengths and a checksum (not checked here), ending with an empty one. Null when it is not that.
std::optional<std::vector<unsigned char>> unpackLz4Blocks(const std::vector<unsigned char>& in) {
    constexpr std::size_t kHeader = 21, kMost = 64 * 1024 * 1024;
    const auto little = [&](std::size_t at) {
        return static_cast<std::size_t>(in[at]) | static_cast<std::size_t>(in[at + 1]) << 8 | static_cast<std::size_t>(in[at + 2]) << 16 | static_cast<std::size_t>(in[at + 3]) << 24;
    };
    std::vector<unsigned char> out;
    for (std::size_t p = 0; p + kHeader <= in.size();) {
        if (std::memcmp(in.data() + p, "LZ4Block", 8) != 0) return std::nullopt;
        const unsigned method = in[p + 8] & 0xF0;
        const std::size_t packed = little(p + 9), size = little(p + 13);
        p += kHeader;
        if (size == 0) return out;
        if (packed > in.size() - p || size > kMost - out.size()) return std::nullopt;
        const std::size_t end = p + packed, start = out.size();
        if (method == 0x10) {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(p), in.begin() + static_cast<std::ptrdiff_t>(end));
            p = end;
        } else if (method == 0x20) {
            // One LZ4 block: runs of literals, each but the last followed by a copy of what was written a little while ago.
            const auto length = [&](std::size_t first) -> std::optional<std::size_t> {
                std::size_t total = first;
                if (first == 15) {
                    unsigned char more = 255;
                    while (more == 255) {
                        if (p >= end) return std::nullopt;
                        more = in[p++];
                        total += more;
                    }
                }
                return total;
            };
            while (p < end) {
                const unsigned token = in[p++];
                const auto literals = length(token >> 4);
                if (!literals || *literals > end - p) return std::nullopt;
                out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(p), in.begin() + static_cast<std::ptrdiff_t>(p + *literals));
                p += *literals;
                if (p >= end) break;
                if (end - p < 2) return std::nullopt;
                const std::size_t back = static_cast<std::size_t>(in[p]) | static_cast<std::size_t>(in[p + 1]) << 8;
                p += 2;
                const auto copied = length(token & 15);
                if (!copied || back == 0 || back > out.size() - start || *copied + 4 > size) return std::nullopt;
                for (std::size_t i = 0; i < *copied + 4; ++i) out.push_back(out[out.size() - back]);
                if (out.size() - start > size) return std::nullopt;
            }
        } else {
            return std::nullopt;
        }
        if (out.size() - start != size) return std::nullopt;
    }
    return std::nullopt;  // (cut off before the empty block)
}

// One chunk's NBT out of the region files of a folder (region or entities).
std::optional<NbtTag> readRegion(const fs::path& dir, int chunkX, int chunkZ) {
    const fs::path file = dir / ("r." + std::to_string(chunkX >> 5) + "." + std::to_string(chunkZ >> 5) + ".mca");
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    // The header: a table of where each of the 32 x 32 chunks is (sector offset and count).
    unsigned char word[5];
    in.seekg(((chunkX & 31) + (chunkZ & 31) * 32) * 4);
    if (!in.read(reinterpret_cast<char*>(word), 4)) return std::nullopt;
    const std::uint32_t entry = bigEndian(word, 4);
    if (entry == 0) return std::nullopt;
    in.seekg(static_cast<std::streamoff>(entry >> 8) * 4096);
    if (!in.read(reinterpret_cast<char*>(word), 5)) return std::nullopt;
    const std::uint32_t length = bigEndian(word, 4);
    const unsigned compression = word[4] & 0x7F;
    // (RegionFile: a chunk too big for its sectors is in a file of its own, and the top bit of the method says so)
    std::vector<unsigned char> data;
    if ((word[4] & 0x80) != 0) {
        std::ifstream outside(dir / ("c." + std::to_string(chunkX) + "." + std::to_string(chunkZ) + ".mcc"), std::ios::binary);
        if (!outside) return std::nullopt;
        data.assign(std::istreambuf_iterator<char>(outside), std::istreambuf_iterator<char>());
    } else {
        if (length < 1 || length > (entry & 255) * 4096) return std::nullopt;
        data.resize(length - 1);
        if (!in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()))) return std::nullopt;
    }
    if (compression == 4) {
        const std::optional<std::vector<unsigned char>> raw = unpackLz4Blocks(data);
        if (!raw) return std::nullopt;
        return parseNbt(*raw);
    }
    if (compression == 3) return parseNbt(data);  // uncompressed
    if (compression == 1) return parseNbt(data);  // gzip: parseNbt unpacks it
    if (compression != 2) return std::nullopt;
    int size = 0;
    char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), &size);
    if (inflated == nullptr) return std::nullopt;
    const std::vector<unsigned char> raw(reinterpret_cast<unsigned char*>(inflated), reinterpret_cast<unsigned char*>(inflated) + size);
    std::free(inflated);
    return parseNbt(raw);
}

// An entity of entities/r.X.Z.mca as a mob waiting for its chunk; its passengers come after it.
void addSavedEntity(const NbtTag& entity, std::vector<PendingMob>& out) {
    const NbtTag* at = entity.get("Pos");
    std::string id = entity.getString("id");
    if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
    if (id.empty() || at == nullptr || at->items.size() != 3) return;
    PendingMob pending;
    pending.id = id;
    pending.x = at->items[0].real;
    pending.y = at->items[1].real;
    pending.z = at->items[2].real;
    if (const NbtTag* turn = entity.get("Rotation"); turn != nullptr && !turn->items.empty()) pending.yaw = static_cast<float>(turn->items[0].real);
    pending.persistent = entity.getBool("PersistenceRequired", false);
    pending.saved = std::make_shared<const NbtTag>(entity);
    out.push_back(std::move(pending));
    if (const NbtTag* riders = entity.get("Passengers")) {
        for (const NbtTag& rider : riders->items) addSavedEntity(rider, out);
    }
}

}  // namespace

std::optional<NbtTag> SavedRegions::readChunk(int chunkX, int chunkZ) const {
    return readRegion(dir_, chunkX, chunkZ);
}

std::shared_ptr<Chunk> SavedRegions::load(int chunkX, int chunkZ, const BlockRegistry& registry,
                                          const std::function<int(std::string_view)>& biomeId) const {
    const std::optional<NbtTag> root = readChunk(chunkX, chunkZ);
    if (!root) return nullptr;
    const std::string status = root->getString("Status");
    const NbtTag* sections = root->get("sections");
    if (sections == nullptr || (status != "minecraft:full" && status != "full")) return nullptr;

    auto chunk = std::make_shared<Chunk>();
    auto biomes = std::make_shared<BiomeGrid>();
    bool anyBiome = false;
    for (const NbtTag& section : sections->items) {
        const int sy = static_cast<int>(section.getInt("Y")) - kMinY / 16;
        if (sy < 0 || sy >= kSectionCount) continue;

        if (const NbtTag* states = section.get("block_states")) {
            const NbtTag* palette = states->get("palette");
            if (palette != nullptr && !palette->items.empty()) {
                std::vector<Block> ids;
                ids.reserve(palette->items.size());
                for (const NbtTag& entry : palette->items) ids.push_back(registry.parse(savedStateText(entry)).value_or(Block::Air));
                const NbtTag* data = states->get("data");
                if (ids.size() == 1 || data == nullptr || data->numbers.empty()) {
                    if (!registry.isAir(ids[0])) chunk->sections[static_cast<std::size_t>(sy)] = uniformSection(ids[0]);
                } else {
                    const int bits = std::max(4, bitsFor(ids.size()));
                    SectionBuilder builder;
                    for (int i = 0; i < 4096; ++i) {  // (y, then z, then x)
                        const int value = packed(data->numbers, bits, i);
                        const Block block = value < static_cast<int>(ids.size()) ? ids[static_cast<std::size_t>(value)] : Block::Air;
                        if (block != Block::Air) builder.set(i & 15, i >> 8, (i >> 4) & 15, block);
                    }
                    chunk->sections[static_cast<std::size_t>(sy)] = builder.build();
                }
            }
        }

        const NbtTag* cells = section.get("biomes");
        const NbtTag* palette = cells != nullptr ? cells->get("palette") : nullptr;
        if (biomeId && palette != nullptr && !palette->items.empty()) {
            std::vector<int> ids;
            for (const NbtTag& entry : palette->items) ids.push_back(biomeId(entry.text));
            const NbtTag* data = cells->get("data");
            const int bits = bitsFor(ids.size());
            for (int i = 0; i < 64; ++i) {  // 4 x 4 x 4: y, then z, then x
                const int value = ids.size() == 1 || data == nullptr ? 0 : packed(data->numbers, bits, i);
                const int id = value < static_cast<int>(ids.size()) ? ids[static_cast<std::size_t>(value)] : 0;
                const int qx = i & 3, qz = (i >> 2) & 3, qy = sy * 4 + (i >> 4);
                if (qy < BiomeGrid::kQuartsY) biomes->ids[static_cast<std::size_t>((qz * 4 + qx) * BiomeGrid::kQuartsY + qy)] = static_cast<std::uint8_t>(std::max(0, id));
                anyBiome = true;
            }
        }
    }
    if (anyBiome) chunk->biomes = std::move(biomes);
    if (const NbtTag* entities = root->get("block_entities"); entities != nullptr && !entities->items.empty()) {
        chunk->savedBlockEntities = std::make_shared<const std::vector<NbtTag>>(entities->items);
    }
    chunk->fromSave = true;
    if (const std::optional<NbtTag> living = readRegion(dir_.parent_path() / "entities", chunkX, chunkZ)) {
        if (const NbtTag* list = living->get("Entities")) {
            for (const NbtTag& entity : list->items) addSavedEntity(entity, chunk->pendingMobs);
        }
    }
    return chunk;
}

NbtTag savedItemStack(const NbtTag& item) {
    NbtTag out = NbtTag::compound();
    out.put("id", NbtTag::ofString(item.getString("id")));
    out.put("count", NbtTag::ofInteger(NbtTag::Type::Int, item.getInt("count", 1)));
    const NbtTag* components = item.get("components");
    if (components == nullptr) return out;
    if (const NbtTag* damage = components->get("minecraft:damage")) out.put("damage", *damage);
    if (const NbtTag* cost = components->get("minecraft:repair_cost")) out.put("repairCost", *cost);
    if (const NbtTag* name = components->get("minecraft:custom_name")) {
        out.put("name", NbtTag::ofString(name->type == NbtTag::Type::String ? name->text : name->getString("text")));
    }
    for (const char* key : {"minecraft:enchantments", "minecraft:stored_enchantments"}) {
        if (const NbtTag* enchantments = components->get(key)) {
            const NbtTag* levels = enchantments->get("levels");  // (before 1.21.5 they were one level down)
            out.put("enchantments", levels != nullptr ? *levels : *enchantments);
        }
    }
    if (const NbtTag* potion = components->get("minecraft:potion_contents")) {
        const std::string id = potion->type == NbtTag::Type::String ? potion->text : potion->getString("potion");
        if (!id.empty()) out.put("potion", NbtTag::ofString(id));
    }
    if (const NbtTag* map = components->get("minecraft:map_id")) out.put("mapId", *map);
    if (const NbtTag* contents = components->get("minecraft:container")) {  // a shulker box: [{slot, item}]
        std::vector<NbtTag> held;
        for (const NbtTag& entry : contents->items) {
            const std::size_t slot = static_cast<std::size_t>(std::clamp<std::int64_t>(entry.getInt("slot"), 0, 255));
            while (held.size() <= slot) held.push_back(NbtTag::compound());
            if (const NbtTag* inner = entry.get("item")) held[slot] = savedItemStack(*inner);
        }
        out.put("contents", NbtTag::ofList(std::move(held)));
    }
    return out;
}

std::optional<SavedGamePlayer> readSavedGamePlayer(const fs::path& worldDir) {
    const std::optional<NbtTag> level = readNbtFile(worldDir / "level.dat");
    const NbtTag* data = level ? level->get("Data") : nullptr;
    if (data == nullptr) return std::nullopt;

    // Before 26.x the player is in level.dat; after, level.dat names them and their file is players/data/<uuid>.dat.
    std::optional<NbtTag> file;
    const NbtTag* player = data->get("Player");
    if (const NbtTag* uuid = data->get("singleplayer_uuid"); uuid != nullptr && uuid->numbers.size() == 4) {
        char hex[33];
        std::snprintf(hex, sizeof hex, "%08x%08x%08x%08x", static_cast<unsigned>(uuid->numbers[0]), static_cast<unsigned>(uuid->numbers[1]),
                      static_cast<unsigned>(uuid->numbers[2]), static_cast<unsigned>(uuid->numbers[3]));
        const std::string h = hex;
        const std::string name = h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20) + ".dat";
        for (const fs::path& path : {worldDir / "players" / "data" / name, worldDir / "playerdata" / name}) {
            if ((file = readNbtFile(path))) {
                player = &*file;
                break;
            }
        }
    }
    const NbtTag* pos = player != nullptr ? player->get("Pos") : nullptr;
    if (pos == nullptr || pos->items.size() != 3) return std::nullopt;

    SavedGamePlayer out;
    out.x = pos->items[0].real;
    out.y = pos->items[1].real;
    out.z = pos->items[2].real;
    if (const NbtTag* rotation = player->get("Rotation"); rotation != nullptr && rotation->items.size() == 2) {
        out.yaw = static_cast<float>(rotation->items[0].real);
        out.pitch = static_cast<float>(rotation->items[1].real);
    }
    out.health = static_cast<float>(player->getDouble("Health", 20.0));
    out.food = static_cast<int>(player->getInt("foodLevel", 20));
    out.level = static_cast<int>(player->getInt("XpLevel"));
    out.progress = static_cast<float>(player->getDouble("XpP"));
    out.selectedSlot = static_cast<int>(player->getInt("SelectedItemSlot"));
    out.gameType = static_cast<int>(player->getInt("playerGameType", -1));
    const std::string dimension = player->getString("Dimension", "minecraft:overworld");
    out.dimension = dimension == "minecraft:the_nether" ? 1 : dimension == "minecraft:the_end" ? 2 : 0;
    if (const NbtTag* inventory = player->get("Inventory")) {
        for (const NbtTag& item : inventory->items) {
            const int slot = static_cast<int>(item.getInt("Slot"));
            if (slot >= 0 && slot < 36) out.items.emplace_back(slot, savedItemStack(item));
        }
    }
    if (const NbtTag* equipment = player->get("equipment")) {  // Inventory::kFeet .. kOffhand
        static const char* const kSlots[] = {"feet", "legs", "chest", "head", "offhand"};
        for (int i = 0; i < 5; ++i) {
            if (const NbtTag* item = equipment->get(kSlots[i])) out.items.emplace_back(36 + i, savedItemStack(*item));
        }
    }
    return out;
}

}  // namespace falcon
