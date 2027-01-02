#include "falcon/world/world_save.hpp"

#include "falcon/world/dye.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/books.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/maps.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/potions.hpp"

#include <nlohmann/json.hpp>
#include <stb_image.h>  // (only the declarations: stbi_zlib_decode_malloc)

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

// stb_image_write.h compiles its zlib compressor into image.cpp with external linkage; it is declared here to be used.
extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace falcon {

namespace {

// Every file this makes starts with a magic, so a save from before them (a gzip-wrapped NBT document) is told apart and can be ported.
constexpr std::array<unsigned char, 8> kSaveMagic{'F', 'A', 'L', 'C', 'O', 'N', 'S', '2'};
constexpr std::array<unsigned char, 8> kRegionMagic{'F', 'A', 'L', 'C', 'E', 'D', 'T', '2'};
constexpr int kRegionShift = 5;  // a region file holds the edits of 32 x 32 chunks (the chunks that share their top bits in x and z)

// The file the player and the world are in: a magic, the size the contents had before compression, a byte saying whether they were compressed, and them.
// zlib shrinks an edit set several times over; when it cannot be used the contents are written as they are, marked so they are read back as they are.
std::vector<unsigned char> wrap(const std::array<unsigned char, 8>& magic, const std::vector<unsigned char>& raw) {
    std::vector<unsigned char> out(magic.begin(), magic.end());
    out.push_back(static_cast<unsigned char>(raw.size() & 0xFF));
    out.push_back(static_cast<unsigned char>((raw.size() >> 8) & 0xFF));
    out.push_back(static_cast<unsigned char>((raw.size() >> 16) & 0xFF));
    out.push_back(static_cast<unsigned char>((raw.size() >> 24) & 0xFF));
    int length = 0;
    unsigned char* deflated = stbi_zlib_compress(const_cast<unsigned char*>(raw.data()), static_cast<int>(raw.size()), &length, 6);
    out.push_back(deflated != nullptr ? 1 : 0);
    if (deflated != nullptr) {
        out.insert(out.end(), deflated, deflated + length);
        std::free(deflated);  // (STBIW_FREE is free)
    } else {
        out.insert(out.end(), raw.begin(), raw.end());
    }
    return out;
}

bool unwrap(const std::vector<unsigned char>& bytes, const std::array<unsigned char, 8>& magic, std::vector<unsigned char>& raw) {
    if (bytes.size() < 13 || !std::equal(magic.begin(), magic.end(), bytes.begin())) return false;
    const std::uint32_t size = static_cast<std::uint32_t>(bytes[8]) | (static_cast<std::uint32_t>(bytes[9]) << 8) | (static_cast<std::uint32_t>(bytes[10]) << 16) |
                               (static_cast<std::uint32_t>(bytes[11]) << 24);
    if (bytes[12] == 1) {
        int length = 0;
        char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(bytes.data() + 13), static_cast<int>(bytes.size() - 13), &length);
        if (inflated == nullptr) return false;
        raw.assign(reinterpret_cast<unsigned char*>(inflated), reinterpret_cast<unsigned char*>(inflated) + length);
        std::free(inflated);
    } else if (bytes[12] == 0) {
        raw.assign(bytes.begin() + 13, bytes.end());
    } else {
        return false;
    }
    return raw.size() == size;
}

void putVarint(std::vector<unsigned char>& out, std::uint32_t value) {
    while (value >= 0x80) {
        out.push_back(static_cast<unsigned char>((value & 0x7F) | 0x80));
        value >>= 7;
    }
    out.push_back(static_cast<unsigned char>(value));
}

// Negative numbers in the space of the positive ones, so a chunk or a position of either sign takes a byte or two.
std::uint32_t zigzag(int value) { return (static_cast<std::uint32_t>(value) << 1) ^ static_cast<std::uint32_t>(value >> 31); }
int unzigzag(std::uint32_t value) { return static_cast<int>((value >> 1) ^ (0u - (value & 1u))); }

// Reads the varints of a region file; `ok` turns false at the first one the file does not hold (it is damaged or made by something else).
struct Cursor {
    const std::vector<unsigned char>& data;
    std::size_t at = 0;
    bool ok = true;

    std::uint32_t varint() {
        std::uint32_t value = 0;
        for (int shift = 0; shift <= 28; shift += 7) {
            if (at >= data.size()) {
                ok = false;
                return 0;
            }
            const unsigned char byte = data[at++];
            value |= static_cast<std::uint32_t>(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0) return value;
        }
        ok = false;
        return 0;
    }
    std::string text() {
        const std::uint32_t length = varint();
        if (!ok || length > data.size() - at) {
            ok = false;
            return {};
        }
        std::string value(reinterpret_cast<const char*>(data.data()) + at, length);
        at += length;
        return value;
    }
};

using ChunkEdits = std::vector<std::pair<std::uint32_t, std::uint16_t>>;  // (local position, block state), in position order

struct RegionSnapshot {
    int x = 0;
    int z = 0;
    std::vector<std::pair<ChunkPos, ChunkEdits>> chunks;  // in x then z order
};

// The region's contents: a palette of the block names its edits use (the same names the version 1 save wrote, so a block this game no longer knows is
// skipped on load instead of becoming some other block), then per chunk its coordinates and the edits, each position a difference from the one before
// and each state its palette index. Both are varints: an edit takes two or three bytes instead of the eight of the old NBT int array.
std::vector<unsigned char> encodeRegion(const RegionSnapshot& region, const BlockRegistry& registry) {
    std::unordered_map<std::uint16_t, std::uint32_t> paletteIndex;
    std::vector<std::string> palette;
    std::vector<std::vector<std::uint32_t>> packed;
    packed.reserve(region.chunks.size());
    for (const auto& [pos, edits] : region.chunks) {
        std::vector<std::uint32_t> entry;
        entry.reserve(edits.size() * 2);
        std::uint32_t previous = 0;
        for (const auto& [key, state] : edits) {
            auto it = paletteIndex.find(state);
            if (it == paletteIndex.end()) {
                it = paletteIndex.emplace(state, static_cast<std::uint32_t>(palette.size())).first;
                palette.push_back(registry.describe(static_cast<Block>(state)));
            }
            entry.push_back(key - previous);
            entry.push_back(it->second);
            previous = key;
        }
        packed.push_back(std::move(entry));
    }
    std::vector<unsigned char> raw;
    putVarint(raw, static_cast<std::uint32_t>(region.chunks.size()));
    putVarint(raw, static_cast<std::uint32_t>(palette.size()));
    for (const std::string& name : palette) {
        putVarint(raw, static_cast<std::uint32_t>(name.size()));
        raw.insert(raw.end(), name.begin(), name.end());
    }
    for (std::size_t i = 0; i < region.chunks.size(); ++i) {
        putVarint(raw, zigzag(region.chunks[i].first.x));
        putVarint(raw, zigzag(region.chunks[i].first.z));
        putVarint(raw, static_cast<std::uint32_t>(packed[i].size() / 2));
        for (const std::uint32_t value : packed[i]) putVarint(raw, value);
    }
    return raw;
}

std::filesystem::path regionFile(const std::filesystem::path& directory, int x, int z) {
    return directory / ("r." + std::to_string(x) + "." + std::to_string(z) + ".falcedit");
}

bool readFile(const std::filesystem::path& file, std::vector<unsigned char>& bytes) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// Writes the file beside its place and moves it there, so a crash leaves the one that was there, whole.
std::string writeFileAtomically(const std::filesystem::path& file, const std::vector<unsigned char>& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path temp = file.parent_path() / (file.filename().string() + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return "cannot write " + temp.string();
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) return "cannot write " + temp.string();
    }
    std::filesystem::rename(temp, file, ec);
    if (ec) return "cannot replace " + file.string() + ": " + ec.message();
    return {};
}

NbtTag real(NbtTag::Type type, double value) {
    NbtTag t;
    t.type = type;
    t.real = value;
    return t;
}
NbtTag dbl(double v) { return real(NbtTag::Type::Double, v); }
NbtTag flt(double v) { return real(NbtTag::Type::Float, v); }
NbtTag integer(std::int64_t v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }

// A fixed run of floats (a model part's pivot, rotation, size and the rest), as a list of Float tags, and back.
template <std::size_t N>
NbtTag floatList(const std::array<float, N>& values) {
    std::vector<NbtTag> items;
    items.reserve(N);
    for (const float v : values) items.push_back(flt(static_cast<double>(v)));
    return NbtTag::ofList(std::move(items));
}
template <std::size_t N>
void readFloatList(const NbtTag* tag, std::array<float, N>& out) {
    if (tag == nullptr || tag->type != NbtTag::Type::List) return;
    const std::size_t count = std::min(N, tag->items.size());
    for (std::size_t i = 0; i < count; ++i) {
        const NbtTag& item = tag->items[i];
        out[i] = item.isInteger() ? static_cast<float>(item.integer) : static_cast<float>(item.real);
    }
}

std::uint32_t pack(int x, int y, int z) {
    return static_cast<std::uint32_t>(x & 15) | (static_cast<std::uint32_t>(z & 15) << 4) | (static_cast<std::uint32_t>(y - kMinY) << 8);
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Block edits

void WorldEdits::set(int x, int y, int z, Block block) {
    if (y < kMinY || y >= kMaxY) return;
    std::lock_guard<std::mutex> lock(mutex_);
    const ChunkPos pos{chunkOf(x), chunkOf(z)};
    chunks_[pos][pack(x, y, z)] = static_cast<std::uint16_t>(block);
    dirty_.insert(pos);
    changed_ = true;
}

Block WorldEdits::get(int x, int y, int z, Block fallback) const {
    if (y < kMinY || y >= kMaxY) return fallback;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = chunks_.find(ChunkPos{chunkOf(x), chunkOf(z)});
    if (found == chunks_.end()) return fallback;
    const auto cell = found->second.find(pack(x, y, z));
    return cell == found->second.end() ? fallback : static_cast<Block>(cell->second);
}

void WorldEdits::applyTo(ChunkPos pos, Chunk& chunk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = chunks_.find(pos);
    if (found == chunks_.end()) return;
    for (const auto& [key, state] : found->second) {
        const int x = static_cast<int>(key & 15), z = static_cast<int>((key >> 4) & 15), y = static_cast<int>(key >> 8);
        SectionPtr& section = chunk.sections[static_cast<std::size_t>(y >> 4)];
        section = sectionWithBlock(section, x, y & 15, z, static_cast<Block>(state));
    }
}

std::size_t WorldEdits::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t n = 0;
    for (const auto& [pos, blocks] : chunks_) n += blocks.size();
    return n;
}

