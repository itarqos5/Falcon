#include "falcon/world/chunk_cache.hpp"

#include <stb_image.h>  // (only the declarations: stbi_zlib_decode_malloc)

#include <algorithm>
#include <cstdlib>
#include <cstring>

// stb_image_write.h compiles its zlib compressor into image.cpp with external linkage; it is declared here to be used.
extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace falcon {

namespace {

// 1: sections and biomes. 2: the same, then the containers a structure left with a loot table to roll (Chunk::pendingLoot).
// 3: the same, then the mobs the structures put there (Chunk::pendingMobs).
constexpr unsigned char kFormat = 3;

void put16(std::vector<unsigned char>& out, unsigned v) {
    out.push_back(static_cast<unsigned char>(v & 0xFF));
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
}
void put32(std::vector<unsigned char>& out, unsigned v) {
    put16(out, v & 0xFFFF);
    put16(out, (v >> 16) & 0xFFFF);
}
void put64(std::vector<unsigned char>& out, std::uint64_t v) {
    put32(out, static_cast<unsigned>(v & 0xFFFFFFFFu));
    put32(out, static_cast<unsigned>(v >> 32));
}

struct Reader {
    const unsigned char* p;
    const unsigned char* end;
    bool bad = false;
    unsigned u8() {
        if (p >= end) { bad = true; return 0; }
        return *p++;
    }
    unsigned u16() {
        const unsigned lo = u8();
        return lo | (u8() << 8);
    }
    unsigned u32() {
        const unsigned lo = u16();
        return lo | (u16() << 16);
    }
    std::uint64_t u64() {
        const std::uint64_t lo = u32();
        return lo | (static_cast<std::uint64_t>(u32()) << 32);
    }
    void bytes(unsigned char* dst, std::size_t n) {
        if (static_cast<std::size_t>(end - p) < n) { bad = true; return; }
        std::memcpy(dst, p, n);
        p += n;
    }
};

}  // namespace

std::vector<unsigned char> ChunkCache::compress(const Chunk& chunk) {
    // Raw form: for each section its kind (0 air, then the Packing + 1), and what it needs; then whether there are biomes, and them.
    std::vector<unsigned char> raw;
    raw.reserve(16 * 1024);
    raw.push_back(kFormat);
    for (const SectionPtr& s : chunk.sections) {
        if (!s) {
            raw.push_back(0);
            continue;
        }
        raw.push_back(static_cast<unsigned char>(static_cast<int>(s->packing) + 1));
        switch (s->packing) {
            case Packing::Uniform: put16(raw, static_cast<unsigned>(s->uniform)); break;
            case Packing::Nibble:
            case Packing::Byte: {
                put16(raw, static_cast<unsigned>(s->palette.size()));
                for (const Block b : s->palette) put16(raw, static_cast<unsigned>(b));
                const std::size_t n = s->packing == Packing::Nibble ? 2048 : 4096;
                raw.insert(raw.end(), s->data.get(), s->data.get() + n);
                break;
            }
            case Packing::Wide: raw.insert(raw.end(), s->data.get(), s->data.get() + 8192); break;
        }
    }
    raw.push_back(chunk.biomes ? 1 : 0);
    if (chunk.biomes) raw.insert(raw.end(), chunk.biomes->ids.begin(), chunk.biomes->ids.end());
    // Format 2: the pending loot containers (world position, seed, loot table path).
    put32(raw, static_cast<unsigned>(chunk.pendingLoot.size()));
    for (const PendingLoot& loot : chunk.pendingLoot) {
        put32(raw, static_cast<unsigned>(loot.x));
        put32(raw, static_cast<unsigned>(loot.y));
        put32(raw, static_cast<unsigned>(loot.z));
        put64(raw, static_cast<std::uint64_t>(loot.seed));
        raw.push_back(loot.hasSeed ? 1 : 0);
        put16(raw, static_cast<unsigned>(loot.table.size()));
        raw.insert(raw.end(), loot.table.begin(), loot.table.end());
    }

    put32(raw, static_cast<unsigned>(chunk.pendingMobs.size()));
    const auto text = [&raw](const std::string& s) {
        put16(raw, static_cast<unsigned>(s.size()));
        raw.insert(raw.end(), s.begin(), s.end());
    };
    for (const PendingMob& mob : chunk.pendingMobs) {
        put64(raw, std::bit_cast<std::uint64_t>(mob.x));
        put64(raw, std::bit_cast<std::uint64_t>(mob.y));
        put64(raw, std::bit_cast<std::uint64_t>(mob.z));
        put32(raw, static_cast<unsigned>(mob.age));
        raw.push_back(mob.persistent ? 1 : 0);
        text(mob.id);
        text(mob.profession);
        text(mob.mainHand);
        text(mob.color);
        for (const std::string& worn : mob.armor) text(worn);
        for (const float angle : mob.pose) put32(raw, std::bit_cast<std::uint32_t>(angle));
        put32(raw, std::bit_cast<std::uint32_t>(mob.yaw));
    }

    int length = 0;
    unsigned char* deflated = stbi_zlib_compress(raw.data(), static_cast<int>(raw.size()), &length, 6);
    if (deflated == nullptr) return raw;  // (cannot happen in practice) kept as it is, marked by its first byte being the format
    std::vector<unsigned char> out;
    out.reserve(static_cast<std::size_t>(length) + 5);
    out.push_back(0xD5);  // deflated
    put16(out, static_cast<unsigned>(raw.size() & 0xFFFF));
    put16(out, static_cast<unsigned>(raw.size() >> 16));
    out.insert(out.end(), deflated, deflated + length);
    std::free(deflated);  // (STBIW_FREE is free)
    return out;
}

std::shared_ptr<Chunk> ChunkCache::decompress(const std::vector<unsigned char>& bytes) {
    std::vector<unsigned char> raw;
    if (!bytes.empty() && bytes[0] == 0xD5 && bytes.size() > 5) {
        int length = 0;
        char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(bytes.data() + 5), static_cast<int>(bytes.size() - 5), &length);
        if (inflated == nullptr) return nullptr;
        raw.assign(reinterpret_cast<unsigned char*>(inflated), reinterpret_cast<unsigned char*>(inflated) + length);
        std::free(inflated);
    } else {
        raw = bytes;
    }
    Reader r{raw.data(), raw.data() + raw.size()};
    const unsigned format = r.u8();
    if (format < 1 || format > kFormat) return nullptr;
    auto chunk = std::make_shared<Chunk>();
    for (SectionPtr& slot : chunk->sections) {
        const unsigned kind = r.u8();
        if (kind == 0) continue;
        auto s = std::make_shared<SectionData>();
        s->packing = static_cast<Packing>(kind - 1);
        switch (s->packing) {
            case Packing::Uniform: s->uniform = static_cast<Block>(r.u16()); break;
            case Packing::Nibble:
            case Packing::Byte: {
                const unsigned count = r.u16();
                s->palette.resize(count);
                for (unsigned i = 0; i < count; ++i) s->palette[i] = static_cast<Block>(r.u16());
                const std::size_t n = s->packing == Packing::Nibble ? 2048 : 4096;
                s->data = std::make_unique<std::uint8_t[]>(n);
                r.bytes(s->data.get(), n);
                break;
            }
            case Packing::Wide:
                s->data = std::make_unique<std::uint8_t[]>(8192);
                r.bytes(s->data.get(), 8192);
                break;
            default: return nullptr;
        }
        slot = std::move(s);
    }
    if (r.u8() == 1) {
        auto grid = std::make_shared<BiomeGrid>();
        r.bytes(grid->ids.data(), grid->ids.size());
        chunk->biomes = std::move(grid);
    }
    if (format >= 2) {
        const unsigned count = r.u32();
        if (count > 4096) return nullptr;  // (a chunk larger than this cache record is not one this program wrote)
        for (unsigned i = 0; i < count && !r.bad; ++i) {
            PendingLoot loot;
            loot.x = static_cast<int>(r.u32());
            loot.y = static_cast<int>(r.u32());
            loot.z = static_cast<int>(r.u32());
            loot.seed = static_cast<std::int64_t>(r.u64());
            loot.hasSeed = r.u8() != 0;
            const unsigned n = r.u16();
            if (n > 512) { r.bad = true; break; }
            loot.table.resize(n);
            r.bytes(reinterpret_cast<unsigned char*>(loot.table.data()), n);
            if (!r.bad) chunk->pendingLoot.push_back(std::move(loot));
        }
    }
    if (format >= 3) {
        const unsigned mobs = r.u32();
        if (mobs > 4096) return nullptr;
        const auto text = [&r](std::string& s) {
            const unsigned n = r.u16();
            if (n > 512) { r.bad = true; return; }
            s.resize(n);
            r.bytes(reinterpret_cast<unsigned char*>(s.data()), n);
        };
        for (unsigned i = 0; i < mobs && !r.bad; ++i) {
            PendingMob mob;
            mob.x = std::bit_cast<double>(r.u64());
            mob.y = std::bit_cast<double>(r.u64());
            mob.z = std::bit_cast<double>(r.u64());
            mob.age = static_cast<int>(r.u32());
            mob.persistent = r.u8() != 0;
            text(mob.id);
            text(mob.profession);
            text(mob.mainHand);
            text(mob.color);
            for (std::string& worn : mob.armor) text(worn);
            for (float& angle : mob.pose) angle = std::bit_cast<float>(static_cast<std::uint32_t>(r.u32()));
            mob.yaw = std::bit_cast<float>(static_cast<std::uint32_t>(r.u32()));
            if (!r.bad) chunk->pendingMobs.push_back(std::move(mob));
        }
    }
    return r.bad ? nullptr : chunk;
}

