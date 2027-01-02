#include "falcon/world/block_physics.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/cauldron.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/player.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <cmath>
#include <numbers>

namespace falcon {

namespace {

constexpr int kRandomTickChunks = 4;

// SpeleothemBlock subclasses: the pointed dripstone and the sulfur spike fall and shatter the same way (spawnFallingStalactite, onBrokenAfterFall).
bool isSpeleothemName(std::string_view name) { return name == "pointed_dripstone" || name == "sulfur_spike"; }

int blockFloor(double v) { return static_cast<int>(std::floor(v)); }

}  // namespace

BlockPhysics::BlockPhysics(const Level& level, std::shared_ptr<const BlockBehaviours> behaviours, ItemEntities& items, Host host, std::uint32_t seed)
    : level_(level), registry_(blockRegistry()), behaviours_(std::move(behaviours)), items_(items), host_(std::move(host)), rng_(seed) {
    if (const auto fire = registry_.findBlock("fire")) fireBlock_ = *fire;
    if (const auto soul = registry_.findBlock("soul_fire")) soulFireBlock_ = *soul;
}

// ---------------------------------------------------------------------------------------------------------------
// Ticking

void BlockPhysics::tick() {
    // Everything this tick changes (every bang of a chain of TNT, the blocks that fall and land) is remeshed once at the end of it, not once per explosion.
    struct BatchScope {
        const Host& host;
        explicit BatchScope(const Host& h) : host(h) {
            if (host.beginBatch) host.beginBatch();
        }
        ~BatchScope() {
            if (host.endBatch) host.endBatch();
        }
        BatchScope(const BatchScope&) = delete;
        BatchScope& operator=(const BatchScope&) = delete;
    } batch(host_);
    ++time_;
    while (!due_.empty() && due_.begin()->first <= time_) {
        const std::array<int, 3> pos = due_.begin()->second;
        due_.erase(due_.begin());
        queued_.erase(pos);
        runScheduled(pos[0], pos[1], pos[2]);
    }
    randomTicks();
    precipitationTicks();
    modBlockTicks();
    for (FallingBlock& e : falling_) tickFalling(e);
    falling_.erase(std::remove_if(falling_.begin(), falling_.end(), [](const FallingBlock& e) { return e.id < 0; }), falling_.end());
    // (an explosion may add more TNT while this runs: go by index)
    for (std::size_t i = 0; i < tnt_.size(); ++i) tickTnt(tnt_[i]);
    tnt_.erase(std::remove_if(tnt_.begin(), tnt_.end(), [](const PrimedTnt& e) { return e.id < 0; }), tnt_.end());
}

void BlockPhysics::schedule(int x, int y, int z, int delay) {
    const std::array<int, 3> pos = {x, y, z};
    if (!queued_.insert(pos).second) return;
    due_.emplace(time_ + std::max(delay, 1), pos);
}

void BlockPhysics::runScheduled(int x, int y, int z) {
    if (!level_.isLoaded(x, z)) return;
    const int index = registry_.state(block(x, y, z)).block;
    if (behaviours_->isFallable(index)) {
        tryFall(x, y, z);
    } else if (isSpeleothemName(registry_.type(index).name)) {
        // PointedDripstoneBlock.spawnFallingStalactite (SpeleothemBlock's for the sulfur spike too): every length from here down to the tip comes away.
        if (registry_.get(block(x, y, z), "tip_direction") != "down" || !registry_.isAir(block(x, y + 1, z)) || !host_.setBlock) return;
        for (int py = y; py >= kMinY; --py) {
            const Block b = block(x, py, z);
            if (registry_.state(b).block != index || registry_.get(b, "tip_direction") != "down") break;
            host_.setBlock(x, py, z, Block::Air);
            spawnFalling(b, x + 0.5, py, z + 0.5);
        }
    } else if (behaviours_->isSpreadingFire(index)) {
        fireTick(x, y, z);
    } else {
        specialTick(x, y, z, block(x, y, z));
    }
}

// The game picks a few blocks at random in every section of the loaded chunks near the player each tick; here the
// only thing that needs it is lava starting fires, so those are what this looks for.
void BlockPhysics::randomTicks() {
    if (!host_.player) return;
    const PhysicsPlayer player = host_.player();
    const int cx = chunkOf(blockFloor((player.box.minX + player.box.maxX) * 0.5));
    const int cz = chunkOf(blockFloor((player.box.minZ + player.box.maxZ) * 0.5));
    for (int dz = -kRandomTickChunks; dz <= kRandomTickChunks; ++dz) {
        for (int dx = -kRandomTickChunks; dx <= kRandomTickChunks; ++dx) {
            const Chunk* chunk = level_.chunk({cx + dx, cz + dz});
            if (chunk == nullptr) continue;
            for (int s = 0; s < kSectionCount; ++s) {
                const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
                if (!section) continue;
                if (section->isUniform() && !registry_.state(section->uniform).has(kStateLava)) continue;
                for (int i = 0; i < randomTickSpeed_; ++i) {
                    const int lx = nextInt(16), ly = nextInt(16), lz = nextInt(16);
                    const Block sampled = section->at(lx, ly, lz);
                    const StateInfo& info = registry_.state(sampled);
                    if (info.has(kStateLava)) lavaRandomTick((cx + dx) * 16 + lx, kMinY + s * 16 + ly, (cz + dz) * 16 + lz);
                    else if (info.has(kStateRandomTicks) || behaviours_->randomTicks(static_cast<int>(info.block)))
                        growthRandomTick((cx + dx) * 16 + lx, kMinY + s * 16 + ly, (cz + dz) * 16 + lz, sampled);
                }
            }
        }
    }
}

// The snow the sky piles up, and the cauldrons it fills (ServerLevel.tickChunk's precipitation pass, which reaches SnowLayerBlock
// .handlePrecipitation and AbstractCauldronBlock.handlePrecipitation): the game looks at one random column of every chunk near the player each
// tick, and this does the same for the chunks within two of the player. What the sky falls on is the first block of a column that is not air: a
// snow layer there grows (up to the game rule max_snow_accumulation_height) or melts a layer where the biome's precipitation is rain instead,
// and a cauldron fills. Bare ground takes the first layer of a snowfall. FALCON_SNOW_LOG=1 prints every change (a test aid, as
// FALCON_WEATHER_LOG is).
void BlockPhysics::precipitationTicks() {
    if (!host_.precipitation || !host_.player || !host_.setBlock) return;
    static constexpr int kRadius = 2;
    const PhysicsPlayer player = host_.player();
    const int cx = chunkOf(blockFloor((player.box.minX + player.box.maxX) * 0.5));
    const int cz = chunkOf(blockFloor((player.box.minZ + player.box.maxZ) * 0.5));
    for (int dz = -kRadius; dz <= kRadius; ++dz) {
        for (int dx = -kRadius; dx <= kRadius; ++dx) {
            const int chunkX = cx + dx, chunkZ = cz + dz;
            if (!level_.isLoaded(chunkX * 16, chunkZ * 16)) continue;
            // ServerLevel.tickChunk: each of the chunk's randomTickSpeed rolls has one chance in forty-eight of a column (nextInt(48) == 0), so a
            // chunk is looked at about once in sixteen ticks, not every tick.
            for (int roll = 0; roll < randomTickSpeed_; ++roll) {
                if (nextInt(48) == 0) columnPrecipitation(chunkX * 16 + nextInt(16), chunkZ * 16 + nextInt(16));
            }
        }
    }
}

void BlockPhysics::columnPrecipitation(int x, int z) {
    static const bool log = std::getenv("FALCON_SNOW_LOG") != nullptr;  // (a test aid: every change the sky makes, with the numbers)
    if (!level_.isLoaded(x, z)) return;
    int y = kMaxY - 1;
    Block top = Block::Air;
    for (; y >= kMinY; --y) {
        top = block(x, y, z);
        if (!registry_.isAir(top)) break;
    }
    if (y < kMinY) return;
    // Biome.shouldFreeze: in the cold, still water under the sky ices over from its edges, unless a lamp is by it (rain or no rain).
    if (host_.coldAt && registry_.type(top).name == "water" && registry_.state(top).fluidLevel == 0 && host_.coldAt(x, y, z)) {
        int sky = 0, lamp = 0;
        if (host_.light) host_.light(x, y + 1, z, sky, lamp);
        static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        bool edge = false;
        for (const auto& d : kSides) edge = edge || !registry_.state(block(x + d[0], y, z + d[1])).has(kStateWater);
        if (const auto ice = registry_.find("ice"); ice && edge && lamp < 10) host_.setBlock(x, y, z, *ice);
        return;
    }
    const weather::Precipitation falls = host_.precipitation(x, y + 1, z);  // (Level.isRainingAt over the top of the column)
    if (falls == weather::Precipitation::None) return;
    if (cauldron::isCauldron(registry_, top)) {
        // CauldronBlock.shouldHandlePrecipitation: a cauldron takes rain one time in twenty and snow one time in ten, each time the sky is asked.
        if (nextFloat() >= (falls == weather::Precipitation::Rain ? 0.05f : 0.10f)) return;
        const cauldron::Contents before = cauldron::contentsOf(registry_, top);
        const cauldron::Contents after = cauldron::precipitationStep(before, falls);
        if (after == before) return;
        host_.setBlock(x, y, z, cauldron::stateOf(registry_, after));
        if (log) {
            falcon::log::line("cauldron at %d %d %d: %d level(s) of %s (the sky fell on it)\n", x, y, z, after.level,
                              after.fill == cauldron::Fill::Water ? "water" : after.fill == cauldron::Fill::PowderSnow ? "powder snow" : "nothing");
        }
        return;
    }
    if (registry_.type(top).name == "snow") {  // SnowLayerBlock: a layer on with the snow, a layer off where the rain falls instead
        const int layers = std::atoi(std::string(registry_.get(top, "layers")).c_str());
        const weather::SnowStep step = weather::precipitationStep(falls, layers, maxSnowAccumulation_);
        if (step.change == weather::SnowChange::None) return;
        host_.setBlock(x, y, z, step.layers > 0 ? registry_.with(top, "layers", std::to_string(step.layers)) : Block::Air);
        if (log) {
            falcon::log::line("snow at %d %d %d: %d layer(s) (%s)\n", x, y, z, step.layers, step.change == weather::SnowChange::Added ? "fallen" : "melted");
        }
        return;
    }
    // The first layer of a snowfall lies on the ground itself, where something solid stands under an open sky.
    if (falls != weather::Precipitation::Snow || maxSnowAccumulation_ <= 0 || y + 1 >= kMaxY) return;
    // Biome.shouldSnow and SnowLayerBlock.canSurvive: not by a lamp, not on ice, packed ice or a barrier; on honey, soul sand and mud it does lie.
    int sky = 0, lamp = 0;
    if (host_.light) host_.light(x, y + 1, z, sky, lamp);
    if (lamp >= 10) return;
    const std::string& groundName = registry_.type(top).name;
    if (groundName == "ice" || groundName == "packed_ice" || groundName == "barrier") return;
    const StateInfo& ground = registry_.state(top);
    const bool takesSnow = groundName == "honey_block" || groundName == "soul_sand" || groundName == "mud";
    if (!takesSnow && !ground.has(kStateFullCollision) && !ground.has(kStateOpaqueCube)) return;
    if (!registry_.isAir(block(x, y + 1, z))) return;
    if (const auto snow = registry_.find("snow")) {
        host_.setBlock(x, y + 1, z, registry_.with(*snow, "layers", "1"));
        if (log) falcon::log::line("snow at %d %d %d: 1 layer (the first of the snowfall)\n", x, y + 1, z);
    }
}

// The blocks of a mod that tick every game tick (a machine). Where one stands is kept as it is placed; the chunks near the player are looked over now and then
// for the ones that came in another way (a save that was loaded, a command). At most kMaxModBlockTicksPerTick answer a tick: more than that take turns, so a
// field of a thousand machines cannot eat the frame.
void BlockPhysics::modBlockTicks() {
    if (!behaviours_->anyEveryTickBlock()) return;
    if (modTicker_.tick) {
        if (time_ >= nextModRescan_) {
            nextModRescan_ = time_ + kModTickRescanTicks;
            rescanModTickBlocks();
        }
    }
    // A block that is gone, or is another block now, is forgotten before anyone is asked about it (a callback may break one as it runs).
    for (auto it = modTickPositions_.begin(); it != modTickPositions_.end();) {
        it = isEveryTickBlock(block((*it)[0], (*it)[1], (*it)[2])) ? std::next(it) : modTickPositions_.erase(it);
    }
    if (!modTicker_.tick || modTickPositions_.empty()) return;
    const std::size_t total = modTickPositions_.size();
    const std::size_t count = std::min<std::size_t>(total, static_cast<std::size_t>(kMaxModBlockTicksPerTick));
    const std::size_t start = modTickCursor_ % total;
    std::vector<std::array<int, 3>> batch;
    batch.reserve(count);
    auto it = std::next(modTickPositions_.begin(), static_cast<std::ptrdiff_t>(start));
    for (std::size_t i = 0; i < count; ++i) {
        batch.push_back(*it);
        if (++it == modTickPositions_.end()) it = modTickPositions_.begin();
    }
    modTickCursor_ = (start + count) % total;  // (the slice after this one next tick; the set may grow or shrink while the callbacks run)
    for (const std::array<int, 3>& pos : batch) {
        const int index = registry_.state(block(pos[0], pos[1], pos[2])).block;
        if (!behaviours_->ticksEveryTick(index)) continue;  // (an earlier callback this tick took it away)
        modTicker_.tick(index, pos[0], pos[1], pos[2]);
    }
}

// A look over the chunks near the player (the ones the random ticks use) for a mod block that ticks every game tick, for the ones the place hook did not see.
// Only a section that holds such a block is unpacked, and no more than 4096 of them are found a look: the point is to catch a saved machine, not to sweep the world.
void BlockPhysics::rescanModTickBlocks() {
    if (!host_.player) return;
    static constexpr int kMaxFound = 4096;
    const PhysicsPlayer player = host_.player();
    const int cx = chunkOf(blockFloor((player.box.minX + player.box.maxX) * 0.5));
    const int cz = chunkOf(blockFloor((player.box.minZ + player.box.maxZ) * 0.5));
    std::size_t found = 0;
    for (int dz = -kRandomTickChunks; dz <= kRandomTickChunks && found < kMaxFound; ++dz) {
        for (int dx = -kRandomTickChunks; dx <= kRandomTickChunks && found < kMaxFound; ++dx) {
            const Chunk* chunk = level_.chunk({cx + dx, cz + dz});
            if (chunk == nullptr) continue;
            for (int s = 0; s < kSectionCount; ++s) {
                const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
                if (!section || section->isUniform()) continue;  // (a section of one block would be 4096 machines: not worth unpacking)
                // The palette of a Nibble/Byte section says whether any of it is a ticking mod block, without unpacking a block of it.
                bool candidate = false;
                for (const Block entry : section->palette) {
                    if (behaviours_->ticksEveryTick(registry_.state(entry).block)) {
                        candidate = true;
                        break;
                    }
                }
                if (!candidate && section->packing == Packing::Wide) {
                    for (int i = 0; i < kSectionVolume; ++i) {
                        if (behaviours_->ticksEveryTick(registry_.state(section->atIndex(i)).block)) {
                            candidate = true;
                            break;
                        }
                    }
                }
                if (!candidate) continue;
                for (int i = 0; i < kSectionVolume && found < kMaxFound; ++i) {
                    const Block b = section->atIndex(i);
                    if (!behaviours_->ticksEveryTick(registry_.state(b).block)) continue;
                    const int lx = i & 15, lz = (i >> 4) & 15, ly = (i >> 8) & 15;
                    modTickPositions_.insert({(cx + dx) * 16 + lx, kMinY + s * 16 + ly, (cz + dz) * 16 + lz});
                    ++found;
                }
            }
        }
    }
}

bool BlockPhysics::isEveryTickBlock(Block b) const { return behaviours_->ticksEveryTick(registry_.state(b).block); }

// ---------------------------------------------------------------------------------------------------------------
// Blocks that fall

bool BlockPhysics::isFree(Block b) const {
    const StateInfo& s = registry_.state(b);
    return s.has(kStateAir) || behaviours_->isFire(s.block) || s.has(kStateLiquid) || s.has(kStateReplaceable) ||
           behaviours_->replaceable(s.block);  // (the last: a mod block that said a falling block may pass through it)  // FallingBlock.isFree
}

bool BlockPhysics::touchesWater(int x, int y, int z, const Reader& at) const {
    static constexpr int kSides[5][3] = {{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};  // (not from below)
    for (const auto& d : kSides) {
        if (registry_.state(at(x + d[0], y + d[1], z + d[2])).has(kStateWater)) return true;
    }
    return false;
}

void BlockPhysics::spawnFalling(Block b, double x, double y, double z) {
    FallingBlock e;
    e.block = b;
    e.x = e.xo = x;
    e.y = e.yo = y;
    e.z = e.zo = z;
    e.id = nextId_++;
    falling_.push_back(e);
}

// When the block below is free the block becomes a falling entity (and the cell it leaves is air).
void BlockPhysics::tryFall(int x, int y, int z) {
    const Block b = block(x, y, z);
    if (!behaviours_->isFallable(registry_.state(b).block) || y < kMinY) return;
    if (!isFree(block(x, y - 1, z))) return;
    host_.setBlock(x, y, z, Block::Air);
    spawnFalling(b, x + 0.5, y, z + 0.5);
    // BrushableBlock.tick: a suspicious sand or gravel that falls is disableDrop()ed, so it is never given back as an item.
    if (registry_.type(registry_.state(b).block).name.starts_with("suspicious_")) falling_.back().dropItem = false;
}

void BlockPhysics::tickFalling(FallingBlock& e) {
    if (e.id < 0) return;
    if (registry_.isAir(e.block) || !level_.isLoaded(blockFloor(e.x), blockFloor(e.z))) {
        if (registry_.isAir(e.block)) e.id = -1;
        return;
    }
    ++e.time;
    e.xo = e.x;
    e.yo = e.y;
    e.zo = e.z;
    e.vy -= 0.04;  // gravity
    const std::array<double, 3> actual = collideAabb(level_, e.box(), e.vx, e.vy, e.vz);
    e.x += actual[0];
    e.y += actual[1];
    e.z += actual[2];
    if (std::abs(e.vx - actual[0]) > 1.0E-5) e.vx = 0.0;
    if (std::abs(e.vz - actual[2]) > 1.0E-5) e.vz = 0.0;
    const bool vertical = std::abs(e.vy - actual[1]) > 1.0E-5;
    e.onGround = vertical && e.vy < 0.0;
    if (vertical) e.vy = 0.0;
    if (!e.onGround && actual[1] < 0.0) e.fallDistance -= actual[1];  // (the step that lands does not count: Entity.checkFallDamage)
    const int bx = blockFloor(e.x), by = blockFloor(e.y + 1.0E-6), bz = blockFloor(e.z);
    const bool powder = behaviours_->isConcretePowder(registry_.state(e.block).block);
    const bool inWater = registry_.state(block(bx, by, bz)).has(kStateWater);
    // FrogspawnBlock.entityInside: a FallingBlockEntity that is in the cell breaks the eggs (destroyBlock, no drops).
    if (registry_.type(block(bx, by, bz)).name == "frogspawn" && host_.setBlock) host_.setBlock(bx, by, bz, Block::Air);
    if (!e.onGround && !(powder && inWater)) {
        if ((e.time > 100 && (by <= kMinY || by > kMaxY)) || e.time > 600) {  // lost: it drops as an item
            const Item item = itemRegistry().itemOfBlock(registry_.state(e.block).block);
            if (item != Item::Air) items_.spawn(ItemStack(item, 1), e.x, e.y, e.z, 0.0, 0.0, 0.0, 10, nextFloat() * 6.2831855f);
            e.id = -1;
        }
    } else {
        landFalling(e);
    }
    if (e.id >= 0) {
        e.vx *= 0.98;
        e.vy *= 0.98;
        e.vz *= 0.98;
    }
}

// FallingBlockEntity landing: an anvil hurts what is under it and may chip; then the block goes back into the world if its cell is free, or drops as an item.
void BlockPhysics::landFalling(FallingBlock& e) {
    const int bx = blockFloor(e.x), by = blockFloor(e.y + 1.0E-6), bz = blockFloor(e.z);
    const int index = registry_.state(e.block).block;
    const bool powder = behaviours_->isConcretePowder(index);
    const bool anvil = behaviours_->isAnvil(index);
    const bool inWater = registry_.state(block(bx, by, bz)).has(kStateWater);
    if (isSpeleothemName(registry_.type(index).name)) {
        // PointedDripstoneBlock.onBrokenAfterFall: a stalactite shatters into its item; its tip hurts whoever it lands on, six points a block fallen.
        const int fell = static_cast<int>(std::ceil(e.fallDistance - 1.0));
        if (fell > 0 && registry_.get(e.block, "thickness") == "tip" && host_.player && host_.hurtPlayer) {
            const PhysicsPlayer player = host_.player();
            if (player.hurtable && e.box().intersects(player.box)) host_.hurtPlayer(std::min(static_cast<float>(fell) * 6.0f, 40.0f), "fallingStalactite");
        }
        // SpeleothemBlock.onBrokenAfterFall sends the block's landing level event: LevelEventHandler 1045 (pointed dripstone) or 1052 (sulfur spike),
        // both at volume 2 and a pitch of 0.9 to 1.0.
        if (host_.sound) host_.sound(registry_.type(index).name == "sulfur_spike" ? "block.sulfur_spike.land" : "block.pointed_dripstone.land", 2.0f, 0.9f + nextFloat() * 0.1f, e.x, e.y, e.z);
        const Item item = itemRegistry().itemOfBlock(index);
        if (item != Item::Air) items_.spawn(ItemStack(item, 1), e.x, e.y, e.z, 0.0, 0.1, 0.0, 10, nextFloat() * 6.2831855f);
        e.id = -1;
        return;
    }
    if (anvil) {
        const int i = static_cast<int>(std::ceil(e.fallDistance - 1.0));
        if (i >= 0) {
            const float damage = std::min(std::floor(static_cast<float>(i) * 2.0f), 40.0f);  // Fallable: fallDamagePerDistance 2, max 40
            if (damage > 0.0f && host_.player) {
                const PhysicsPlayer player = host_.player();
                if (player.hurtable && e.box().intersects(player.box) && host_.hurtPlayer) host_.hurtPlayer(damage, "anvil");
            }
            if (damage > 0.0f && nextFloat() < 0.05f + static_cast<float>(i) * 0.05f) {  // AnvilBlock.damage: anvil, chipped, damaged, gone
                const std::string& name = registry_.type(index).name;
                const char* next = name == "anvil" ? "chipped_anvil" : name == "chipped_anvil" ? "damaged_anvil" : nullptr;
                if (next == nullptr) {
                    e.cancelDrop = true;
                } else if (const auto damaged = registry_.find(next)) {
                    const std::string_view facing = registry_.get(e.block, "facing");
                    e.block = facing.empty() ? *damaged : registry_.with(*damaged, "facing", facing);
                }
            }
        }
    }
    e.vx *= 0.7;
    e.vy *= -0.5;
    e.vz *= 0.7;
    const Block there = block(bx, by, bz);
    const bool canBeReplaced = registry_.isAir(there) || registry_.state(there).has(kStateReplaceable) || behaviours_->replaceable(registry_.state(there).block);
    const bool freeBelow = isFree(block(bx, by - 1, bz)) && (!powder || !inWater);
    if (e.cancelDrop) {
        if (host_.sound) host_.sound("block.anvil.destroy", 1.0f, 0.9f + nextFloat() * 0.1f, e.x, e.y, e.z);
        e.id = -1;
    } else if (canBeReplaced && !freeBelow) {
        Block placed = e.block;
        if (powder && inWater) {
            if (const int concrete = behaviours_->concreteOf(index); concrete >= 0) placed = registry_.defaultState(concrete);
        }
        if (host_.setBlock) host_.setBlock(bx, by, bz, placed);
        if (anvil && host_.sound) host_.sound("block.anvil.land", 0.3f, nextFloat() * 0.1f + 0.9f, bx + 0.5, by + 0.5, bz + 0.5);
        e.id = -1;
    } else {
        // FallingBlockEntity.tick: with nowhere to land, the block drops as its item unless it was disableDrop()ed (suspicious sand or gravel: lost).
        if (e.dropItem) {
            const Item item = itemRegistry().itemOfBlock(index);
            if (item != Item::Air) items_.spawn(ItemStack(item, 1), e.x, e.y, e.z, 0.0, 0.1, 0.0, 10, nextFloat() * 6.2831855f);
        }
        e.id = -1;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Placing and neighbours

void BlockPhysics::blockPlaced(int x, int y, int z) {
    const Block b = block(x, y, z);
    const int index = registry_.state(b).block;
    // A machine of a mod ticks from where it stands (and stops when another block takes its place).
    if (behaviours_->ticksEveryTick(index)) modTickPositions_.insert({x, y, z});
    else modTickPositions_.erase({x, y, z});
    if (behaviours_->isFallable(index)) {
        schedule(x, y, z, 2);
        if (behaviours_->isConcretePowder(index) && touchesWater(x, y, z, [this](int a, int c, int d) { return block(a, c, d); })) {
            if (const int concrete = behaviours_->concreteOf(index); concrete >= 0 && host_.setBlock) host_.setBlock(x, y, z, registry_.defaultState(concrete));
        }
    } else if (behaviours_->isSpreadingFire(index)) {
        schedule(x, y, z, 30 + nextInt(10));
    } else {
        scheduleSpecial(x, y, z, b, [this](int a, int c, int d) { return block(a, c, d); });
    }
}

Block BlockPhysics::afterNeighborChange(Block b, int x, int y, int z, const Reader& at) {
    const int index = registry_.state(b).block;
    if (const std::string& name = registry_.type(index).name; name.rfind("attached_", 0) == 0) {
        const std::string_view facing = registry_.get(b, "facing");
        const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0, dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
        const std::string fruit = name == "attached_melon_stem" ? "melon" : "pumpkin";
        if (registry_.type(static_cast<int>(registry_.state(at(x + dx, y, z + dz)).block)).name != fruit) {
            if (const auto stem = registry_.find(fruit + "_stem")) return registry_.with(*stem, "age", "7");
        }
        return b;
    }
    // FarmlandBlock.canSurvive / PathBlock.canSurvive: a block put on top turns them back into dirt when it isSolid() (the same legacy test
    // as mobBlocks: a slab or a stair counts, a torch or a carpet does not). A fence gate is let be, and farmland also keeps the blocks
    // its maintains_farmland tag lists (the crops, which are not solid anyway, and a moving piston).
    if (const std::string& name = registry_.type(index).name; name == "farmland" || name == "dirt_path") {
        const Block over = at(x, y + 1, z);
        const std::string& overName = registry_.type(over).name;
        const bool keeps = overName.ends_with("fence_gate") || (name == "farmland" && overName == "moving_piston");
        if (!keeps && mobBlocks(over)) {
            if (const auto dirt = registry_.find("dirt")) return *dirt;
        }
        return b;
    }
    // FrogspawnBlock.canSurvive (mayPlaceOn): water (fluid tag supports_frogspawn) under it and no fluid above. Without that it is gone
    // (updateShape gives air, no drops).
    if (registry_.type(index).name == "frogspawn") {
        const bool waterBelow = registry_.state(at(x, y - 1, z)).has(kStateWater);
        const bool fluidAbove = registry_.state(at(x, y + 1, z)).has(kStateLiquid);
        if (!waterBelow || fluidAbove) return Block::Air;
    }
    if (const std::string& name = registry_.type(index).name; name == "chorus_plant" || name == "chorus_flower") return chorusShape(b, x, y, z, at);
    // PointedDripstoneBlock: a length with nothing to stand on breaks; a stalactite with nothing to hang from falls two ticks later.
    if (isSpeleothemName(registry_.type(index).name)) {
        const bool hangs = registry_.get(b, "tip_direction") == "down";
        if (!registry_.isAir(at(x, hangs ? y + 1 : y - 1, z))) return b;
        if (!hangs) return Block::Air;
        schedule(x, y, z, 2);
        return b;
    }
    // AmethystClusterBlock.canSurvive: a bud or a cluster needs the block it grew out of.
    if (const std::string& name = registry_.type(index).name; name == "amethyst_cluster" || name.ends_with("_amethyst_bud")) {
        const std::string_view facing = registry_.get(b, "facing");
        const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0, dy = facing == "up" ? 1 : facing == "down" ? -1 : 0, dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
        return registry_.isAir(at(x - dx, y - dy, z - dz)) ? Block::Air : b;
    }
    if (behaviours_->isFallable(index)) {
        schedule(x, y, z, 2);
        if (behaviours_->isConcretePowder(index) && touchesWater(x, y, z, at)) {
            if (const int concrete = behaviours_->concreteOf(index); concrete >= 0) return registry_.defaultState(concrete);
        }
        return b;
    }
    if (behaviours_->isFire(index)) {
        if (!fireCanSurvive(b, x, y, z, at)) return Block::Air;
        if (behaviours_->isSpreadingFire(index)) {
            const std::string_view age = registry_.get(b, "age");
            return fireWithAge(x, y, z, std::atoi(std::string(age).c_str()), at);  // the flames on its sides follow what burns round it
        }
    } else if (registry_.type(index).name != "frosted_ice") {
        scheduleSpecial(x, y, z, b, at);
    }
    return b;
}

// ---------------------------------------------------------------------------------------------------------------
// Fire

bool BlockPhysics::canBurn(Block b) const {
    if (registry_.get(b, "waterlogged") == "true") return false;
    return behaviours_->igniteOdds(registry_.state(b).block) > 0;
}

bool BlockPhysics::validFireLocation(int x, int y, int z, const Reader& at) const {
    static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    for (const auto& d : kDir) {
        if (canBurn(at(x + d[0], y + d[1], z + d[2]))) return true;
    }
    return false;
}

bool BlockPhysics::fireCanSurvive(Block fire, int x, int y, int z, const Reader& at) const {
    const Block below = at(x, y - 1, z);
    const StateInfo& under = registry_.state(below);
    if (registry_.state(fire).block == soulFireBlock_) {  // soul fire stands on soul sand or soul soil only
        const std::string& name = registry_.type(under.block).name;
        return name == "soul_sand" || name == "soul_soil";
    }
    return under.has(kStateFullCollision) || under.has(kStateOpaqueCube) || validFireLocation(x, y, z, at);  // FireBlock.canSurvive
}

// The flames on a side show where something burns, unless the fire stands on a floor.
Block BlockPhysics::fireWithAge(int x, int y, int z, int age, const Reader& at) const {
    if (fireBlock_ < 0) return Block::Air;
    Block fire = registry_.with(registry_.defaultState(fireBlock_), "age", std::to_string(std::clamp(age, 0, 15)));
    const Block below = at(x, y - 1, z);
    const StateInfo& under = registry_.state(below);
    if (canBurn(below) || under.has(kStateFullCollision) || under.has(kStateOpaqueCube)) return fire;
    static constexpr struct {
        const char* name;
        int dx, dy, dz;
    } kSides[5] = {{"north", 0, 0, -1}, {"east", 1, 0, 0}, {"south", 0, 0, 1}, {"west", -1, 0, 0}, {"up", 0, 1, 0}};
    for (const auto& side : kSides) fire = registry_.with(fire, side.name, canBurn(at(x + side.dx, y + side.dy, z + side.dz)) ? "true" : "false");
    return fire;
}

Block BlockPhysics::fireStateAt(int x, int y, int z) const {  // BaseFireBlock.getState
    const Reader at = [this](int a, int b, int c) { return block(a, b, c); };
    const std::string& below = registry_.type(block(x, y - 1, z)).name;
    if (soulFireBlock_ >= 0 && (below == "soul_sand" || below == "soul_soil")) return registry_.defaultState(soulFireBlock_);
    return fireWithAge(x, y, z, 0, at);
}

bool BlockPhysics::canPlaceFireAt(int x, int y, int z) const {  // BaseFireBlock.canBePlacedAt
    if (!registry_.isAir(block(x, y, z)) || y < kMinY || y >= kMaxY) return false;
    const Reader at = [this](int a, int b, int c) { return block(a, b, c); };
    return fireCanSurvive(fireStateAt(x, y, z), x, y, z, at);
}

int BlockPhysics::igniteOddsAround(int x, int y, int z) const {  // Only an empty cell can catch
    if (!registry_.isAir(block(x, y, z))) return 0;
    static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    int best = 0;
    for (const auto& d : kDir) {
        const Block n = block(x + d[0], y + d[1], z + d[2]);
        if (registry_.get(n, "waterlogged") == "true") continue;
        best = std::max(best, behaviours_->igniteOdds(registry_.state(n).block));
    }
    return best;
}

// A block next to the fire may catch (becoming fire) or burn away; TNT that does goes off.
void BlockPhysics::checkBurnOut(int x, int y, int z, int chance, int age) {
    const Block b = block(x, y, z);
    const int index = registry_.state(b).block;
    if (registry_.get(b, "waterlogged") == "true") return;
    const int burn = behaviours_->burnOdds(index);
    if (burn <= 0 || nextInt(chance) >= burn) return;
    // FireBlock.checkBurnOut: a block the rain falls on burns away rather than catching fire.
    if (nextInt(age + 10) < 5 && !(host_.rainsAt && host_.rainsAt(x, y, z))) {
        const int newAge = std::min(age + nextInt(5) / 4, 15);
        host_.setBlock(x, y, z, fireWithAge(x, y, z, newAge, [this](int a, int c, int d) { return block(a, c, d); }));
    } else {
        host_.setBlock(x, y, z, Block::Air);
    }
    if (behaviours_->isTnt(index)) primeTnt(x, y, z);
}

// FireBlock.tick (the damp biomes are not modelled: a fire in the rain is the one difference the weather makes).
void BlockPhysics::fireTick(int x, int y, int z) {
    const Reader at = [this](int a, int b, int c) { return block(a, b, c); };
    Block state = block(x, y, z);
    schedule(x, y, z, 30 + nextInt(10));
    if (fireSpreadRadius_ == 0) return;  // the game rule fire_spread_radius_around_player: no fire ticks at all
    if (fireSpreadRadius_ > 0 && host_.player) {  // ... and none far from the player
        const PhysicsPlayer player = host_.player();
        const double dx = x + 0.5 - (player.box.minX + player.box.maxX) * 0.5, dz = z + 0.5 - (player.box.minZ + player.box.maxZ) * 0.5;
        if (dx * dx + dz * dz > static_cast<double>(fireSpreadRadius_) * fireSpreadRadius_) return;
    }
    if (!fireCanSurvive(state, x, y, z, at)) {
        host_.setBlock(x, y, z, Block::Air);
        return;
    }
    // FireBlock.isNearRain: rain on the fire, or on one of its four side neighbours, puts it out and holds back its spread.
    const auto rainsOn = [this](int a, int b, int c) { return host_.rainsAt && host_.rainsAt(a, b, c); };
    const auto nearRain = [&rainsOn](int a, int b, int c) {
        return rainsOn(a, b, c) || rainsOn(a - 1, b, c) || rainsOn(a + 1, b, c) || rainsOn(a, b, c - 1) || rainsOn(a, b, c + 1);
    };
    const bool rainedOn = nearRain(x, y, z);
    const Block below = block(x, y - 1, z);
    const std::string& belowName = registry_.type(below).name;
    // #minecraft:infiniburn_overworld, and the bedrock that #infiniburn_end adds.
    const bool infiniburn = belowName == "netherrack" || belowName == "magma_block" || (bedrockBurns_ && belowName == "bedrock");
    const int age = std::atoi(std::string(registry_.get(state, "age")).c_str());
    // FireBlock.tick: the rain puts a fire out, the sooner the older it is; one on an infiniburn block stays.
    if (rainedOn && !infiniburn && nextFloat() < 0.2f + static_cast<float>(age) * 0.03f) {
        host_.setBlock(x, y, z, Block::Air);
        return;
    }
    const int newAge = std::min(15, age + nextInt(3) / 2);  // (FireBlock.tick: the rain does not age a fire faster, it puts it out)
    if (age != newAge) {
        state = registry_.with(state, "age", std::to_string(newAge));
        host_.setBlock(x, y, z, state);
    }
    if (!infiniburn) {
        if (!validFireLocation(x, y, z, at)) {
            const StateInfo& under = registry_.state(below);
            if (!(under.has(kStateFullCollision) || under.has(kStateOpaqueCube)) || age > 3) host_.setBlock(x, y, z, Block::Air);
            return;
        }
        if (age == 15 && nextInt(4) == 0 && !canBurn(below)) {
            host_.setBlock(x, y, z, Block::Air);
            return;
        }
    }
    // FireBlock.tick: in a biome with increased fire burnout (the jungles, the mangrove swamp, the peaks) each neighbour's burn roll is
    // 50 out of a smaller range (so it burns more often), and the fire spreads at half the odds.
    const bool increasedBurnout = host_.increasedFireBurnout && host_.increasedFireBurnout(x, y, z);
    const int extra = increasedBurnout ? -50 : 0;
    checkBurnOut(x + 1, y, z, 300 + extra, age);
    checkBurnOut(x - 1, y, z, 300 + extra, age);
    checkBurnOut(x, y - 1, z, 250 + extra, age);
    checkBurnOut(x, y + 1, z, 250 + extra, age);
    checkBurnOut(x, y, z - 1, 300 + extra, age);
    checkBurnOut(x, y, z + 1, 300 + extra, age);
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dy = -1; dy <= 4; ++dy) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                int rate = 100;
                if (dy > 1) rate += (dy - 1) * 100;
                const int mx = x + dx, my = y + dy, mz = z + dz;
                const int ignite = igniteOddsAround(mx, my, mz);
                if (ignite <= 0) continue;
                int odds = (ignite + 40 + difficulty_ * 7) / (age + 30);  // (FireBlock.tick: harder worlds burn faster)
                if (increasedBurnout) odds /= 2;
                if (odds > 0 && nextInt(rate) <= odds && !nearRain(mx, my, mz)) {  // (FireBlock.tick: not into the rain)
                    const int fireAge = std::min(15, age + nextInt(5) / 4);
                    host_.setBlock(mx, my, mz, fireWithAge(mx, my, mz, fireAge, at));
                }
            }
        }
    }
}