std::size_t WorldEdits::chunkCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return chunks_.size();
}

bool WorldEdits::changed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return changed_;
}

NbtTag WorldEdits::toNbt(const BlockRegistry& registry) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::map<std::uint16_t, int> paletteIndex;  // state -> index, in the order first met (stable for one save)
    std::vector<NbtTag> palette;
    std::vector<NbtTag> chunkTags;
    // In a fixed order, so saving twice without changes writes the same bytes.
    std::vector<ChunkPos> order;
    for (const auto& [pos, blocks] : chunks_) order.push_back(pos);
    std::sort(order.begin(), order.end(), [](const ChunkPos& a, const ChunkPos& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
    for (const ChunkPos& pos : order) {
        const auto& blocks = chunks_.at(pos);
        std::vector<std::pair<std::uint32_t, std::uint16_t>> sorted(blocks.begin(), blocks.end());
        std::sort(sorted.begin(), sorted.end());
        NbtTag data;
        data.type = NbtTag::Type::IntArray;
        for (const auto& [key, state] : sorted) {
            auto it = paletteIndex.find(state);
            if (it == paletteIndex.end()) {
                it = paletteIndex.emplace(state, static_cast<int>(palette.size())).first;
                palette.push_back(NbtTag::ofString(registry.describe(static_cast<Block>(state))));
            }
            data.numbers.push_back(static_cast<std::int64_t>(key));
            data.numbers.push_back(it->second);
        }
        NbtTag chunkTag = NbtTag::compound();
        chunkTag.put("x", integer(pos.x)).put("z", integer(pos.z)).put("blocks", std::move(data));
        chunkTags.push_back(std::move(chunkTag));
    }
    NbtTag out = NbtTag::compound();
    out.put("palette", NbtTag::ofList(std::move(palette)));
    out.put("chunks", NbtTag::ofList(std::move(chunkTags)));
    changed_ = false;
    return out;
}

bool WorldEdits::fromNbt(const NbtTag& tag, const BlockRegistry& registry) {
    const NbtTag* palette = tag.get("palette");
    const NbtTag* chunks = tag.get("chunks");
    if (palette == nullptr || chunks == nullptr || palette->type != NbtTag::Type::List || chunks->type != NbtTag::Type::List) return false;
    std::vector<std::optional<std::uint16_t>> states;
    for (const NbtTag& name : palette->items) {
        const auto block = registry.parse(name.text);
        states.push_back(block ? std::optional<std::uint16_t>(static_cast<std::uint16_t>(*block)) : std::nullopt);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    chunks_.clear();
    dirty_.clear();
    for (const NbtTag& c : chunks->items) {
        const NbtTag* data = c.get("blocks");
        if (data == nullptr || data->type != NbtTag::Type::IntArray) continue;
        const ChunkPos pos{static_cast<int>(c.getInt("x")), static_cast<int>(c.getInt("z"))};
        auto& blocks = chunks_[pos];
        for (std::size_t i = 0; i + 1 < data->numbers.size(); i += 2) {
            const auto index = static_cast<std::size_t>(data->numbers[i + 1]);
            if (index < states.size() && states[index]) blocks[static_cast<std::uint32_t>(data->numbers[i])] = *states[index];
        }
        if (blocks.empty()) {
            chunks_.erase(pos);
        } else {
            dirty_.insert(pos);  // (a world read in the old form is written in the new one at once)
        }
    }
    changed_ = false;
    return true;
}

std::string WorldEdits::saveRegions(const std::filesystem::path& directory, const BlockRegistry& registry) {
    std::vector<RegionSnapshot> regions;
    std::vector<ChunkPos> taken;  // the chunks marked dirty when the snapshot was made
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (dirty_.empty()) return {};
        std::map<std::pair<int, int>, std::size_t> index;
        for (const ChunkPos& pos : dirty_) {
            const std::pair<int, int> region{pos.x >> kRegionShift, pos.z >> kRegionShift};
            if (index.emplace(region, regions.size()).second) regions.push_back({region.first, region.second, {}});
        }
        for (const auto& [pos, blocks] : chunks_) {
            const auto found = index.find({pos.x >> kRegionShift, pos.z >> kRegionShift});
            if (found == index.end()) continue;  // (in a region nothing changed in)
            ChunkEdits edits(blocks.begin(), blocks.end());
            std::sort(edits.begin(), edits.end());
            regions[found->second].chunks.emplace_back(pos, std::move(edits));
        }
        for (RegionSnapshot& region : regions) {
            std::sort(region.chunks.begin(), region.chunks.end(), [](const std::pair<ChunkPos, ChunkEdits>& a, const std::pair<ChunkPos, ChunkEdits>& b) {
                return a.first.x != b.first.x ? a.first.x < b.first.x : a.first.z < b.first.z;
            });
        }
        std::sort(regions.begin(), regions.end(), [](const RegionSnapshot& a, const RegionSnapshot& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
        // Unmarked now, not after the write: a block changed while the files are written marks its chunk again and goes out with the next save.
        taken.assign(dirty_.begin(), dirty_.end());
        dirty_.clear();
    }
    for (const RegionSnapshot& region : regions) {
        const std::string error = writeFileAtomically(regionFile(directory, region.x, region.z), wrap(kRegionMagic, encodeRegion(region, registry)));
        if (!error.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            dirty_.insert(taken.begin(), taken.end());  // (all of them are written again: which ones made it is not worth keeping track of)
            return error;
        }
    }
    return {};
}

bool WorldEdits::loadRegionFile(const std::filesystem::path& file, const BlockRegistry& registry) {
    std::vector<unsigned char> bytes;
    if (!readFile(file, bytes)) return false;
    std::vector<unsigned char> raw;
    if (!unwrap(bytes, kRegionMagic, raw)) return false;
    Cursor cursor{raw};
    const std::uint32_t chunkCount = cursor.varint();
    const std::uint32_t paletteCount = cursor.varint();
    if (!cursor.ok || paletteCount > 0x10000u || chunkCount > 0x1000000u) return false;  // (a damaged count is not an allocation)
    std::vector<std::optional<std::uint16_t>> states(paletteCount);
    for (std::size_t i = 0; i < paletteCount && cursor.ok; ++i) {
        const std::string name = cursor.text();
        if (const auto block = registry.parse(name)) states[i] = static_cast<std::uint16_t>(*block);
    }
    for (std::uint32_t c = 0; c < chunkCount && cursor.ok; ++c) {
        const int cx = unzigzag(cursor.varint());
        const int cz = unzigzag(cursor.varint());
        const std::uint32_t count = cursor.varint();
        if (!cursor.ok) break;
        auto& blocks = chunks_[{cx, cz}];
        std::uint32_t key = 0;
        for (std::uint32_t i = 0; i < count && cursor.ok; ++i) {
            key += cursor.varint();
            const std::uint32_t which = cursor.varint();
            if (which < states.size() && states[which]) blocks[key] = *states[which];
        }
        if (blocks.empty()) chunks_.erase({cx, cz});
    }
    return cursor.ok;
}

bool WorldEdits::loadRegions(const std::filesystem::path& directory, const BlockRegistry& registry, std::string& error) {
    error.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    chunks_.clear();
    dirty_.clear();
    changed_ = false;
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) return true;  // (a world with no edits yet)
    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() == ".falcedit") files.push_back(it->path());
    }
    if (ec) {
        error = "cannot read " + directory.string() + ": " + ec.message();
        return false;
    }
    std::sort(files.begin(), files.end());
    for (const std::filesystem::path& file : files) {
        if (!loadRegionFile(file, registry)) falcon::log::line("the edits in %s could not be read (the blocks there are as the generator makes them)\n", file.string().c_str());
    }
    return true;
}

std::filesystem::path editsDirectory(const std::filesystem::path& saveFile) {
    // falcon_save.dat -> edits, falcon_save_nether.dat -> edits_nether, falcon_save_end.dat -> edits_end.
    constexpr std::string_view kPrefix = "falcon_save_";
    const std::string stem = saveFile.stem().string();
    std::string name = "edits";
    if (stem.size() > kPrefix.size() && stem.compare(0, kPrefix.size(), kPrefix) == 0) name += "_" + stem.substr(kPrefix.size());
    return saveFile.parent_path() / name;
}

// ---------------------------------------------------------------------------------------------------------------
// Items

// A lore line keeps its colours (plainText would lose them): the chat component form, an array of the styled pieces, which
// parseChatComponentJson reads back.
std::string loreLineToJson(const StyledText& line) {
    nlohmann::json pieces = nlohmann::json::array();
    for (const TextSpan& span : line) {
        nlohmann::json piece = {{"text", span.text}};
        if (span.hasColor) {
            char hex[8];
            std::snprintf(hex, sizeof hex, "#%06x", span.rgb & 0xFFFFFFu);
            piece["color"] = hex;
        }
        if (span.bold) piece["bold"] = true;
        if (span.italic) piece["italic"] = true;
        if (span.underlined) piece["underlined"] = true;
        if (span.strikethrough) piece["strikethrough"] = true;
        pieces.push_back(std::move(piece));
    }
    return pieces.dump();
}