void ChunkCache::hold(ChunkPos pos, std::shared_ptr<Chunk> chunk) {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry& e = entries_[pos];
    packedBytes_ -= e.packed.size();
    e.packed.clear();
    e.held = std::move(chunk);
}

void ChunkCache::pack(ChunkPos pos) {
    std::shared_ptr<Chunk> chunk;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(pos);
        if (it == entries_.end() || !it->second.held) return;  // taken back (or forgotten) before its turn came
        chunk = it->second.held;
    }
    std::vector<unsigned char> packed = compress(*chunk);  // the slow part, outside the lock
    packed.shrink_to_fit();
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(pos);
    if (it == entries_.end() || it->second.held != chunk) return;  // changed meanwhile
    packedBytes_ += packed.size();
    it->second.packed = std::move(packed);
    it->second.held.reset();
}

std::shared_ptr<Chunk> ChunkCache::take(ChunkPos pos) {
    Entry e;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(pos);
        if (it == entries_.end()) return nullptr;
        e = std::move(it->second);
        packedBytes_ -= e.packed.size();
        entries_.erase(it);
    }
    if (e.held) {
        auto chunk = std::make_shared<Chunk>();
        chunk->sections = e.held->sections;
        chunk->biomes = e.held->biomes;
        chunk->pendingLoot = e.held->pendingLoot;
        chunk->pendingMobs = e.held->pendingMobs;
        return chunk;  // (no light: it is made again)
    }
    return decompress(e.packed);
}

bool ChunkCache::contains(ChunkPos pos) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.contains(pos);
}

void ChunkCache::trim(ChunkPos center) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (packedBytes_ <= budget_) return;
    std::vector<std::pair<long long, ChunkPos>> order;
    order.reserve(entries_.size());
    for (const auto& [pos, e] : entries_) {
        if (e.held) continue;  // not packed yet: leave it, it is on its way
        const long long dx = pos.x - center.x, dz = pos.z - center.z;
        order.push_back({dx * dx + dz * dz, pos});
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });  // furthest first
    for (const auto& [d2, pos] : order) {
        if (packedBytes_ <= budget_) break;
        const auto it = entries_.find(pos);
        packedBytes_ -= it->second.packed.size();
        entries_.erase(it);
    }
}

void ChunkCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    packedBytes_ = 0;
}

std::size_t ChunkCache::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::size_t ChunkCache::packedBytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return packedBytes_;
}

void ChunkCache::setBudget(std::size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    budget_ = bytes;
}

}  // namespace falcon
