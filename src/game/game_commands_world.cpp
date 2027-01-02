// The commands that change the world itself: /fillbiome and /place.

#include "command_runner.hpp"

#include "falcon/world/decoration.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/structure_place.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <random>

namespace falcon {

namespace {
// A biome cell of a chunk, in the order BiomeGrid keeps them.
int cellIndex(int quartX, int quartY, int quartZ) { return ((quartZ & 3) * 4 + (quartX & 3)) * BiomeGrid::kQuartsY + (quartY - BiomeGrid::kMinQuartY); }
}  // namespace

// FillBiomeCommand: both corners are rounded down to their biome cell (four blocks), and every cell between them takes the biome.
void CommandRunner::fillBiomeCommand() {
    const Pos a = position(arg("from"), true), b = position(arg("to"), true);
    if (!a.ok || !b.ok) return;
    const auto quart = [](double v) { return static_cast<int>(std::floor(v)) >> 2; };
    const int x0 = std::min(quart(a.x), quart(b.x)), x1 = std::max(quart(a.x), quart(b.x));
    const int y0 = std::min(quart(a.y), quart(b.y)), y1 = std::max(quart(a.y), quart(b.y));
    const int z0 = std::min(quart(a.z), quart(b.z)), z1 = std::max(quart(a.z), quart(b.z));
    const long long volume = static_cast<long long>((x1 - x0) * 4 + 1) * ((y1 - y0) * 4 + 1) * ((z1 - z0) * 4 + 1);
    const std::string maxText = s.gameRules_.count("max_block_modifications") != 0 ? s.gameRules_.at("max_block_modifications") : "32768";
    if (volume > std::atoll(maxText.c_str())) return fail(tr("commands.fillbiome.toobig", {maxText, std::to_string(volume)}));
    const Level& level = s.renderer_.level();
    for (int cx = x0 >> 2; cx <= x1 >> 2; ++cx) {
        for (int cz = z0 >> 2; cz <= z1 >> 2; ++cz) {
            if (level.chunk({cx, cz}) == nullptr) return fail(tr("argument.pos.unloaded"));
        }
    }
    const worldgen::OverworldGenerator* generator = s.activeGenerator();
    const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : nullptr;
    const std::string name = "minecraft:" + stripNamespace(arg("biome"));
    if (biomes == nullptr || biomes->find(name) == worldgen::kNoBiome) return fail(tr("argument.resource.not_found", {name, "minecraft:worldgen/biome"}));
    std::set<std::string> only;
    if (has("replace")) only = biomesNamed(arg("filter"));

    int count = 0;
    for (int qx = x0; qx <= x1; ++qx) {
        for (int qz = z0; qz <= z1; ++qz) {
            const ChunkPos pos{qx >> 2, qz >> 2};
            const Chunk* chunk = level.chunk(pos);
            for (int qy = std::max(y0, BiomeGrid::kMinQuartY); qy <= std::min(y1, BiomeGrid::kMinQuartY + BiomeGrid::kQuartsY - 1); ++qy) {
                if (!only.empty()) {
                    const int now = chunk->biomes ? chunk->biomes->ids[static_cast<std::size_t>(cellIndex(qx, qy, qz))] : biomes->find("minecraft:plains");
                    if (only.count(biomes->name(static_cast<worldgen::BiomeId>(now))) == 0) continue;
                }
                s.biomeEdits_[{s.dimension_, pos.x, pos.z}][cellIndex(qx, qy, qz)] = name;
                s.biomeApplied_.erase({pos.x, pos.z});
                ++count;
            }
        }
    }
    if (count == 0) return fail(tr("commands.fillbiome.no_changes"));
    s.applyBiomeEdits();
    result = count;
    say(tr("commands.fillbiome.success.count", {std::to_string(count), std::to_string(x0 * 4), std::to_string(y0 * 4), std::to_string(z0 * 4), std::to_string(x1 * 4),
                                                std::to_string(y1 * 4), std::to_string(z1 * 4)}));
}

// A block of something /place built: written as the game writes it, with no neighbour updates, and what stood there spills.
bool GameSession::writePlaced(int x, int y, int z, Block block) {
    const Block old = renderer_.level().block(x, y, z);
    if (old == block || !renderer_.setBlock(x, y, z, block)) return false;
    storageBlockReplaced(old, block, x, y, z);
    if (isBlockNamed(block, "spawner")) spawnerScanned_.erase({chunkOf(x), chunkOf(z)});  // (to be found again)
    return true;
}

// The biomes /fillbiome set, laid over each chunk they belong to whenever it is loaded (the generator makes it from the seed again).
void GameSession::applyBiomeEdits() {
    if (biomeEdits_.empty()) return;
    const worldgen::OverworldGenerator* generator = activeGenerator();
    if (generator == nullptr) return;
    Level& level = renderer_.level();
    bool changed = false;
    for (const auto& [where, cells] : biomeEdits_) {
        const auto [dimension, cx, cz] = where;
        if (dimension != dimension_) continue;
        Chunk* chunk = level.chunk({cx, cz});
        if (chunk == nullptr) continue;
        std::weak_ptr<const BiomeGrid>& applied = biomeApplied_[{cx, cz}];
        if (chunk->biomes && applied.lock() == chunk->biomes) continue;
        auto grid = std::make_shared<BiomeGrid>();
        if (chunk->biomes) *grid = *chunk->biomes;
        else grid->ids.fill(static_cast<std::uint8_t>(generator->biomes().find("minecraft:plains")));
        for (const auto& [index, name] : cells) {
            const worldgen::BiomeId id = generator->biomes().find(name);
            if (id != worldgen::kNoBiome && index >= 0 && index < static_cast<int>(grid->ids.size())) grid->ids[static_cast<std::size_t>(index)] = static_cast<std::uint8_t>(id);
        }
        chunk->biomes = grid;
        applied = chunk->biomes;
        changed = true;
    }
    if (changed) renderer_.reloadChunks();  // (grass, leaf and water colours are baked into the meshes)
}


// PlaceCommand: /place feature | jigsaw | structure | template.
void CommandRunner::placeCommand() {
    const std::string positionArgument = find("position") != nullptr ? "position" : "pos";
    Pos at{origin.x, origin.y, origin.z, true};
    if (find(positionArgument) != nullptr) at = position(arg(positionArgument), true);
    if (!at.ok) return;
    const int x = static_cast<int>(std::floor(at.x)), y = static_cast<int>(std::floor(at.y)), z = static_cast<int>(std::floor(at.z));
    const int chunkX = chunkOf(x), chunkZ = chunkOf(z);
    Level& level = s.renderer_.level();
    if (level.chunk({chunkX, chunkZ}) == nullptr) return fail(tr("argument.pos.unloaded"));
    const std::vector<std::string> coordinates{std::to_string(x), std::to_string(y), std::to_string(z)};
    const auto said = [&](const std::string& key, const std::string& id) {
        std::vector<std::string> values;
        if (!id.empty()) values.push_back(id);
        values.insert(values.end(), coordinates.begin(), coordinates.end());
        result = 1;
        say(tr(key, values));
    };
    const auto lootFrom = [&](int bx, int by, int bz, const std::string& table, std::int64_t seed, bool hasSeed) {
        Chunk holder;
        holder.pendingLoot.push_back({bx, by, bz, table, seed, hasSeed});
        s.adoptChunkLoot(holder);
    };

    if (has("feature")) {
        const std::string id = "minecraft:" + stripNamespace(arg("feature"));
        const Features* features = s.dimension_ == 0 ? (s.dims_[0].decorator ? s.dims_[0].decorator->features() : nullptr) : s.dims_[static_cast<std::size_t>(s.dimension_)].features.get();
        if (features == nullptr) return fail(tr("commands.place.feature.failed"));
        Features::Nine nine;
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) nine.chunks[Features::Nine::index(dx, dz)] = level.chunk({chunkX + dx, chunkZ + dz});
        }
        std::vector<Features::Write> writes;
        std::random_device device;
        if (!features->placeAt(nine, chunkX, chunkZ, id, x, y, z, device(), writes)) return fail(tr("commands.place.feature.failed"));
        s.renderer_.beginBatch();
        for (const Features::Write& write : writes) (void)s.writePlaced(write.x, write.y, write.z, write.block);
        s.renderer_.endBatch();
        return said("commands.place.feature.success", id);
    }

    if (has("structure")) {
        const std::string id = "minecraft:" + stripNamespace(arg("structure"));
        const std::string name = stripNamespace(id);
        const Structures* structures = s.dims_[static_cast<std::size_t>(s.dimension_)].structures;
        if (structures == nullptr || std::find(structures->kinds().begin(), structures->kinds().end(), name) == structures->kinds().end()) {
            return fail(tr("commands.place.structure.failed"));
        }
        // The structure starts in the chunk of the position, and each loaded chunk it may reach gets its part: built on a copy, and what differs written.
        constexpr int kReach = 9;
        int changed = 0;
        s.renderer_.beginBatch();
        for (int cx = chunkX - kReach; cx <= chunkX + kReach; ++cx) {
            for (int cz = chunkZ - kReach; cz <= chunkZ + kReach; ++cz) {
                const Chunk* live = level.chunk({cx, cz});
                if (live == nullptr) continue;
                Chunk built = *live;
                built.pendingLoot.clear();
                built.pendingMobs.clear();
                structures->placeStructure(name, built, cx, cz, chunkX, chunkZ);
                for (int section = 0; section < kSectionCount; ++section) {
                    const SectionPtr after = built.sections[static_cast<std::size_t>(section)];
                    if (after == level.chunk({cx, cz})->sections[static_cast<std::size_t>(section)]) continue;
                    for (int i = 0; i < kSectionVolume; ++i) {
                        const int bx = cx * 16 + (i & 15), bz = cz * 16 + ((i >> 4) & 15), by = kMinY + section * 16 + (i >> 8);
                        if (s.writePlaced(bx, by, bz, after ? after->atIndex(i) : Block::Air)) ++changed;
                    }
                }
                s.adoptChunkLoot(built);
                if (s.mobSim_ != nullptr) {
                    for (const PendingMob& pending : built.pendingMobs) s.mobSim_->makeStructureMob(pending);
                }
            }
        }
        s.renderer_.endBatch();
        if (changed == 0) return fail(tr("commands.place.structure.failed"));
        return said("commands.place.structure.success", id);
    }

    if (has("jigsaw")) {
        worldgen::JigsawSpec spec;
        spec.startPool = "minecraft:" + stripNamespace(arg("pool"));
        spec.startJigsawName = arg("target");
        spec.size = std::clamp(std::atoi(arg("max_depth").c_str()), 1, 20);
        spec.maxDistanceFromCenter = 128;
        spec.startHeight = {worldgen::JigsawSpec::StartHeight::Kind::Constant, y, y};
        spec.startAt = std::array<int, 2>{x, z};
        spec.worldBlock = [&level](int bx, int by, int bz) { return level.block(bx, by, bz); };
        const auto placed = worldgen::assembleJigsawAt(spec, s.dataRoot_.string(), *s.registry_, nullptr, s.info_.seed, chunkX, chunkZ);
        if (!placed || placed->blocks.empty()) return fail(tr("commands.place.jigsaw.failed"));
        s.renderer_.beginBatch();
        for (const worldgen::PlacedStructureBlock& block : placed->blocks) (void)s.writePlaced(block.x, block.y, block.z, block.state);
        s.renderer_.endBatch();
        for (const worldgen::PlacedStructureBlock& block : placed->blocks) {
            if (block.loot == 0 || block.loot > placed->loot.size()) continue;
            const worldgen::PlacedLoot& loot = placed->loot[block.loot - 1];
            lootFrom(block.x, block.y, block.z, loot.lootTable, loot.lootSeed, loot.hasLootSeed);
        }
        if (s.mobSim_ != nullptr) {
            for (const PendingMob& pending : placed->entities) s.mobSim_->makeStructureMob(pending);
        }
        return said("commands.place.jigsaw.success", "");
    }

    const std::string id = "minecraft:" + stripNamespace(arg("template"));
    const auto templ = worldgen::templateLibrary(s.dataRoot_.string()).get(id);
    if (!templ) return fail(tr("commands.place.template.invalid", {id}));
    int rotation = 0, mirror = 0;
    const std::string turned = arg("rotation"), flipped = arg("mirror");
    if (turned == "clockwise_90") rotation = 1;
    else if (turned == "180") rotation = 2;
    else if (turned == "counterclockwise_90") rotation = 3;
    if (flipped == "front_back") mirror = 2;        // Mirror.FRONT_BACK flips x
    else if (flipped == "left_right") mirror = 1;  // Mirror.LEFT_RIGHT flips z
    worldgen::TemplateProcessors processors;
    const std::string integrity = arg("integrity");
    const float kept = integrity.empty() ? 1.0f : static_cast<float>(std::atof(integrity.c_str()));
    std::random_device device;
    const std::string seedText = arg("seed");
    worldgen::JavaRandom dice(seedText.empty() || std::atoll(seedText.c_str()) == 0 ? static_cast<std::int64_t>(device()) : std::atoll(seedText.c_str()));
    worldgen::PlacementTarget target;
    if (kept < 1.0f) {
        worldgen::TemplateProcessors::Step rot;
        rot.kind = worldgen::TemplateProcessors::Step::Kind::BlockRot;
        rot.integrity = kept;
        processors.steps.push_back(rot);
        target.nextFloat = [&dice] { return dice.nextFloat(); };
    }
    int changed = 0;
    std::vector<PendingLoot> loot;
    target.set = [&](int bx, int by, int bz, Block block) {
        if (s.writePlaced(bx, by, bz, block)) ++changed;
    };
    target.setBlockEntity = [&](int bx, int by, int bz, const NbtTag& tag) {
        const std::string table = tag.getString("LootTable");
        if (!table.empty()) loot.push_back({bx, by, bz, stripNamespace(table), 0, false});
    };
    s.renderer_.beginBatch();
    (void)worldgen::placeTemplate(*templ, processors, *s.registry_, nullptr, x, y, z, rotation & 3, target, mirror);
    s.renderer_.endBatch();
    for (const PendingLoot& entry : loot) lootFrom(entry.x, entry.y, entry.z, entry.table, entry.seed, entry.hasSeed);
    if (changed == 0) return fail(tr("commands.place.template.failed"));
    said("commands.place.template.success", id);
}

}  // namespace falcon
