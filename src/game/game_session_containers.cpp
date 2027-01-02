#include "falcon/worldgen/structure_place.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/world/vanilla_world.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/audio/sound_system.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_render.hpp"
#include "falcon/world/components.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/util/log.hpp"
#include "falcon/assets/image.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <string>

// GameSession: the blocks of a world played here that hold items or open a window: a crafting table, chests (single and double), barrels, shulker boxes, hoppers, dispensers and droppers,
// the player's ender chest, furnaces, blast furnaces and smokers that burn fuel and cook, and the anvil (whose own rules and window work are in game_session_anvil.cpp). The stonecutter,
// loom, grindstone, smithing table and beacon, and the three blocks that still say what they need (the cartography table, the lectern and the crafter), are game_session_stations.cpp's.

namespace falcon {

using namespace session;

namespace {

// The four horizontal directions in the order the game turns them clockwise (Direction.getClockWise): north, east, south, west.
constexpr int kStepX[4] = {0, 1, 0, -1};
constexpr int kStepZ[4] = {-1, 0, 1, 0};
constexpr const char* kDirectionName[4] = {"north", "east", "south", "west"};

int directionOf(std::string_view name) {
    for (int i = 0; i < 4; ++i) {
        if (name == kDirectionName[i]) return i;
    }
    return -1;
}
int clockwise(int d) { return (d + 1) % 4; }
int counterClockwise(int d) { return (d + 3) % 4; }
int opposite(int d) { return (d + 2) % 4; }
// The horizontal direction of a block face (-1 for up and down).
int directionOfFace(int face) {
    switch (face) {
        case kEast: return 1;
        case kWest: return 3;
        case kSouth: return 2;
        case kNorth: return 0;
        default: return -1;
    }
}

}  // namespace

// ChestBlock.getConnectedDirection: where the other half of a double chest is.
static int connectedDirection(int facing, std::string_view type) { return type == "left" ? clockwise(facing) : counterClockwise(facing); }

// ---- loot in the containers structures leave behind ----
// A structure's chest carries the game's loot table; it is rolled the first time anything looks inside, as
// RandomizableContainerBlockEntity.unpackLootTable does (LootTable.fill: roll, split the stacks, shuffle them into slots).
void GameSession::prepareLootStorage(BlockStorage& storage) {
    if (storage.lootTable.empty() || storage.lootRolled) return;
    storage.lootRolled = true;
    const std::string table = storage.lootTable;
    storage.lootTable.clear();
    if (!loot_) return;
    // A template's LootTableSeed pins the draw; a seed of 0 (or none) is a fresh roll from the session's own random.
    std::mt19937 random = storage.lootSeed != 0 ? std::mt19937(static_cast<std::uint32_t>(storage.lootSeed)) : std::mt19937(rng_());
    // The table's location_check conditions (a chest in a bamboo jungle or a sulfur cave) read the biome of the chest's place.
    std::function<std::string(int, int, int)> biomeAt;
    if (const worldgen::OverworldGenerator* generator = activeGenerator()) {
        biomeAt = [generator](int x, int y, int z) { return std::string(generator->biomeNameAt(x, y, z)); };
    }
    std::vector<ItemStack> rolled = loot_->rollAt(table, random, storage.place, biomeAt);
    fillLootContainer(storage.items, std::move(rolled), random);
}

// The containers and signs of a chunk Minecraft saved, the first time it is seen. What is there already is left alone.
void GameSession::adoptSavedBlockEntities(const Chunk& chunk) {
    if (!chunk.savedBlockEntities) return;
    const Level& level = renderer_.level();
    for (const NbtTag& entity : *chunk.savedBlockEntities) {
        const std::array<int, 3> pos{static_cast<int>(entity.getInt("x")), static_cast<int>(entity.getInt("y")), static_cast<int>(entity.getInt("z"))};
        const Block block = level.block(pos[0], pos[1], pos[2]);
        const std::string& name = registry_->type(block).name;
        if (const NbtTag* front = entity.get("front_text")) {
            if (signs_.find(pos) != nullptr) continue;
            const auto side = [](const NbtTag* tag) {
                static const char* const kDyes[] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                                    "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
                SignText text;
                if (tag == nullptr) return text;
                const std::string color = tag->getString("color", "black");
                for (int i = 0; i < 16; ++i) {
                    if (color == kDyes[i]) text.color = i;
                }
                text.glowing = tag->getBool("has_glowing_text");
                if (const NbtTag* messages = tag->get("messages")) {
                    for (std::size_t i = 0; i < messages->items.size() && i < 4; ++i) {
                        const NbtTag& line = messages->items[i];
                        text.lines[i] = parseLegacyFormatting(line.type == NbtTag::Type::String ? line.text : line.getString("text"));
                    }
                }
                return text;
            };
            Sign sign;
            sign.front = side(front);
            sign.back = side(entity.get("back_text"));
            sign.waxed = entity.getBool("is_waxed");
            signs_.set(pos, std::move(sign));
            continue;
        }
        const StorageKind kind = storageKindOf(name);
        if (kind == StorageKind::None || kind == StorageKind::EnderChest || storages_.find(pos) != nullptr) continue;
        if (kind == StorageKind::Banner) {
            if (const std::string layers = worldgen::bannerEntry(entity); !layers.empty()) storages_.ensure(pos, kind).banner = layers.substr(7);
            continue;
        }
        const NbtTag* items = entity.get("Items");
        const std::string table = entity.getString("LootTable");
        if (items == nullptr && table.empty()) continue;
        BlockStorage& storage = storages_.ensure(pos, kind);
        if (!table.empty()) {  // a chest nobody has opened: rolled when somebody does
            storage.lootTable = table.substr(table.find(':') + 1);
            storage.lootSeed = entity.getInt("LootTableSeed", 0);
        }
        if (items != nullptr) {
            for (const NbtTag& item : items->items) {
                const int slot = static_cast<int>(item.getInt("Slot"));
                if (slot >= 0 && slot < storage.items.size()) storage.items.item(slot) = stackFromNbt(savedItemStack(item));
            }
        }
    }
}

void GameSession::adoptChunkLoot(const Chunk& chunk) {
    const Level& level = renderer_.level();
    adoptSavedBlockEntities(chunk);
    for (const PendingLoot& loot : chunk.pendingLoot) {
        const Block block = level.block(loot.x, loot.y, loot.z);
        // A trial spawner's template carries its config's name the same way a chest carries its loot table.
        if (loot.table.rfind("spawner_config:", 0) == 0) {
            if (registry_->type(block).name == "trial_spawner") {
                TrialState& trial = storages_.ensure({loot.x, loot.y, loot.z}, StorageKind::TrialSpawner).trial;
                if (trial.config.empty()) trial.config = loot.table.substr(15);
            }
            continue;
        }
        const StorageKind kind = storageKindOf(registry_->type(block).name);
        if (kind == StorageKind::None || kind == StorageKind::EnderChest) continue;
        if (loot.table.rfind("banner:", 0) == 0) {  // a structure's banner: its layers travel like a loot table does
            if (kind == StorageKind::Banner) {
                std::string& banner = storages_.ensure({loot.x, loot.y, loot.z}, kind).banner;
                if (banner.empty()) banner = loot.table.substr(7);
            }
            continue;
        }
        const std::array<int, 3> pos{loot.x, loot.y, loot.z};
        BlockStorage& storage = storages_.ensure(pos, kind);
        if (storage.lootRolled || !storage.lootTable.empty()) continue;  // (already seeded, or something is in it)
        bool empty = true;
        for (int i = 0; i < storage.items.size() && empty; ++i) empty = storage.items.item(i).isEmpty();
        if (!empty) continue;
        storage.lootTable = loot.table;
        storage.lootSeed = loot.hasSeed ? loot.seed : 0;
    }
}

void GameSession::adoptPendingLoot() {
    if (remote_ || !registry_ || !loot_) return;
    const Level& level = renderer_.level();
    for (const auto& [cp, chunk] : level.chunks()) {
        if (chunk == nullptr || !lootScanned_.insert(cp).second) continue;
        adoptChunkLoot(*chunk);
    }
}

BlockStorage& GameSession::containerStorage(const std::array<int, 3>& pos, StorageKind kind) {
    // Make sure the container's chunk has handed its structure loot over before the storage is made: a chest opened the
    // moment its chunk arrives must not come up empty and miss its roll.
    if (registry_ && !remote_) {
        const ChunkPos cp{chunkOf(pos[0]), chunkOf(pos[2])};
        if (lootScanned_.insert(cp).second) {
            if (const Chunk* chunk = renderer_.level().chunk(cp)) adoptChunkLoot(*chunk);
        }
    }
    BlockStorage& storage = storages_.ensure(pos, kind);
    prepareLootStorage(storage);
    return storage;
}

// A chest that was just put down joins a single chest of the same facing next to it (ChestBlock.getStateForPlacement), and that chest becomes the other half
// (ChestBlock.updateShape). Sneaking joins only the chest that was clicked on the side.
void GameSession::connectChest(int x, int y, int z) {
    const Block placed = renderer_.level().block(x, y, z);
    if (storageKindOf(registry_->type(placed).name) != StorageKind::Chest || registry_->get(placed, "type").empty()) return;
    const int block = registry_->state(placed).block;
    const auto candidate = [&](int dir) -> int {  // ChestBlock.candidatePartnerFacing: the facing of a single chest of this block on that side, or -1
        const Block there = renderer_.level().block(x + kStepX[dir], y, z + kStepZ[dir]);
        if (registry_->state(there).block != block || registry_->get(there, "type") != "single") return -1;
        return directionOf(registry_->get(there, "facing"));
    };
    int facing = directionOf(registry_->get(placed, "facing"));
    if (facing < 0) return;
    std::string type = "single";
    const bool secondary = player_.sneaking;
    const int clicked = target_ ? directionOfFace(target_->face) : -1;
    if (clicked >= 0 && secondary) {
        const int connected = candidate(opposite(clicked));
        if (connected >= 0 && (connected % 2) != (clicked % 2)) {
            facing = connected;
            type = counterClockwise(connected) == opposite(clicked) ? "right" : "left";
        }
    }
    if (type == "single" && !secondary) {
        if (facing == candidate(clockwise(facing))) type = "left";
        else if (facing == candidate(counterClockwise(facing))) type = "right";
    }
    if (type == "single") return;
    Block now = registry_->with(placed, "facing", kDirectionName[facing]);
    now = registry_->with(now, "type", type);
    setBlock(x, y, z, now);
    const int side = connectedDirection(facing, type);
    const int px = x + kStepX[side], pz = z + kStepZ[side];
    const Block partner = renderer_.level().block(px, y, pz);
    setBlock(px, y, pz, registry_->with(partner, "type", type == "left" ? "right" : "left"));
}

// A block that held items was taken away or turned into another block: what it held falls out (Containers.dropContents), and the other half of a double chest is a single chest again.
void GameSession::storageBlockReplaced(Block old, Block now, int x, int y, int z) {
    if (registry_->state(old).block == registry_->state(now).block) return;
    // The window of a station belongs to its block: when that block goes (the game's menus ask stillValid every tick), the window shuts.
    if (openStoragePos_ && *openStoragePos_ == std::array<int, 3>{x, y, z}) containerCloseRequested_ = true;
    // A beacon has a block entity of its own even before its window is opened (BeaconBlockEntity): it is put down with its pyramid's level already counted,
    // and a block of the pyramid being put down or broken counts it again, so that its beam is there without anyone having to look at it.
    if (registry_->type(now).name == "beacon") {
        beaconLevelFound({x, y, z}, storages_.ensure({x, y, z}, StorageKind::Beacon));
    } else {
        const auto isBase = [&](Block b) {
            return blockTags_ != nullptr && blockTags_->contains("#minecraft:beacon_base_blocks", static_cast<std::size_t>(registry_->state(b).block));
        };
        if (isBase(old) || isBase(now)) {
            for (int dy = 1; dy <= 4; ++dy) {
                if (registry_->type(renderer_.level().block(x, y + dy, z)).name != "beacon") continue;
                beaconLevelFound({x, y + dy, z}, storages_.ensure({x, y + dy, z}, StorageKind::Beacon));
                break;
            }
        }
    }
    // A block a mod registered that holds items is not flagged as a block entity by the registry: its behaviour says it holds them.
    const StorageKind kind = behaviours_ ? storageKindOf(*registry_, *behaviours_, old) : storageKindOf(registry_->type(old).name);
    // (a mod's container and a beacon keep their things whether or not the registry flags the state as one with a block entity)
    if (kind == StorageKind::None || (!registry_->state(old).has(kStateBlockEntity) && kind != StorageKind::ModContainer && kind != StorageKind::Beacon && kind != StorageKind::Spawner)) return;
    if (kind == StorageKind::Chest) {
        const std::string_view type = registry_->get(old, "type");
        const int facing = directionOf(registry_->get(old, "facing"));
        if ((type == "left" || type == "right") && facing >= 0) {
            const int side = connectedDirection(facing, type);
            const int px = x + kStepX[side], pz = z + kStepZ[side];
            const Block partner = renderer_.level().block(px, y, pz);
            if (registry_->state(partner).block == registry_->state(old).block && registry_->get(partner, "type") != "single") setBlock(px, y, pz, registry_->with(partner, "type", "single"));
        }
    }
    if (registry_ && storages_.find({x, y, z}) != nullptr) prepareLootStorage(*storages_.find({x, y, z}));  // (a chest broken unopened still spills its loot)
    // BeehiveBlock: the bees of a hive that goes come out of it, angry unless a campfire has them quiet or silk touch took it.
    if (kind == StorageKind::Beehive) {
        const bool silk = enchantmentLevel(inventory_.selectedItem(), "minecraft:silk_touch") > 0;
        if (BlockStorage* hive = storages_.find({x, y, z}); silk && hive != nullptr && !hive->bees.empty()) {
            // The hive's loot table, copy_components of bees: taken with silk touch they stay inside the item.
            std::string inside;
            for (const HiveBee& bee : hive->bees) {
                inside += (inside.empty() ? "" : ",") + std::string("{entity_data:{id:\"minecraft:bee\",HasNectar:") + (bee.nectar ? "1b" : "0b") +
                          "},min_ticks_in_hive:" + std::to_string(bee.minTicks) + ",ticks_in_hive:" + std::to_string(bee.ticks) + "}";
            }
            if (const Item own = itemRegistry().itemOfBlock(registry_->state(old).block); own != Item::Air) brokenShulkers_.push_back({{x, y, z}, own, {}, {}, {}, {}, "[" + inside + "]"});
            hive->bees.clear();
        }
        releaseBees({x, y, z}, !silk && !smokedFromBelow({x, y, z}));
    }
    const auto storage = storages_.take({x, y, z});
    // JukeboxBlockEntity.preRemoveSideEffects: the song stops with the box.
    if (storage && kind == StorageKind::Jukebox && !storage->items.item(0).isEmpty()) services_.sounds.stopWhere("music_disc." + storage->items.item(0).type().name.substr(11), "");
    if (openStoragePos_ && *openStoragePos_ == std::array<int, 3>{x, y, z}) containerCloseRequested_ = true;
    if (!storage) return;
    // AbstractFurnaceBlockEntity.preRemoveSideEffects: a furnace that goes still pops the experience it owes for what it made, as orbs in the
    // middle of its block (getRecipesToAwardAndPopExperience at the block's centre); the recipes are not awarded then.
    if (isFurnaceKind(kind)) {
        const auto recipes = currentRecipeManager();
        awardExperienceOrbs(collectFurnaceExperience(storage->furnace, recipes.get(), randomFloat()), x + 0.5, y + 0.5, z + 0.5);
    }
    // BrushableBlock: a suspicious block broken or fallen keeps its secret; only brushing gives it up.
    if (kind == StorageKind::Brushable) return;
    // The banner's loot table, copy_components: the banner that drops keeps its patterns and its name.
    if (kind == StorageKind::Banner) {
        const Item own = itemRegistry().itemOfBlock(registry_->state(old).block);
        if (own != Item::Air && (!storage->banner.empty() || !storage->customName.empty())) brokenShulkers_.push_back({{x, y, z}, own, {}, {}, storage->customName, storage->banner});
        return;
    }
    // A shulker box does not spill: what it holds goes with the box (packBrokenShulkers, once the box's own drop is in the world).
    if (kind == StorageKind::Shulker) {
        std::vector<ItemStack> held;
        bool any = false;
        for (int i = 0; i < storage->items.size(); ++i) {
            held.push_back(storage->items.item(i));
            any = any || !held.back().isEmpty();
        }
        const Item box = itemRegistry().itemOfBlock(registry_->state(old).block);
        if ((any || !storage->customName.empty()) && box != Item::Air) brokenShulkers_.push_back({{x, y, z}, box, any ? std::move(held) : std::vector<ItemStack>(), {}, storage->customName});
        return;
    }
    if (!storage->customName.empty()) {
        const Item own = itemRegistry().itemOfBlock(registry_->state(old).block);
        if (own != Item::Air) brokenShulkers_.push_back({{x, y, z}, own, {}, {}, storage->customName});
    }
    // DecoratedPotBlock's loot table, copy_components: a pot taken whole keeps its four sides.
    if (kind == StorageKind::DecoratedPot && !storage->sherds.empty()) {
        const Item pot = itemRegistry().itemOfBlock(registry_->state(old).block);
        if (pot != Item::Air) brokenShulkers_.push_back({{x, y, z}, pot, {}, storage->sherds});
    }
    for (int i = 0; i < storage->items.size(); ++i) {
        ItemStack stack = storage->items.item(i);
        while (!stack.isEmpty()) {  // Containers.dropItemStack: in pieces of 10 to 30, spread over the cell
            const double px = x + 0.125 + randomFloat() * 0.75, py = y + randomFloat() * 0.75, pz = z + 0.125 + randomFloat() * 0.75;
            const ItemStack piece = stack.split(10 + static_cast<int>(randomFloat() * 21.0f));
            itemEntities_.spawn(piece, px, py, pz, (randomFloat() - randomFloat()) * 0.115, 0.2 + (randomFloat() - randomFloat()) * 0.115, (randomFloat() - randomFloat()) * 0.115, 10,
                                randomFloat() * 6.2831855f);
        }
    }
}

// ShulkerBoxBlock.playerWillDestroy and its loot table's copy_components: the box that dropped takes the contents with it. Where nothing
// dropped one (a creative player breaking it), one is dropped here, as the game does for a box that is not empty.
void GameSession::packBrokenShulkers() {
    for (BrokenShulker& broken : brokenShulkers_) {
        const auto [x, y, z] = broken.at;
        ItemEntity* dropped = nullptr;
        for (ItemEntity& e : itemEntities_.items()) {
            // (a hive's drop already has its honey level on it, copy_state)
            if (e.stack.item == broken.box && e.stack.contents.empty() && (e.stack.components.empty() || !broken.bees.empty()) && e.age <= 1 && std::abs(e.x - (x + 0.5)) < 1.0 &&
                std::abs(e.y - (y + 0.5)) < 1.0 && std::abs(e.z - (z + 0.5)) < 1.0) {
                dropped = &e;
                break;
            }
        }
        if (!broken.sherds.empty()) {  // (a pot that shattered or was broken in creative dropped none, and none is made)
            if (dropped != nullptr) dropped->stack.components = withComponent({}, "pot_decorations", broken.sherds);
            continue;
        }
        if (dropped != nullptr && !broken.components.empty()) dropped->stack.components = broken.components;
        if (dropped != nullptr && !broken.bees.empty()) dropped->stack.components = withComponent(dropped->stack.components, "bees", broken.bees);
        // (only a box that holds something is dropped where nothing dropped one; a name alone is put on whatever did drop)
        if (dropped == nullptr && broken.contents.empty()) continue;
        if (dropped == nullptr) dropped = &itemEntities_.spawn(ItemStack(broken.box, 1), x + 0.5, y + 0.5, z + 0.5, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        dropped->stack.contents = std::move(broken.contents);
        if (!broken.name.empty()) dropped->stack.customName = parseLegacyFormatting(broken.name);
    }
    brokenShulkers_.clear();
}

// Player.giveExperiencePoints: the bar fills and the level rises, and the orb that was picked up is heard. This is the one place experience
// reaches the bar, whether it came from an orb the player walked into (tickXpOrbs) or from something that pays straight into it as the game
// does: a villager trade (MerchantResultSlot.onTake), a fishing catch, the enchanting table, /experience.
void GameSession::addExperience(int points) {
    if (points <= 0) return;
    xpGainedAt_ = playerAgeTicks_;  // (Player.giveExperiencePoints: the experience bar is shown for the next five seconds, over the locator)
    repairWithMending(points);  // (Player.giveExperiencePoints repairs what has mending with some of the experience first)
    if (points <= 0) return;
    const auto needed = [](int level) { return level >= 30 ? 112 + (level - 30) * 9 : level >= 15 ? 37 + (level - 15) * 5 : 7 + level * 2; };
    vitals_.progress += static_cast<float>(points) / static_cast<float>(needed(vitals_.level));
    while (vitals_.progress >= 1.0f) {
        vitals_.progress = (vitals_.progress - 1.0f) * static_cast<float>(needed(vitals_.level));
        ++vitals_.level;
        vitals_.progress /= static_cast<float>(needed(vitals_.level));
    }
    vitals_.progress = std::clamp(vitals_.progress, 0.0f, 0.999f);
    playWorldSound("entity.experience_orb.pickup", SoundSource::Players, 0.1f, 0.5f * ((randomFloat() - randomFloat()) * 0.7f + 1.8f));
}

// ExperienceOrb.award: experience that is dropped in the world instead of paid into the bar. It lies there as the orbs its value ladder makes
// of it until the player is near enough for them to fly over (tickXpOrbs), which is what a kill and a birth do.
void GameSession::awardExperienceOrbs(int points, double x, double y, double z) {
    if (points <= 0 || remote_) return;  // (on a server the experience is the server's to drop)
    const int orbs = xpOrbs_.award(points, x, y, z);
    falcon::log::line("xp: %d point(s) dropped at %.1f %.1f %.1f as %d orb(s), %zu lying in the world\n", points, x, y, z, orbs, xpOrbs_.orbs().size());
}

// The experience a furnace owes for what it made is dropped when something is taken out of its output, as orbs at the player's feet
// (AbstractFurnaceBlockEntity.awardUsedRecipesAndPopExperience(player): getRecipesToAwardAndPopExperience(level, player.position())).
// The player walks into them and the bar fills then, as for any orb.
void GameSession::awardFurnaceExperience(BlockStorage& storage) {
    const auto recipes = currentRecipeManager();
    awardExperienceOrbs(collectFurnaceExperience(storage.furnace, recipes.get(), randomFloat()), player_.x, player_.y, player_.z);
}

void GameSession::openChestLids(const std::array<int, 3>& at, bool open) {
    // A closing lid is only told to go down: it stays hidden until it has shut (tickChestLids unhides it then).
    const auto set = [this, open](const std::array<int, 3>& pos) {
        if (open) {
            chestLids_[pos].wanted = true;
            renderer_.setHidden(pos, true);
        } else if (const auto lid = chestLids_.find(pos); lid != chestLids_.end()) {
            lid->second.wanted = false;
        }
    };
    set(at);
    const Block block = renderer_.level().block(at[0], at[1], at[2]);
    if (registry_->type(block).name.ends_with("shulker_box")) return;  // (a shulker box has one lid and no second half)
    const std::string_view type = registry_->get(block, "type");
    if (type != "left" && type != "right") return;
    // ChestBlock.getConnectedDirection: a left half's partner is clockwise of the way it faces, a right half's the other way.
    const std::string_view facing = registry_->get(block, "facing");
    int dx = facing == "north" ? 1 : facing == "south" ? -1 : 0, dz = facing == "east" ? 1 : facing == "west" ? -1 : 0;
    if (type == "right") dx = -dx, dz = -dz;
    set({at[0] + dx, at[1], at[2] + dz});
}

void GameSession::tickChestLids() {
    for (auto it = chestLids_.begin(); it != chestLids_.end();) {
        ChestLid& lid = it->second;
        lid.previous = lid.open;
        lid.open = std::clamp(lid.open + (lid.wanted ? 0.1f : -0.1f), 0.0f, 1.0f);
        const Block block = renderer_.level().block(it->first[0], it->first[1], it->first[2]);
        const std::string blockName = std::string(registry_->type(block).name);
        const bool gone = !(blockName.ends_with("chest") || blockName.ends_with("shulker_box"));
        // ShulkerBoxBlockEntity.updateAnimation: only while it is opening does the lid push what it sweeps (the tick's progress from the last to this one).
        if (!gone && blockName.ends_with("shulker_box") && lid.open > lid.previous) pushEntitiesForShulker(it->first, lid.previous, lid.open);
        if (gone || (!lid.wanted && lid.previous <= 0.0f)) {
            renderer_.setHidden(it->first, false);
            it = chestLids_.erase(it);
        } else {
            ++it;
        }
    }
}

void GameSession::renderChestLids(const std::array<double, 3>& camPos) {
    if (mobs_ == nullptr) return;
    for (const auto& [at, lid] : chestLids_) {
        const Block block = renderer_.level().block(at[0], at[1], at[2]);
        const std::string name = std::string(registry_->type(block).name);
        if (name.ends_with("shulker_box")) {  // (only a box facing up is drawn: its lid is tracked for the push alone otherwise)
            if (registry_->get(block, "facing") == "up") renderShulkerLid(camPos, at, name, lid.previous + (lid.open - lid.previous) * static_cast<float>(partialTick_));
            continue;
        }
        const std::string_view type = registry_->get(block, "type"), facing = registry_->get(block, "facing");
        const bool half = type == "left" || type == "right";
        std::string picture = name == "ender_chest" ? "ender" : name == "trapped_chest" ? "trapped" : "normal";
        if (name.ends_with("copper_chest")) {
            picture = "copper";
            for (const char* stage : {"exposed", "weathered", "oxidized"}) {
                if (name.find(stage) != std::string::npos) picture += std::string("_") + stage;
            }
        }
        if (half) picture += "_" + std::string(type);
        const int turn = facing == "west" ? 90 : facing == "north" ? 180 : facing == "east" ? 270 : 0;
        int sky = 15, light = 0;
        renderer_.lightAtWithCarried(at[0], at[1] + 1, at[2], sky, light);
        mobs_->renderChest(renderer_.viewProjection(), camPos, at, turn, half ? "double_chest_" + std::string(type) : std::string("chest"), picture,
                           lid.previous + (lid.open - lid.previous) * static_cast<float>(partialTick_), entityLightColor(sky, light, effectiveGamma()), renderer_.fogColor(),
                           renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f), renderer_.envFog());
    }
}

const Texture2D* GameSession::shulkerTexture(const std::string& picture) {
    if (const auto found = shulkerTextures_.find(picture); found != shulkerTextures_.end()) return found->second.get();
    std::unique_ptr<Texture2D> texture;
    if (const auto bytes = resources_.readBytes(ResourceLocation("minecraft", "textures/entity/shulker/" + picture + ".png")); bytes && !bytes->empty()) {
        if (auto image = decodePng(*bytes); image && !image->empty()) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
    }
    return shulkerTextures_.emplace(picture, std::move(texture)).first->second.get();
}

// ShulkerBoxRenderer.ShulkerBoxModel.setupAnim: the lid's pivot rises from 24 to 16 (24 - progress * 0.5 * 16) and turns 270 degrees about the
// vertical, the same progress as the box's own (ShulkerBoxBlockEntity.getProgress). The box is drawn as the chests are, in block space.
void GameSession::renderShulkerLid(const std::array<double, 3>& camPos, const std::array<int, 3>& at, const std::string& name, float openness) {
    if (mobs_ == nullptr) return;
    if (!shulkerBoxModel_ && !shulkerBoxModelTried_) {
        shulkerBoxModelTried_ = true;
        std::string error;
        shulkerBoxModel_ = loadEntityModel(dataRoot_, "minecraft:shulker_box#main", error);
    }
    // The picture: shulker.png, or shulker_<colour>.png for a dyed box ("red_shulker_box").
    std::string picture = "shulker";
    if (name != "shulker_box") picture += "_" + name.substr(0, name.size() - std::string("_shulker_box").size());
    const Texture2D* texture = shulkerTexture(picture);
    if (!shulkerBoxModel_ || texture == nullptr) return;
    EntityPart model = *shulkerBoxModel_;
    if (EntityPart* lid = model.find("lid")) {
        lid->offset[1] = 24.0f - openness * 8.0f;
        lid->rotation[1] = 270.0f * openness * 3.1415927f / 180.0f;
    }
    int sky = 15, light = 0;
    renderer_.lightAtWithCarried(at[0], at[1] + 1, at[2], sky, light);
    EntityPart centred;
    centred.offset = {-8.0f, 0.0f, -8.0f};
    centred.children.push_back(std::move(model));
    EntityPart root;
    root.offset = {0.0f, 1.501f * 16.0f, 0.0f};
    root.scale = {-1.0f, -1.0f, 1.0f};
    root.children.push_back(std::move(centred));
    mobs_->renderModPart(renderer_.viewProjection(), camPos, root, *texture, {at[0] + 0.5, static_cast<double>(at[1]), at[2] + 0.5}, 180.0f, 1.0f,
                         {1.0f, 1.0f, 1.0f}, entityLightColor(sky, light, effectiveGamma()), 0.0f, renderer_.fogColor(),
                         renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f), renderer_.envFog());
}