// Lava sets fire to the air above it where something near burns, and to flammable blocks next to it.
void BlockPhysics::lavaRandomTick(int x, int y, int z) {
    if (fireSpreadRadius_ == 0) return;  // LavaFluid.randomTick: no fire where fire may not spread
    if (fireSpreadRadius_ > 0 && host_.player) {
        const PhysicsPlayer player = host_.player();
        const double dx = x + 0.5 - (player.box.minX + player.box.maxX) * 0.5, dz = z + 0.5 - (player.box.minZ + player.box.maxZ) * 0.5;
        if (dx * dx + dz * dz > static_cast<double>(fireSpreadRadius_) * fireSpreadRadius_) return;
    }
    const auto flammable = [this](int a, int b, int c) { return registry_.state(block(a, b, c)).has(kStateIgnitedByLava); };
    const int i = nextInt(3);
    if (i > 0) {
        int px = x, py = y, pz = z;
        for (int j = 0; j < i; ++j) {
            px += nextInt(3) - 1;
            py += 1;
            pz += nextInt(3) - 1;
            if (!level_.isLoaded(px, pz)) return;
            const Block b = block(px, py, pz);
            if (registry_.isAir(b)) {
                static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
                bool near = false;
                for (const auto& d : kDir) near = near || flammable(px + d[0], py + d[1], pz + d[2]);
                if (near) {
                    host_.setBlock(px, py, pz, fireStateAt(px, py, pz));
                    return;
                }
            } else if (registry_.state(b).has(kStateFullCollision) || registry_.state(b).has(kStateOpaqueCube)) {
                return;
            }
        }
    } else {
        for (int k = 0; k < 3; ++k) {
            const int px = x + nextInt(3) - 1, pz = z + nextInt(3) - 1;
            if (!level_.isLoaded(px, pz)) return;
            if (registry_.isAir(block(px, y + 1, pz)) && flammable(px, y, pz)) host_.setBlock(px, y + 1, pz, fireStateAt(px, y + 1, pz));
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// TNT and explosions

// TntBlock.prime and wasExploded: a block of TNT is lit (by fire, a redstone signal, a blast, a dispenser...) only while the game rule tnt_explodes is on.
void BlockPhysics::primeTnt(int x, int y, int z, int fuse, bool byPlayer) {
    if (tntExplodes_) spawnTnt(x + 0.5, y, z + 0.5, fuse, byPlayer);
}

int BlockPhysics::killTnt(const std::function<bool(const PrimedTnt&)>& which) {
    int n = 0;
    for (PrimedTnt& e : tnt_) {
        if (e.id >= 0 && which(e)) {
            e.id = -1;
            ++n;
        }
    }
    tnt_.erase(std::remove_if(tnt_.begin(), tnt_.end(), [](const PrimedTnt& e) { return e.id < 0; }), tnt_.end());
    return n;
}

int BlockPhysics::killFalling(const std::function<bool(const FallingBlock&)>& which) {
    int n = 0;
    for (FallingBlock& e : falling_) {
        if (e.id >= 0 && which(e)) {
            e.id = -1;
            ++n;
        }
    }
    falling_.erase(std::remove_if(falling_.begin(), falling_.end(), [](const FallingBlock& e) { return e.id < 0; }), falling_.end());
    return n;
}

// The entity itself (EntityType.TNT, what /summon makes): it is made whatever tnt_explodes says, and explodes only when the rule is on.
void BlockPhysics::spawnTnt(double x, double y, double z, int fuse, bool byPlayer) {
    PrimedTnt e;
    e.byPlayer = byPlayer;
    const double angle = static_cast<double>(nextFloat()) * std::numbers::pi * 2.0;
    e.x = e.xo = x;
    e.y = e.yo = y;
    e.z = e.zo = z;
    e.vx = -std::sin(angle) * 0.02;
    e.vy = 0.2;
    e.vz = -std::cos(angle) * 0.02;
    e.fuse = fuse;
    e.id = nextId_++;
    tnt_.push_back(e);
    if (host_.sound) host_.sound("entity.tnt.primed", 1.0f, 1.0f, e.x, e.y, e.z);
}

void BlockPhysics::tickTnt(PrimedTnt& e) {
    if (e.id < 0) return;
    e.xo = e.x;
    e.yo = e.y;
    e.zo = e.z;
    e.vy -= 0.04;
    const std::array<double, 3> actual = collideAabb(level_, e.box(), e.vx, e.vy, e.vz);
    e.x += actual[0];
    e.y += actual[1];
    e.z += actual[2];
    if (std::abs(e.vx - actual[0]) > 1.0E-5) e.vx = 0.0;
    if (std::abs(e.vz - actual[2]) > 1.0E-5) e.vz = 0.0;
    const bool vertical = std::abs(e.vy - actual[1]) > 1.0E-5;
    e.onGround = vertical && e.vy < 0.0;
    if (vertical) e.vy = 0.0;
    e.vx *= 0.98;
    e.vy *= 0.98;
    e.vz *= 0.98;
    if (e.onGround) {
        e.vx *= 0.7;
        e.vy *= -0.5;
        e.vz *= 0.7;
    }
    if (--e.fuse <= 0) {
        const double x = e.x, y = e.y + 0.98 * 0.0625, z = e.z;
        const bool byPlayer = e.byPlayer;  // (copied: the explosion may add TNT to the list, which moves e)
        e.id = -1;
        tntBlast_ = true;
        tntByPlayer_ = byPlayer;
        // PrimedTnt.explode: the blast happens only while tnt_explodes is on (the entity is gone either way).
        if (tntExplodes_) explode(x, y, z, 4.0f);
        tntBlast_ = false;
        tntByPlayer_ = false;
    }
}

// How much of a body an explosion can see (Explosion.getSeenPercent): rays from a grid of points in the box to the centre, the share that reach it unblocked.
float BlockPhysics::seenPercent(double cx, double cy, double cz, const Aabb& box) const {
    const double sx = box.maxX - box.minX, sy = box.maxY - box.minY, sz = box.maxZ - box.minZ;
    const double dx = 1.0 / (sx * 2.0 + 1.0), dy = 1.0 / (sy * 2.0 + 1.0), dz = 1.0 / (sz * 2.0 + 1.0);
    const double ox = (1.0 - std::floor(1.0 / dx) * dx) / 2.0, oz = (1.0 - std::floor(1.0 / dz) * dz) / 2.0;
    if (dx < 0.0 || dy < 0.0 || dz < 0.0) return 0.0f;
    int seen = 0, total = 0;
    for (double k = 0.0; k <= 1.0; k += dx) {
        for (double l = 0.0; l <= 1.0; l += dy) {
            for (double m = 0.0; m <= 1.0; m += dz) {
                const double px = box.minX + sx * k + ox, py = box.minY + sy * l, pz = box.minZ + sz * m + oz;
                const double vx = cx - px, vy = cy - py, vz = cz - pz;
                const double length = std::sqrt(vx * vx + vy * vy + vz * vz);
                bool clear = true;
                const int steps = std::max(1, static_cast<int>(std::ceil(length / 0.25)));
                for (int s = 1; s < steps && clear; ++s) {
                    const double t = static_cast<double>(s) / steps;
                    const double qx = px + vx * t, qy = py + vy * t, qz = pz + vz * t;
                    clear = !aabbCollides(level_, Aabb{qx - 0.02, qy - 0.02, qz - 0.02, qx + 0.02, qy + 0.02, qz + 0.02});
                }
                if (clear) ++seen;
                ++total;
            }
        }
    }
    return total == 0 ? 0.0f : static_cast<float>(seen) / static_cast<float>(total);
}

// ServerExplosion: rays leave the centre through a 16 x 16 x 16 grid, losing strength to the blocks they pass; every block they still reach with strength left is
// destroyed (and drops what its loot table says: TNT does not thin its drops out). TNT among them is set off with a short fuse. What stands near is hurt and
// thrown, the closer the more, the less so behind cover. `fire` is Explosion.finalizeExplosion's own flag: a third of the cells it cleared, with ground under them,
// are left burning.
int BlockPhysics::explodeByBlock(double x, double y, double z, float radius, bool fire) {
    blockBlast_ = true;
    const int destroyed = explode(x, y, z, radius, fire);
    blockBlast_ = false;
    return destroyed;
}

int BlockPhysics::explode(double cx, double cy, double cz, float radius, bool fire, bool breakBlocks) {
    std::set<std::array<int, 3>> destroyed;
    for (int j = 0; breakBlocks && j < 16; ++j) {
        for (int k = 0; k < 16; ++k) {
            for (int l = 0; l < 16; ++l) {
                if (j != 0 && j != 15 && k != 0 && k != 15 && l != 0 && l != 15) continue;
                double dx = j / 15.0 * 2.0 - 1.0, dy = k / 15.0 * 2.0 - 1.0, dz = l / 15.0 * 2.0 - 1.0;
                const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
                dx /= length;
                dy /= length;
                dz /= length;
                float power = radius * (0.7f + nextFloat() * 0.6f);
                double px = cx, py = cy, pz = cz;
                for (; power > 0.0f; power -= 0.22500001f) {
                    const int bx = blockFloor(px), by = blockFloor(py), bz = blockFloor(pz);
                    if (by < kMinY || by >= kMaxY) break;
                    const Block b = block(bx, by, bz);
                    if (!registry_.isAir(b)) {
                        power -= (registry_.state(b).explosionResistance + 0.3f) * 0.3f;
                        if (power > 0.0f) destroyed.insert({bx, by, bz});
                    }
                    px += dx * 0.3;
                    py += dy * 0.3;
                    pz += dz * 0.3;
                }
            }
        }
    }
    const float diameter = radius * 2.0f;
    const auto affect = [&](double ex, double ey, double ez, double eyeY, float seen, double& outDx, double& outDy, double& outDz, float& impact) {
        const double dist = std::sqrt((ex - cx) * (ex - cx) + (ey - cy) * (ey - cy) + (ez - cz) * (ez - cz)) / diameter;
        if (dist > 1.0) return false;
        double dx = ex - cx, dy = eyeY - cy, dz = ez - cz;
        const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (length == 0.0) return false;
        outDx = dx / length;
        outDy = dy / length;
        outDz = dz / length;
        impact = static_cast<float>((1.0 - dist) * seen);
        return true;
    };
    // The player.
    if (host_.player) {
        const PhysicsPlayer p = host_.player();
        double dx, dy, dz;
        float impact;
        const double px = (p.box.minX + p.box.maxX) * 0.5, pz = (p.box.minZ + p.box.maxZ) * 0.5;
        if (p.hurtable && affect(px, p.box.minY, pz, p.eyeY, seenPercent(cx, cy, cz, p.box), dx, dy, dz, impact) && impact > 0.0f) {
            const auto damage = static_cast<float>(static_cast<int>((impact * impact + impact) / 2.0f * 7.0f * diameter + 1.0f));
            // (a bed or an anchor blast is the bad_respawn_point damage type, which Falcon tells by its message id; the others are "explosion")
            const ExplosionSource source = sourceOfBlast();
            if (host_.blastPlayer) host_.blastPlayer(damage, cx, cz, source);
            else if (host_.hurtPlayer) host_.hurtPlayer(damage, source == ExplosionSource::Block ? "badRespawnPoint" : source == ExplosionSource::PlayerTnt ? "explosion.player" : "explosion");
            if (host_.pushPlayer) host_.pushPlayer(dx * impact, dy * impact, dz * impact);
        }
    }
    // The other living things near (Explosion.hurtEntities): hurt by how much of the bang they caught, and thrown the same way as the player.
    if (host_.entities && host_.hurtEntity) {
        for (const PhysicsEntity& e : host_.entities()) {
            const double ex = (e.box.minX + e.box.maxX) * 0.5, ez = (e.box.minZ + e.box.maxZ) * 0.5;
            // The distance first: seenPercent walks a grid of rays over the box, and most of the world's mobs are nowhere near this bang.
            const double reachX = ex - cx, reachY = e.box.minY - cy, reachZ = ez - cz;
            if (std::sqrt(reachX * reachX + reachY * reachY + reachZ * reachZ) > static_cast<double>(diameter)) continue;
            double dx, dy, dz;
            float impact;
            if (!affect(ex, e.box.minY, ez, e.eyeY, seenPercent(cx, cy, cz, e.box), dx, dy, dz, impact) || impact <= 0.0f) continue;
            host_.hurtEntity(e.id, static_cast<float>(static_cast<int>((impact * impact + impact) / 2.0f * 7.0f * diameter + 1.0f)), dx * impact, dy * impact, dz * impact);
        }
    }
    // The armor stands near it (ArmorStand.ignoreExplosion is false for a visible one when the blast affects blocks, and hurtServer then breaks
    // it: brokenByAnything). Its distance is from its feet, as Explosion.hurtEntities measures an entity's position. A blast that breaks no
    // blocks leaves them standing.
    if (breakBlocks && host_.stands && host_.breakStand) {
        for (const PhysicsEntity& stand : host_.stands()) {
            const double sx = (stand.box.minX + stand.box.maxX) * 0.5, sz = (stand.box.minZ + stand.box.maxZ) * 0.5;
            double dx, dy, dz;
            float impact;
            if (!affect(sx, stand.box.minY, sz, stand.box.minY, 1.0f, dx, dy, dz, impact)) continue;
            host_.breakStand(stand.id);
        }
    }
    // Dropped items (the bigger bangs destroy them) and other TNT (thrown about).
    for (ItemEntity& item : items_.items()) {
        double dx, dy, dz;
        float impact;
        if (!affect(item.x, item.y, item.z, item.y + 0.125, 1.0f, dx, dy, dz, impact)) continue;
        // (ItemEntity.hurtServer: a nether star takes no harm from a blast, it is only thrown)
        if (static_cast<int>((impact * impact + impact) / 2.0f * 7.0f * diameter + 1.0f) >= 5 && (item.stack.isEmpty() || item.stack.type().name != "nether_star")) {
            item.stack = ItemStack();
        } else {
            item.vx += dx * impact;
            item.vy += dy * impact;
            item.vz += dz * impact;
        }
    }
    for (PrimedTnt& other : tnt_) {
        double dx, dy, dz;
        float impact;
        if (other.id < 0 || !affect(other.x, other.y, other.z, other.y, 1.0f, dx, dy, dz, impact)) continue;
        other.vx += dx * impact;
        other.vy += dy * impact;
        other.vz += dz * impact;
    }
    // The blocks, in random order.
    std::vector<std::array<int, 3>> order(destroyed.begin(), destroyed.end());
    std::shuffle(order.begin(), order.end(), rng_);
    int cleared = 0;
    if (host_.beginBatch) host_.beginBatch();
    // ServerExplosion.interactWithBlocks: the drops of every block go into piles (StackCollector): a drop joins the first pile it can, up to 16 of
    // one item (ItemEntity.merge with 16), and each pile is popped where the first block of it stood, once every block has been hit.
    std::vector<std::pair<std::array<int, 3>, ItemStack>> piles;
    for (const std::array<int, 3>& pos : order) {
        const Block b = block(pos[0], pos[1], pos[2]);
        if (registry_.isAir(b)) continue;
        const int index = registry_.state(b).block;
        if (behaviours_->isTnt(index)) {
            // TntBlock.onExplosionHit: a short fuse (80 / 8 .. 80 / 4 + 80 / 8); the TNT it starts has the same igniter as the blast's TNT.
            primeTnt(pos[0], pos[1], pos[2], nextInt(20) + 10, tntBlast_ && tntByPlayer_);
        } else if (host_.drops) {
            // LootContext's explosion_radius, with the rule on: the tables' survives_explosion and explosion_decay then decide what is left (BlockLoot::drops).
            const bool decay = host_.explosionDecay && host_.explosionDecay(sourceOfBlast());
            for (ItemStack drop : host_.drops(b, decay ? radius : 0.0f)) {
                for (auto& entry : piles) {
                    ItemStack& pile = entry.second;
                    if (drop.isEmpty()) break;
                    // ItemEntity.areMergable: the same item and components, and the pile plus the drop still fits one stack.
                    if (!isSameItemSameComponents(pile, drop) || pile.count + drop.count > pile.maxStackSize()) continue;
                    const int delta = std::min(std::min(pile.maxStackSize(), 16) - pile.count, drop.count);
                    pile.grow(delta);
                    drop.shrink(delta);
                }
                if (!drop.isEmpty()) piles.push_back({pos, drop});
            }
        }
        if (host_.setBlock) host_.setBlock(pos[0], pos[1], pos[2], Block::Air);
        ++cleared;
    }
    // Block.popResource: each pile appears at the middle of its block, jittered by a quarter of a block, and is thrown a little.
    for (const auto& [pos, pile] : piles) {
        const auto jitter = [this] { return static_cast<double>(nextFloat()) * 0.5 - 0.25; };
        items_.spawn(pile, pos[0] + 0.5 + jitter(), pos[1] + 0.5 + jitter() - 0.125, pos[2] + 0.5 + jitter(), static_cast<double>(nextFloat()) * 0.2 - 0.1, 0.2,
                     static_cast<double>(nextFloat()) * 0.2 - 0.1, 10, nextFloat() * 6.2831855f);
    }
    // The fire it leaves (Explosion.finalizeExplosion): a third of the cells it cleared, with something solid under them, burn. It goes through the
    // world's own block change, so a fire that cannot stand there does not stay (the neighbours are told either way).
    if (fire && host_.setBlock) {
        for (const std::array<int, 3>& pos : order) {
            if (nextInt(3) != 0) continue;
            const int x = pos[0], y = pos[1], z = pos[2];
            if (!registry_.isAir(block(x, y, z))) continue;
            // ServerExplosion.createFire: the ground must be isSolidRender() (a full opaque face), so glass or leaves under a cell do not take fire.
            const Block under = block(x, y - 1, z);
            if (!registry_.state(under).has(kStateOpaqueCube)) continue;
            if (!canPlaceFireAt(x, y, z)) continue;
            host_.setBlock(x, y, z, fireStateAt(x, y, z));
        }
    }
    if (host_.endBatch) host_.endBatch();
    if (host_.sound) host_.sound("entity.generic.explode", 4.0f, (1.0f + (nextFloat() - nextFloat()) * 0.2f) * 0.7f, cx, cy, cz);
    if (host_.exploded) host_.exploded(cx, cy, cz, radius, cleared);
    return cleared;
}

// ServerExplosion.explode with SimpleExplosionDamageCalculator(true, false, knockbackMultiplier, immuneBlocks): the ray grid is the one
// explode() uses, but with an immune block set only those blocks cost power (all others leave the ray untouched), positions are only
// collected when the interaction triggers blocks, nothing is hurt or destroyed, bodies are thrown by the multiplier, and each collected
// position is handed to triggerBlock (BlockBehaviour.onExplosionHit) in shuffled order.
int BlockPhysics::triggerExplosion(double cx, double cy, double cz, const TriggerBlast& blast) {
    const float radius = blast.radius;
    std::set<std::array<int, 3>> reached;
    if (blast.triggerBlocks) {
        constexpr float kImmuneResistance = 3600000.0f;
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                for (int l = 0; l < 16; ++l) {
                    if (j != 0 && j != 15 && k != 0 && k != 15 && l != 0 && l != 15) continue;
                    double dx = j / 15.0 * 2.0 - 1.0, dy = k / 15.0 * 2.0 - 1.0, dz = l / 15.0 * 2.0 - 1.0;
                    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
                    dx /= length;
                    dy /= length;
                    dz /= length;
                    float power = radius * (0.7f + nextFloat() * 0.6f);
                    double px = cx, py = cy, pz = cz;
                    for (; power > 0.0f; power -= 0.22500001f) {
                        const int bx = blockFloor(px), by = blockFloor(py), bz = blockFloor(pz);
                        if (by < kMinY || by >= kMaxY) break;
                        const Block b = block(bx, by, bz);
                        if (blast.hasImmuneBlocks) {
                            const int index = registry_.state(b).block;
                            if (std::find(blast.immuneBlocks.begin(), blast.immuneBlocks.end(), index) != blast.immuneBlocks.end()) {
                                power -= (kImmuneResistance + 0.3f) * 0.3f;
                            }
                        } else if (!registry_.isAir(b)) {
                            // ExplosionDamageCalculator.getBlockExplosionResistance: every non-empty block has its own resistance.
                            power -= (registry_.state(b).explosionResistance + 0.3f) * 0.3f;
                        }
                        if (power > 0.0f) reached.insert({bx, by, bz});
                        const double step = static_cast<double>(0.3f);
                        px += dx * step;
                        py += dy * step;
                        pz += dz * step;
                    }
                }
            }
        }
    }
    // ServerExplosion.hurtEntities: radius under 1e-5 touches nothing; otherwise bodies in a box two radii across (plus a block) are
    // thrown away from the centre by (1 - distance) * seen * multiplier. No damage is dealt here.
    if (radius >= 1.0e-5f) {
        const float diameterF = radius * 2.0f;
        const double diameter = static_cast<double>(diameterF);
        const int minX = blockFloor(cx - diameter - 1.0), maxX = blockFloor(cx + diameter + 1.0);
        const int minY = blockFloor(cy - diameter - 1.0), maxY = blockFloor(cy + diameter + 1.0);
        const int minZ = blockFloor(cz - diameter - 1.0), maxZ = blockFloor(cz + diameter + 1.0);
        const Aabb region{static_cast<double>(minX), static_cast<double>(minY), static_cast<double>(minZ),
                          static_cast<double>(maxX + 1), static_cast<double>(maxY + 1), static_cast<double>(maxZ + 1)};
        const auto inRegion = [&](const Aabb& box) {
            return box.maxX >= region.minX && box.minX <= region.maxX && box.maxY >= region.minY && box.minY <= region.maxY &&
                   box.maxZ >= region.minZ && box.minZ <= region.maxZ;
        };
        // The throw for one body: false when it is out of reach or gets nothing (a flying player, or a zero multiplier).
        const auto knockback = [&](double ex, double ey, double ez, double eyeY, const Aabb& box, double multiplier, double& outX, double& outY,
                                   double& outZ) {
            const double toX = ex - cx, toY = ey - cy, toZ = ez - cz;
            const double dist = std::sqrt(toX * toX + toY * toY + toZ * toZ) / diameter;
            if (dist > 1.0) return false;
            double dx = ex - cx, dy = eyeY - cy, dz = ez - cz;
            const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (length == 0.0) return false;
            dx /= length;
            dy /= length;
            dz /= length;
            const float seen = multiplier != 0.0 ? seenPercent(cx, cy, cz, box) : 0.0f;
            const double knock = (1.0 - dist) * static_cast<double>(seen) * multiplier;
            if (knock == 0.0) return false;
            outX = dx * knock;
            outY = dy * knock;
            outZ = dz * knock;
            return true;
        };
        if (host_.player) {
            const PhysicsPlayer p = host_.player();
            if (inRegion(p.box)) {
                const double px = (p.box.minX + p.box.maxX) * 0.5, pz = (p.box.minZ + p.box.maxZ) * 0.5;
                double dx, dy, dz;
                // SimpleExplosionDamageCalculator.getKnockbackMultiplier: a flying player gets 0, everyone else the blast's multiplier.
                if (knockback(px, p.box.minY, pz, p.eyeY, p.box, p.flying ? 0.0 : static_cast<double>(blast.knockbackMultiplier), dx, dy, dz) &&
                    host_.pushPlayer) {
                    host_.pushPlayer(dx, dy, dz);
                }
            }
        }
        if (host_.entities && host_.pushEntity) {
            for (const PhysicsEntity& e : host_.entities()) {
                if (!inRegion(e.box)) continue;
                const double ex = (e.box.minX + e.box.maxX) * 0.5, ez = (e.box.minZ + e.box.maxZ) * 0.5;
                double dx, dy, dz;
                if (knockback(ex, e.box.minY, ez, e.eyeY, e.box, static_cast<double>(blast.knockbackMultiplier), dx, dy, dz)) {
                    host_.pushEntity(e.id, dx, dy, dz);
                }
            }
        }
        // Dropped items, primed TNT and falling blocks are entities too: they are only thrown, never destroyed.
        for (ItemEntity& item : items_.items()) {
            double dx, dy, dz;
            if (knockback(item.x, item.y, item.z, item.y + 0.2125, item.box(), static_cast<double>(blast.knockbackMultiplier), dx, dy, dz)) {
                item.vx += dx;
                item.vy += dy;
                item.vz += dz;
            }
        }
        for (PrimedTnt& other : tnt_) {
            double dx, dy, dz;
            if (other.id < 0) continue;
            if (knockback(other.x, other.y, other.z, other.y, other.box(), static_cast<double>(blast.knockbackMultiplier), dx, dy, dz)) {
                other.vx += dx;
                other.vy += dy;
                other.vz += dz;
            }
        }
        for (FallingBlock& other : falling_) {
            double dx, dy, dz;
            if (knockback(other.x, other.y, other.z, other.y + 0.49, other.box(), static_cast<double>(blast.knockbackMultiplier), dx, dy, dz)) {
                other.vx += dx;
                other.vy += dy;
                other.vz += dz;
            }
        }
    }
    if (host_.triggerBlock && !reached.empty()) {
        std::vector<std::array<int, 3>> order(reached.begin(), reached.end());
        std::shuffle(order.begin(), order.end(), rng_);
        for (const std::array<int, 3>& pos : order) host_.triggerBlock(pos[0], pos[1], pos[2]);
    }
    return static_cast<int>(reached.size());
}

}  // namespace falcon
