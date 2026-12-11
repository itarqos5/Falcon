#pragma once

// The player as a mod may see and change them: the vetted façade a host function calls (the WebAssembly mod API's sandbox hands nothing else of the client
// over, docs/mods/). It has no state and no rules of its own: every read is one of the session's own numbers, and every write goes through the system the
// game itself uses - hurt for a loss of health (the absorption hearts first, the death screen at nothing), addExperience for the bar, Inventory for the
// items, the loading screen for a teleport - so that a mod cannot leave the player in a state the game would never have made.
//
// A world a server owns is never written: there the player is the server's, and what this session holds is only the echo of it. A host function answers
// for that with its own status (unavailable), and nothing here throws.
//
// Everything on this side runs on the game thread, inside a host function; stacks and strings come back by value, so a mod never holds a pointer into the
// client.

#include "falcon/world/inventory.hpp"
#include "falcon/world/item_stack.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

class GameSession;

// The health a set asks for, clamped to what the game allows: 0 (dead) up to the maximum the effects give (health_boost). A maximum that is not a
// number, or not over nothing, leaves 0: nothing alive. The callers refuse a health that is not a number before they get here.
[[nodiscard]] float clampPlayerHealth(float health, float maxHealth);

// The saturation for a food bar that holds `food` points: never more than the bar holds (FoodData.setSaturation) and never negative.
[[nodiscard]] float clampPlayerSaturation(float saturation, int food);

namespace modplayer {

// The inventory operations, on any Inventory (the player's, or one a test makes): all of them through Inventory and Container, so the stacks they move are
// the ones the recipe book, an open window and the save read.

// Inventory.add: puts as much of `stack` as fits away (onto stacks with room first, then empty slots) and returns what could not be placed (empty when all
// of it went in). With infinite materials (creative) the whole stack is taken and nothing comes back (the game's own rule).
[[nodiscard]] ItemStack addToInventory(Inventory& inventory, ItemStack stack);

// Takes up to `count` of one item out of the 36 slots and the off hand - not the four the player wears, which a mod has no business taking off - and
// returns what was taken (empty when there was none). What several slots held comes back as one stack of that item; the name or the enchantment of what
// was in one of them does not come back with it.
[[nodiscard]] ItemStack removeFromInventory(Inventory& inventory, Item item, int count);

// The total of one item across the same 37 slots (Inventory.countOf).
[[nodiscard]] int countInInventory(const Inventory& inventory, Item item);

// Puts `stack` in a slot of the 41 the inventory has and returns what was there (an empty stack empties the slot). Nothing at all when the slot is not one
// the inventory has.
[[nodiscard]] std::optional<ItemStack> replaceInventorySlot(Inventory& inventory, int slot, ItemStack stack);

}  // namespace modplayer

class ModPlayer {
public:
    explicit ModPlayer(GameSession& session) : session_(&session) {}

    // ---- what a host function asks first ----
    // A world is open and its chunks are there. While the loading screen is up (the way in, a teleport, a portal) the numbers below are the last world's.
    [[nodiscard]] bool available() const;
    // Whether this session may change the player: a world of this computer that is loaded. A server's player is never written from here.
    [[nodiscard]] bool writable() const;

    // ---- reading ----
    [[nodiscard]] float health() const;
    [[nodiscard]] float maxHealth() const;  // what the effects make it (health_boost), which is what a set is clamped to
    [[nodiscard]] float absorption() const;  // the extra yellow hearts an absorption effect has left
    [[nodiscard]] int food() const;          // 0..20
    [[nodiscard]] float saturation() const;
    [[nodiscard]] int experienceLevel() const;
    [[nodiscard]] float experienceProgress() const;  // 0..1 of the way to the next level
    [[nodiscard]] int gameType() const;              // 0 survival, 1 creative, 2 adventure, 3 spectator
    [[nodiscard]] bool dead() const;

    [[nodiscard]] double x() const;  // the feet, the middle of the bottom of the body
    [[nodiscard]] double y() const;
    [[nodiscard]] double z() const;
    [[nodiscard]] float yaw() const;    // degrees, 0 looks south (+Z), 90 west
    [[nodiscard]] float pitch() const;  // degrees, positive looks down
    [[nodiscard]] double velocityX() const;  // blocks a tick (the game's deltaMovement)
    [[nodiscard]] double velocityY() const;
    [[nodiscard]] double velocityZ() const;

    [[nodiscard]] int dimension() const;              // 0 the Overworld, 1 the Nether, 2 the End
    [[nodiscard]] std::string dimensionName() const;  // "minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"

    [[nodiscard]] bool onGround() const;
    [[nodiscard]] bool inWater() const;
    [[nodiscard]] bool flying() const;  // creative flight (or a spectator's)
    [[nodiscard]] bool sneaking() const;
    [[nodiscard]] bool sprinting() const;

    [[nodiscard]] int selectedSlot() const;  // the hotbar slot in the hand, 0..8
    // What a slot holds: 0-8 the hotbar, 9-35 the rest of the inventory, 36-39 the four worn, 40 the off hand; empty for a slot that is not there.
    [[nodiscard]] ItemStack itemInSlot(int slot) const;
    // The nine slots of the hotbar, in order (0 is the leftmost).
    [[nodiscard]] std::vector<ItemStack> hotbar() const;

    // ---- writing ----
    // Each of these is false when the session may not change the player (no world loaded, or a server's) or when the value was refused. The ones that
    // change the inventory give back what they did instead (what could not be placed, what was taken).

    // The difference goes through LivingEntity.hurt or the heal the game itself has, so the sound, the view's tilt, the statistics and the death screen
    // happen as for any other damage; a dead player is not healed and a creative or spectator one is not hurt (the game's own rules). What the absorption
    // hearts and a resistance effect take of it is spent first, and the player still ends at the health that was asked for.
    bool setHealth(float health);
    bool setFood(int food);              // 0..20 (clamped); the saturation never stays above it
    bool setSaturation(float saturation);
    bool addExperience(int points);      // Player.giveExperiencePoints: the bar, the level, and what is worn with mending (only ever adds)
    bool setGameType(int gameType);      // 0 survival, 1 creative, 2 adventure, 3 spectator (clamped)
    // /tp: put there, the speed and the fall cleared, and the loading screen held until the chunks are there (so that the player does not fall through
    // what has not been made yet). The second form also turns the view.
    bool teleport(double x, double y, double z);
    bool teleport(double x, double y, double z, float yaw, float pitch);
    bool setVelocity(double vx, double vy, double vz);  // blocks a tick
    bool setSelectedSlot(int slot);                     // 0..8

    // Inventory.add: what could not be placed comes back (and everything does when the session may not change the player).
    [[nodiscard]] ItemStack addItem(ItemStack stack);
    // What was taken of that item (nothing when there was none); see modplayer::removeFromInventory for which slots it takes from.
    [[nodiscard]] ItemStack removeItem(Item item, int count);
    [[nodiscard]] int countOf(Item item) const;
    // What the slot held before it was given `stack`; nothing at all when the session may not change the player or the slot is not one the inventory has.
    [[nodiscard]] std::optional<ItemStack> replaceSlot(int slot, ItemStack stack);

private:
    GameSession* session_;
};

}  // namespace falcon