void GameSession::openLocalMenu(RemoteMenuKind kind, int rows, Container* storage, bool local, const std::string& title, StorageKind storageKind, const std::array<int, 3>* at) {
    remoteMenu_.reset();
    openStoragePos_.reset();
    remoteMenu_ = std::make_unique<RemoteMenu>(inventoryMenu_->player(), kind, rows, 1, storage, local);
    if (kind == RemoteMenuKind::BrewingStand) remoteMenu_->onBottleTaken = [this](const std::string& potion) { advancementEvent("brewed_potion", {}, {}, {}, potion); };
    // CopperChestBlock.getHingeSound: a copper chest has its own hinge sounds, by its weathering (the unaffected and exposed ones share copper_chest).
    std::string copperChestSound = "block.chest";
    if (storageKind == StorageKind::Chest && at != nullptr) {
        const std::string& name = registry_->type(renderer_.level().block((*at)[0], (*at)[1], (*at)[2])).name;
        if (name.ends_with("oxidized_copper_chest")) copperChestSound = "block.copper_chest_oxidized";
        else if (name.ends_with("weathered_copper_chest")) copperChestSound = "block.copper_chest_weathered";
        else if (name.ends_with("copper_chest")) copperChestSound = "block.copper_chest";
    }
    const std::string soundBase = storageKind == StorageKind::Chest      ? copperChestSound
                                  : storageKind == StorageKind::EnderChest ? "block.ender_chest"
                                  : storageKind == StorageKind::Barrel    ? "block.barrel"
                                  : storageKind == StorageKind::Shulker   ? "block.shulker_box"
                                                                          : std::string();
    std::array<double, 3> where = {0.0, 0.0, 0.0};
    if (at != nullptr) where = {(*at)[0] + 0.5, (*at)[1] + 0.5, (*at)[2] + 0.5};
    const std::optional<std::array<int, 3>> menuAt = at != nullptr ? std::optional<std::array<int, 3>>(*at) : std::nullopt;
    remoteMenu_->onRemoved = [this, soundBase, where, menuAt, barrel = storageKind == StorageKind::Barrel] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        for (auto& [pos, lid] : chestLids_) lid.wanted = false;
        // BarrelBlock.openerCountChanged: the lid comes down with the last window of the barrel.
        if (barrel && menuAt) setBlock((*menuAt)[0], (*menuAt)[1], (*menuAt)[2], registry_->with(renderer_.level().block((*menuAt)[0], (*menuAt)[1], (*menuAt)[2]), "open", "false"));
        // ChestBlockEntity.signalOpenCount: a trapped chest tells its neighbours that its window shut (its signal is how many are open).
        if (redstone_ && menuAt) redstone_->blockChanged((*menuAt)[0], (*menuAt)[1], (*menuAt)[2]);
        if (!soundBase.empty()) playWorldSound(soundBase + ".close", SoundSource::Blocks, 0.5f, randomFloat() * 0.1f + 0.9f, &where);
    };
    if (at != nullptr && (storageKind == StorageKind::Chest || storageKind == StorageKind::EnderChest)) openChestLids(*at);
    // ShulkerBoxBlock: the lid goes up with the window. A box facing up is also drawn with its lid (the model is drawn upright); any other facing keeps its
    // mesh, but its lid is still tracked, so that it pushes what it sweeps.
    if (at != nullptr && storageKind == StorageKind::Shulker) {
        if (registry_->get(renderer_.level().block((*at)[0], (*at)[1], (*at)[2]), "facing") == "up") openChestLids(*at);
        else chestLids_[*at].wanted = true;
    }
    // BarrelBlock.openerCountChanged: the lid goes up with the first window of the barrel (its blockstate's open=true model).
    if (at != nullptr && storageKind == StorageKind::Barrel) setBlock((*at)[0], (*at)[1], (*at)[2], registry_->with(renderer_.level().block((*at)[0], (*at)[1], (*at)[2]), "open", "true"));
    remoteMenu_->experienceLevel = [this] { return vitals_.level; };
    if (isFurnaceKind(storageKind) && at != nullptr) {
        const std::array<int, 3> pos = *at;
        remoteMenu_->isFuel = [storageKind](const ItemStack& s) { return fuelBurnTicks(s, storageKind) > 0; };
        remoteMenu_->canSmelt = [storageKind](const ItemStack& s) {
            const auto recipes = currentRecipeManager();
            return recipes && recipes->findCooking(cookingKindOf(storageKind), s) != nullptr;
        };
        remoteMenu_->onOutputTaken = [this, pos] {
            if (BlockStorage* s = storages_.find(pos)) awardFurnaceExperience(*s);
        };
    }
    if (storageKind == StorageKind::BrewingStand) {
        // BrewingStandBlockEntity.canPlaceItem(3): the ingredient slot takes what some brewing recipe uses.
        remoteMenu_->isBrewIngredient = [](const ItemStack& s) {
            const auto recipes = currentRecipeManager();
            return !s.isEmpty() && recipes && recipes->isBrewingIngredient(s.item);
        };
    }
    remoteMenuTitle_ = title;
    remoteMenuStyledTitle_.clear();
    remoteMenuOpen_ = true;
    containerOpenRequested_ = true;
    if (at != nullptr) openStoragePos_ = *at;
    // ChestBlockEntity.signalOpenCount: a trapped chest tells its neighbours that it was opened (its signal is how many are open).
    if (redstone_ && at != nullptr) redstone_->blockChanged((*at)[0], (*at)[1], (*at)[2]);
    if (!soundBase.empty()) playWorldSound(soundBase + ".open", SoundSource::Blocks, 0.5f, randomFloat() * 0.1f + 0.9f, &where);
}