NbtTag stackToNbt(const ItemStack& stack) {
    NbtTag t = NbtTag::compound();
    t.put("id", NbtTag::ofString(stack.type().name)).put("count", integer(stack.count)).put("damage", integer(stack.damage));
    if (!stack.customName.empty()) t.put("name", NbtTag::ofString(plainText(stack.customName)));
    if (!stack.itemName.empty()) t.put("itemName", NbtTag::ofString(loreLineToJson(stack.itemName)));
    if (!stack.lore.empty()) {  // (the game's lore component: one chat component a line)
        std::vector<NbtTag> lines;
        for (const StyledText& line : stack.lore) lines.push_back(NbtTag::ofString(loreLineToJson(line)));
        t.put("lore", NbtTag::ofList(std::move(lines)));
    }
    if (stack.workPenalty != 0) t.put("repairCost", integer(stack.workPenalty));  // (what it has been through at an anvil: the game's repair_cost)
    if (stack.maxStackComponent > 0) t.put("maxStack", integer(stack.maxStackComponent));
    if (stack.maxDamageComponent > 0) t.put("maxDamage", integer(stack.maxDamageComponent));
    if (stack.rarityComponent) t.put("rarity", integer(static_cast<int>(*stack.rarityComponent)));
    if (stack.enchantabilityComponent > 0) t.put("enchantable", integer(stack.enchantabilityComponent));
    if (stack.glider) t.put("glider", NbtTag::ofBool(true));
    if (stack.hideTooltip) t.put("hideTooltip", NbtTag::ofBool(true));
    if (!stack.hiddenTooltip.empty()) {  // the components whose tooltip lines the tooltip_display hides
        std::vector<NbtTag> hidden;
        for (const std::string& component : stack.hiddenTooltip) hidden.push_back(NbtTag::ofString(component));
        t.put("hiddenTooltip", NbtTag::ofList(std::move(hidden)));
    }
    if (stack.useRemainderComponent) t.put("useRemainder", NbtTag::ofString(itemRegistry().item(*stack.useRemainderComponent).name));
    if (stack.consumeSecondsComponent) t.put("consumeSeconds", flt(*stack.consumeSecondsComponent));
    if (stack.weaponComponent) {
        NbtTag weapon = NbtTag::compound();
        weapon.put("itemDamagePerAttack", integer(stack.weaponComponent->itemDamagePerAttack));
        weapon.put("disableBlockingSeconds", flt(stack.weaponComponent->disableBlockingForSeconds));
        t.put("weapon", std::move(weapon));
    }
    if (stack.toolComponent) {  // the tool component: its rules, and the speed and wear it gives when no rule says otherwise
        NbtTag tool = NbtTag::compound();
        std::vector<NbtTag> rules;
        for (const ToolRule& rule : stack.toolComponent->rules) {
            NbtTag written = NbtTag::compound();
            written.put("blocks", NbtTag::ofString(rule.blocks));
            if (rule.hasSpeed) written.put("speed", flt(rule.speed));
            if (rule.correctForDrops >= 0) written.put("correctForDrops", NbtTag::ofBool(rule.correctForDrops == 1));
            rules.push_back(std::move(written));
        }
        tool.put("rules", NbtTag::ofList(std::move(rules)));
        tool.put("defaultMiningSpeed", flt(stack.toolComponent->defaultMiningSpeed));
        tool.put("damagePerBlock", integer(stack.toolComponent->damagePerBlock));
        t.put("tool", std::move(tool));
    }
    if (stack.attackComponent) {  // the attribute_modifiers component's attack damage and attack speed in the hand
        t.put("attackDamage", flt(stack.attackComponent->damage));
        t.put("attackSpeed", flt(stack.attackComponent->speed));
    }
    if (!(stack.customModelData == CustomModelValues{})) {  // the four lists of custom_model_data, each written only when it has values
        const CustomModelValues& values = stack.customModelData;
        NbtTag model = NbtTag::compound();
        if (!values.floats.empty()) {
            std::vector<NbtTag> items;
            for (const float f : values.floats) items.push_back(flt(f));
            model.put("floats", NbtTag::ofList(std::move(items)));
        }
        if (!values.flags.empty()) {
            std::vector<NbtTag> items;
            for (const bool b : values.flags) items.push_back(NbtTag::ofBool(b));
            model.put("flags", NbtTag::ofList(std::move(items)));
        }
        if (!values.strings.empty()) {
            std::vector<NbtTag> items;
            for (const std::string& s : values.strings) items.push_back(NbtTag::ofString(s));
            model.put("strings", NbtTag::ofList(std::move(items)));
        }
        if (!values.colors.empty()) {
            std::vector<NbtTag> items;
            for (const int c : values.colors) items.push_back(integer(c));
            model.put("colors", NbtTag::ofList(std::move(items)));
        }
        t.put("customModel", std::move(model));
    }
    if (stack.useCooldownSeconds) {
        NbtTag cooldown = NbtTag::compound();
        cooldown.put("seconds", flt(*stack.useCooldownSeconds));
        if (!stack.cooldownGroup.empty()) cooldown.put("group", NbtTag::ofString(stack.cooldownGroup));
        t.put("useCooldown", std::move(cooldown));
    }
    if (stack.foodComponent) {
        NbtTag food = NbtTag::compound();
        food.put("nutrition", integer(stack.foodComponent->nutrition)).put("saturation", flt(stack.foodComponent->saturation));
        food.put("canAlwaysEat", NbtTag::ofBool(stack.foodComponent->canAlwaysEat));
        t.put("food", std::move(food));
    }
    if (!stack.components.empty()) t.put("components", NbtTag::ofString(stack.components));
    if (!stack.variantName.empty()) t.put("variant", NbtTag::ofString(stack.variantName));
    // A bottle keeps what is in it: the potion's name, which gives its effects and its colour back (world/potions.hpp).
    if (!stack.potion.isEmpty()) t.put("potion", NbtTag::ofString(stack.potion.type));
    if (stack.charged && stack.loadedItem != Item::Air) {  // (a wound crossbow keeps its arrow)
        t.put("loaded", NbtTag::ofString(itemRegistry().item(stack.loadedItem).name));
        if (!stack.loadedPotion.empty()) t.put("loadedPotion", NbtTag::ofString(stack.loadedPotion));
    }
    // What an enchanting table put on the item: the game's own shape, a compound of id -> level.
    if (!stack.enchantments.empty()) {
        NbtTag list = NbtTag::compound();
        for (const AppliedEnchantment& e : stack.enchantments) list.put(e.id, integer(e.level));
        t.put("enchantments", std::move(list));
    }
    if (stack.lodestone.present) {
        NbtTag tracker = NbtTag::compound();
        tracker.put("dimension", integer(stack.lodestone.dimension)).put("x", integer(stack.lodestone.x)).put("y", integer(stack.lodestone.y)).put("z", integer(stack.lodestone.z));
        t.put("lodestone", std::move(tracker));
    }
    if (stack.mapId >= 0) t.put("mapId", integer(stack.mapId));
    if (stack.book.present) t.put("book", bookToNbt(stack.book));
    if (!stack.contents.empty()) {  // (a shulker box's or a bundle's, each a stack of its own; empty slots keep their places)
        std::vector<NbtTag> held;
        for (const ItemStack& s : stack.contents) held.push_back(s.isEmpty() ? NbtTag::compound() : stackToNbt(s));
        t.put("contents", NbtTag::ofList(std::move(held)));
    }
    return t;
}

