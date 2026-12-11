// What a mod may change and ask of the world: the logic of world/mod_world.hpp. Every write is handed to the session (which hands it to the game's
// own system) and every question is answered from the world's own tables; what lives here is what a mod must not be trusted with: the checks, the
// caps, and the fill's rules.

#include "falcon/world/mod_world.hpp"

#include "falcon/world/item_registry.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/raycast.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace falcon {

namespace {

// "stone" -> "minecraft:stone": a name a mod gives without a namespace is the game's own, as everywhere else in the game.
std::string withNamespace(std::string_view name) {
    return name.find(':') == std::string_view::npos ? "minecraft:" + std::string(name) : std::string(name);
}

// The game's own ids have no namespace in its tables: "minecraft:zombie" is the species "zombie".
std::string withoutNamespace(std::string_view name) {
    const std::size_t colon = name.find(':');
    return std::string(colon == std::string_view::npos ? name : name.substr(colon + 1));
}

}  // namespace

ModWorld::ModWorld(const Level& level, const BlockRegistry& registry, ModWorldHost host)
    : level_(level), registry_(registry), host_(std::move(host)) {}

// Inside the world and in a chunk that is in memory, or why not. A fill asks this of the whole box before it writes anything, so that a mod is
// never given half a wall (the game's own /fill gives up in the middle; a mod cannot see that it did).
ModWorldStatus ModWorld::cellStatus(int x, int y, int z) const {
    if (y < kMinY || y >= kMaxY) return ModWorldStatus::OutOfWorld;
    if (!level_.isLoaded(x, z)) return ModWorldStatus::NotLoaded;
    return ModWorldStatus::Ok;
}

bool ModWorld::parseBlock(std::string_view state, Block& out) const {
    const auto block = registry_.parse(state);
    if (!block) return false;
    out = *block;
    return true;
}

ModBlockState ModWorld::describeBlock(Block state) const {
    ModBlockState out;
    out.state = state;
    const StateInfo& info = registry_.state(state);
    const BlockType& type = registry_.type(info.block);
    out.name = withNamespace(type.name);
    out.properties.reserve(type.properties.size());
    for (const BlockProperty& property : type.properties) {
        out.properties.emplace_back(property.name, std::string(registry_.get(state, property.name)));
    }
    return out;
}

bool ModWorld::blockAt(int x, int y, int z, ModBlockState& out) const {
    if (cellStatus(x, y, z) != ModWorldStatus::Ok) return false;
    out = describeBlock(level_.block(x, y, z));
    return true;
}

bool ModWorld::lightAt(int x, int y, int z, int& sky, int& block) const {
    if (!host_.light || cellStatus(x, y, z) != ModWorldStatus::Ok) return false;
    host_.light(x, y, z, sky, block);
    return true;
}

bool ModWorld::biomeAt(int x, int y, int z, std::string& name) const {
    return host_.biome ? host_.biome(x, y, z, name) : false;
}

bool ModWorld::chunkLoaded(int blockX, int blockZ) const { return level_.isLoaded(blockX, blockZ); }

// The same scan the weather makes before a bolt comes down (GameSession::weatherTopAt): the highest block of a column that is not air.
int ModWorld::topAt(int x, int z) const {
    if (!level_.isLoaded(x, z)) return kMinY - 1;
    for (int y = kMaxY - 1; y >= kMinY; --y) {
        if (!registry_.isAir(level_.block(x, y, z))) return y;
    }
    return kMinY - 1;
}

bool ModWorld::raycast(const std::array<double, 3>& origin, const std::array<double, 3>& direction, double reach, ModRayHit& hit) const {
    const double length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
    if (!(length > 0.0)) return false;  // (a line with no direction meets nothing, rather than the world's first block)
    const double capped = std::clamp(reach, 0.0, kModMaxRaycastReach);
    if (capped <= 0.0) return false;
    const std::array<double, 3> unit = {direction[0] / length, direction[1] / length, direction[2] / length};
    const auto met = raycastBlocks(level_, origin, unit, capped);
    if (!met) return false;
    hit.x = met->x;
    hit.y = met->y;
    hit.z = met->z;
    hit.face = met->face;
    hit.distance = met->distance;
    hit.placePosition = met->placePosition();
    hit.block = describeBlock(level_.block(met->x, met->y, met->z));
    return true;
}

bool ModWorld::blockFacts(Block state, ModBlockFacts& out) const {
    const StateInfo& info = registry_.state(state);
    const BlockType& type = registry_.type(info.block);
    out = ModBlockFacts{};
    out.name = withNamespace(type.name);
    out.hardness = info.hardness;
    out.explosionResistance = info.explosionResistance;
    out.requiresTool = info.has(kStateRequiresTool);
    out.light = info.emission;
    out.sound = type.sound;
    return true;
}

