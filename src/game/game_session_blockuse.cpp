// What a right click does beyond a tool on a block: things put on water, and the blocks with rules of their own (26.3).

#include "falcon/game/game_session.hpp"
#include "falcon/audio/sound_system.hpp"

#include "falcon/render/camera.hpp"

#include "falcon/world/block_render.hpp"

#include "falcon/world/block_physics.hpp"
#include "falcon/world/cauldron.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/redstone.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>

namespace falcon {

// PlaceOnWaterBlockItem.use (lily pads, frogspawn): the aim stops at the first water source, which a block ray looks straight through,
// and the item goes down on top of it.
bool GameSession::placeOnWater(ItemStack& stack, const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand) {
    const std::string& name = stack.type().name;
    if (name != "lily_pad" && name != "frogspawn") return false;
    const double reach = target_ ? target_->distance : 4.5;
    for (double distance = 0.0; distance <= reach; distance += 0.05) {
        const int x = static_cast<int>(std::floor(eye[0] + look[0] * distance));
        const int y = static_cast<int>(std::floor(eye[1] + look[1] * distance));
        const int z = static_cast<int>(std::floor(eye[2] + look[2] * distance));
        const Block there = renderer_.level().block(x, y, z);
        if (registry_->type(there).name != "water" || registry_->state(there).fluidLevel != 0) continue;
        const auto block = registry_->find(name);
        if (!block || !registry_->isAir(renderer_.level().block(x, y + 1, z))) return false;
        setBlock(x, y + 1, z, *block);
        const std::array<double, 3> where = {x + 0.5, y + 1.0, z + 0.5};
        playWorldSound(name == "lily_pad" ? "block.lily_pad.place" : "block.frogspawn.place", SoundSource::Blocks, 1.0f, 1.0f, &where);
        swingArm(offhand);
        useUpOne(stack);
        return true;
    }
    return false;
}

// RespawnAnchorBlock.useItemOn / useWithoutItem: glowstone charges it; a charged one holds the respawn point in the Nether and blows
// up anywhere else.
bool GameSession::useRespawnAnchor(ItemStack& stack, const BlockHit& hit) {
    const Block anchor = renderer_.level().block(hit.x, hit.y, hit.z);
    if (registry_->type(anchor).name != "respawn_anchor") return false;
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const int charges = std::atoi(std::string(registry_->get(anchor, "charges")).c_str());
    if (!stack.isEmpty() && stack.type().name == "glowstone" && charges < 4) {
        setBlock(hit.x, hit.y, hit.z, registry_->with(anchor, "charges", std::to_string(charges + 1)));
        useUpOne(stack);
        playWorldSound("block.respawn_anchor.charge", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return true;
    }
    if (charges == 0) return false;
    if (dimension_ != 1) {
        setBlock(hit.x, hit.y, hit.z, Block::Air);
        if (physics_) physics_->explodeByBlock(where[0], where[1], where[2], 5.0f, true);
        return true;
    }
    // RespawnAnchorBlock.useWithoutItem: an anchor that already is the player's respawn point (same dimension, same block) is CONSUME, with
    // no sound and no message; only a new point is set (ServerPlayer.setRespawnPosition shows the message then).
    const std::array<double, 3> at = {hit.x + 0.5, hit.y + 1.0, hit.z + 0.5};
    if (personalSpawn_ && spawnDimension_ == 1 && spawn_ == at) return true;
    spawn_ = at;
    spawnDimension_ = 1;
    spawnSet_ = personalSpawn_ = spawnAnchor_ = true;  // (kept with the world, as the player's own)
    spawnBed_ = false;
    spawnYaw_ = player_.yaw;
    playWorldSound("block.respawn_anchor.set_spawn", SoundSource::Blocks, 1.0f, 1.0f, &where);
    addChatMessage(services_.language.get("block.minecraft.set_spawn"));
    return true;
}

// ServerPlayer.findRespawnAndUseSpawnBlock: coming back to an anchor after a death takes one of its charges; one that is gone or empty
// is no spawn point any more ("block.minecraft.spawn.not_valid"), and the player goes to the world's.
void GameSession::tickRespawnAnchor() {
    if (!anchorSpendPending_ || remote_ || !ready_ || dead_ || arrival_.pending || dimension_ != spawnDimension_) return;
    const int x = static_cast<int>(std::floor(spawn_[0])), y = static_cast<int>(std::floor(spawn_[1])) - 1, z = static_cast<int>(std::floor(spawn_[2]));
    if (!renderer_.level().isLoaded(x, z)) return;
    anchorSpendPending_ = false;
    const Block anchor = renderer_.level().block(x, y, z);
    if (spawnBed_ && !spawnAnchor_ && registry_->type(anchor).name.ends_with("_bed")) {
        int dx = 0, dz = 0;
        float facingYaw = 0.0f;
        bedFacing(registry_->get(anchor, "facing"), dx, dz, facingYaw);
        const std::array<double, 3> at = bedStandUpPosition(x, y, z, dx, dz, spawnYaw_);
        player_.setPosition(at[0], at[1], at[2]);
        return;
    }
    const int charges = registry_->type(anchor).name == "respawn_anchor" ? std::atoi(std::string(registry_->get(anchor, "charges")).c_str()) : 0;
    if (charges > 0) {
        setBlock(x, y, z, registry_->with(anchor, "charges", std::to_string(charges - 1)));
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        playWorldSound("block.respawn_anchor.deplete", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return;
    }
    addChatMessage(services_.language.get("block.minecraft.spawn.not_valid"));
    spawnSet_ = personalSpawn_ = spawnAnchor_ = spawnBed_ = false;
    spawn_ = worldSpawn_;
    spawnDimension_ = 0;
    if (dimension_ != 0) {
        travelTo(0, spawn_[0], spawn_[1], spawn_[2], false);
    } else {
        player_.setPosition(spawn_[0], spawn_[1], spawn_[2]);
        holdForLoading();
    }
}

namespace {

// DismountHelper's floor under a cell: the top of its own shape, or of the block below where that reaches up into it.
std::optional<double> floorHeight(const CollisionShapes& shapes, const Level& level, int x, int y, int z) {
    if (const VoxelShape own = shapes.shape(level.block(x, y, z)); !own.empty()) {
        const double top = own.bounds().maxY;
        return top < 1.0 ? std::optional<double>(top) : std::nullopt;
    }
    const VoxelShape below = shapes.shape(level.block(x, y - 1, z));
    if (below.empty() || below.bounds().maxY < 1.0) return std::nullopt;
    const double top = below.bounds().maxY - 1.0;
    return top < 1.0 ? std::optional<double>(top) : std::nullopt;
}

bool hurtsToStandOn(const std::string& name) {
    return name == "fire" || name == "soul_fire" || name == "lava" || name == "magma_block" || name.ends_with("campfire") || name == "wither_rose" ||
           name == "sweet_berry_bush" || name == "cactus" || name == "powder_snow";
}

// Monster and its subclasses, which keep a player from sleeping while one is near (slimes, phantoms, ghasts and hoglins are no Monster).
bool keepsAwake(const Mob& mob) {
    if (mob.species == nullptr || mob.dead()) return false;
    static constexpr std::string_view kMonsters[] = {
        "zombie", "husk", "drowned", "zombie_villager", "skeleton", "stray", "bogged", "parched", "wither_skeleton", "creeper", "spider", "cave_spider",
        "enderman", "endermite", "silverfish", "witch", "pillager", "vindicator", "evoker", "illusioner", "ravager", "vex", "blaze", "guardian",
        "elder_guardian", "piglin", "piglin_brute", "zoglin", "breeze", "creaking", "warden", "wither", "giant"};
    const std::string_view id = mob.species->id;
    if (id == "zombified_piglin") return mob.angry > 0;
    return std::find(std::begin(kMonsters), std::end(kMonsters), id) != std::end(kMonsters);
}

}  // namespace

bool bedFacing(std::string_view facing, int& dx, int& dz, float& yaw) {
    dx = facing == "east" ? 1 : facing == "west" ? -1 : 0;
    dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
    yaw = facing == "north" ? 180.0f : facing == "west" ? 90.0f : facing == "east" ? 270.0f : 0.0f;  // (Direction.toYRot)
    return dx != 0 || dz != 0;
}

// AbstractBedBlock.findStandUpPosition: the cells round the bed, the side the sleeper was not looking to first, safe ones before any.
std::array<double, 3> GameSession::bedStandUpPosition(int x, int y, int z, int dx, int dz, float yaw) const {
    const double radians = static_cast<double>(yaw) * 3.14159265358979323846 / 180.0;
    int sx = -dz, sz = dx;  // (forward turned clockwise)
    if (sx * -std::sin(radians) + sz * std::cos(radians) > 0.0) {
        sx = -sx;
        sz = -sz;
    }
    const std::array<std::array<int, 2>, 12> offsets = {{{sx, sz}, {sx - dx, sz - dz}, {sx - dx * 2, sz - dz * 2}, {-dx * 2, -dz * 2},
                                                         {-sx - dx * 2, -sz - dz * 2}, {-sx - dx, -sz - dz}, {-sx, -sz}, {-sx + dx, -sz + dz},
                                                         {dx, dz}, {sx + dx, sz + dz}, {0, 0}, {-dx, -dz}}};
    const auto& level = renderer_.level();
    for (const bool careful : {true, false}) {
        for (const auto& [ox, oz] : offsets) {
            const int bx = x + ox, bz = z + oz;
            const std::optional<double> floor = floorHeight(collisionShapes(), level, bx, y, bz);
            if (!floor) continue;
            if (careful && (hurtsToStandOn(registry_->type(level.block(bx, y, bz)).name) ||
                            (*floor <= 0.0 && hurtsToStandOn(registry_->type(level.block(bx, y - 1, bz)).name)))) {
                continue;
            }
            const double feet = y + *floor;
            if (!aabbCollides(level, {bx + 0.2, feet, bz + 0.2, bx + 0.8, feet + 1.8, bz + 0.8})) return {bx + 0.5, feet, bz + 0.5};
        }
    }
    return {x + 0.5, y + 1.1, z + 0.5};
}

// AbstractBedBlock.useWithoutItem, then ServerPlayer.startSleepInBed. The head half decides; where the dimension's bed rule destroys a bed
// (the Nether and the End) it does, and elsewhere a click sets the respawn point and, in the dark, lays the player down.
bool GameSession::useBed(int x, int y, int z) {
    Block bed = renderer_.level().block(x, y, z);
    const std::string name = registry_->type(bed).name;
    if (!name.ends_with("_bed")) return false;
    int dx = 0, dz = 0;
    float facingYaw = 0.0f;
    bedFacing(registry_->get(bed, "facing"), dx, dz, facingYaw);
    if (registry_->get(bed, "part") != "head") {
        x += dx;
        z += dz;
        bed = renderer_.level().block(x, y, z);
        if (registry_->type(bed).name != name || registry_->get(bed, "part") != "head") return true;
    }
    const bool straw = name == "straw_bed";
    if (dimension_ != 0) {
        if (straw) {  // (StrawBedBlock.destroyOnUse: it only falls apart)
            const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
            playWorldSound("block.straw_bed.break_leave", SoundSource::Blocks, 1.0f, 1.0f, &where);
            setBlock(x, y, z, Block::Air);
            setBlock(x - dx, y, z - dz, Block::Air);
        } else {
            explodeBed(x, y, z);
        }
        return true;
    }
    const auto say = [this](const char* key) { overlays_.showActionBar(services_.language.get(key)); };
    if (registry_->get(bed, "occupied") == "true") {
        say("block.minecraft.bed.occupied");
        return true;
    }
    if (sleeping_ || dead_) return true;
    const auto reachable = [&](int bx, int bz) {
        return std::abs(player_.x - (bx + 0.5)) <= 3.0 && std::abs(player_.y - y) <= 2.0 && std::abs(player_.z - (bz + 0.5)) <= 3.0;
    };
    if (!reachable(x, z) && !reachable(x - dx, z - dz)) {
        say("block.minecraft.bed.too_far_away");
        return true;
    }
    const auto suffocates = [&](int bx, int by, int bz) {
        const StateInfo& info = registry_->state(renderer_.level().block(bx, by, bz));
        return info.has(kStateOpaqueCube) && info.has(kStateFullCollision);
    };
    if (suffocates(x, y + 1, z) || suffocates(x - dx, y + 1, z - dz)) {
        say("block.minecraft.bed.obstructed");
        return true;
    }
    // A straw bed never takes the respawn point (its rule's can_set_spawn is "never").
    if (!straw) {
        const std::array<double, 3> at = {x + 0.5, y + 1.0, z + 0.5};
        if (!spawnBed_ || !personalSpawn_ || spawn_ != at || spawnDimension_ != 0) addChatMessage(services_.language.get("block.minecraft.set_spawn"));
        spawn_ = at;
        spawnDimension_ = 0;
        spawnYaw_ = player_.yaw;
        spawnSet_ = personalSpawn_ = spawnBed_ = true;
        spawnAnchor_ = false;
    }
    if (skyDarken() < 4) {
        say("block.minecraft.bed.no_sleep");
        return true;
    }
    if (!creative() && mobSim_ != nullptr) {
        for (const Mob& mob : mobSim_->mobs()) {
            if (std::abs(mob.x - (x + 0.5)) < 8.0 + mob.width / 2.0 && std::abs(mob.z - (z + 0.5)) < 8.0 + mob.width / 2.0 && mob.y < y + 5.0 &&
                mob.y + mob.height > y - 5.0 && keepsAwake(mob)) {
                say("block.minecraft.bed.not_safe");
                return true;
            }
        }
    }
    beginSleep(x, y, z);
    if (!straw) advancementEvent("slept_in_bed");
    if (std::atoi(gameRuleValue("players_sleeping_percentage").c_str()) > 100) say("sleep.not_possible");
    return true;
}

// BedBlock.useWithoutItem where nobody can sleep (the Nether, the End): both halves go and the bed blows up, power 5, with fire.
void GameSession::explodeBed(int x, int y, int z) {
    const Block bed = renderer_.level().block(x, y, z);
    const std::string_view facing = registry_->get(bed, "facing");
    const int sign = registry_->get(bed, "part") == "head" ? -1 : 1;
    const int dx = facing == "east" ? sign : facing == "west" ? -sign : 0, dz = facing == "south" ? sign : facing == "north" ? -sign : 0;
    setBlock(x, y, z, Block::Air);
    setBlock(x + dx, y, z + dz, Block::Air);
    if (physics_) physics_->explodeByBlock(x + 0.5, y + 0.5, z + 0.5, 5.0f, true);
}

// CauldronInteraction's WATER entries for BannerItem and ShulkerBoxBlock: the water takes a banner's last pattern off, or a box's colour,
// and loses a level for it.
bool GameSession::washInCauldron(ItemStack& stack, const BlockHit& hit) {
    const Block at = renderer_.level().block(hit.x, hit.y, hit.z);
    if (stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    const std::string& kind = registry_->type(at).name;
    // ... and a bottle of water poured in fills a level (CauldronInteraction, POTION), into an empty cauldron too.
    if (name == "potion" && stack.potion.type == "water" && (kind == "cauldron" || kind == "water_cauldron")) {
        const cauldron::Contents before = cauldron::contentsOf(*registry_, at);
        if (before.level >= cauldron::kMaxLevel) return false;
        setBlock(hit.x, hit.y, hit.z, cauldron::stateOf(*registry_, {cauldron::Fill::Water, before.level + 1}));
        addStat("custom/use_cauldron");  // CauldronInteractions: a bottle of water poured in is use_cauldron, not fill_cauldron
        const std::array<double, 3> pour = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
        playWorldSound("item.bottle.empty", SoundSource::Blocks, 1.0f, 1.0f, &pour);
        if (const auto bottle = itemRegistry().find("glass_bottle"); bottle && !creative()) stack = ItemStack(*bottle, 1);
        return true;
    }
    if (kind != "water_cauldron") return false;
    ItemStack washed = stack.copyWithCount(1);
    bool washes = false;
    if (name.ends_with("_shulker_box")) {
        const auto plain = itemRegistry().find("shulker_box");
        if (!plain) return false;
        washed.item = *plain;
        washes = true;
    } else if (name.ends_with("_banner")) {
        // The last {pattern, color} of the banner_patterns list goes, and the list with it when that was the only one.
        const std::size_t list = washed.components.find("banner_patterns");
        const std::size_t open = list == std::string::npos ? list : washed.components.find('[', list);
        const std::size_t close = open == std::string::npos ? open : washed.components.find(']', open);
        if (close == std::string::npos) return false;
        const std::size_t last = washed.components.rfind('{', close);
        if (last == std::string::npos || last < open) return false;
        const std::size_t comma = washed.components.rfind(',', last);
        if (comma != std::string::npos && comma > open) {
            washed.components.erase(comma, close - comma);
        } else {
            washed.components.erase(last, close - last);
        }
        washes = true;
    }
    if (!washes) return false;
    addStat(name.ends_with("_shulker_box") ? "custom/clean_shulker_box" : name.ends_with("_banner") ? "custom/clean_banner" : "custom/clean_armor");
    // CauldronInteractions.bannerInteraction and shulkerBoxInteraction play no sound of their own, and LayeredCauldronBlock.lowerFillLevel
    // plays none either: a washed banner or box is silent.
    const cauldron::Contents before = cauldron::contentsOf(*registry_, at);
    const cauldron::Contents after = before.level > 1 ? cauldron::Contents{cauldron::Fill::Water, before.level - 1} : cauldron::Contents{};
    setBlock(hit.x, hit.y, hit.z, cauldron::stateOf(*registry_, after));
    if (!creative()) {
        if (stack.count <= 1) {
            stack = washed;
        } else {
            stack.shrink(1);
            if (!inventory_.add(washed)) dropFromPlayer(washed);
        }
    }
    return true;
}

// MultiPlayerGameMode.useItemOn comes before Item.use: a composter takes an apple, and dirt a water bottle, before either is consumed.
bool GameSession::blockTakesFood(const ItemStack& stack) const {
    if (!target_ || player_.sneaking) return false;
    const std::string& block = registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name;
    const std::string& item = stack.type().name;
    if (item == "potion" && stack.potion.type == "water" && target_->face != kDown && (block == "dirt" || block == "coarse_dirt" || block == "rooted_dirt")) return true;
    if ((block == "campfire" || block == "soul_campfire") && stack.type().food.has_value()) {
        const auto recipes = currentRecipeManager();
        if (recipes && recipes->findCooking(CookingKind::Campfire, stack) != nullptr) return true;
    }
    if (item == "potion" && stack.potion.type == "water" && (block == "cauldron" || block == "water_cauldron")) return true;
    if (block != "composter") return false;
    return item == "apple" || item == "beetroot" || item == "carrot" || item == "potato" || item == "baked_potato" || item == "bread" || item == "cookie" ||
           item == "pumpkin_pie" || item == "melon_slice" || item == "dried_kelp" || item == "sweet_berries" || item == "glow_berries";
}

std::array<double, 3> GameSession::hitPoint(const BlockHit& hit) const {
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    return {eye[0] + look[0] * hit.distance, eye[1] + look[1] * hit.distance, eye[2] + look[2] * hit.distance};
}

void GameSession::takeInHand(ItemStack& hand, ItemStack got) {
    if (got.isEmpty()) return;
    if (hand.isEmpty()) {
        hand = std::move(got);
    } else if (!inventory_.add(got)) {
        dropFromPlayer(got);
    }
}

// ChiseledBookShelfBlock: the front shows two shelves of three; a book goes into the empty place aimed at, and comes out of a full one.
bool GameSession::useShelf(ItemStack& stack, const BlockHit& hit) {
    const Block shelf = renderer_.level().block(hit.x, hit.y, hit.z);
    if (registry_->type(shelf).name != "chiseled_bookshelf") return false;
    const std::string_view facing = registry_->get(shelf, "facing");
    const int front = facing == "east" ? kEast : facing == "west" ? kWest : facing == "south" ? kSouth : kNorth;
    if (hit.face != front) return false;
    // ChiseledBookShelfBlock.getHitSlot: across the face from the left as it is looked at, the top shelf first.
    const std::array<double, 3> at = hitPoint(hit);
    const double x = at[0] - hit.x, y = at[1] - hit.y, z = at[2] - hit.z;
    const double across = front == kNorth ? 1.0 - x : front == kSouth ? x : front == kWest ? z : 1.0 - z;
    const int slot = (y >= 0.5 ? 0 : 3) + (across < 0.375 ? 0 : across < 0.6875 ? 1 : 2);
    const std::string occupied = "slot_" + std::to_string(slot) + "_occupied";
    const bool full = registry_->get(shelf, occupied) == "true";
    const std::string item = stack.isEmpty() ? std::string() : stack.type().name;
    const bool book = item == "book" || item == "written_book" || item == "writable_book" || item == "enchanted_book" || item == "knowledge_book";
    if (!full && !book) return false;
    BlockStorage& storage = storages_.ensure({hit.x, hit.y, hit.z}, StorageKind::ChiseledBookshelf);
    ItemStack& place = storage.items.item(slot);
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    std::string name = item;
    storage.lastShelfSlot = slot;
    if (full) {
        name = place.isEmpty() ? std::string("book") : place.type().name;
        ItemStack out = place;
        place = ItemStack();
        takeInHand(stack, std::move(out));
    } else {
        place = stack.copyWithCount(1);
        useUpOne(stack);
    }
    const std::string event = std::string("block.chiseled_bookshelf.") + (full ? "pickup" : "insert") + (name == "enchanted_book" ? ".enchanted" : "");
    playWorldSound(event, SoundSource::Blocks, 1.0f, 1.0f, &where);
    setBlock(hit.x, hit.y, hit.z, registry_->with(shelf, occupied, full ? "false" : "true"));
    return true;
}

// ShelfBlock.useItemOn (the main hand, a shelf that is not powered): the front has one row of three places, and ShelfBlock.getHitSlot picks the one aimed
// at by the column the hit is in, across the face from the left as it is looked at. A held item goes into that place (one of the stack, as the game
// puts one) and what was there comes into the hand (swapSingleItem); an empty hand takes what is there. A powered shelf is swapped with the hotbar
// instead (ShelfBlock.swapHotbar, below).
bool GameSession::useShelfBlock(ItemStack& stack, const BlockHit& hit) {
    const Block shelf = renderer_.level().block(hit.x, hit.y, hit.z);
    // (the game's shelves are named for their wood: oak_shelf, bamboo_shelf ..., which Blocks.OAK_SHELF registers with ShelfBlock::new)
    if (!registry_->type(shelf).name.ends_with("_shelf")) return false;
    const std::string_view facing = registry_->get(shelf, "facing");
    const int front = facing == "east" ? kEast : facing == "west" ? kWest : facing == "south" ? kSouth : kNorth;
    if (hit.face != front) return false;
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    if (registry_->get(shelf, "powered") == "true") {
        // ShelfBlock.swapHotbar: the shelves of the chain this one is in (Redstone::shelfChain, left to right) each trade their three places with
        // the hotbar. The chain's places are read from the last three of the nine slots in order: with n shelves, shelf i's place s is hotbar slot
        // 9 - (n - i) * 3 + s. Whatever is in a place goes to the hotbar and the hotbar's stack comes in; nothing moved is a click that is used up
        // with no sound (ShelfBlock.useItemOn returns CONSUME).
        const std::vector<std::array<int, 3>> chain = redstone_ ? redstone_->shelfChain(hit.x, hit.y, hit.z) : std::vector<std::array<int, 3>>{{hit.x, hit.y, hit.z}};
        bool swapped = false;
        for (std::size_t i = 0; i < chain.size(); ++i) {
            BlockStorage& part = storages_.ensure({chain[i][0], chain[i][1], chain[i][2]}, StorageKind::Shelf);
            for (int slot = 0; slot < 3; ++slot) {
                const int hotbarSlot = 9 - (static_cast<int>(chain.size()) - static_cast<int>(i)) * 3 + slot;
                if (hotbarSlot < 0) continue;
                ItemStack& hotbar = inventory_.item(hotbarSlot);
                ItemStack& place = part.items.item(slot);
                ItemStack taken = std::move(hotbar);
                hotbar = ItemStack();
                ItemStack removed = std::move(place);
                place = std::move(taken);
                if (!place.isEmpty() || !removed.isEmpty()) {
                    hotbar = std::move(removed);
                    swapped = true;
                }
            }
        }
        if (swapped) playWorldSound("block.shelf.multi_swap", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return true;
    }
    const std::array<double, 3> at = hitPoint(hit);
    const double x = at[0] - hit.x, z = at[2] - hit.z;
    const double across = front == kNorth ? 1.0 - x : front == kSouth ? x : front == kWest ? z : 1.0 - z;
    const int slot = across < 1.0 / 3.0 ? 0 : across < 2.0 / 3.0 ? 1 : 2;  // (getSection(across, 3), clamped to the three places)
    BlockStorage& storage = storages_.ensure({hit.x, hit.y, hit.z}, StorageKind::Shelf);
    ItemStack& place = storage.items.item(slot);
    if (stack.isEmpty()) {
        if (place.isEmpty()) return false;
        ItemStack out = place;
        place = ItemStack();
        takeInHand(stack, std::move(out));
        playWorldSound("block.shelf.take_item", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return true;
    }
    if (place.isEmpty()) {
        place = stack.copyWithCount(1);
        useUpOne(stack);
        playWorldSound("block.shelf.place_item", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return true;
    }
    ItemStack out = place;
    place = stack.copyWithCount(1);
    useUpOne(stack);
    takeInHand(stack, std::move(out));
    playWorldSound("block.shelf.single_swap", SoundSource::Blocks, 1.0f, 1.0f, &where);
    return true;
}

// DecoratedPotBlock.useItemOn: a pot takes one item at a time of one kind, up to a stack of it; anything else only makes it wobble.
bool GameSession::usePot(ItemStack& stack, const BlockHit& hit) {
    if (registry_->type(renderer_.level().block(hit.x, hit.y, hit.z)).name != "decorated_pot") return false;
    BlockStorage& storage = storages_.ensure({hit.x, hit.y, hit.z}, StorageKind::DecoratedPot);
    ItemStack& inside = storage.items.item(0);
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const bool fits = !stack.isEmpty() && (inside.isEmpty() || (isSameItemSameComponents(inside, stack) && inside.count < inside.maxStackSize()));
    if (!fits) {
        playWorldSound("block.decorated_pot.insert_fail", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return true;
    }
    if (inside.isEmpty()) inside = stack.copyWithCount(1);
    else inside.grow(1);
    useUpOne(stack);
    const float fill = static_cast<float>(inside.count) / static_cast<float>(inside.maxStackSize());
    playWorldSound("block.decorated_pot.insert", SoundSource::Blocks, 1.0f, 0.7f + 0.5f * fill, &where);
    particles_.spawnNamed("dust_plume", hit.x + 0.5, hit.y + 1.2, hit.z + 0.5, 0.0, 0.0, 0.0);
    if (redstone_) redstone_->blockChanged(hit.x, hit.y, hit.z);  // (a comparator reads how full it is)
    return true;
}

// JukeboxBlock.useItemOn / useWithoutItem: a disc goes in and plays; a click on a full box throws it out and the song stops.
bool GameSession::useJukebox(ItemStack& stack, int x, int y, int z) {
    const Block box = renderer_.level().block(x, y, z);
    if (registry_->type(box).name != "jukebox") return false;
    static constexpr std::string_view kDisc = "music_disc_";
    BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Jukebox);
    ItemStack& inside = storage.items.item(0);
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    if (registry_->get(box, "has_record") == "true") {
        if (!inside.isEmpty()) {  // JukeboxBlockEntity.popOutTheItem: just above the top
            services_.sounds.stopWhere("music_disc." + inside.type().name.substr(kDisc.size()), "");
            itemEntities_.spawn(inside, x + 0.5, y + 1.01, z + 0.5, randomFloat() * 0.2 - 0.1, 0.2, randomFloat() * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
            inside = ItemStack();
        }
        setBlock(x, y, z, registry_->with(box, "has_record", "false"));
        return true;
    }
    if (stack.isEmpty() || !std::string_view(stack.type().name).starts_with(kDisc)) return false;
    inside = stack.copyWithCount(1);
    const std::string song = "music_disc." + inside.type().name.substr(kDisc.size());
    useUpOne(stack);
    setBlock(x, y, z, registry_->with(box, "has_record", "true"));
    playWorldSound(song, SoundSource::Records, 4.0f, 1.0f, &where);
    // Gui.setNowPlaying (LevelEventHandler's jukebox event): "Now Playing: <song>" over the hotbar, its colour running round the hues.
    overlays_.showActionBar(plainStyledText(formatLanguageString(services_.language.get("record.nowPlaying"), {services_.language.get("jukebox_song.minecraft." + inside.type().name.substr(kDisc.size()))})), true);
    addStat("custom/play_record");
    particles_.spawnNamed("note", x + 0.5, y + 1.2, z + 0.5, randomFloat(), 0.0, 0.0);
    return true;
}

// CampfireBlock.useItemOn: food with a campfire recipe goes into the first free place.
bool GameSession::useCampfire(ItemStack& stack, const BlockHit& hit) {
    const std::string& block = registry_->type(renderer_.level().block(hit.x, hit.y, hit.z)).name;
    if (stack.isEmpty() || (block != "campfire" && block != "soul_campfire")) return false;
    const auto recipes = currentRecipeManager();
    const CookingRecipe* recipe = recipes ? recipes->findCooking(CookingKind::Campfire, stack) : nullptr;
    if (recipe == nullptr) return false;
    BlockStorage& storage = storages_.ensure({hit.x, hit.y, hit.z}, StorageKind::Campfire);
    for (int i = 0; i < 4; ++i) {
        ItemStack& place = storage.items.item(i);
        if (!place.isEmpty()) continue;
        place = stack.copyWithCount(1);
        storage.campfire.progress[i] = 0;
        storage.campfire.total[i] = recipe->cookingTime;
        useUpOne(stack);
        return true;
    }
    return true;  // (full: the click is still the campfire's)
}

// CampfireBlockEntity.cookTick, and cooldownTick when the fire is out: what is done jumps off the side.
void GameSession::tickCampfire(BlockStorage& storage, const std::array<int, 3>& pos) {
    const Block fire = renderer_.level().block(pos[0], pos[1], pos[2]);
    const std::string& name = registry_->type(fire).name;
    if (name != "campfire" && name != "soul_campfire") return;
    const bool lit = registry_->get(fire, "lit") == "true";
    for (int i = 0; i < 4; ++i) {
        ItemStack& place = storage.items.item(i);
        int& progress = storage.campfire.progress[i];
        if (place.isEmpty()) continue;
        if (!lit) {
            progress = std::max(0, progress - 2);
            continue;
        }
        if (++progress < storage.campfire.total[i]) continue;
        const auto recipes = currentRecipeManager();
        const CookingRecipe* recipe = recipes ? recipes->findCooking(CookingKind::Campfire, place) : nullptr;
        const ItemStack done = recipe != nullptr ? recipe->result : place;
        itemEntities_.spawn(done, pos[0] + 0.5 + randomFloat() * 0.5 - 0.25, pos[1] + 0.6, pos[2] + 0.5 + randomFloat() * 0.5 - 0.25, randomFloat() * 0.1 - 0.05, 0.15,
                            randomFloat() * 0.1 - 0.05, 10, randomFloat() * 6.2831855f);
        place = ItemStack();
        progress = 0;
    }
}

// DragonEggBlock.teleport: up to a thousand tries for an empty cell within 16 across and 8 up or down.
bool GameSession::teleportDragonEgg(int x, int y, int z) {
    const Block egg = renderer_.level().block(x, y, z);
    if (registry_->type(egg).name != "dragon_egg" || remote_) return false;
    for (int attempt = 0; attempt < 1000; ++attempt) {
        const int nx = x + randomInt(16) - randomInt(16), ny = y + randomInt(8) - randomInt(8), nz = z + randomInt(16) - randomInt(16);
        if (ny < kMinY || ny >= kMaxY || !renderer_.level().isLoaded(nx, nz) || !registry_->isAir(renderer_.level().block(nx, ny, nz)) ||
            registry_->isAir(renderer_.level().block(nx, ny - 1, nz))) continue;  // (something under it: it is not sent over the void)
        for (int i = 0; i < 128; ++i) {  // a trail of portal sparks between the two places
            const double t = i / 127.0;
            particles_.spawnNamed("portal", nx + (x - nx) * t + randomFloat(), ny + (y - ny) * t + randomFloat() - 0.5, nz + (z - nz) * t + randomFloat(),
                                  (randomFloat() - 0.5f) * 0.2, (randomFloat() - 0.5f) * 0.2, (randomFloat() - 0.5f) * 0.2);
        }
        setBlock(x, y, z, Block::Air);
        setBlock(nx, ny, nz, egg);
        return true;
    }
    return false;
}

// NoteBlock.triggerEvent: the instrument of its state at the pitch of its note; a block on top muffles it, a mob head above does not.
void GameSession::playNoteBlock(int x, int y, int z) {
    const Block block = renderer_.level().block(x, y, z);
    const std::string instrument(registry_->get(block, "instrument"));
    const bool head = instrument == "zombie" || instrument == "skeleton" || instrument == "creeper" || instrument == "dragon" || instrument == "wither_skeleton" ||
                      instrument == "piglin";
    // (NoteBlockInstrument.CUSTOM_HEAD works above the block too, but plays only the skull's own note sound, which Falcon does not read: silent.)
    const bool custom = instrument == "custom_head";
    if (!head && !custom && !registry_->isAir(renderer_.level().block(x, y + 1, z))) return;
    if (mobSim_ && !remote_) mobSim_->noteBlockPlayed(x, y, z);  // (the note_block_play game event: the allays that listen)
    if (custom) return;
    const int note = std::atoi(std::string(registry_->get(block, "note")).c_str());
    const float pitch = head ? 1.0f : static_cast<float>(std::pow(2.0, (note - 12.0) / 12.0));
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    const std::string event = head ? "block.note_block.imitate." + instrument : "block.note_block." + (instrument.empty() ? std::string("harp") : instrument);
    playWorldSound(event, SoundSource::Records, 3.0f, pitch, &where);
    if (!head) particles_.spawnNamed("note", x + 0.5, y + 1.2, z + 0.5, note / 24.0, 0.0, 0.0);
}

// RedStoneOreBlock.stepOn: walking on it lights it. (What hurts on contact is tickContact's.)
void GameSession::tickOreStep() {
    if (remote_ || dead_ || !player_.onGround || player_.sneaking) return;
    lightRedstoneOre(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)));
}

// RedStoneOreBlock.interact: it lights, throws red sparks from its faces, and the random tick puts it out again.
void GameSession::lightRedstoneOre(int x, int y, int z) {
    const Block ore = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(ore).name;
    if (remote_ || (name != "redstone_ore" && name != "deepslate_redstone_ore") || registry_->get(ore, "lit") == "true") return;
    setBlock(x, y, z, registry_->with(ore, "lit", "true"));
    sparkleFaces("dust", x, y, z);
}

// Block.spawnAfterBreak: ores, sculk and spawners pay experience for the right tool without silk touch (DropExperienceBlock's ranges),
// and an infested block lets its silverfish out.
void GameSession::breakExtras(Block broken, int x, int y, int z) {
    const ItemStack& tool = inventory_.selectedItem();
    if (!gameRuleOn("block_drops") || enchantmentLevel(tool, "minecraft:silk_touch") > 0) return;
    const std::string& name = registry_->type(broken).name;
    if (name.starts_with("infested_")) {
        if (mobSim_ && difficulty_ > 0) mobSim_->spawn("silverfish", x + 0.5, y, z + 0.5);
        return;
    }
    if (mining_ && !mining_->correctForDrops(tool, broken)) return;
    const auto between = [this](int low, int high) { return low + randomInt(high - low + 1); };
    const auto ore = [&](std::string_view of) { return name == std::string(of) || name == "deepslate_" + std::string(of); };
    int points = 0;
    if (ore("coal_ore")) points = between(0, 2);
    else if (ore("diamond_ore") || ore("emerald_ore")) points = between(3, 7);
    else if (ore("lapis_ore") || name == "nether_quartz_ore") points = between(2, 5);
    else if (ore("redstone_ore")) points = between(1, 5);
    else if (name == "nether_gold_ore") points = between(0, 1);
    else if (name == "sculk") points = 1;
    else if (name == "sculk_sensor" || name == "calibrated_sculk_sensor" || name == "sculk_shrieker" || name == "sculk_catalyst") points = 5;
    else if (name == "spawner") points = 15 + randomInt(15) + randomInt(15);
    if (points > 0) awardExperienceOrbs(points, x + 0.5, y + 0.5, z + 0.5);
}

// BubbleColumnBlock.entityInside (Entity.onInsideBubbleColumn and onAboveBubbleColumn): soul sand's columns throw upward, magma's pull
// down, faster at the open surface; inside one the fall is forgotten and the lungs fill.
void GameSession::tickBubbleColumn() {
    if (remote_ || dead_ || player_.flying || player_.spectator) return;
    const int x = static_cast<int>(std::floor(player_.x)), y = static_cast<int>(std::floor(player_.y)), z = static_cast<int>(std::floor(player_.z));
    const Block block = renderer_.level().block(x, y, z);
    if (registry_->type(block).name != "bubble_column") return;
    const bool down = registry_->get(block, "drag") == "true";
    if (registry_->isAir(renderer_.level().block(x, y + 1, z))) {
        player_.vy = down ? std::max(-0.9, player_.vy - 0.03) : std::min(1.8, player_.vy + 0.1);
    } else {
        player_.vy = down ? std::max(-0.3, player_.vy - 0.03) : std::min(0.7, player_.vy + 0.06);
        airSupply_ = std::min(airSupply_ + 4, 300);
    }
    player_.fallDistance = 0.0;
}

}  // namespace falcon
