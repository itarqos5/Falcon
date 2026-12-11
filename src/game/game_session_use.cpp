#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/potions.hpp"

#include <algorithm>
#include <cmath>

// GameSession: using an item that takes time (eating and drinking): the use starts with the click and ends when the key is let go, the hotbar slot is changed or the time runs out
// (starting, updating and finishing the use of an item, with what each item can be used for).

namespace falcon {

using namespace session;

// Food only when the player is hungry (or the food can always be eaten, or it is creative mode); anything else (a potion, milk) always.
bool GameSession::canConsume(const ItemStack& stack) const {
    if (stack.isEmpty() || !stack.type().consumable) return false;
    if (const auto& food = stack.type().food) return creative() || food->canAlwaysEat || vitals_.food < 20;
    return true;
}

void GameSession::startUsingItem(bool offhand) {
    const ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (held.isEmpty() || !held.type().consumable) return;
    const int ticks = static_cast<int>(held.type().consumeSeconds * 20.0f);
    usedSlot_ = offhand ? Inventory::kOffhand : inventory_.selected;
    usedOffhand_ = offhand;
    useTicksLeft_ = useDuration_ = std::max(ticks, 1);
    usingItem_ = true;
    swingArm(offhand);
    // Falcon's own mods: kEventItemUsed, for the item the player started using (the game's own definition of "using" an item: a bow drawn, food being eaten).
    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->itemUsed(held.type().name);
}

void GameSession::stopUsingItem() {
    usingItem_ = false;
    useTicksLeft_ = 0;
    useDuration_ = 0;
    usedSlot_ = -1;
    usedOffhand_ = false;
}

// A bite is quiet or loud by chance with a pitch around 1, a sip is quiet with a pitch of 0.9 to 1. (The crumbs that fly from a bite are not drawn.)
void GameSession::emitUseEffects(const ItemType& type) {
    const bool drink = type.consumeAnimation == "drink";
    const float volume = drink ? 0.5f : (randomFloat() < 0.5f ? 0.5f : 1.0f);
    const float pitch = drink ? 0.9f + randomFloat() * 0.1f : 1.0f + (randomFloat() - randomFloat()) * 0.2f;
    playWorldSound(type.consumeSound, SoundSource::Players, volume, pitch);
}

// LivingEntity.updatingUsingItem for the item that is eaten: a bite is heard every fourth tick once the first third is over; when the time is up it is eaten.
void GameSession::tickUsingItem() {
    if (!usingItem_) return;
    ItemStack& held = inventory_.item(usedSlot_);
    if (!useHeld_ || dead_ || info_.gameType == 3 || (!usedOffhand_ && inventory_.selected != usedSlot_) || held.isEmpty() || !held.type().consumable) {
        stopUsingItem();
        return;
    }
    const ItemType& type = held.type();
    const int consumeTicks = static_cast<int>(type.consumeSeconds * 20.0f);
    const int elapsed = consumeTicks - useTicksLeft_;
    if (elapsed > static_cast<int>(static_cast<float>(consumeTicks) * 0.21875f) && useTicksLeft_ % 4 == 0) emitUseEffects(type);
    if (--useTicksLeft_ > 0) return;
    if (remote_) {  // (on a server what was eaten is the server's to say)
        stopUsingItem();
        return;
    }
    completeUsingItem();
}

// The last bite, the food (and the sound of it), the burp, and one of the stack is gone (a potion leaves its bottle, a stew its
// bowl); creative mode uses nothing up. What the food or the potion carries with it (the effects of its consumable component: a golden apple's regeneration and
// absorption, a pufferfish's poison) is applied here too.
void GameSession::completeUsingItem() {
    ItemStack& held = inventory_.item(usedSlot_);
    const ItemStack before = held;
    const ItemType& type = before.type();
    emitUseEffects(type);
    if (const auto& food = type.food) {
        playWorldSound(type.consumeSound, SoundSource::Neutral, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
        vitals_.food = std::min(20, vitals_.food + food->nutrition);
        vitals_.saturation = std::clamp(vitals_.saturation + food->saturation, 0.0f, static_cast<float>(vitals_.food));
        playWorldSound("entity.player.burp", SoundSource::Players, 0.5f, 0.9f + randomFloat() * 0.1f);
    }
    consumeEffectsOf(type);
    // A potion carries its effects in the bottle rather than in the item's data (the potion_contents component): PotionContents.forEachEffect,
    // which is what a sip of a brewed potion applies — whatever its kind (a mundane one does nothing, it has no effects).
    const PotionContents potion = potionOfStack(before);
    if (!potion.isEmpty()) applyPotionEffects(potion);
    // A chorus fruit does not fill the player up so much as take them somewhere else: sixteen tries, each up to eight blocks away in
    // every direction, and the first place where the body fits (two blocks of room, ground within reach, chunks that are there) wins.
    if (!remote_ && type.name == "chorus_fruit" && teleportLikeChorusFruit()) {
        playWorldSound("item.chorus_fruit.teleport", SoundSource::Players, 1.0f, 0.9f + randomFloat() * 0.2f);
    }
    if (!creative()) {
        held.shrink(1);
        const auto remainder = type.useRemainder.empty() ? std::nullopt : itemRegistry().find(type.useRemainder);
        if (held.isEmpty()) {
            held = remainder && *remainder != Item::Air ? ItemStack(*remainder, 1) : ItemStack();
        } else if (remainder && *remainder != Item::Air) {
            ItemStack left(*remainder, 1);
            inventory_.placeItemBack(left, [this](const ItemStack& s) { dropFromPlayer(s); });
        }
    }
    stopUsingItem();
}

// CompassItem.useOn: a compass clicked on a lodestone is bound to it, keeping the whole stack in creative (infinite materials) or
// when it holds one; with more, one compass is turned into the bound one and the rest stay plain.
void GameSession::useCompassOnLodestone(ItemStack& stack, int x, int y, int z) {
    playWorldSound("item.lodestone_compass.lock", SoundSource::Players, 1.0f, 1.0f);
    LodestoneTracker tracker;
    tracker.present = true;
    tracker.dimension = dimension_;
    tracker.x = x;
    tracker.y = y;
    tracker.z = z;
    if (creative() || stack.count == 1) {
        stack.lodestone = tracker;
        return;
    }
    ItemStack bound = stack.copyWithCount(1);  // (ItemStack.transmuteCopy: its name and components go with it)
    bound.lodestone = tracker;
    stack.shrink(1);
    inventory_.placeItemBack(std::move(bound), [this](const ItemStack& s) { dropFromPlayer(s); });
}

bool GameSession::teleportLikeChorusFruit() {
    const auto solid = [this](int x, int y, int z) { return registry_->state(renderer_.level().block(x, y, z)).has(kStateFullCollision); };
    for (int i = 0; i < 16; ++i) {
        const double tx = player_.x + (randomFloat() * 2.0 - 1.0) * 8.0;
        const double ty = player_.y + (randomFloat() * 2.0 - 1.0) * 8.0;
        const double tz = player_.z + (randomFloat() * 2.0 - 1.0) * 8.0;
        const int bx = static_cast<int>(std::floor(tx)), by = static_cast<int>(std::floor(ty)), bz = static_cast<int>(std::floor(tz));
        // Only into chunks that are already made, with room for the two blocks of the body and a block to stand on: a jump into the
        // End's void or into rock would be a way to die that the fruit is not supposed to offer.
        if (!renderer_.sectionReady(bx, by, bz) || !renderer_.sectionReady(bx, by + 1, bz)) continue;
        if (solid(bx, by, bz) || solid(bx, by + 1, bz) || !solid(bx, by - 1, bz)) continue;
        player_.setPosition(tx, ty, tz);
        player_.vx = player_.vy = player_.vz = 0.0;
        player_.fallDistance = 0.0;
        if (physics_) physics_->reset();
        return true;
    }
    return false;
}

}  // namespace falcon