ItemStack stackFromNbt(const NbtTag& tag) {
    const auto item = itemRegistry().find(tag.getString("id"));
    if (!item || *item == Item::Air) return ItemStack();
    ItemStack stack(*item, static_cast<int>(tag.getInt("count", 1)));
    stack.damage = static_cast<int>(tag.getInt("damage", 0));
    stack.customName = parseLegacyFormatting(tag.getString("name"));
    stack.itemName = parseChatComponentJson(tag.getString("itemName"));
    if (const NbtTag* lore = tag.get("lore"); lore != nullptr && lore->type == NbtTag::Type::List) {
        for (const NbtTag& line : lore->items) stack.lore.push_back(parseChatComponentJson(line.text));
    }
    stack.workPenalty = static_cast<int>(tag.getInt("repairCost", 0));
    stack.maxStackComponent = static_cast<int>(tag.getInt("maxStack", 0));
    stack.maxDamageComponent = static_cast<int>(tag.getInt("maxDamage", 0));
    stack.enchantabilityComponent = static_cast<int>(tag.getInt("enchantable", 0));
    stack.glider = tag.getBool("glider", false);
    stack.hideTooltip = tag.getBool("hideTooltip", false);
    if (const NbtTag* hidden = tag.get("hiddenTooltip"); hidden != nullptr && hidden->type == NbtTag::Type::List) {
        for (const NbtTag& component : hidden->items) stack.hiddenTooltip.push_back(component.text);
    }
    if (const std::string left = tag.getString("useRemainder"); !left.empty()) {
        if (const auto remainder = itemRegistry().find(left)) stack.useRemainderComponent = *remainder;
    }
    if (tag.contains("consumeSeconds")) stack.consumeSecondsComponent = static_cast<float>(tag.getDouble("consumeSeconds", 0.0));
    if (const NbtTag* weapon = tag.get("weapon"); weapon != nullptr && weapon->type == NbtTag::Type::Compound) {
        WeaponComponent w;
        w.itemDamagePerAttack = static_cast<int>(weapon->getInt("itemDamagePerAttack", 1));
        w.disableBlockingForSeconds = static_cast<float>(weapon->getDouble("disableBlockingSeconds", 0.0));
        stack.weaponComponent = w;
    }
    if (const NbtTag* tool = tag.get("tool"); tool != nullptr && tool->type == NbtTag::Type::Compound) {
        ToolComponent component;
        component.defaultMiningSpeed = static_cast<float>(tool->getDouble("defaultMiningSpeed", 1.0));
        component.damagePerBlock = static_cast<int>(tool->getInt("damagePerBlock", 1));
        if (const NbtTag* rules = tool->get("rules")) {
            for (const NbtTag& written : rules->items) {
                ToolRule rule;
                rule.blocks = written.getString("blocks");
                if (written.contains("speed")) {
                    rule.hasSpeed = true;
                    rule.speed = static_cast<float>(written.getDouble("speed", 1.0));
                }
                if (written.contains("correctForDrops")) rule.correctForDrops = written.getBool("correctForDrops", false) ? 1 : 0;
                component.rules.push_back(rule);
            }
        }
        stack.toolComponent = component;
    }
    if (tag.contains("attackDamage") || tag.contains("attackSpeed")) {
        AttackModifiers attack;
        attack.damage = static_cast<float>(tag.getDouble("attackDamage", 0.0));
        attack.speed = static_cast<float>(tag.getDouble("attackSpeed", 0.0));
        stack.attackComponent = attack;
    }
    if (const NbtTag* model = tag.get("customModel"); model != nullptr && model->type == NbtTag::Type::Compound) {
        CustomModelValues& values = stack.customModelData;
        if (const NbtTag* list = model->get("floats")) {
            for (const NbtTag& v : list->items) values.floats.push_back(static_cast<float>(v.isInteger() ? static_cast<double>(v.integer) : v.real));
        }
        if (const NbtTag* list = model->get("flags")) {
            for (const NbtTag& v : list->items) values.flags.push_back(v.integer != 0);
        }
        if (const NbtTag* list = model->get("strings")) {
            for (const NbtTag& v : list->items) values.strings.push_back(v.text);
        }
        if (const NbtTag* list = model->get("colors")) {
            for (const NbtTag& v : list->items) values.colors.push_back(static_cast<int>(v.integer));
        }
    }
    if (const NbtTag* cooldown = tag.get("useCooldown"); cooldown != nullptr && cooldown->type == NbtTag::Type::Compound) {
        stack.useCooldownSeconds = static_cast<float>(cooldown->getDouble("seconds", 0.0));
        stack.cooldownGroup = cooldown->getString("group");
    }
    if (const NbtTag* food = tag.get("food"); food != nullptr && food->type == NbtTag::Type::Compound) {
        FoodInfo info;
        info.nutrition = static_cast<int>(food->getInt("nutrition", 0));
        info.saturation = static_cast<float>(food->getDouble("saturation", 0.0));
        info.canAlwaysEat = food->getBool("canAlwaysEat", false);
        stack.foodComponent = info;
    }
    if (tag.contains("rarity")) {
        const std::int64_t rarity = tag.getInt("rarity", 0);
        if (rarity >= 0 && rarity <= 3) stack.rarityComponent = static_cast<Rarity>(rarity);
    }
    stack.components = tag.getString("components");
    stack.variantName = tag.getString("variant");
    if (const std::string potion = tag.getString("potion"); !potion.empty()) {
        stack.potion = makePotionContents(potion);
        if (!stack.potion.isEmpty()) stack.tintColor = stack.potion.color;
    }
    if (const std::string loaded = tag.getString("loaded"); !loaded.empty()) {
        if (const auto arrow = itemRegistry().find(loaded)) {
            stack.charged = true;
            stack.loadedItem = *arrow;
            stack.loadedPotion = tag.getString("loadedPotion");
        }
    }
    if (const NbtTag* enchantments = tag.get("enchantments"); enchantments != nullptr && enchantments->type == NbtTag::Type::Compound) {
        for (const auto& [id, level] : enchantments->fields) {
            if (id.empty() || !level.isInteger()) continue;
            stack.enchantments.push_back({id, static_cast<int>(std::max<std::int64_t>(1, level.integer))});
        }
    }
    if (const NbtTag* tracker = tag.get("lodestone"); tracker != nullptr && tracker->type == NbtTag::Type::Compound) {
        stack.lodestone.present = true;
        stack.lodestone.dimension = static_cast<int>(tracker->getInt("dimension", 0));
        stack.lodestone.x = static_cast<int>(tracker->getInt("x", 0));
        stack.lodestone.y = static_cast<int>(tracker->getInt("y", 0));
        stack.lodestone.z = static_cast<int>(tracker->getInt("z", 0));
    }
    stack.mapId = static_cast<int>(tag.getInt("mapId", -1));
    if (const NbtTag* book = tag.get("book"); book != nullptr && book->type == NbtTag::Type::Compound) stack.book = bookFromNbt(*book);
    if (const int dyed = dye::dyedColor(stack.components); dyed >= 0) stack.tintColor = dyed;
    if (const NbtTag* held = tag.get("contents"); held != nullptr && held->type == NbtTag::Type::List) {
        for (const NbtTag& entry : held->items) stack.contents.push_back(entry.getString("id").empty() ? ItemStack() : stackFromNbt(entry));
    }
    // Potions carry their liquid colour in the "minecraft:custom_color" component (0xAARRGGBB integer).
    if (!stack.components.empty()) {
        const std::string& comp = stack.components;
        std::size_t pos = comp.find("minecraft:custom_color");
        if (pos != std::string::npos) {
            std::size_t colon = comp.find(':', pos);
            if (colon != std::string::npos) {
                std::size_t start = colon + 1;
                while (start < comp.size() && (comp[start] == ' ' || comp[start] == '\t' || comp[start] == '\n')) ++start;
                std::size_t end = start;
                while (end < comp.size() && (std::isdigit(static_cast<unsigned char>(comp[end])) || comp[end] == '-')) ++end;
                if (end > start) {
                    try {
                        stack.tintColor = std::stoi(comp.substr(start, end - start)) & 0xFFFFFFu;
                    } catch (...) {}
                }
            }
        }
    }
    return stack;
}

// ---------------------------------------------------------------------------------------------------------------
// The mods' own data for a world

const std::string* ModWorldStore::get(const std::string& mod, const std::string& key) const {
    const auto found = data_.find(mod);
    if (found == data_.end()) return nullptr;
    const auto entry = found->second.find(key);
    return entry == found->second.end() ? nullptr : &entry->second;
}

std::string ModWorldStore::value(const std::string& mod, const std::string& key, std::string fallback) const {
    const std::string* stored = get(mod, key);
    return stored != nullptr ? *stored : std::move(fallback);
}

std::size_t ModWorldStore::bytes(const std::string& mod) const {
    const auto found = data_.find(mod);
    if (found == data_.end()) return 0;
    std::size_t total = 0;
    for (const auto& [key, value] : found->second) total += key.size() + value.size();
    return total;
}

ModWorldStore::Result ModWorldStore::set(const std::string& mod, const std::string& key, std::string value) {
    if (mod.empty() || key.empty() || mod.size() > kMaxModDataModIdBytes || key.size() > kMaxModDataKeyBytes || value.size() > kMaxModDataValueBytes) {
        return Result::Refused;
    }
    if (data_.find(mod) == data_.end() && data_.size() >= kMaxModDataMods) return Result::Full;
    // The bytes a key already takes do not count against the cap: replacing a value with one of the same size always goes in.
    const std::string* previous = get(mod, key);
    const std::size_t before = previous != nullptr ? key.size() + previous->size() : 0;
    if (bytes(mod) - before + key.size() + value.size() > kMaxModDataBytes) return Result::Full;
    if (previous == nullptr && size(mod) >= kMaxModDataKeys) return Result::Full;
    data_[mod][key] = std::move(value);  // (the mod is made by this line: one that could not store anything is not left behind as an empty entry)
    return Result::Ok;
}

bool ModWorldStore::remove(const std::string& mod, const std::string& key) {
    const auto found = data_.find(mod);
    if (found == data_.end()) return false;
    if (found->second.erase(key) == 0) return false;
    if (found->second.empty()) data_.erase(found);  // (a mod with nothing kept is not in the file)
    return true;
}

void ModWorldStore::clear(const std::string& mod) { data_.erase(mod); }

std::vector<std::string> ModWorldStore::keys(const std::string& mod) const {
    std::vector<std::string> out;
    const auto found = data_.find(mod);
    if (found == data_.end()) return out;
    out.reserve(found->second.size());
    for (const auto& entry : found->second) out.push_back(entry.first);
    return out;
}

std::size_t ModWorldStore::size(const std::string& mod) const {
    const auto found = data_.find(mod);
    return found == data_.end() ? 0 : found->second.size();
}