void GameSession::onBlockStorageRemoved(const BlockStorage& storage) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return;
    const Container* bound = menu->boundStorage();
    if (bound == nullptr) return;
    const bool direct = bound == &storage.items;
    const bool compoundRefs = openCompound_ != nullptr && openCompound_->references(storage.items);
    const bool usesCompound = bound != nullptr && bound == openCompound_.get();
    if (!direct && !(usesCompound && compoundRefs)) {
        if (compoundRefs) openCompound_.reset();  // (a compound left over from an earlier double chest, not shown now)
        return;
    }
    // The slots still point into the storage that is about to go: copy them into the menu's own container first, so a screen
    // that draws one more frame (or a menu that is only remembered after its close) never touches freed memory.
    menu->detachStorage();
    if (compoundRefs) openCompound_.reset();
    if (remoteMenuOpen_) {
        menu->removed();  // (returns the carried stack, clears the menu's own state and runs the close callbacks)
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        containerCloseRequested_ = true;
    }
}

void GameSession::detachMenuStorage() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return;
    const bool compound = openCompound_ != nullptr && menu->boundStorage() == openCompound_.get();
    menu->detachStorage();
    if (compound) openCompound_.reset();
}

void GameSession::closeOpenMenuForWorldChange() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return;
    const bool wasOpen = remoteMenuOpen_;
    detachMenuStorage();
    if (!wasOpen) return;
    menu->removed();
    remoteMenuOpen_ = false;
    openStoragePos_.reset();
    containerCloseRequested_ = true;
}

