#include "falcon/game/game_session.hpp"
#include "falcon/audio/sound_system.hpp"
#include "falcon/game/screen_services.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/recipes.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

// GameSession: hoppers (HopperBlockEntity.pushItemsTick): one item every eight ticks pushed into what the spout points at, and one pulled
// out of the container on top.

namespace falcon {

using namespace session;

namespace {

constexpr int kHopperCooldown = 8;

// One item of `from` into the first of `slots` that takes it: a stack of its own kind with room first come, or an empty slot. True when it went.
bool putOne(ItemStack& from, Container& to, const std::vector<int>& slots) {
    for (const int slot : slots) {
        ItemStack& into = to.item(slot);
        if (into.isEmpty()) {
            into = from.copyWithCount(1);
        } else if (isSameItemSameComponents(into, from) && into.count < into.maxStackSize()) {
            into.grow(1);
        } else {
            continue;
        }
        from.shrink(1);
        if (from.isEmpty()) from = ItemStack();
        to.setChanged();
        return true;
    }
    return false;
}

std::vector<int> everySlot(const Container& container) {
    std::vector<int> out;
    for (int i = 0; i < container.size(); ++i) out.push_back(i);
    return out;
}

}  // namespace

// The containers at a position a hopper may work with: the block's own storage (made if it is a container nobody has opened), and for a
// double chest its other half after it.
std::vector<std::pair<std::array<int, 3>, BlockStorage*>> GameSession::hopperContainers(int x, int y, int z) {
    std::vector<std::pair<std::array<int, 3>, BlockStorage*>> out;
    if (!renderer_.level().isLoaded(x, z)) return out;
    const Block block = renderer_.level().block(x, y, z);
    const StorageKind kind = storageKindOf(registry_->type(block).name);
    switch (kind) {
        case StorageKind::Chest:
        case StorageKind::Barrel:
        case StorageKind::Shulker:
        case StorageKind::Hopper:
        case StorageKind::Dispenser:
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker:
        case StorageKind::BrewingStand:
        case StorageKind::ChiseledBookshelf:
        case StorageKind::DecoratedPot:
        case StorageKind::Jukebox:
        case StorageKind::Crafter:
        case StorageKind::Shelf: break;
        default: return out;
    }
    out.emplace_back(std::array<int, 3>{x, y, z}, &containerStorage({x, y, z}, kind));
    if (kind == StorageKind::Chest && registry_->get(block, "type") != "single") {
        // ChestBlock.getConnectedDirection: a left half's partner is clockwise of its facing, a right half's the other way.
        const std::string_view facing = registry_->get(block, "facing");
        const bool left = registry_->get(block, "type") == "left";
        int dx = facing == "north" ? 1 : facing == "south" ? -1 : 0, dz = facing == "east" ? 1 : facing == "west" ? -1 : 0;
        if (!left) {
            dx = -dx;
            dz = -dz;
        }
        const Block other = renderer_.level().block(x + dx, y, z + dz);
        if (registry_->state(other).block == registry_->state(block).block && registry_->get(other, "type") != "single")
            out.emplace_back(std::array<int, 3>{x + dx, y, z + dz}, &containerStorage({x + dx, y, z + dz}, kind));
    }
    return out;
}

// What the block shows of what it holds, after a hopper or a dropper has put something in or taken it out: the bookshelf's six places and
// the jukebox's record, which starts to play when it goes in and stops when it comes out (JukeboxBlockEntity.setTheItem).
void GameSession::holderChanged(const std::array<int, 3>& pos, const BlockStorage& holder) {
    const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
    if (holder.kind == StorageKind::ChiseledBookshelf) {
        Block shown = block;
        for (int i = 0; i < 6 && i < holder.items.size(); ++i) {
            shown = registry_->with(shown, "slot_" + std::to_string(i) + "_occupied", holder.items.item(i).isEmpty() ? "false" : "true");
        }
        if (shown != block) setBlock(pos[0], pos[1], pos[2], shown);
    } else if (holder.kind == StorageKind::Jukebox) {
        const bool has = !holder.items.item(0).isEmpty();
        if (has == (registry_->get(block, "has_record") == "true")) return;
        setBlock(pos[0], pos[1], pos[2], registry_->with(block, "has_record", has ? "true" : "false"));
        const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
        constexpr std::string_view kDisc = "music_disc_";
        if (has && std::string_view(holder.items.item(0).type().name).starts_with(kDisc)) {
            playWorldSound("music_disc." + holder.items.item(0).type().name.substr(kDisc.size()), SoundSource::Records, 4.0f, 1.0f, &where);
            // Gui.setNowPlaying, as for a disc put in by hand: the hopper's disc is the same jukebox event.
            overlays_.showActionBar(plainStyledText(formatLanguageString(services_.language.get("record.nowPlaying"), {services_.language.get("jukebox_song.minecraft." + holder.items.item(0).type().name.substr(kDisc.size()))})), true);
        }
    }
}

// HopperBlockEntity.addItem: one item of `stack` into the first of `targets` that will take it, from above or from the side. A furnace takes
// what is to be cooked from above and fuel from the side; a brewing stand its ingredient from above, bottles and blaze powder from the side.
bool GameSession::insertOneItem(ItemStack& stack, const std::vector<std::pair<std::array<int, 3>, BlockStorage*>>& targets, bool fromAbove, bool fromHopper) {
    for (const auto& [pos, target] : targets) {
        std::vector<int> slots;
        if (isFurnaceKind(target->kind)) {
            if (fromAbove) slots = {0};
            else if (fuelBurnTicks(stack, target->kind) > 0) slots = {1};
        } else if (target->kind == StorageKind::BrewingStand) {
            const std::string& item = stack.type().name;
            const auto recipes = currentRecipeManager();
            if (fromAbove) {
                if (recipes && recipes->isBrewingIngredient(stack.item)) slots = {3};
            } else if (item == "blaze_powder") {
                slots = {4};
            } else if (item == "potion" || item == "splash_potion" || item == "lingering_potion" || item == "glass_bottle") {
                for (int i = 0; i < 3; ++i) {  // (one bottle to a slot)
                    if (target->items.item(i).isEmpty()) slots.push_back(i);
                }
            }
        } else if (target->kind == StorageKind::ChiseledBookshelf) {  // (ItemTags.BOOKSHELF_BOOKS, one to a place)
            const std::string& item = stack.type().name;
            if (item == "book" || item == "written_book" || item == "writable_book" || item == "enchanted_book" || item == "knowledge_book") {
                for (int i = 0; i < target->items.size(); ++i) {
                    if (target->items.item(i).isEmpty()) slots.push_back(i);
                }
            }
        } else if (target->kind == StorageKind::Jukebox) {  // (JukeboxBlockEntity.canPlaceItem: a disc into an empty box)
            if (target->items.item(0).isEmpty() && stack.type().name.starts_with("music_disc_")) slots = {0};
        } else if (target->kind == StorageKind::Crafter) {
            // CrafterBlockEntity.canPlaceItem: a place that is switched on, the emptiest of those the stack can go in (the first of equals).
            int best = -1;
            for (int i = 0; i < target->items.size(); ++i) {
                const ItemStack& there = target->items.item(i);
                if (!crafterSlotEnabled(target->crafter, i)) continue;
                if (!there.isEmpty() && (there.count >= there.maxStackSize() || !isSameItemSameComponents(there, stack))) continue;
                if (best < 0 || there.count < target->items.item(best).count) best = i;
            }
            if (best >= 0) slots = {best};
        } else if (!(target->kind == StorageKind::Shulker && stack.type().name.ends_with("shulker_box"))) {
            slots = everySlot(target->items);
        }
        const bool wasEmpty = std::all_of(slots.begin(), slots.end(), [&](int i) { return target->items.item(i).isEmpty(); });
        if (!putOne(stack, target->items, slots)) continue;
        // HopperBlockEntity.tryMoveInItem: an empty hopper that is fed waits its own eight ticks before it passes the item on.
        // (HopperBlockEntity.tryMoveInItem: the wait is eight ticks less one when the hopper fed it has already had its turn this tick, since
        // the fed hopper's own count-down of this tick is then already spent; only a hopper feeding it counts, not a dispenser or a chest.)
        if (target->kind == StorageKind::Hopper && wasEmpty) hopperCooldowns_[pos] = kHopperCooldown - (fromHopper && hoppersTicked_.count(pos) != 0 ? 1 : 0);
        holderChanged(pos, *target);
        if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);  // (a comparator reads the new fill)
        return true;
    }
    return false;
}