void ModWorldStore::load(const ModWorldData& data) {
    data_.clear();
    for (const auto& [mod, entries] : data) {
        for (const auto& [key, value] : entries) set(mod, key, value);  // (a Result other than Ok: the cap was hit, and what does not fit is left out)
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The file

namespace {

// The NBT part of a save: the player, the items lying about, the boats and the rest of it. The block edits are not here (their region files are).
NbtTag saveToNbt(const WorldSave& save) {
    NbtTag root = NbtTag::compound();
    root.put("version", integer(WorldSave::kVersion));
    if (save.hasPlayer) {
        const SavedPlayer& p = save.player;
        NbtTag player = NbtTag::compound();
        player.put("x", dbl(p.x)).put("y", dbl(p.y)).put("z", dbl(p.z));
        player.put("yaw", flt(static_cast<double>(p.yaw))).put("pitch", flt(static_cast<double>(p.pitch)));
        player.put("flying", NbtTag::ofBool(p.flying));
        player.put("health", flt(static_cast<double>(p.health))).put("food", integer(p.food)).put("saturation", flt(static_cast<double>(p.saturation)));
        player.put("level", integer(p.level)).put("progress", flt(static_cast<double>(p.progress)));
        player.put("selected", integer(p.selectedSlot)).put("gameType", integer(p.gameType));
        if (p.hasEnchantmentSeed) player.put("enchantmentSeed", integer(p.enchantmentSeed));
        if (p.lastDeath.present) {
            NbtTag death = NbtTag::compound();
            death.put("dimension", integer(p.lastDeath.dimension)).put("x", integer(p.lastDeath.x)).put("y", integer(p.lastDeath.y)).put("z", integer(p.lastDeath.z));
            player.put("lastDeath", std::move(death));
        }
        std::vector<NbtTag> slots;
        for (const auto& [slot, stack] : p.inventory) {
            NbtTag s = stackToNbt(stack);
            s.put("slot", integer(slot));
            slots.push_back(std::move(s));
        }
        player.put("inventory", NbtTag::ofList(std::move(slots)));
        std::vector<NbtTag> effects;
        for (const SavedEffect& e : p.effects) {
            NbtTag t = NbtTag::compound();
            t.put("id", NbtTag::ofString(e.id));
            t.put("duration", integer(e.duration));
            t.put("amplifier", integer(e.amplifier));
            t.put("showIcon", NbtTag::ofBool(e.showIcon));
            t.put("ambient", NbtTag::ofBool(e.ambient));
            effects.push_back(std::move(t));
        }
        player.put("effects", NbtTag::ofList(std::move(effects)));
        root.put("player", std::move(player));
    }
    std::vector<NbtTag> items;
    for (const ItemEntity& e : save.items) {
        NbtTag t = stackToNbt(e.stack);
        t.put("x", dbl(e.x)).put("y", dbl(e.y)).put("z", dbl(e.z)).put("vx", dbl(e.vx)).put("vy", dbl(e.vy)).put("vz", dbl(e.vz));
        t.put("age", integer(e.age)).put("pickupDelay", integer(e.pickupDelay)).put("bob", flt(static_cast<double>(e.bobOffset)));
        if (e.portalCooldown > 0) t.put("portalCooldown", integer(e.portalCooldown));  // (Entity.portalCooldown: 300 after a portal)
        if (e.portalArrival) t.put("portalArrival", NbtTag::ofBool(true));           // (not yet put at the matching portal)
        // (ItemEntity.setThrower: who threw it, so that the advancement for taking it back still knows; the game saves it as Owner/Thrower)
        if (e.thrower != ItemEntity::Thrower::None) t.put("thrower", integer(static_cast<int>(e.thrower)));
        items.push_back(std::move(t));
    }
    root.put("items", NbtTag::ofList(std::move(items)));
    {
        std::vector<NbtTag> orbs;
        for (const XpOrb& orb : save.orbs) {
            NbtTag t = NbtTag::compound();
            t.put("value", integer(orb.value)).put("count", integer(orb.count));
            t.put("x", dbl(orb.x)).put("y", dbl(orb.y)).put("z", dbl(orb.z)).put("vx", dbl(orb.vx)).put("vy", dbl(orb.vy)).put("vz", dbl(orb.vz));
            t.put("age", integer(orb.age));
            orbs.push_back(std::move(t));
        }
        root.put("orbs", NbtTag::ofList(std::move(orbs)));
    }
    {
        std::vector<NbtTag> boats;
        for (const SavedBoat& b : save.boats) {
            NbtTag t = NbtTag::compound();
            t.put("type", NbtTag::ofString(b.type));
            t.put("x", dbl(b.x)).put("y", dbl(b.y)).put("z", dbl(b.z));
            t.put("yaw", flt(static_cast<double>(b.yaw)));
            t.put("vx", dbl(b.vx)).put("vy", dbl(b.vy)).put("vz", dbl(b.vz));
            t.put("deltaRotation", flt(static_cast<double>(b.deltaRotation)));
            if (b.portalCooldown > 0) t.put("portalCooldown", integer(b.portalCooldown));
            if (b.portalArrival) t.put("portalArrival", NbtTag::ofBool(true));
            if (!b.items.empty()) {
                std::vector<NbtTag> items;
                for (const auto& [slot, stack] : b.items) {
                    NbtTag s = stackToNbt(stack);
                    s.put("slot", integer(slot));
                    items.push_back(std::move(s));
                }
                t.put("items", NbtTag::ofList(std::move(items)));
            }
            boats.push_back(std::move(t));
        }
        root.put("boats", NbtTag::ofList(std::move(boats)));
    }
    {
        std::vector<NbtTag> minecarts;
        for (const SavedMinecart& c : save.minecarts) {
            NbtTag t = NbtTag::compound();
            t.put("type", NbtTag::ofString(c.type));
            t.put("x", dbl(c.x)).put("y", dbl(c.y)).put("z", dbl(c.z));
            t.put("yaw", flt(static_cast<double>(c.yaw)));
            t.put("vx", dbl(c.vx)).put("vy", dbl(c.vy)).put("vz", dbl(c.vz));
            std::vector<NbtTag> items;
            for (std::size_t slot = 0; slot < c.items.size(); ++slot) {
                if (c.items[slot].isEmpty()) continue;
                NbtTag item = stackToNbt(c.items[slot]);
                item.put("slot", integer(static_cast<std::int64_t>(slot)));
                items.push_back(std::move(item));
            }
            t.put("items", NbtTag::ofList(std::move(items)));
            t.put("fuel", integer(c.fuel)).put("pushX", dbl(c.pushX)).put("pushZ", dbl(c.pushZ)).put("fuse", integer(c.fuse));
            t.put("command", NbtTag::ofString(c.command));
            t.put("Enabled", NbtTag::ofBool(c.hopperEnabled));
            if (c.portalCooldown > 0) t.put("portalCooldown", integer(c.portalCooldown));
            if (c.portalArrival) t.put("portalArrival", NbtTag::ofBool(true));
            minecarts.push_back(std::move(t));
        }
        root.put("minecarts", NbtTag::ofList(std::move(minecarts)));
    }
    {
        std::vector<NbtTag> hangings;
        for (const SavedHanging& h : save.hangings) {
            NbtTag t = stackToNbt(h.item);  // (an empty stack for a painting or an empty frame)
            t.put("kind", NbtTag::ofString(h.kind));
            if (!h.variant.empty()) t.put("variant", NbtTag::ofString(h.variant));
            t.put("x", integer(h.x)).put("y", integer(h.y)).put("z", integer(h.z));
            t.put("facing", integer(h.facing)).put("rotation", integer(h.rotation));
            hangings.push_back(std::move(t));
        }
        root.put("hangings", NbtTag::ofList(std::move(hangings)));
    }
    {
        // An armor stand (SavedStand): where it stands, and each item it wears or holds with its slot number (an empty slot is not written).
        std::vector<NbtTag> stands;
        for (const SavedStand& s : save.stands) {
            NbtTag t = NbtTag::compound();
            t.put("x", dbl(s.x)).put("y", dbl(s.y)).put("z", dbl(s.z)).put("yaw", dbl(s.yaw)).put("flags", integer(s.flags));
            std::vector<NbtTag> worn;
            for (std::size_t slot = 0; slot < s.slots.size(); ++slot) {
                if (s.slots[slot].isEmpty()) continue;
                NbtTag item = stackToNbt(s.slots[slot]);
                item.put("slot", integer(static_cast<std::int64_t>(slot)));
                worn.push_back(std::move(item));
            }
            t.put("worn", NbtTag::ofList(std::move(worn)));
            stands.push_back(std::move(t));
        }
        root.put("stands", NbtTag::ofList(std::move(stands)));
    }
    {
        // The mod entities that asked to be saved (world/mod_entity.hpp): whose they are, what they show, where they stand, how hurt they are, and
        // the mod's own state, carried as the block it was given (a mod's own format, which this file never looks inside).
        std::vector<NbtTag> modEntities;
        for (const SavedModEntity& e : save.modEntities) {
            NbtTag t = NbtTag::compound();
            t.put("mod", NbtTag::ofString(e.modId)).put("type", NbtTag::ofString(e.type)).put("tag", integer(e.tag));
            t.put("x", dbl(e.x)).put("y", dbl(e.y)).put("z", dbl(e.z)).put("vx", dbl(e.vx)).put("vy", dbl(e.vy)).put("vz", dbl(e.vz));
            t.put("yaw", flt(e.yaw)).put("pitch", flt(e.pitch));
            t.put("width", flt(e.width)).put("height", flt(e.height)).put("scale", flt(e.scale));
            t.put("gravity", flt(e.gravity)).put("drag", flt(e.drag));
            t.put("health", flt(e.health)).put("maxHealth", flt(e.maxHealth));
            t.put("age", integer(e.age)).put("lifetime", integer(e.lifetime));
            t.put("glowing", NbtTag::ofBool(e.glowing)).put("noGravity", NbtTag::ofBool(e.noGravity)).put("noCollision", NbtTag::ofBool(e.noCollision));
            const char* model = e.modelKind == ModEntityModelKind::Item    ? "item"
                                : e.modelKind == ModEntityModelKind::Block ? "block"
                                : e.modelKind == ModEntityModelKind::Custom ? "custom"
                                                                            : "none";
            t.put("model", NbtTag::ofString(model));
            if (!e.modelName.empty()) t.put("modelName", NbtTag::ofString(e.modelName));
            if (e.modelKind == ModEntityModelKind::Custom) {
                NbtTag shape = NbtTag::compound();
                shape.put("texture", NbtTag::ofString(e.model.texture));
                std::vector<NbtTag> parts;
                for (const ModModelPart& part : e.model.parts) {
                    NbtTag p = NbtTag::compound();
                    p.put("name", NbtTag::ofString(part.name));
                    p.put("pivot", floatList(part.pivot)).put("rotation", floatList(part.rotation));
                    p.put("origin", floatList(part.origin)).put("size", floatList(part.size));
                    p.put("texture", NbtTag::ofString(part.texture)).put("tint", floatList(part.tint));
                    p.put("uv", floatList(part.uv)).put("textureSize", floatList(part.textureSize));
                    parts.push_back(std::move(p));
                }
                shape.put("parts", NbtTag::ofList(std::move(parts)));
                t.put("modelData", std::move(shape));
            }
            if (e.state.type != NbtTag::Type::End) t.put("state", e.state);
            modEntities.push_back(std::move(t));
        }
        root.put("modEntities", NbtTag::ofList(std::move(modEntities)));
    }
    if (save.containers.type == NbtTag::Type::List) root.put("containers", save.containers);
    if (save.signs.type == NbtTag::Type::List && !save.signs.items.empty()) root.put("signs", save.signs);
    if (save.structureBlocks.type == NbtTag::Type::List && !save.structureBlocks.items.empty()) root.put("structureBlocks", save.structureBlocks);
    if (save.maps.type == NbtTag::Type::List && !save.maps.items.empty()) root.put("maps", save.maps);
    if (save.sculk.type == NbtTag::Type::List && !save.sculk.items.empty()) root.put("sculk", save.sculk);
    {
        std::vector<NbtTag> ender;
        for (const auto& [slot, stack] : save.enderChest) {
            NbtTag s = stackToNbt(stack);
            s.put("slot", integer(slot));
            ender.push_back(std::move(s));
        }
        root.put("enderChest", NbtTag::ofList(std::move(ender)));
    }
    {
        NbtTag rules = NbtTag::compound();
        for (const auto& [name, value] : save.gameRules) rules.put(name, NbtTag::ofString(value));
        root.put("gameRules", std::move(rules));
        root.put("difficulty", integer(save.difficulty));
        NbtTag stats = NbtTag::compound();
        for (const auto& [name, value] : save.stats) stats.put(name, NbtTag::ofInteger(NbtTag::Type::Long, value));
        root.put("stats", std::move(stats));
        NbtTag done = NbtTag::compound();
        for (const std::string& id : save.advancements) done.put(id, integer(1));
        root.put("advancements", std::move(done));
        // What the mods keep for this world (falcon/game/mod_player.hpp): by mod id a small key/value store, with the shape it is written in, so that a
        // later Falcon can read it differently and a save from before any of it reads as a world where no mod has kept anything.
        {
            NbtTag mods = NbtTag::compound();
            for (const auto& [mod, entries] : save.modData) {
                if (entries.empty()) continue;
                NbtTag values = NbtTag::compound();
                for (const auto& [key, value] : entries) values.put(key, NbtTag::ofString(value));
                mods.put(mod, std::move(values));
            }
            NbtTag data = NbtTag::compound();
            data.put("version", integer(kModDataVersion)).put("mods", std::move(mods));
            root.put("modData", std::move(data));
        }
        if (save.mobs.type == NbtTag::Type::Compound) root.put("mobs", save.mobs);
        root.put("dayTime", NbtTag::ofInteger(NbtTag::Type::Long, save.dayTime));
        root.put("dimension", integer(save.dimension));
        root.put("dragonState", integer(save.dragonState));
        root.put("gameTime", NbtTag::ofInteger(NbtTag::Type::Long, save.gameTime));
        {  // (the chunks lived in, as a list of x, z and the ticks: ChunkAccess.inhabitedTime is saved with each chunk in the game)
            std::vector<NbtTag> lived;
            for (const auto& [pos, ticks] : save.inhabited) {
                NbtTag t = NbtTag::compound();
                t.put("x", integer(pos.x)).put("z", integer(pos.z)).put("ticks", NbtTag::ofInteger(NbtTag::Type::Long, ticks));
                lived.push_back(std::move(t));
            }
            root.put("inhabited", NbtTag::ofList(std::move(lived)));
        }
        // The weather (ServerLevelData's own: whether it rains and thunders, and when that changes).
        NbtTag weatherTag = NbtTag::compound();
        weatherTag.put("raining", NbtTag::ofBool(save.weatherRaining)).put("thundering", NbtTag::ofBool(save.weatherThundering));
        weatherTag.put("rainTime", integer(save.rainTime)).put("thunderTime", integer(save.thunderTime)).put("clearWeatherTime", integer(save.clearWeatherTime));
        root.put("weather", std::move(weatherTag));
    }
    return root;
}

// What saveToNbt() writes, back. (The edits of a version 1 save are read by the caller: they were inside this compound.)
void loadSaveNbt(const NbtTag& root, WorldSave& loaded) {
    if (const NbtTag* p = root.get("player"); p != nullptr && p->type == NbtTag::Type::Compound) {
        loaded.hasPlayer = true;
        SavedPlayer& s = loaded.player;
        s.x = p->getDouble("x");
        s.y = p->getDouble("y");
        s.z = p->getDouble("z");
        s.yaw = static_cast<float>(p->getDouble("yaw"));
        s.pitch = static_cast<float>(p->getDouble("pitch"));
        s.flying = p->getBool("flying");
        s.health = static_cast<float>(p->getDouble("health", 20.0));
        s.food = static_cast<int>(p->getInt("food", 20));
        s.saturation = static_cast<float>(p->getDouble("saturation", 5.0));
        s.level = static_cast<int>(p->getInt("level", 0));
        s.progress = static_cast<float>(p->getDouble("progress", 0.0));
        s.selectedSlot = static_cast<int>(p->getInt("selected", 0));
        s.gameType = static_cast<int>(p->getInt("gameType", -1));
        if (p->contains("enchantmentSeed")) {
            s.hasEnchantmentSeed = true;
            s.enchantmentSeed = static_cast<int>(p->getInt("enchantmentSeed", 0));
        }
        if (const NbtTag* death = p->get("lastDeath"); death != nullptr) {
            s.lastDeath = {true, static_cast<int>(death->getInt("dimension", 0)), static_cast<int>(death->getInt("x", 0)), static_cast<int>(death->getInt("y", 0)),
                           static_cast<int>(death->getInt("z", 0))};
        }
        if (const NbtTag* inv = p->get("inventory"); inv != nullptr) {
            for (const NbtTag& slot : inv->items) {
                ItemStack stack = stackFromNbt(slot);
                if (!stack.isEmpty()) s.inventory.emplace_back(static_cast<int>(slot.getInt("slot", 0)), std::move(stack));
            }
        }
        if (const NbtTag* effects = p->get("effects"); effects != nullptr) {
            for (const NbtTag& t : effects->items) {
                SavedEffect e;
                if (const NbtTag* id = t.get("id"); id != nullptr) e.id = id->text;
                if (e.id.empty()) continue;
                e.duration = static_cast<int>(t.getInt("duration", 0));
                e.amplifier = static_cast<int>(t.getInt("amplifier", 0));
                e.showIcon = t.getBool("showIcon", true);
                e.ambient = t.getBool("ambient", false);
                s.effects.push_back(std::move(e));
            }
        }
    }
    if (const NbtTag* rules = root.get("gameRules"); rules != nullptr && rules->type == NbtTag::Type::Compound) {
        for (const auto& [name, value] : rules->fields) loaded.gameRules[name] = value.text;
    }
    loaded.difficulty = static_cast<int>(root.getInt("difficulty", -1));
    if (const NbtTag* stats = root.get("stats"); stats != nullptr && stats->type == NbtTag::Type::Compound) {
        for (const auto& [name, value] : stats->fields) loaded.stats[name] = value.integer;
    }
    if (const NbtTag* done = root.get("advancements"); done != nullptr && done->type == NbtTag::Type::Compound) {
        for (const auto& field : done->fields) loaded.advancements.push_back(field.first);
    }
    if (const NbtTag* data = root.get("modData"); data != nullptr && data->type == NbtTag::Type::Compound) {
        const auto version = data->getInt("version", 0);
        if (version > kModDataVersion) {
            falcon::log::line("the mod data of this world was written by a newer Falcon (shape %lld): it is left out\n", static_cast<long long>(version));
        } else if (const NbtTag* mods = data->get("mods"); mods != nullptr && mods->type == NbtTag::Type::Compound) {
            // In through the store, so that a file that carries more than a mod may (a hand-edited one, or one from a build with wider caps) is cut down
            // to the same caps as it is written with, instead of being loaded whole.
            ModWorldStore store;
            for (const auto& [mod, values] : mods->fields) {
                if (values.type != NbtTag::Type::Compound) continue;
                for (const auto& [key, value] : values.fields) {
                    if (value.type != NbtTag::Type::String) continue;
                    store.set(mod, key, value.text);
                }
            }
            loaded.modData = store.data();
        }
    }
    loaded.dayTime = root.getInt("dayTime", -1);
    loaded.dimension = static_cast<int>(root.getInt("dimension", 0));
    loaded.dragonState = static_cast<int>(root.getInt("dragonState", 0));
    if (const NbtTag* weatherTag = root.get("weather"); weatherTag != nullptr && weatherTag->type == NbtTag::Type::Compound) {
        loaded.hasWeather = true;
        loaded.weatherRaining = weatherTag->getBool("raining", false);
        loaded.weatherThundering = weatherTag->getBool("thundering", false);
        loaded.rainTime = static_cast<int>(weatherTag->getInt("rainTime", 0));
        loaded.thunderTime = static_cast<int>(weatherTag->getInt("thunderTime", 0));
        loaded.clearWeatherTime = static_cast<int>(weatherTag->getInt("clearWeatherTime", 0));
    }
    if (const NbtTag* mobs = root.get("mobs"); mobs != nullptr) loaded.mobs = *mobs;
    loaded.gameTime = root.getInt("gameTime", 0);
    if (const NbtTag* lived = root.get("inhabited"); lived != nullptr && lived->type == NbtTag::Type::List) {  // (a save from before version 8 has none)
        for (const NbtTag& t : lived->items) loaded.inhabited[ChunkPos{static_cast<int>(t.getInt("x", 0)), static_cast<int>(t.getInt("z", 0))}] = t.getInt("ticks", 0);
    }
    if (const NbtTag* items = root.get("items"); items != nullptr) {
        for (const NbtTag& t : items->items) {
            ItemStack stack = stackFromNbt(t);
            if (stack.isEmpty()) continue;
            ItemEntity e;
            e.stack = std::move(stack);
            e.x = e.xo = t.getDouble("x");
            e.y = e.yo = t.getDouble("y");
            e.z = e.zo = t.getDouble("z");
            e.vx = t.getDouble("vx");
            e.vy = t.getDouble("vy");
            e.vz = t.getDouble("vz");
            e.age = static_cast<int>(t.getInt("age", 0));
            e.pickupDelay = static_cast<int>(t.getInt("pickupDelay", 0));
            e.bobOffset = static_cast<float>(t.getDouble("bob"));
            e.portalCooldown = static_cast<int>(t.getInt("portalCooldown", 0));
            e.portalArrival = t.getBool("portalArrival");
            e.thrower = static_cast<ItemEntity::Thrower>(std::clamp<std::int64_t>(t.getInt("thrower", 0), 0, 2));
            loaded.items.push_back(std::move(e));
        }
    }
    if (const NbtTag* orbs = root.get("orbs"); orbs != nullptr && orbs->type == NbtTag::Type::List) {
        for (const NbtTag& t : orbs->items) {
            XpOrb orb;
            orb.value = static_cast<int>(t.getInt("value", 1));
            orb.count = static_cast<int>(t.getInt("count", 1));
            if (orb.value <= 0 || orb.count <= 0) continue;
            orb.x = orb.xo = t.getDouble("x");
            orb.y = orb.yo = t.getDouble("y");
            orb.z = orb.zo = t.getDouble("z");
            orb.vx = t.getDouble("vx");
            orb.vy = t.getDouble("vy");
            orb.vz = t.getDouble("vz");
            orb.age = static_cast<int>(t.getInt("age", 0));
            loaded.orbs.push_back(orb);
        }
    }
    if (const NbtTag* boats = root.get("boats"); boats != nullptr && boats->type == NbtTag::Type::List) {
        for (const NbtTag& t : boats->items) {
            SavedBoat b;
            b.type = t.getString("type");
            if (b.type.empty()) continue;
            b.x = t.getDouble("x");
            b.y = t.getDouble("y");
            b.z = t.getDouble("z");
            b.yaw = static_cast<float>(t.getDouble("yaw"));
            b.vx = t.getDouble("vx");
            b.vy = t.getDouble("vy");
            b.vz = t.getDouble("vz");
            b.deltaRotation = static_cast<float>(t.getDouble("deltaRotation"));
            if (const NbtTag* items = t.get("items"); items != nullptr) {
                for (const NbtTag& slot : items->items) {
                    ItemStack stack = stackFromNbt(slot);
                    if (!stack.isEmpty()) b.items.emplace_back(static_cast<int>(slot.getInt("slot", 0)), std::move(stack));
                }
            }
            b.portalCooldown = static_cast<int>(t.getInt("portalCooldown", 0));
            b.portalArrival = t.getBool("portalArrival");
            loaded.boats.push_back(std::move(b));
        }
    }
    if (const NbtTag* minecarts = root.get("minecarts"); minecarts != nullptr && minecarts->type == NbtTag::Type::List) {
        for (const NbtTag& t : minecarts->items) {
            SavedMinecart c;
            c.type = t.getString("type");
            if (c.type.empty()) continue;
            c.x = t.getDouble("x");
            c.y = t.getDouble("y");
            c.z = t.getDouble("z");
            c.yaw = static_cast<float>(t.getDouble("yaw"));
            c.vx = t.getDouble("vx");
            c.vy = t.getDouble("vy");
            c.vz = t.getDouble("vz");
            c.fuel = static_cast<int>(t.getInt("fuel", 0));
            c.fuse = static_cast<int>(t.getInt("fuse", -1));
            c.command = t.getString("command");
            c.hopperEnabled = t.getBool("Enabled", true);  // (an older save has no flag: a hopper cart is on)
            c.pushX = t.getDouble("pushX");
            c.pushZ = t.getDouble("pushZ");
            if (const NbtTag* items = t.get("items"); items != nullptr && items->type == NbtTag::Type::List) {
                for (const NbtTag& item : items->items) {
                    const std::int64_t slot = item.getInt("slot", -1);
                    if (slot < 0 || slot >= 27) continue;  // (a chest cart has 27 slots, MinecartChest.getContainerSize)
                    if (c.items.size() <= static_cast<std::size_t>(slot)) c.items.resize(static_cast<std::size_t>(slot) + 1);
                    c.items[static_cast<std::size_t>(slot)] = stackFromNbt(item);
                }
            }
            c.portalCooldown = static_cast<int>(t.getInt("portalCooldown", 0));
            c.portalArrival = t.getBool("portalArrival");
            loaded.minecarts.push_back(std::move(c));
        }
    }
    if (const NbtTag* hangings = root.get("hangings"); hangings != nullptr && hangings->type == NbtTag::Type::List) {
        for (const NbtTag& t : hangings->items) {
            SavedHanging h;
            h.kind = t.getString("kind");
            if (h.kind != "painting" && h.kind != "item_frame" && h.kind != "glow_item_frame") continue;
            h.variant = t.getString("variant");
            h.x = static_cast<int>(t.getInt("x", 0));
            h.y = static_cast<int>(t.getInt("y", 0));
            h.z = static_cast<int>(t.getInt("z", 0));
            h.facing = static_cast<int>(t.getInt("facing", 0)) & 3;
            h.rotation = static_cast<int>(t.getInt("rotation", 0)) & 7;
            h.item = stackFromNbt(t);  // (the frame's item sits in the same compound)
            loaded.hangings.push_back(std::move(h));
        }
    }
    if (const NbtTag* stands = root.get("stands"); stands != nullptr && stands->type == NbtTag::Type::List) {
        for (const NbtTag& t : stands->items) {
            SavedStand s;
            s.x = t.getDouble("x");
            s.y = t.getDouble("y");
            s.z = t.getDouble("z");
            s.yaw = static_cast<float>(t.getDouble("yaw"));
            s.flags = static_cast<int>(t.getInt("flags", 0));
            if (const NbtTag* worn = t.get("worn"); worn != nullptr && worn->type == NbtTag::Type::List) {
                for (const NbtTag& item : worn->items) {
                    const std::int64_t slot = item.getInt("slot", -1);
                    if (slot < 0 || slot >= static_cast<std::int64_t>(s.slots.size())) continue;
                    s.slots[static_cast<std::size_t>(slot)] = stackFromNbt(item);
                }
            }
            loaded.stands.push_back(std::move(s));
        }
    }
    if (const NbtTag* modEntities = root.get("modEntities"); modEntities != nullptr && modEntities->type == NbtTag::Type::List) {
        for (const NbtTag& t : modEntities->items) {
            SavedModEntity e;
            e.modId = t.getString("mod");
            if (e.modId.empty()) continue;  // (an entity no mod owns is nobody's to put back)
            e.type = t.getString("type");
            e.tag = static_cast<int>(t.getInt("tag", 0));
            e.x = t.getDouble("x");
            e.y = t.getDouble("y");
            e.z = t.getDouble("z");
            e.vx = t.getDouble("vx");
            e.vy = t.getDouble("vy");
            e.vz = t.getDouble("vz");
            e.yaw = static_cast<float>(t.getDouble("yaw"));
            e.pitch = static_cast<float>(t.getDouble("pitch"));
            e.width = static_cast<float>(t.getDouble("width", 0.6));
            e.height = static_cast<float>(t.getDouble("height", 1.8));
            e.scale = static_cast<float>(t.getDouble("scale", 1.0));
            e.gravity = static_cast<float>(t.getDouble("gravity", 0.08));
            e.drag = static_cast<float>(t.getDouble("drag", 0.91));
            e.health = static_cast<float>(t.getDouble("health", 20.0));
            e.maxHealth = static_cast<float>(t.getDouble("maxHealth", 20.0));
            e.age = static_cast<int>(t.getInt("age", 0));
            e.lifetime = static_cast<int>(t.getInt("lifetime", -1));
            e.glowing = t.getBool("glowing", false);
            e.noGravity = t.getBool("noGravity", false);
            e.noCollision = t.getBool("noCollision", false);
            const std::string model = t.getString("model", "none");
            e.modelKind = model == "item" ? ModEntityModelKind::Item : model == "block" ? ModEntityModelKind::Block : model == "custom" ? ModEntityModelKind::Custom : ModEntityModelKind::None;
            e.modelName = t.getString("modelName");
            if (e.modelKind == ModEntityModelKind::Custom) {
                if (const NbtTag* shape = t.get("modelData"); shape != nullptr && shape->type == NbtTag::Type::Compound) {
                    e.model.texture = shape->getString("texture");
                    if (const NbtTag* parts = shape->get("parts"); parts != nullptr && parts->type == NbtTag::Type::List) {
                        for (const NbtTag& p : parts->items) {
                            ModModelPart part;
                            part.name = p.getString("name");
                            readFloatList(p.get("pivot"), part.pivot);
                            readFloatList(p.get("rotation"), part.rotation);
                            readFloatList(p.get("origin"), part.origin);
                            readFloatList(p.get("size"), part.size);
                            part.texture = p.getString("texture");
                            readFloatList(p.get("tint"), part.tint);
                            readFloatList(p.get("uv"), part.uv);
                            readFloatList(p.get("textureSize"), part.textureSize);
                            e.model.parts.push_back(std::move(part));
                        }
                    }
                }
                if (e.model.parts.empty()) e.modelKind = ModEntityModelKind::None;  // (nothing to draw: no model at all)
            }
            if (const NbtTag* state = t.get("state"); state != nullptr) e.state = *state;
            loaded.modEntities.push_back(std::move(e));
        }
    }
    if (const NbtTag* s = root.get("signs"); s != nullptr && s->type == NbtTag::Type::List) loaded.signs = *s;
    if (const NbtTag* s = root.get("structureBlocks"); s != nullptr && s->type == NbtTag::Type::List) loaded.structureBlocks = *s;
    if (const NbtTag* c = root.get("containers"); c != nullptr && c->type == NbtTag::Type::List) loaded.containers = *c;
    if (const NbtTag* m = root.get("maps"); m != nullptr && m->type == NbtTag::Type::List) loaded.maps = *m;
    if (const NbtTag* s = root.get("sculk"); s != nullptr && s->type == NbtTag::Type::List) loaded.sculk = *s;
    if (const NbtTag* ender = root.get("enderChest"); ender != nullptr) {
        for (const NbtTag& slot : ender->items) {
            ItemStack stack = stackFromNbt(slot);
            if (!stack.isEmpty()) loaded.enderChest.emplace_back(static_cast<int>(slot.getInt("slot", 0)), std::move(stack));
        }
    }
}

}  // namespace

std::string writeWorldSave(const std::filesystem::path& file, const WorldSave& save, WorldEdits& edits, const BlockRegistry& registry) {
    const std::vector<unsigned char> bytes = wrap(kSaveMagic, serializeNbt(saveToNbt(save), ""));
    // Keep the previous save as a spare, then put the new one in its place.
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (std::filesystem::exists(file, ec)) {
        std::filesystem::copy_file(file, file.parent_path() / (file.filename().string() + "_old"), std::filesystem::copy_options::overwrite_existing, ec);
    }
    const std::string error = writeFileAtomically(file, bytes);
    if (!error.empty()) return error;
    return edits.saveRegions(editsDirectory(file), registry);
}

bool readWorldSave(const std::filesystem::path& file, WorldSave& save, WorldEdits& edits, const BlockRegistry& registry, std::string& error) {
    error.clear();
    enum class Kind { Missing, Damaged, Legacy, Current };
    const auto readAt = [&](const std::filesystem::path& path, bool& existed, WorldSave& loaded, bool& legacy) -> Kind {
        existed = false;
        std::vector<unsigned char> bytes;
        if (!readFile(path, bytes)) return Kind::Missing;
        existed = true;
        if (bytes.size() >= kSaveMagic.size() && std::equal(kSaveMagic.begin(), kSaveMagic.end(), bytes.begin())) {
            std::vector<unsigned char> raw;
            if (!unwrap(bytes, kSaveMagic, raw)) return Kind::Damaged;
            const auto root = parseNbt(raw);
            if (!root || root->type != NbtTag::Type::Compound) return Kind::Damaged;
            if (root->getInt("version", 0) > WorldSave::kVersion) return Kind::Damaged;  // made by a newer Falcon
            loadSaveNbt(*root, loaded);
            legacy = false;
            return Kind::Current;
        }
        // The form before the region files: gzip-wrapped NBT with the edits inside it.
        const auto root = parseNbt(bytes);
        if (!root || root->type != NbtTag::Type::Compound) return Kind::Damaged;
        if (root->getInt("version", 0) > WorldSave::kVersion) return Kind::Damaged;
        loadSaveNbt(*root, loaded);
        if (const NbtTag* e = root->get("edits"); e != nullptr) {
            if (!edits.fromNbt(*e, registry)) return Kind::Damaged;
        }
        legacy = true;
        return Kind::Legacy;
    };
    const auto finish = [&](WorldSave&& loaded, bool legacy, bool fromPrimary) {
        if (legacy) {
            if (fromPrimary) {
                // Ported at once, so a world in the old form is only read that way once. (The old file is kept as falcon_save.dat_old.)
                const std::string ported = writeWorldSave(file, loaded, edits, registry);
                if (ported.empty()) {
                    falcon::log::line("ported the world save to the region format\n");
                } else {
                    falcon::log::line("could not port the world save: %s\n", ported.c_str());
                }
            } else {
                falcon::log::line("the save was recovered from its spare; it will be saved in the new format next time\n");
            }
        } else {
            std::string note;
            if (!edits.loadRegions(editsDirectory(file), registry, note)) falcon::log::line("%s\n", note.c_str());
        }
        save = std::move(loaded);
        return true;
    };
    WorldSave loaded;
    bool legacy = false, existed = false;
    Kind kind = readAt(file, existed, loaded, legacy);
    if (kind == Kind::Current || kind == Kind::Legacy) return finish(std::move(loaded), kind == Kind::Legacy, true);
    WorldSave spare;
    bool spareLegacy = false, spareExisted = false;
    kind = readAt(file.parent_path() / (file.filename().string() + "_old"), spareExisted, spare, spareLegacy);
    if (kind == Kind::Current || kind == Kind::Legacy) return finish(std::move(spare), kind == Kind::Legacy, false);
    if (!existed && !spareExisted) return false;  // no save yet
    error = "the save " + file.string() + " is damaged";
    return false;
}

// ---------------------------------------------------------------------------------------------------------------
// The projectiles in flight (Mobs.projectiles)

namespace {

NbtTag doubleTag(double v) {
    NbtTag t;
    t.type = NbtTag::Type::Double;
    t.real = v;
    return t;
}

NbtTag intTag(std::int64_t v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }

const char* shotKindName(Projectile::Kind kind) {
    switch (kind) {
        case Projectile::Kind::Arrow: return "arrow";
        case Projectile::Kind::SmallFireball: return "small_fireball";
        case Projectile::Kind::LargeFireball: return "large_fireball";
        case Projectile::Kind::Fangs: return "fangs";
        case Projectile::Kind::ShulkerBullet: return "shulker_bullet";
        case Projectile::Kind::WitherSkull: return "wither_skull";
        case Projectile::Kind::WindCharge: return "wind_charge";
        case Projectile::Kind::Snowball: return "snowball";
        case Projectile::Kind::Potion: return "potion";
        case Projectile::Kind::Spit: return "spit";
        case Projectile::Kind::Trident: return "trident";
        case Projectile::Kind::DragonFireball: return "dragon_fireball";
    }
    return "arrow";
}

Projectile::Kind shotKindFromName(const std::string& name) {
    for (int k = 0; k <= static_cast<int>(Projectile::Kind::DragonFireball); ++k) {
        const auto kind = static_cast<Projectile::Kind>(k);
        if (name == shotKindName(kind)) return kind;
    }
    return Projectile::Kind::Arrow;
}

}  // namespace

NbtTag projectilesToNbt(const std::vector<Projectile>& shots) {
    std::vector<NbtTag> list;
    for (const Projectile& p : shots) {
        if (p.age >= 100000) continue;  // (gone)
        NbtTag t = NbtTag::compound();
        t.put("kind", NbtTag::ofString(shotKindName(p.kind)));
        t.put("x", doubleTag(p.x));
        t.put("y", doubleTag(p.y));
        t.put("z", doubleTag(p.z));
        t.put("vx", doubleTag(p.vx));
        t.put("vy", doubleTag(p.vy));
        t.put("vz", doubleTag(p.vz));
        t.put("age", intTag(p.age));
        t.put("stuck", intTag(p.stuck));
        t.put("blockX", intTag(p.inBlock[0]));
        t.put("blockY", intTag(p.inBlock[1]));
        t.put("blockZ", intTag(p.inBlock[2]));
        t.put("flightX", doubleTag(p.flight[0]));
        t.put("flightY", doubleTag(p.flight[1]));
        t.put("flightZ", doubleTag(p.flight[2]));
        t.put("warmup", intTag(p.warmup));
        t.put("damage", doubleTag(p.damage));
        t.put("owner", intTag(p.ownerId));
        t.put("crossbow", NbtTag::ofBool(p.fromCrossbow));
        t.put("shotX", doubleTag(p.shotX));
        t.put("shotZ", doubleTag(p.shotZ));
        t.put("knockback", doubleTag(p.knockback));
        t.put("pierce", intTag(p.pierce));
        t.put("flame", NbtTag::ofBool(p.flame));
        t.put("crit", NbtTag::ofBool(p.crit));
        t.put("spectral", NbtTag::ofBool(p.spectral));
        if (!p.effects.empty()) {
            std::vector<NbtTag> effects;
            for (const MobEffectSpec& e : p.effects) {
                NbtTag fx = NbtTag::compound();
                fx.put("id", NbtTag::ofString(e.id));
                fx.put("duration", intTag(e.duration));
                fx.put("amplifier", intTag(e.amplifier));
                fx.put("showIcon", NbtTag::ofBool(e.showIcon));
                fx.put("probability", doubleTag(e.probability));
                effects.push_back(std::move(fx));
            }
            t.put("effects", NbtTag::ofList(std::move(effects)));
        }
        if (!p.pickup.isEmpty()) t.put("pickup", stackToNbt(p.pickup));
        t.put("portalCooldown", intTag(p.portalCooldown));
        t.put("portalArrival", NbtTag::ofBool(p.portalArrival));
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

std::vector<Projectile> projectilesFromNbt(const NbtTag& list) {
    std::vector<Projectile> out;
    for (const NbtTag& t : list.items) {
        Projectile p;
        p.kind = shotKindFromName(t.getString("kind"));
        p.x = p.xo = t.getDouble("x");
        p.y = p.yo = t.getDouble("y");
        p.z = p.zo = t.getDouble("z");
        p.vx = t.getDouble("vx");
        p.vy = t.getDouble("vy");
        p.vz = t.getDouble("vz");
        p.age = static_cast<int>(t.getInt("age"));
        p.stuck = static_cast<int>(t.getInt("stuck"));
        p.inBlock = {static_cast<int>(t.getInt("blockX")), static_cast<int>(t.getInt("blockY")), static_cast<int>(t.getInt("blockZ"))};
        p.flight = {t.getDouble("flightX"), t.getDouble("flightY"), t.getDouble("flightZ")};
        p.warmup = static_cast<int>(t.getInt("warmup"));
        p.damage = static_cast<float>(t.getDouble("damage", 2.0));
        p.ownerId = static_cast<int>(t.getInt("owner"));
        p.fromCrossbow = t.getBool("crossbow");
        p.shotX = t.getDouble("shotX");
        p.shotZ = t.getDouble("shotZ");
        p.knockback = static_cast<float>(t.getDouble("knockback"));
        p.pierce = static_cast<int>(t.getInt("pierce"));
        p.flame = t.getBool("flame");
        p.crit = t.getBool("crit");
        p.spectral = t.getBool("spectral");
        if (const NbtTag* effects = t.get("effects"); effects != nullptr) {
            for (const NbtTag& fx : effects->items) {
                MobEffectSpec spec;
                spec.id = fx.getString("id");
                spec.duration = static_cast<int>(fx.getInt("duration"));
                spec.amplifier = static_cast<int>(fx.getInt("amplifier"));
                spec.showIcon = fx.getBool("showIcon", true);
                spec.probability = static_cast<float>(fx.getDouble("probability", 1.0));
                p.effects.push_back(spec);
            }
        }
        if (const NbtTag* pickup = t.get("pickup"); pickup != nullptr) p.pickup = stackFromNbt(*pickup);
        p.portalCooldown = static_cast<int>(t.getInt("portalCooldown"));
        p.portalArrival = t.getBool("portalArrival");
        p.id = -static_cast<int>(out.size()) - 2;  // (negative: no id a session hands out is one of these)
        out.push_back(std::move(p));
    }
    return out;
}

}  // namespace falcon