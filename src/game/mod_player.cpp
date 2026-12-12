// The player façade a mod calls (falcon/game/mod_player.hpp). Everything here goes through the session's own systems: the same vitals the HUD draws, the
// same Player the tick moves, the same Inventory the windows and the save read. Nothing is copied and nothing is guessed, and nothing is written while a
// server owns the player.
#include "falcon/game/mod_player.hpp"

#include "falcon/game/game_session.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace falcon {

float clampPlayerHealth(float health, float maxHealth) {
    // A maximum that is not a number, or nothing, leaves nothing to be alive at (a save that was hand-edited, an effect that went wrong).
    const float top = std::isfinite(maxHealth) && maxHealth > 0.0f ? maxHealth : 0.0f;
    return std::clamp(health, 0.0f, top);
}

float clampPlayerSaturation(float saturation, int food) {
    const int bar = std::clamp(food, 0, 20);
    if (!std::isfinite(saturation)) return 0.0f;
    return std::clamp(saturation, 0.0f, static_cast<float>(bar));  // (FoodData.setSaturation: the saturation never sits above the food)
}

namespace modplayer {

ItemStack addToInventory(Inventory& inventory, ItemStack stack) {
    if (stack.isEmpty()) return ItemStack();
    inventory.add(stack);  // (Inventory.add leaves what did not fit in `stack`)
    return stack;
}

ItemStack removeFromInventory(Inventory& inventory, Item item, int count) {
    if (count <= 0 || item == Item::Air) return ItemStack();
    int left = count;
    for (int slot = 0; slot < Inventory::kMainSize && left > 0; ++slot) {
        const ItemStack& held = inventory.item(slot);
        if (held.isEmpty() || !held.is(item)) continue;
        left -= inventory.removeItem(slot, left).count;
    }
    // The off hand is the player's too; the four slots they wear are not (a mod has no business taking off what is worn).
    if (left > 0) {
        const ItemStack& held = inventory.offhand();
        if (!held.isEmpty() && held.is(item)) left -= inventory.removeItem(Inventory::kOffhand, left).count;
    }
    const int taken = count - left;
    return taken > 0 ? ItemStack(item, taken) : ItemStack();
}

int countInInventory(const Inventory& inventory, Item item) { return inventory.countOf(item); }

std::optional<ItemStack> replaceInventorySlot(Inventory& inventory, int slot, ItemStack stack) {
    if (slot < 0 || slot >= Inventory::kSize) return std::nullopt;
    ItemStack previous = inventory.item(slot);       // (a copy: the slot is about to change)
    inventory.setItem(slot, std::move(stack));       // (Container.setItem: one place a slot changes, which an open window and the recipe book read)
    return previous;
}

}  // namespace modplayer

// ---- what a host function asks first ----

bool ModPlayer::available() const { return session_->ready(); }

bool ModPlayer::writable() const { return !session_->isRemote() && session_->ready(); }

// ---- reading ----

float ModPlayer::health() const { return session_->vitals().health; }
float ModPlayer::maxHealth() const { return session_->vitals().maxHealth; }
float ModPlayer::absorption() const { return session_->absorptionHealth(); }
int ModPlayer::food() const { return session_->vitals().food; }
float ModPlayer::saturation() const { return session_->vitals().saturation; }
int ModPlayer::experienceLevel() const { return session_->vitals().level; }
float ModPlayer::experienceProgress() const { return session_->vitals().progress; }
int ModPlayer::gameType() const { return session_->gameType(); }
bool ModPlayer::dead() const { return session_->dead(); }

double ModPlayer::x() const { return session_->player().x; }
double ModPlayer::y() const { return session_->player().y; }
double ModPlayer::z() const { return session_->player().z; }
float ModPlayer::yaw() const { return session_->player().yaw; }
float ModPlayer::pitch() const { return session_->player().pitch; }
double ModPlayer::velocityX() const { return session_->player().vx; }
double ModPlayer::velocityY() const { return session_->player().vy; }
double ModPlayer::velocityZ() const { return session_->player().vz; }

int ModPlayer::dimension() const { return session_->dimension(); }

std::string ModPlayer::dimensionName() const {
    switch (dimension()) {
        case 1: return "minecraft:the_nether";
        case 2: return "minecraft:the_end";
        default: return "minecraft:overworld";
    }
}

bool ModPlayer::onGround() const { return session_->player().onGround; }
bool ModPlayer::inWater() const { return session_->player().inWater; }
bool ModPlayer::flying() const { return session_->player().flying; }
bool ModPlayer::sneaking() const { return session_->player().sneaking; }
bool ModPlayer::sprinting() const { return session_->player().sprinting; }

int ModPlayer::selectedSlot() const { return session_->selectedSlot(); }

ItemStack ModPlayer::itemInSlot(int slot) const {
    if (slot < 0 || slot >= Inventory::kSize) return ItemStack();
    return session_->inventory().item(slot);
}

