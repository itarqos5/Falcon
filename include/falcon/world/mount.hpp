#pragma once

// The animals a player can sit on (AbstractHorse and its kin): what one of them is born with, what it remembers, and what it does under a rider.
// The state lives in Mob::mount; the rules are here so that they can be read and tested without a world.

#include "falcon/world/item_stack.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

class Level;
struct Mob;

struct MountState {
    float jumpStrength = 0.0f;  // the jump_strength attribute; 0 for an animal that has none
    int temper = 0;             // AbstractHorse.temper: how close an untamed one is to giving in, 0..mountMaxTemper
    bool ridden = false;        // the player is on its back (not saved: the game puts its rider down on leaving)
    bool saddled = false;       // the saddle slot has a saddle in it
    bool steered = false;       // the rider has the reins this tick (getControllingPassenger)
    float sideways = 0.0f;      // getRiddenInput: what the rider's keys ask for, left and ahead, -1..1
    float ahead = 0.0f;
    float riderYaw = 0.0f, riderPitch = 0.0f;
    float jumpPending = 0.0f;   // AbstractHorse.playerJumpPendingScale: the jump asked for and not yet made, 0..1
    bool cold = false;          // Strider.isSuffocating: out of its lava it shivers and slows
    int boostTime = 0, boostTotal = 0;  // ItemBasedSteering: a pig's or a strider's burst of speed; no boost while the total is 0
    ItemStack bodyArmor;        // a horse's armour (the body equipment slot)
    int variant = 0;            // Horse's coat (colour, and markings times 256) or a llama's colour
    bool chested = false;       // a donkey, a mule or a llama with a chest strapped on
    int strength = 0;           // a llama's (1..5): how many columns its chest has
    std::vector<ItemStack> chest;  // what the chest holds, three rows of its width
    float landedFall = 0.0f;    // how far the fall that has just ended was, for the rider to take their share of; 0 when none
};

// AbstractHorse's own: horses, donkeys, mules and llamas.
[[nodiscard]] bool isHorseKind(std::string_view species);

// LocalPlayer.aiStep: how full the jump bar is after the key has been held this many ticks. It fills in ten and then sags back towards 0.8.
[[nodiscard]] constexpr float mountJumpCharge(int ticks) {
    return ticks < 10 ? static_cast<float>(ticks) * 0.1f : 0.8f + 2.0f / static_cast<float>(ticks - 9) * 0.1f;
}
// AbstractHorse.getPlayerJumpPendingScale: the jump a bar let go at this much (0..100) makes.
[[nodiscard]] constexpr float mountJumpScale(int charge) { return charge >= 90 ? 1.0f : 0.4f + 0.4f * static_cast<float>(charge) / 90.0f; }
// The animals a saddle goes on (the saddle's equippable entities, among those Falcon has): horses, donkeys, mules, pigs and striders.
[[nodiscard]] bool takesSaddle(std::string_view species);
// The equipment slot's own rule (AbstractHorse.canUseSlot, Pig's): grown, and for a horse tamed.
[[nodiscard]] bool canSaddle(const Mob& m);
// What has to be in the rider's hand to steer it: a carrot on a stick for a pig, a warped fungus on one for a strider; "" for a horse, whose reins
// need only the saddle.
[[nodiscard]] std::string_view steeringItem(std::string_view species);
// ItemBasedSteering.boost: a burst of 140 to 980 ticks, unless one is running. `draw` is 0..1.
bool startBoost(MountState& mount, float draw);
// ItemBasedSteering.boostFactor: the burst rises and falls as a half wave, up to 2.15 times the speed.
[[nodiscard]] float boostFactor(const MountState& mount);
// The coat's pictures under textures/entity/, without ".png" and without the "_baby" a foal's has: a horse's colour and, over it, its markings
// ("" for none); a llama's colour. Both empty for an animal with one look.
[[nodiscard]] std::string coatPicture(std::string_view species, int variant);
[[nodiscard]] std::string markingsPicture(std::string_view species, int variant);
// Horse.getBreedOffspring and Llama.getBreedOffspring: the foal takes after one parent or the other, now and then after neither.
[[nodiscard]] int inheritCoat(std::string_view species, int first, int second, const std::function<float()>& random);
// The folder name of a horse armour's picture (entity/equipment/horse_body): "gold" for golden_horse_armor, "" for anything that is no horse armour.
[[nodiscard]] std::string horseArmorMaterial(std::string_view item);
// The folder name of a nautilus armour's picture (entity/equipment/nautilus_body): "gold" for golden_nautilus_armor, "" for anything else.
[[nodiscard]] std::string nautilusArmorMaterial(std::string_view item);
// A dye carpet ("white_carpet" -> "white") that a llama or trader llama wears in its body slot; "" for any other item.
[[nodiscard]] std::string llamaCarpetMaterial(std::string_view item);
// AbstractChestedHorse: the animals a chest goes on, and the width of the chest it has now (getInventoryColumns: five, or a llama's strength).
[[nodiscard]] bool takesChest(std::string_view species);
[[nodiscard]] int mountColumns(const Mob& m);
// Strider.floatStrider and canStandOnFluid: whether it stands on a lava surface this tick (so it walks there as on ground), and after it has
// moved, keeping it on top of the lava (or rising through it).
[[nodiscard]] bool striderStands(const Level& level, const Mob& m);
void striderFloat(const Level& level, Mob& m);
// What the animal does this tick under a rider who has the reins (tickRidden): it faces where they look.
void steerMount(Mob& m);
// The step_height attribute: a block for horses and striders, the usual 0.6 for anything else.
[[nodiscard]] double mountStepHeight(std::string_view species);

// What one item does for a horse (AbstractHorse.handleEating) or a llama (Llama.handleEating): the health it heals, the seconds of growing up it
// saves a foal, the temper it adds, and whether a grown tamed one falls in love on it. All zero for something it does not eat.
struct MountFood {
    float heal = 0.0f;
    int growSeconds = 0;
    int temper = 0;
    bool love = false;
    [[nodiscard]] bool edible() const { return heal > 0.0f || growSeconds > 0 || temper > 0 || love; }
};
[[nodiscard]] MountFood mountFood(std::string_view species, std::string_view item);
// AbstractHorse.getMaxTemper and Llama's.
[[nodiscard]] constexpr int mountMaxTemper(bool llama) { return llama ? 30 : 100; }
// Horse.canMate, Donkey.canMate and Llama.canMate: horses and donkeys with each other, llamas with llamas, a mule with nobody.
[[nodiscard]] bool mountSpeciesMate(std::string_view first, std::string_view second);
// AbstractHorse.canParent: tamed, grown, unhurt and with nobody on its back.
[[nodiscard]] bool mountCanParent(const Mob& m);

// AbstractHorse.generateMaxHealth, generateSpeed and generateJumpStrength, and Horse.randomizeAttributes / AbstractChestedHorse's: a horse rolls all
// three, a donkey, a mule or a llama its health only. `random` gives 0..1. Fills the mob's base health, speed and jump strength.
void rollMountAttributes(Mob& m, const std::function<float()>& random);

// AbstractHorse.createOffspringAttribute: a foal's value from its parents', inside the range the attribute is rolled in; `a`, `b` and `c` are draws of 0..1.
[[nodiscard]] double foalAttribute(double first, double second, double min, double max, float a, float b, float c);
// AbstractHorse.setOffspringAttributes: health, speed and jump strength of the baby of these two.
void inheritMountAttributes(Mob& baby, const Mob& first, const Mob& second, const std::function<float()>& random);

}  // namespace falcon