bool ModWorld::blockFacts(std::string_view state, ModBlockFacts& out) const {
    Block parsed = Block::Air;
    if (!parseBlock(state, parsed)) return false;
    return blockFacts(parsed, out);
}

bool ModWorld::player(ModPlayerLook& out) const {
    if (!host_.player) return false;
    out = host_.player();
    return true;
}

int ModWorld::dimension() const { return host_.dimension ? host_.dimension() : 0; }

bool ModWorld::dimensionLoaded(int which) const { return host_.dimensionLoaded ? host_.dimensionLoaded(which) : false; }

// One block, already checked, through the world's own change: the neighbours, the water, the redstone, the falling blocks and the mesh all hear
// of it. The event is the caller's: it is the one that knows which block this write took away.
bool ModWorld::writeBlock(int x, int y, int z, Block state) {
    return host_.setBlock ? host_.setBlock(x, y, z, state) : false;
}

ModWorldResult ModWorld::setBlock(int x, int y, int z, std::string_view state) {
    Block parsed = Block::Air;
    if (!parseBlock(state, parsed)) return {ModWorldStatus::UnknownBlock};
    return setBlock(x, y, z, parsed);
}

ModWorldResult ModWorld::setBlock(int x, int y, int z, Block state) {
    if (const ModWorldStatus status = cellStatus(x, y, z); status != ModWorldStatus::Ok) return {status};
    if (!host_.setBlock) return {ModWorldStatus::Unavailable};
    const Block old = level_.block(x, y, z);
    if (old == state) return {ModWorldStatus::Ok, 0};  // (the game's /setblock calls that a failure; a mod is told nothing happened)
    if (!writeBlock(x, y, z, state)) return {ModWorldStatus::Unavailable};
    const Block told = registry_.isAir(state) ? old : state;  // (a write of air takes a block away: the mod hears which one)
    if (!registry_.isAir(told)) {
        const std::string id = withNamespace(registry_.type(registry_.state(told).block).name);
        if (registry_.isAir(state)) {
            if (events_.blockBroken) events_.blockBroken(x, y, z, id);
        } else if (events_.blockPlaced) {
            events_.blockPlaced(x, y, z, id);
        }
    }
    return {ModWorldStatus::Ok, 1};
}

// The game's /fill, as FillCommand runs it: the corners in any order, the whole box checked before anything is written, then a block at a time in
// the command's own order (y, then z, then x), so that the water and the falling blocks see what the command would have given them.
ModWorldResult ModWorld::fill(int x0, int y0, int z0, int x1, int y1, int z1, std::string_view state, FillMode mode, std::string_view filter) {
    Block place = Block::Air;
    if (!parseBlock(state, place)) return {ModWorldStatus::UnknownBlock};
    // The corners in any order: the game's own /fill takes the two that are given.
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    if (z0 > z1) std::swap(z0, z1);
    if (y0 < kMinY || y1 >= kMaxY) return {ModWorldStatus::OutOfWorld};
    const long long volume = static_cast<long long>(x1 - x0 + 1) * static_cast<long long>(y1 - y0 + 1) * static_cast<long long>(z1 - z0 + 1);
    if (volume > kModMaxFillVolume) return {ModWorldStatus::TooBig};
    // The whole box has to be in memory before anything is written: a fill is one change, not half of one.
    for (int x = x0; x <= x1; x += kSectionSize) {
        for (int z = z0; z <= z1; z += kSectionSize) {
            if (!level_.isLoaded(x, z)) return {ModWorldStatus::NotLoaded};
            if (!level_.isLoaded(std::min(x + kSectionSize - 1, x1), std::min(z + kSectionSize - 1, z1))) return {ModWorldStatus::NotLoaded};
        }
    }
    if (!host_.setBlock) return {ModWorldStatus::Unavailable};
    if (mode == FillMode::Destroy && !host_.breakBlock) return {ModWorldStatus::Unavailable};
    Block filterBlock = Block::Air;
    bool hasFilter = false;
    if (!filter.empty()) {
        if (!parseBlock(filter, filterBlock)) return {ModWorldStatus::UnknownBlock};
        hasFilter = true;
    }
    // A filter of a plain id names a block in any of its states; one with properties in brackets names one state (the game's own two forms).
    const bool exactFilter = filter.find('[') != std::string_view::npos;
    int changed = 0;
    if (host_.beginBatch) host_.beginBatch();
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const bool edge = x == x0 || x == x1 || y == y0 || y == y1 || z == z0 || z == z1;
                const Block old = level_.block(x, y, z);
                Block now = place;
                if (mode == FillMode::Hollow && !edge) now = Block::Air;
                else if (mode == FillMode::Outline && !edge) continue;
                else if (mode == FillMode::Keep && !registry_.isAir(old)) continue;
                else if (mode == FillMode::Replace && hasFilter &&
                         (exactFilter ? old != filterBlock : registry_.state(old).block != registry_.state(filterBlock).block)) {
                    continue;
                }
                if (old == now) continue;
                if (mode == FillMode::Destroy && !registry_.isAir(old)) {
                    // FillCommand's destroy takes what stood there out of the world first, with what it drops.
                    if (!host_.breakBlock(x, y, z)) continue;
                    if (events_.blockBroken) events_.blockBroken(x, y, z, withNamespace(registry_.type(registry_.state(old).block).name));
                }
                if (!writeBlock(x, y, z, now)) continue;
                ++changed;
                const std::string id = withNamespace(registry_.type(registry_.state(now).block).name);
                if (registry_.isAir(now)) {
                    if (events_.blockBroken && !registry_.isAir(old)) events_.blockBroken(x, y, z, withNamespace(registry_.type(registry_.state(old).block).name));
                } else if (events_.blockPlaced) {
                    events_.blockPlaced(x, y, z, id);
                }
            }
        }
    }
    if (host_.endBatch) host_.endBatch();
    return {ModWorldStatus::Ok, changed};
}