std::vector<ItemStack> ModPlayer::hotbar() const {
    std::vector<ItemStack> out;
    out.reserve(Inventory::kHotbarSize);
    for (int slot = 0; slot < Inventory::kHotbarSize; ++slot) out.push_back(session_->inventory().item(slot));
    return out;
}

// ---- writing ----

bool ModPlayer::setHealth(float health) {
    GameSession& s = *session_;
    // A dead player's health belongs to the death screen (LivingEntity.heal does nothing at nothing), and a health that is not a number is no request at all.
    if (!writable() || s.dead() || !std::isfinite(health)) return false;
    const float target = clampPlayerHealth(health, s.vitals_.maxHealth);
    const float current = s.vitals_.health;
    if (target == current) return true;
    if (target < current) {
        // The difference is a hit: LivingEntity.hurt spends the absorption hearts first, plays its sound, tilts the view, counts the damage and, at nothing
        // left, brings the death screen up. What a resistance effect or a point of protection softens of it is taken off afterwards (as hurt's callers do
        // elsewhere), so that the player ends at the health that was asked for.
        if (!s.hurt(current - target, /*bypassCooldown=*/true, /*bypassArmor=*/true, DamageKind::Generic)) return false;
        if (!s.dead() && s.vitals_.health > target) s.vitals_.health = target;
        return true;
    }
    // LivingEntity.heal: the health goes up and nothing else (no sound of its own; the HUD blinks the hearts that were gained).
    s.vitals_.health = target;
    return true;
}

bool ModPlayer::setFood(int food) {
    GameSession& s = *session_;
    if (!writable()) return false;
    s.vitals_.food = std::clamp(food, 0, 20);
    s.vitals_.saturation = clampPlayerSaturation(s.vitals_.saturation, s.vitals_.food);  // (the saturation never stays above the bar)
    return true;
}

bool ModPlayer::setSaturation(float saturation) {
    GameSession& s = *session_;
    if (!writable() || !std::isfinite(saturation)) return false;
    s.vitals_.saturation = clampPlayerSaturation(saturation, s.vitals_.food);
    return true;
}

bool ModPlayer::addExperience(int points) {
    if (!writable() || points <= 0) return false;  // (Player.giveExperiencePoints only ever adds; taking experience is not a thing the game does here)
    session_->addExperience(points);
    return true;
}

bool ModPlayer::setGameType(int gameType) {
    if (!writable()) return false;
    session_->setGameType(std::clamp(gameType, 0, 3));
    return true;
}

namespace {

// Level.isInSpawnableBounds: the game's own bound on a position, twenty million blocks up or down. What is above the world is a place to fall from, and
// asking to go there is allowed; what is outside cannot be named at all.
constexpr double kWorldEdge = 20'000'000.0;

bool finitePosition(double x, double y, double z) { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }

}  // namespace

bool ModPlayer::teleport(double x, double y, double z) {
    GameSession& s = *session_;
    if (!writable() || !finitePosition(x, y, z) || y < -kWorldEdge || y > kWorldEdge) return false;
    s.player().setPosition(x, y, z);
    s.player().vx = s.player().vy = s.player().vz = 0.0;
    s.player().fallDistance = 0.0;
    s.holdForLoading();  // the loading screen until the chunks there are made, as /tp does
    return true;
}

bool ModPlayer::teleport(double x, double y, double z, float yaw, float pitch) {
    if (!std::isfinite(yaw) || !std::isfinite(pitch)) return false;
    if (!teleport(x, y, z)) return false;
    session_->player().yaw = yaw;
    session_->player().pitch = std::clamp(pitch, -90.0f, 90.0f);  // (a view cannot look further up or down than that)
    return true;
}

bool ModPlayer::setVelocity(double vx, double vy, double vz) {
    if (!writable() || !finitePosition(vx, vy, vz)) return false;
    session_->player().vx = vx;
    session_->player().vy = vy;
    session_->player().vz = vz;
    return true;
}

bool ModPlayer::setSelectedSlot(int slot) {
    if (!writable() || slot < 0 || slot >= Inventory::kHotbarSize) return false;
    session_->inventory().setSelected(slot);
    session_->syncHeldSlot();  // (a server is told which slot a mod put in the hand, the way any other change of it is)
    return true;
}

ItemStack ModPlayer::addItem(ItemStack stack) {
    if (!writable()) return stack;  // (nothing was placed: all of it comes back)
    return modplayer::addToInventory(session_->inventory(), std::move(stack));
}

ItemStack ModPlayer::removeItem(Item item, int count) {
    if (!writable()) return ItemStack();
    return modplayer::removeFromInventory(session_->inventory(), item, count);
}

int ModPlayer::countOf(Item item) const { return modplayer::countInInventory(session_->inventory(), item); }

std::optional<ItemStack> ModPlayer::replaceSlot(int slot, ItemStack stack) {
    if (!writable()) return std::nullopt;
    return modplayer::replaceInventorySlot(session_->inventory(), slot, std::move(stack));
}

}  // namespace falcon