// HopperBlockEntity.ejectItems: the first item of the hopper that the container the spout points at will take.
bool GameSession::hopperPush(int x, int y, int z, BlockStorage& hopper) {
    const std::string_view facing = registry_->get(renderer_.level().block(x, y, z), "facing");
    const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0, dy = facing == "down" ? -1 : 0, dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
    // ComposterBlock.InputContainer: it takes what composts from a hopper above, one item at a time.
    if (dy == -1 && registry_->type(renderer_.level().block(x, y - 1, z)).name == "composter") {
        for (int slot = 0; slot < hopper.items.size(); ++slot) {
            ItemStack& stack = hopper.items.item(slot);
            if (stack.isEmpty() || !compostInto(x, y - 1, z, stack.type().name)) continue;
            stack.shrink(1);
            if (stack.isEmpty()) stack = ItemStack();
            hopper.items.setChanged();
            return true;
        }
        return false;
    }
    const auto targets = hopperContainers(x + dx, y + dy, z + dz);
    if (targets.empty()) return false;
    for (int slot = 0; slot < hopper.items.size(); ++slot) {
        ItemStack& stack = hopper.items.item(slot);
        if (!stack.isEmpty() && insertOneItem(stack, targets, facing == "down", true)) return true;
    }
    return false;
}

