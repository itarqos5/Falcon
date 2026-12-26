#include "falcon/world/chunk.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <mutex>

namespace falcon {

void SectionData::copyRow(int x0, int y, int z, int count, Block* dst) const {
    if (packing == Packing::Uniform) {
        std::fill_n(dst, count, uniform);
        return;
    }
    const int base = index(x0, y, z);
    for (int i = 0; i < count; ++i) dst[i] = atIndex(base + i);
}

void SectionData::decode(Block* dst) const {
    switch (packing) {
        case Packing::Uniform:
            std::fill_n(dst, kSectionVolume, uniform);
            break;
        case Packing::Nibble:
            for (int i = 0; i < kSectionVolume; i += 2) {
                const std::uint8_t two = data[static_cast<std::size_t>(i >> 1)];
                dst[i] = palette[two & 15];
                dst[i + 1] = palette[two >> 4];
            }
            break;
        case Packing::Byte:
            for (int i = 0; i < kSectionVolume; ++i) dst[i] = palette[data[static_cast<std::size_t>(i)]];
            break;
        case Packing::Wide:
            if constexpr (std::endian::native == std::endian::little) {
                std::memcpy(dst, data.get(), kSectionVolume * sizeof(Block));
            } else {
                for (int i = 0; i < kSectionVolume; ++i) dst[i] = atIndex(i);
            }
            break;
    }
}

std::size_t SectionData::memoryBytes() const {
    std::size_t bytes = sizeof(SectionData) + palette.capacity() * sizeof(Block);
    switch (packing) {
        case Packing::Uniform: break;
        case Packing::Nibble: bytes += 2048; break;
        case Packing::Byte: bytes += 4096; break;
        case Packing::Wide: bytes += 8192; break;
    }
    return bytes;
}

void SectionBuilder::fillLayers(int y0, int y1, Block b) {
    for (int y = std::max(y0, 0); y < std::min(y1, kSectionSize); ++y) {
        std::fill_n(blocks_.begin() + y * 256, 256, b);
    }
}

void SectionBuilder::load(const SectionPtr& section) {
    if (!section) {
        blocks_.fill(Block::Air);
        return;
    }
    section->decode(blocks_.data());
}

namespace {

void writeWide(std::uint8_t* data, int index, Block block) {
    const auto offset = static_cast<std::size_t>(index) * 2;
    data[offset] = static_cast<std::uint8_t>(stateId(block));
    data[offset + 1] = static_cast<std::uint8_t>(stateId(block) >> 8);
}

void fillWide(SectionData& section, const Block* blocks) {
    section.packing = Packing::Wide;
    section.data = std::make_unique_for_overwrite<std::uint8_t[]>(2 * kSectionVolume);
    if constexpr (std::endian::native == std::endian::little) {
        std::memcpy(section.data.get(), blocks, kSectionVolume * sizeof(Block));
    } else {
        for (int i = 0; i < kSectionVolume; ++i) writeWide(section.data.get(), i, blocks[i]);
    }
}

}  // namespace

SectionPtr SectionBuilder::build() const {
    const Block first = blocks_[0];
    if (std::all_of(blocks_.begin(), blocks_.end(), [first](Block b) { return b == first; })) {
        return first == Block::Air ? nullptr : uniformSection(first);
    }
    // The distinct blocks, in order of first appearance. A bitmap over all 65536 ids would be faster but this runs
    // once per non-uniform section, and the palette stops growing at 257 entries.
    auto section = std::make_shared<SectionData>();
    std::array<std::uint16_t, 65536>* lookup = nullptr;
    thread_local std::array<std::uint16_t, 65536> table;
    lookup = &table;
    std::vector<Block> palette;
    bool overflow = false;
    {
        // 0xFFFF marks "not in the palette"; the table is cleaned up again below.
        static thread_local bool initialised = false;
        if (!initialised) {
            table.fill(0xFFFF);
            initialised = true;
        }
        for (const Block b : blocks_) {
            std::uint16_t& slot = (*lookup)[stateId(b)];
            if (slot == 0xFFFF) {
                if (palette.size() >= 256) {
                    overflow = true;
                    break;
                }
                slot = static_cast<std::uint16_t>(palette.size());
                palette.push_back(b);
            }
        }
        if (overflow) {
            for (const Block b : palette) (*lookup)[stateId(b)] = 0xFFFF;
            // Rare: every block's own id is stored.
            for (const Block b : blocks_) (*lookup)[stateId(b)] = 0xFFFF;
            fillWide(*section, blocks_.data());
            return section;
        }
        if (palette.size() <= 16) {
            section->packing = Packing::Nibble;
            section->data = std::make_unique<std::uint8_t[]>(2048);
            for (int i = 0; i < kSectionVolume; i += 2) {
                const std::uint8_t lo = static_cast<std::uint8_t>((*lookup)[stateId(blocks_[static_cast<std::size_t>(i)])]);
                const std::uint8_t hi = static_cast<std::uint8_t>((*lookup)[stateId(blocks_[static_cast<std::size_t>(i) + 1])]);
                section->data[static_cast<std::size_t>(i >> 1)] = static_cast<std::uint8_t>(lo | (hi << 4));
            }
        } else {
            section->packing = Packing::Byte;
            section->data = std::make_unique<std::uint8_t[]>(4096);
            for (int i = 0; i < kSectionVolume; ++i) {
                section->data[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((*lookup)[stateId(blocks_[static_cast<std::size_t>(i)])]);
            }
        }
        for (const Block b : palette) (*lookup)[stateId(b)] = 0xFFFF;
    }
    section->uniform = palette.front();
    section->palette = std::move(palette);
    return section;
}

SectionPtr uniformSection(Block b) {
    if (b == Block::Air) return nullptr;
    // One shared object per block state.
    static std::mutex mutex;
    static std::unordered_map<std::uint16_t, SectionPtr> shared;
    std::lock_guard<std::mutex> lock(mutex);
    SectionPtr& slot = shared[stateId(b)];
    if (!slot) {
        auto s = std::make_shared<SectionData>();
        s->uniform = b;
        slot = s;
    }
    return slot;
}

SectionPtr sectionWithBlock(const SectionPtr& section, int x, int y, int z, Block b) {
    SectionBuilder builder;
    builder.load(section);
    builder.set(x, y, z, b);
    return builder.build();
}

Block Chunk::at(int x, int y, int z) const {
    if (y < kMinY || y >= kMaxY) return Block::Air;
    const SectionPtr& s = sections[static_cast<std::size_t>(sectionOf(y))];
    return s ? s->at(x, (y - kMinY) & 15, z) : Block::Air;
}

SectionPtr Chunk::snapshotSection(std::size_t index) const {
    const SectionPtr& section = sections[index];
    if (!section || !section->batchPrivate) return section;
    SectionBuilder builder;
    builder.load(section);
    return builder.build();
}

std::size_t Chunk::memoryBytes() const {
    std::size_t bytes = sizeof(Chunk);
    for (const SectionPtr& s : sections) {
        if (s && !s->isUniform()) bytes += s->memoryBytes();  // uniform sections are shared
    }
    return bytes;
}

Chunk* Level::lookupChunk(ChunkPos pos) const {
    const std::size_t slot = static_cast<std::size_t>(((static_cast<std::uint32_t>(pos.x) * 73856093u) ^ (static_cast<std::uint32_t>(pos.z) * 19349663u)) & 7u);
    ChunkCacheEntry& entry = chunkCache_[slot];
    if (entry.valid && entry.x == pos.x && entry.z == pos.z) return entry.chunk;
    const auto it = chunks_.find(pos);
    if (it == chunks_.end()) return nullptr;
    entry.x = pos.x;
    entry.z = pos.z;
    entry.valid = true;
    entry.chunk = it->second.get();
    return entry.chunk;
}

Chunk* Level::chunk(ChunkPos pos) { return lookupChunk(pos); }

const Chunk* Level::chunk(ChunkPos pos) const { return lookupChunk(pos); }

const Chunk* Level::chunkForSnapshot(ChunkPos pos) const {
    const auto it = chunks_.find(pos);
    return it == chunks_.end() ? nullptr : it->second.get();
}

bool Level::isLoaded(int blockX, int blockZ) const { return chunk({chunkOf(blockX), chunkOf(blockZ)}) != nullptr; }

Block Level::block(int x, int y, int z) const {
    const Chunk* c = chunk({chunkOf(x), chunkOf(z)});
    return c != nullptr ? c->at(x & 15, y, z & 15) : Block::Air;
}

bool Level::setBlock(int x, int y, int z, Block b, bool batched) {
    if (y < kMinY || y >= kMaxY) return false;
    Chunk* c = chunk({chunkOf(x), chunkOf(z)});
    if (c == nullptr) return false;
    SectionPtr& s = c->sections[static_cast<std::size_t>(sectionOf(y))];
    const int ly = (y - kMinY) & 15;
    if (!batched) {
        s = sectionWithBlock(s, x & 15, ly, z & 15, b);
        return true;
    }
    // Workers never get batch storage. The count protects copies retained on the main thread.
    if (!s || !s->batchPrivate || s.use_count() != 1) {
        SectionBuilder builder;
        builder.load(s);
        auto wide = std::make_shared<SectionData>();
        fillWide(*wide, builder.raw().data());
        wide->batchPrivate = true;
        s = std::move(wide);
    }
    writeWide(s->data.get(), SectionData::index(x & 15, ly, z & 15), b);
    return true;
}

void Level::compactSection(ChunkPos pos, int section) {
    if (section < 0 || section >= kSectionCount) return;
    Chunk* c = chunk(pos);
    if (!c) return;
    const auto index = static_cast<std::size_t>(section);
    c->sections[index] = c->snapshotSection(index);
}

std::size_t Level::memoryBytes() const {
    std::size_t bytes = 0;
    for (const auto& [pos, c] : chunks_) bytes += c->memoryBytes();
    return bytes;
}

}  // namespace falcon