// The right click on a block that opens a window: true if it was one (the click is used up, nothing is put down).
bool GameSession::useBlockContainer(int x, int y, int z) {
    if (remote_) return false;
    // A spectator's click (ServerPlayerGameMode.useItemOn) opens the block's MenuProvider only: no stat, no piglins, and a container whose loot is not
    // rolled yet does not open for it (RandomizableContainerBlockEntity.canOpen: a spectator may not roll the table).
    const bool spectator = info_.gameType == 3;
    // RandomizableContainerBlockEntity.unpackLootTable with the player: a structure's chest rolls its table as the player opens it (the trigger's moment).
    if (const BlockStorage* pending = storages_.find({x, y, z}); pending != nullptr && !pending->lootRolled && !pending->lootTable.empty()) {
        if (spectator) return true;
        advancementEvent("player_generates_container_loot", {}, {}, {}, {}, {}, pending->lootTable);
    }
    const Block block = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(block).name;
    const auto text = [this](const std::string& key) { return services_.language.get(key); };
    // BaseContainerBlockEntity.getName: a renamed container titles its window with its own name.
    const auto titleOf = [&text](const BlockStorage& storage, const std::string& key) { return storage.customName.empty() ? text(key) : storage.customName; };
    if (name == "crafting_table") {
        addStat("custom/interact_with_crafting_table");
        openLocalMenu(RemoteMenuKind::Crafting, 0, nullptr, true, text("container.crafting"), StorageKind::None, nullptr);
        return true;
    }
    if (name == "anvil" || name == "chipped_anvil" || name == "damaged_anvil") {  // AnvilBlock.use: the window; how worn the block is only
        addStat("custom/interact_with_anvil");
        openAnvil(x, y, z);                                                     // changes its picture (and one use in eight wears it further)
        return true;
    }
    if (name == "enchanting_table") {  // EnchantingTableBlock.useWithoutItem: the three offers of what is put in it
        if (!openEnchantingTable(x, y, z)) addChatMessage("\xC2\xA7" "7The game's enchantment files are missing: this table offers nothing.");
        return true;
    }
    // The work stations (game_session_stations.cpp): each opens the game's own window for it.
    if (name == "stonecutter") {  // StonecutterBlock.useWithoutItem
        addStat("custom/interact_with_stonecutter");
        if (!openStonecutter(x, y, z)) addChatMessage("\xC2\xA7" "7The game's recipe files are missing: this stonecutter has nothing to cut.");
        return true;
    }
    if (name == "loom") {  // LoomBlock.useWithoutItem
        addStat("custom/interact_with_loom");
        if (!openLoom(x, y, z)) addChatMessage("\xC2\xA7" "7The game's banner patterns are missing: this loom has none to offer.");
        return true;
    }
    if (name == "grindstone") {  // GrindstoneBlock.useWithoutItem
        addStat("custom/interact_with_grindstone");
        openGrindstone(x, y, z);
        return true;
    }
    if (name == "smithing_table") {  // SmithingTableBlock.useWithoutItem
        addStat("custom/interact_with_smithing_table");
        if (!openSmithingTable(x, y, z)) addChatMessage("\xC2\xA7" "7The game's smithing recipes are missing: this table makes nothing.");
        return true;
    }
    if (name == "beacon") {  // BeaconBlock.useWithoutItem
        addStat("custom/interact_with_beacon");
        openBeacon(x, y, z);
        return true;
    }
    if (name == "cartography_table") {  // CartographyTableBlock.useWithoutItem: the map, what is put with it, and what it becomes
        addStat("custom/interact_with_cartography_table");
        openCartographyTable(x, y, z);
        return true;
    }
    if (name == "lectern") {  // LecternBlock.useWithoutItem: the page the book was left open at; an empty lectern takes the click no way
        if (openLectern(x, y, z)) {
            addStat("custom/interact_with_lectern");
            return true;
        }
        return false;  // (the click goes on: a book in the hand is put on it, LecternBlock.tryPlaceBook)
    }
    if (name == "crafter") {  // CrafterBlock.useWithoutItem: the grid, its switches and the preview of what a pulse would make
        openCrafter(x, y, z);
        return true;
    }
    int modSlots = 0;
    std::string modTitle;
    const StorageKind kind = behaviours_ ? storageKindOf(*registry_, *behaviours_, block, &modSlots, &modTitle) : storageKindOf(name);
    if (kind == StorageKind::None) return false;  // (every block that opens a window of its own is answered above; the rest is a plain right click)
    const std::array<int, 3> pos = {x, y, z};
    const auto blockedAbove = [this](int bx, int by, int bz) { return registry_->state(renderer_.level().block(bx, by + 1, bz)).has(kStateOpaqueCube); };
    // ChestBlock.isCatSittingOnChest: a sitting cat whose box reaches into the cell above the chest keeps it shut (the ender chest has no such rule).
    const auto catSittingOn = [this](int bx, int by, int bz) {
        if (!mobSim_) return false;
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.sitting || m.species == nullptr || std::string_view(m.species->id) != "cat") continue;
            const double half = m.width / 2.0;
            const bool overX = m.x + half > bx && m.x - half < bx + 1.0;
            const bool overZ = m.z + half > bz && m.z - half < bz + 1.0;
            const bool overY = m.y < by + 2.0 && m.y + m.height > by + 1.0;
            if (overX && overZ && overY) return true;
        }
        return false;
    };
    const auto chestBlocked = [&](int bx, int by, int bz) { return blockedAbove(bx, by, bz) || catSittingOn(bx, by, bz); };
    // PiglinAi.angerNearbyPiglins after a chest, ender chest, barrel or shulker box opens: the piglins near the player that see it turn on it.
    const auto angerPiglins = [this, spectator] {
        if (mobSim_ && !spectator) mobSim_->angerPiglins(renderer_.level(), player_.x, player_.y, player_.z, player_.eyeY(), survivalBars());
    };
    switch (kind) {
        case StorageKind::EnderChest:
            if (spectator) return false;  // (EnderChestBlock has no MenuProvider of its own: a spectator cannot open it)
            if (blockedAbove(x, y, z)) return true;
            addStat("custom/open_enderchest");
            openLocalMenu(RemoteMenuKind::Chest, 3, &enderChest_, false, text("container.enderchest"), kind, &pos);
            angerPiglins();
            return true;
        case StorageKind::Chest: {
            if (chestBlocked(x, y, z)) return true;  // ChestBlock.isChestBlockedAt: a solid block on top, or a cat sitting there, keeps it shut
            BlockStorage& self = containerStorage(pos, kind);
            addStat(name == "trapped_chest" ? "custom/trigger_trapped_chest" : "custom/open_chest");
            const std::string_view type = registry_->get(block, "type");
            const int facing = directionOf(registry_->get(block, "facing"));
            if ((type == "left" || type == "right") && facing >= 0) {
                const int side = connectedDirection(facing, type);
                const int px = x + kStepX[side], pz = z + kStepZ[side];
                const Block other = renderer_.level().block(px, y, pz);
                if (registry_->state(other).block == registry_->state(block).block && registry_->get(other, "type") != "single") {
                    if (chestBlocked(px, y, pz)) return true;
                    BlockStorage& partner = containerStorage({px, y, pz}, kind);
                    // The right half is the first of the two (DoubleBlockCombiner: the "first" block of a double chest is the right one).
                    openCompound_ = type == "right" ? std::make_unique<CompoundContainer>(self.items, partner.items) : std::make_unique<CompoundContainer>(partner.items, self.items);
                    // ChestBlock.MENU_PROVIDER_COMBINER's title: the first half's name, else the second's, else "Large Chest" (the right half is the first).
                    const BlockStorage& firstHalf = type == "right" ? self : partner;
                    const BlockStorage& secondHalf = type == "right" ? partner : self;
                    const std::string doubleTitle = !firstHalf.customName.empty() ? firstHalf.customName : !secondHalf.customName.empty() ? secondHalf.customName : text("container.chestDouble");
                    openLocalMenu(RemoteMenuKind::Chest, 6, openCompound_.get(), false, doubleTitle, kind, &pos);
                    angerPiglins();
                    return true;
                }
            }
            openLocalMenu(RemoteMenuKind::Chest, 3, &self.items, false, self.customName.empty() ? text("container.chest") : self.customName, kind, &pos);
            angerPiglins();
            return true;
        }
        case StorageKind::Barrel:
            addStat("custom/open_barrel");
            {
                BlockStorage& barrel = containerStorage(pos, kind);
                openLocalMenu(RemoteMenuKind::Chest, 3, &barrel.items, false, barrel.customName.empty() ? text("container.barrel") : barrel.customName, kind, &pos);
            }
            angerPiglins();
            return true;
        case StorageKind::Shulker:
            // ShulkerBoxBlock.useWithoutItem: a closed box whose lid has no room to come up does not open (the click still counts).
            if (!spectator && chestLids_.count(pos) == 0 && !shulkerLidClear(pos)) return true;  // (a spectator's MenuProvider opens it whatever the lid)
            addStat("custom/open_shulker_box");
            {
                BlockStorage& box = containerStorage(pos, kind);
                openLocalMenu(RemoteMenuKind::Shulker, 3, &box.items, false, box.customName.empty() ? text("block.minecraft." + name) : box.customName, kind, &pos);
            }
            angerPiglins();
            return true;
        case StorageKind::Hopper:
            addStat("custom/inspect_hopper");
            openLocalMenu(RemoteMenuKind::Hopper, 0, &containerStorage(pos, kind).items, false, titleOf(containerStorage(pos, kind), "container.hopper"), kind, &pos);
            return true;
        case StorageKind::Dispenser:
            addStat(name == "dropper" ? "custom/inspect_dropper" : "custom/inspect_dispenser");
            openLocalMenu(RemoteMenuKind::Dispenser, 0, &containerStorage(pos, kind).items, false, titleOf(containerStorage(pos, kind), name == "dropper" ? "container.dropper" : "container.dispenser"), kind, &pos);
            return true;
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker: {
            const RemoteMenuKind menuKind = kind == StorageKind::Furnace ? RemoteMenuKind::Furnace : kind == StorageKind::BlastFurnace ? RemoteMenuKind::BlastFurnace : RemoteMenuKind::Smoker;
            addStat(kind == StorageKind::Furnace ? "custom/interact_with_furnace" : kind == StorageKind::BlastFurnace ? "custom/interact_with_blast_furnace" : "custom/interact_with_smoker");
            openLocalMenu(menuKind, 0, &containerStorage(pos, kind).items, false, titleOf(containerStorage(pos, kind), kind == StorageKind::Furnace ? "container.furnace" : kind == StorageKind::BlastFurnace ? "container.blast_furnace" : "container.smoker"),
                          kind, &pos);
            return true;
        }
        case StorageKind::BrewingStand:  // BrewingStandBlock.useWithoutItem: no sound of its own, the window just opens
            addStat("custom/interact_with_brewingstand");
            openLocalMenu(RemoteMenuKind::BrewingStand, 0, &containerStorage(pos, kind).items, false, titleOf(containerStorage(pos, kind), "container.brewing"), kind, &pos);
            return true;
        case StorageKind::ModContainer: {
            // A block a mod registered that holds items: as many rows as its slots need, titled by the key its behaviour gave.
            if (modSlots <= 0) return false;
            BlockStorage& storage = storages_.ensure(pos, kind, modSlots);
            openLocalMenu(RemoteMenuKind::Chest, std::clamp((modSlots + 8) / 9, 1, 6), &storage.items, false, text(modTitle), kind, &pos);
            return true;
        }
        case StorageKind::Beacon:  // (a beacon's window is opened above: its payment slot is the block's and its powers are not a container)
            break;
        case StorageKind::Lectern:  // (a lectern's window is opened above too: its slot is the book and its page is the block's)
        case StorageKind::Crafter:  // (and the crafter's: its grid is the block's and its switches are the window's)
        case StorageKind::Spawner:  // (a spawner opens no window)
        case StorageKind::TrialSpawner:
        case StorageKind::Vault:    // (a vault is opened with its key: GameSession::useTrialBlock)
        case StorageKind::Beehive:  // (a hive has no window)
        case StorageKind::ChiseledBookshelf:  // (books go in and out by hand: GameSession::useShelf)
        case StorageKind::DecoratedPot:       // (and a pot's one stack: GameSession::usePot)
        case StorageKind::Jukebox:            // (and a jukebox's disc: GameSession::useJukebox)
        case StorageKind::Campfire:           // (and a campfire's food: GameSession::useCampfire)
        case StorageKind::EndGateway:         // (a gateway is entered, not opened)
        case StorageKind::Brushable:          // (its item is dug out with a brush: GameSession::tickBrush)
        case StorageKind::Banner:             // (a banner only holds its patterns)
        case StorageKind::Shelf:              // (its places are filled and emptied by hand: GameSession::useShelfBlock)
            break;
        case StorageKind::None: break;
    }
    return false;
}