// HopperBlockEntity.suckInItems, the container above: a furnace gives only what it has made (and an emptied fuel bucket), a brewing stand its
// finished bottles, anything else whatever it holds, first slot first.
bool GameSession::hopperPull(int x, int y, int z, Container& into) {
    for (const auto& [pos, source] : hopperContainers(x, y + 1, z)) {
        std::vector<int> slots;
        if (isFurnaceKind(source->kind)) {
            slots = {2};
            if (source->items.item(1).isEmpty() == false && source->items.item(1).type().name == "bucket") slots.push_back(1);
        } else if (source->kind == StorageKind::BrewingStand) {
            // BrewingStandBlockEntity.canTakeItemThroughFace: the three bottles may be taken at any time, brewing or not.
            slots = {0, 1, 2};
        } else {
            slots = everySlot(source->items);
        }
        for (const int slot : slots) {
            ItemStack& stack = source->items.item(slot);
            if (stack.isEmpty() || !putOne(stack, into, everySlot(into))) continue;
            source->items.setChanged();
            if (source->kind == StorageKind::Jukebox) {  // (the song stops with the record gone)
                for (int i = 0; i < into.size(); ++i) {
                    const std::string& name = into.item(i).isEmpty() ? std::string() : into.item(i).type().name;
                    if (name.starts_with("music_disc_")) services_.sounds.stopWhere("music_disc." + name.substr(11), "");
                }
            }
            holderChanged(pos, *source);
            if (slot == 2 && isFurnaceKind(source->kind) && stack.isEmpty()) source->furnace.recipesUsed.clear();  // (a hopper takes no experience out)
            if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);
            return true;
        }
    }
    return false;
}

// HopperBlockEntity.suckInItems with no container on top: the items lying in the bowl and in the block above it go in, a stack at a time.
bool GameSession::hopperCollect(int x, int y, int z, BlockStorage& hopper) {
    // ComposterBlock.OutputContainer: a ready composter on top hands down its bone meal and is empty again.
    const Block above = renderer_.level().block(x, y + 1, z);
    if (registry_->type(above).name == "composter" && registry_->get(above, "level") == "8") {
        const auto meal = itemRegistry().find("bone_meal");
        if (!meal) return false;
        ItemStack stack(*meal, 1);
        if (!putOne(stack, hopper.items, everySlot(hopper.items))) return false;
        setBlock(x, y + 1, z, registry_->with(above, "level", "0"));
        return true;
    }
    // HopperBlockEntity.suckInItems: with no container, a full block over the hopper stops the pickup, unless it is in
    // the tag minecraft:does_not_block_hoppers (isGridAligned, isCollisionShapeFullBlock, DOES_NOT_BLOCK_HOPPERS).
    const bool blocked = registry_->state(above).has(kStateFullCollision) &&
                         !(blockTags_ && blockTags_->contains("#minecraft:does_not_block_hoppers", static_cast<std::size_t>(registry_->state(above).block)));
    if (blocked) return false;
    const Aabb bowl{static_cast<double>(x), y + 0.6875, static_cast<double>(z), x + 1.0, y + 2.0, z + 1.0};
    for (ItemEntity& entity : itemEntities_.items()) {
        if (entity.stack.isEmpty() || !entity.box().intersects(bowl)) continue;
        bool took = false;
        while (!entity.stack.isEmpty() && putOne(entity.stack, hopper.items, everySlot(hopper.items))) took = true;
        if (took) return true;
    }
    return false;
}

void GameSession::tickHoppers() {
    if (remote_ || storages_.size() == 0) return;
    std::vector<std::array<int, 3>> hoppers;  // (listed first: pushing and pulling add storages to the map being walked)
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind == StorageKind::Hopper) hoppers.push_back(pos);
    }
    hoppersTicked_.clear();
    for (const std::array<int, 3>& pos : hoppers) {
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(block).name != "hopper") continue;
        hoppersTicked_.insert(pos);  // (HopperBlockEntity.pushItemsTick sets tickedGameTime before anything else)
        int& cooldown = hopperCooldowns_[pos];
        if (cooldown > 0 && --cooldown > 0) continue;
        if (registry_->get(block, "enabled") != "true") continue;  // (powered: it neither gives nor takes)
        BlockStorage* storage = storages_.find(pos);
        if (storage == nullptr) continue;
        const bool pushed = hopperPush(pos[0], pos[1], pos[2], *storage);
        // (a container on top is what it pulls from; without one it collects what lies there)
        const bool pulled = hopperContainers(pos[0], pos[1] + 1, pos[2]).empty() ? hopperCollect(pos[0], pos[1], pos[2], *storage)
                                                                                   : hopperPull(pos[0], pos[1], pos[2], storage->items);
        if (!pushed && !pulled) continue;
        hopperCooldowns_[pos] = kHopperCooldown;
        if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);
    }
}

}  // namespace falcon