ModWorldResult ModWorld::breakBlock(int x, int y, int z) {
    if (const ModWorldStatus status = cellStatus(x, y, z); status != ModWorldStatus::Ok) return {status};
    if (!host_.breakBlock) return {ModWorldStatus::Unavailable};
    const Block old = level_.block(x, y, z);
    if (registry_.isAir(old)) return {ModWorldStatus::Ok, 0};
    if (!host_.breakBlock(x, y, z)) return {ModWorldStatus::Unavailable};
    if (events_.blockBroken) events_.blockBroken(x, y, z, withNamespace(registry_.type(registry_.state(old).block).name));
    return {ModWorldStatus::Ok, 1};
}

// ServerExplosion, through the world's own physics: the blocks the rays still reach, the 1 in 3 of them that catches fire when the bang is a fiery
// one, and the bodies near (the player, the mobs, the items, other TNT) thrown and hurt by how much of the bang they caught.
ModWorldResult ModWorld::explode(double x, double y, double z, float power, bool fire) {
    if (!host_.explode) return {ModWorldStatus::Unavailable};
    if (!(power > 0.0f)) return {ModWorldStatus::Ok, 0};
    if (power > kModMaxExplosionPower) return {ModWorldStatus::TooBig};
    if (const ModWorldStatus status = cellStatus(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)));
        status != ModWorldStatus::Ok) {
        return {status};
    }
    const int destroyed = host_.explode(x, y, z, power, fire);
    if (destroyed < 0) return {ModWorldStatus::Unavailable};
    if (events_.exploded) events_.exploded(x, y, z, power, destroyed);
    return {ModWorldStatus::Ok, destroyed};
}

ModWorldResult ModWorld::spawnMob(std::string_view type, double x, double y, double z) {
    if (!host_.summonMob) return {ModWorldStatus::Unavailable};
    const std::string species = withoutNamespace(type);  // (the game's entity ids, and Mobs::spawn's, carry no namespace)
    if (mobSpecies(species) == nullptr) return {ModWorldStatus::UnknownMob};
    if (const ModWorldStatus status = cellStatus(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)));
        status != ModWorldStatus::Ok) {
        return {status};
    }
    const int id = host_.summonMob(species, x, y, z);
    if (id <= 0) return {ModWorldStatus::Unavailable};
    ModWorldResult out{ModWorldStatus::Ok};
    out.entityId = id;
    return out;
}

ModWorldResult ModWorld::spawnItem(std::string_view item, int count, double x, double y, double z) {
    if (!host_.spawnItem) return {ModWorldStatus::Unavailable};
    const auto found = itemRegistry().find(item);
    if (!found || *found == Item::Air) return {ModWorldStatus::UnknownItem};
    if (const ModWorldStatus status = cellStatus(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)));
        status != ModWorldStatus::Ok) {
        return {status};
    }
    const int id = host_.spawnItem(ItemStack(*found, std::clamp(count, 1, kModMaxItemCount)), x, y, z);
    if (id <= 0) return {ModWorldStatus::Unavailable};
    ModWorldResult out{ModWorldStatus::Ok};
    out.entityId = id;
    return out;
}

ModWorldResult ModWorld::playSound(std::string_view event, double x, double y, double z, float volume, float pitch) {
    if (!host_.sound || event.empty()) return {ModWorldStatus::Unavailable};
    host_.sound(std::string(event), std::max(volume, 0.0f), std::max(pitch, 0.0f), x, y, z);
    return {ModWorldStatus::Ok};
}

}  // namespace falcon