// One game tick of every furnace whose chunk is loaded: fuel burns, food and ore cook, the block's flame follows; and the numbers a furnace window shows are brought up to date.
void GameSession::tickContainers() {
    if (remote_) return;
    adoptPendingLoot();
    applyBiomeEdits();
    packBrokenShulkers();
    // A villager's window follows the villager: a restock (twice a day) puts an offer that was used up back in stock, and the result slot has to
    // be there again for the next click, as the game's menu re-reads its offers every slot change.
    if (remoteMenuOpen_ && remoteMenu_ != nullptr && remoteMenu_->localMerchant()) refreshTradeSlots();
    if (storages_.size() == 0) return;
    const auto recipes = currentRecipeManager();
    std::vector<std::pair<std::array<int, 3>, bool>> flips;
    for (auto& [pos, storage] : storages_.all()) {
        if (storage->kind == StorageKind::Campfire) {
            if (renderer_.level().isLoaded(pos[0], pos[2])) tickCampfire(*storage, pos);
            continue;
        }
        if (!isFurnaceKind(storage->kind) && storage->kind != StorageKind::BrewingStand) continue;
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const std::string& type = registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name;
        if (storageKindOf(type) != storage->kind) continue;
        if (storage->kind == StorageKind::BrewingStand) {
            const BrewingTickResult r = tickBrewingStand(*storage, recipes.get());
            if (r.brewed) {
                const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
                playWorldSound("block.brewing_stand.brew", SoundSource::Blocks, 1.0f, 1.0f, &where);
                falcon::log::line("brewed at %d %d %d\n", pos[0], pos[1], pos[2]);  // (a test aid: what a scripted run made)
            }
            // The block shows which of its three bottles are there (BrewingStandBlockEntity's has_bottle_0..2).
            Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
            for (int slot = 0; slot < 3; ++slot) {
                const std::string name = "has_bottle_" + std::to_string(slot);
                const std::string_view was = registry_->get(block, name);
                const std::string now = storage->items.item(slot).isEmpty() ? "false" : "true";
                if (was != now) block = registry_->with(block, name, now);
            }
            if (block != renderer_.level().block(pos[0], pos[1], pos[2])) setBlock(pos[0], pos[1], pos[2], block);
            continue;
        }
        if (!isFurnaceKind(storage->kind)) continue;
        const FurnaceTickResult r = tickFurnace(*storage, recipes.get());
        if (r.litChanged) flips.emplace_back(pos, r.lit);
    }
    for (const auto& [pos, lit] : flips) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        setBlock(pos[0], pos[1], pos[2], registry_->with(block, "lit", lit ? "true" : "false"));
    }
    if (remoteMenuOpen_ && openStoragePos_ && remoteMenu_ != nullptr) {
        if (const BlockStorage* s = storages_.find(*openStoragePos_); s != nullptr && isFurnaceKind(s->kind)) {
            remoteMenu_->setData(0, s->furnace.litTimeRemaining);
            remoteMenu_->setData(1, s->furnace.litTotalTime);
            remoteMenu_->setData(2, s->furnace.cookingProgress);
            remoteMenu_->setData(3, s->furnace.cookingTotalTime);
        } else if (s != nullptr && s->kind == StorageKind::BrewingStand) {
            remoteMenu_->setData(0, s->brewing.brewTime);  // (BrewingStandMenu's two numbers)
            remoteMenu_->setData(1, s->brewing.fuel);
        }
    }
}

}  // namespace falcon
