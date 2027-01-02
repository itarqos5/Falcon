// What a mob wears and holds: the roll a spawned mob comes with (Mob.populateDefaultEquipmentSlots and DifficultyInstance.getSpecialMultiplier), the
// armour that kit adds up to and what a blow through it does, the comparison a mob makes before it takes something off the ground
// (Mob.canReplaceCurrentItem) and the kit a dead mob drops (Mob.dropCustomDeathLoot). All of it without a world.
#include "falcon/world/item_registry.hpp"
#include "falcon/world/mob.hpp"
#include "test_logic.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace falcon;

// A source of random numbers that says what it is asked: every roll is `fixed`, so an if is decided the same way every time.
std::function<float()> constant(float fixed) {
    return [fixed] { return fixed; };
}

// A source that hands out the numbers it is given, in order, and the last one again after that.
std::function<float()> sequence(std::vector<float> values) {
    auto index = std::make_shared<std::size_t>(0);
    return [values = std::move(values), index]() {
        const std::size_t at = std::min(*index, values.empty() ? std::size_t{0} : values.size() - 1);
        ++*index;
        return values.empty() ? 0.0f : values[at];
    };
}

}  // namespace

void testMobEquipment() {
    // ---- DifficultyInstance.getSpecialMultiplier and the armour roll ----
    // Hard, every roll at zero: the armour check fires, the set goes up three tiers to diamond, and the first "stop" check (a tenth on Hard) ends the
    // set at the helmet. The sword of a zombie (one in twenty) is there, and so is the 0.55 * 1.5 pick-up roll.
    {
        const MobKit kit = rollMobKit("zombie", 3, constant(0.0f));
        LCHECK(std::string(kit.armor[0]) == "chainmail_helmet");
        LCHECK(kit.armor[1] == nullptr && kit.armor[2] == nullptr && kit.armor[3] == nullptr);
        LCHECK(kit.hand != nullptr && std::string(kit.hand) == "iron_sword");
        LCHECK(kit.handDropChance < 0.1f);
        LCHECK(kit.canPickUpLoot);
    }
    // Every roll high: nothing at all, at any difficulty — no armour, no sword, no picking up.
    for (int difficulty = 0; difficulty <= 3; ++difficulty) {
        const MobKit kit = rollMobKit("zombie", difficulty, constant(0.99f));
        LCHECK(kit.armor[0] == nullptr);
        LCHECK(kit.hand == nullptr);
        LCHECK(!kit.canPickUpLoot);
    }
    // Peaceful: no kit whatever the numbers say (getSpecialMultiplier is 0 there).
    {
        const MobKit kit = rollMobKit("zombie", 0, constant(0.0f));
        LCHECK(kit.armor[0] == nullptr && kit.hand == nullptr && !kit.canPickUpLoot);
    }
    // The armour roll's own chance is 0.15 * specialMultiplier: 0.225 on Hard, 0.15 on Normal, 0.1125 on Easy. A roll just under and just over it.
    LCHECK(rollMobKit("zombie", 3, constant(0.22f)).armor[0] != nullptr);
    LCHECK(rollMobKit("zombie", 3, constant(0.23f)).armor[0] == nullptr);
    LCHECK(rollMobKit("zombie", 2, constant(0.14f)).armor[0] != nullptr);
    LCHECK(rollMobKit("zombie", 2, constant(0.16f)).armor[0] == nullptr);
    LCHECK(rollMobKit("zombie", 1, constant(0.11f)).armor[0] != nullptr);
    LCHECK(rollMobKit("zombie", 1, constant(0.12f)).armor[0] == nullptr);
    // A full leather set at Normal, with the side chance to stop at each piece (0.25, not the 0.1 of Hard) never taken. The rolls come in the order
    // the kit makes them: the pick-up roll, the iron sword's one in twenty, the armour check, the tier, three upgrades, then the four stop checks.
    {
        const std::vector<float> rolls = {0.1f,                        // pick up loot (0.1 < 0.55)
                                          0.9f,                        // no iron sword (0.9 is not under 0.05)
                                          0.1f,                        // armour (0.1 < 0.15)
                                          0.1f,                        // a tier of 0: leather
                                          0.5f, 0.5f, 0.5f,            // no upgrade
                                          0.9f, 0.9f, 0.9f, 0.9f};     // and no stop at any of the four pieces
        const MobKit kit = rollMobKit("zombie", 2, sequence(rolls));
        LCHECK(kit.armor[0] != nullptr && std::string(kit.armor[0]) == "leather_helmet");
        LCHECK(kit.armor[1] != nullptr && std::string(kit.armor[1]) == "leather_chestplate");
        LCHECK(kit.armor[2] != nullptr && std::string(kit.armor[2]) == "leather_leggings");
        LCHECK(kit.armor[3] != nullptr && std::string(kit.armor[3]) == "leather_boots");
        LCHECK(kit.hand == nullptr);
    }
    // A skeleton carries its bow whatever the difficulty (its arrows come from the archer brain; the bow in the hand is what it is drawn with).
    for (int difficulty = 1; difficulty <= 3; ++difficulty) {
        const MobKit kit = rollMobKit("skeleton", difficulty, constant(0.99f));
        LCHECK(kit.hand != nullptr && std::string(kit.hand) == "bow");
    }
    // A piglin's hand is the golden sword or the crossbow, half each, and it always picks gold up off the ground.
    LCHECK(std::string(rollMobKit("piglin", 2, constant(0.25f)).hand) == "crossbow");
    LCHECK(std::string(rollMobKit("piglin", 2, constant(0.75f)).hand) == "golden_sword");
    LCHECK(std::string(rollMobKit("zombie", 3, sequence({0.9f, 0.0f, 0.5f, 0.9f})).hand) == "iron_shovel");
    LCHECK(rollMobKit("piglin", 0, constant(0.75f)).canPickUpLoot);
    LCHECK(std::string(rollMobKit("piglin_brute", 2, constant(0.75f)).hand) == "golden_axe");
    LCHECK(std::string(rollMobKit("vindicator", 2, constant(0.75f)).hand) == "iron_axe");
    LCHECK(std::string(rollMobKit("wither_skeleton", 3, constant(0.0f)).hand) == "stone_sword");
    LCHECK(rollMobKit("wither_skeleton", 3, constant(0.0f)).armor[0] == nullptr);  // (it wears nothing)
    // A species with no kit of its own comes with nothing, and one the table does not have too.
    for (const char* plain : {"pig", "cow", "creeper", "villager", "enderman", "not_a_mob"}) {
        const MobKit kit = rollMobKit(plain, 3, constant(0.0f));
        LCHECK(kit.armor[0] == nullptr && kit.armor[1] == nullptr && kit.armor[2] == nullptr && kit.armor[3] == nullptr);
        LCHECK(kit.hand == nullptr && !kit.canPickUpLoot);
    }

    // ---- the armour arithmetic (CombatRules.getDamageAfterAbsorb) ----
    {
        LCHECK(mobDamageThroughArmor(8.0f, MobArmor{}) == 8.0f);  // (no armour: the blow is the blow)
        // Eight points of armour (an iron helmet and chestplate) and no toughness, an eight-point blow: g = 8 - 8/2 = 4, so four of the twenty-five taken off.
        const float hit = mobDamageThroughArmor(8.0f, MobArmor{8.0f, 0.0f});
        LCHECK(std::abs(hit - 8.0f * (1.0f - 4.0f / 25.0f)) < 1.0e-5f);
        // A small blow barely eats into the armour: g = 8 - 1/2 = 7.5, well above the 20 % floor of 1.6, so only three of the twenty-five come off.
        const float small = mobDamageThroughArmor(1.0f, MobArmor{8.0f, 0.0f});
        LCHECK(std::abs(small - 1.0f * (1.0f - 7.5f / 25.0f)) < 1.0e-5f);
        // No more than twenty points of armour ever count.
        LCHECK(std::abs(mobDamageThroughArmor(8.0f, MobArmor{30.0f, 0.0f}) - 8.0f * (1.0f - 20.0f / 25.0f)) < 1.0e-5f);
        // Toughness makes armour tell against a big blow: 8 points and 8 toughness, a blow of 10 → f = 4, g = 8 - 2.5 = 5.5.
        LCHECK(std::abs(mobDamageThroughArmor(10.0f, MobArmor{8.0f, 8.0f}) - 10.0f * (1.0f - 5.5f / 25.0f)) < 1.0e-5f);
    }

    // ---- what a mob takes, and off what ----
    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry()));
    const auto helmet = itemRegistry().find("iron_helmet");
    const auto chestplate = itemRegistry().find("iron_chestplate");
    const auto diamondChest = itemRegistry().find("diamond_chestplate");
    const auto sword = itemRegistry().find("iron_sword");
    const auto pickaxe = itemRegistry().find("diamond_pickaxe");
    const auto stone = itemRegistry().find("stone");
    LCHECK(helmet && chestplate && diamondChest && sword && pickaxe && stone);
    if (!helmet || !chestplate || !diamondChest || !sword || !stone) return;
    std::array<ItemStack, kMobSlotCount> worn{};
    LCHECK(mobSlotFor(ItemStack(*helmet, 1)) == kMobHead);
    LCHECK(mobSlotFor(ItemStack(*chestplate, 1)) == kMobChest);
    LCHECK(mobSlotFor(ItemStack(*sword, 1)) == kMobHand);
    LCHECK(mobSlotFor(ItemStack(*stone, 1)) == kMobSlotCount);  // (a mob does not take blocks)
    LCHECK(mobSlotFor(ItemStack()) == kMobSlotCount);
    // An empty slot takes it; the same piece again does not; a helmet goes to the head, which is a slot of its own; a better piece for the chest
    // does, and a worse one does not.
    MobSlot where = kMobSlotCount;
    LCHECK(mobWantsItem(worn, ItemStack(*chestplate, 1), &where) && where == kMobChest);
    worn[kMobChest] = ItemStack(*chestplate, 1);
    LCHECK(!mobWantsItem(worn, ItemStack(*chestplate, 1)));
    LCHECK(mobWantsItem(worn, ItemStack(*helmet, 1), &where) && where == kMobHead);
    LCHECK(mobWantsItem(worn, ItemStack(*diamondChest, 1), &where) && where == kMobChest);  // (8 armour and 2 toughness beats 6 and none)
    worn[kMobChest] = ItemStack(*diamondChest, 1);
    LCHECK(!mobWantsItem(worn, ItemStack(*chestplate, 1)));
    // The hand by the damage the weapon adds.
    worn[kMobHand] = ItemStack(*pickaxe, 1);
    LCHECK(mobWantsItem(worn, ItemStack(*sword, 1), &where) && where == kMobHand);  // (a sword's 5 beats a pickaxe's 4)
    worn[kMobHand] = ItemStack(*sword, 1);
    LCHECK(!mobWantsItem(worn, ItemStack(*pickaxe, 1)));
    // What the kit adds up to: the four armour slots and nothing else.
    worn = {};
    worn[kMobHead] = ItemStack(*helmet, 1);
    worn[kMobChest] = ItemStack(*diamondChest, 1);
    worn[kMobHand] = ItemStack(*sword, 1);
    const MobArmor armor = mobArmorOf(worn);
    LCHECK(std::abs(armor.points - 10.0f) < 1.0e-5f);  // (2 + 8)
    LCHECK(std::abs(armor.toughness - 2.0f) < 1.0e-5f);
    LCHECK(std::abs(mobArmorOf(std::array<ItemStack, kMobSlotCount>{}).points) < 1.0e-5f);

    // ---- a mob spawned is equipped, hurt through its kit, and drops it ----
    {
        MobsHost host;
        std::vector<std::string> dropped;
        host.dropItem = [&dropped](ItemStack stack, double, double, double) {
            if (!stack.isEmpty()) dropped.push_back(stack.type().name);
        };
        Mobs mobs(host, 7);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5);
        LCHECK(zombie != nullptr);
        if (zombie == nullptr) return;
        const int id = zombie->id;
        // (what the roll gave it is the roll's business: the arithmetic below is done on a kit it is given here)
        mobs.find(id)->equipment = {};
        mobs.find(id)->equipment[kMobHead] = ItemStack(*helmet, 1);
        mobs.find(id)->equipment[kMobChest] = ItemStack(*chestplate, 1);
        // The eight points it wears and the two a zombie has of its own (Zombie.createAttributes: ARMOR 2).
        LCHECK(mobs.hurt(id, 8.0f, 0.0, 0.0, 0.0f, true));
        const float expected = 20.0f - mobDamageThroughArmor(8.0f, MobArmor{10.0f, 0.0f});
        LCHECK(std::abs(mobs.find(id)->health - expected) < 1.0e-4f);
        // A blow that bypasses the armour (fire, lava, a fall) is the blow it says.
        mobs.find(id)->invulnerable = 0;
        const float before = mobs.find(id)->health;
        LCHECK(mobs.hurt(id, 1.0f, 0.0, 0.0, 0.0f, false, /*bypassArmor=*/true));
        LCHECK(std::abs((before - mobs.find(id)->health) - 1.0f) < 1.0e-5f);
        // The kit drops with the game's chance: a slot set to 1 always drops, a slot set to 0 never does, and the species' own loot comes with it.
        mobs.find(id)->equipment[static_cast<std::size_t>(kMobHead)] = ItemStack(*helmet, 1);
        mobs.find(id)->equipmentDropChance[static_cast<std::size_t>(kMobHead)] = 1.0f;
        mobs.find(id)->equipment[static_cast<std::size_t>(kMobChest)] = ItemStack(*chestplate, 1);
        mobs.find(id)->equipmentDropChance[static_cast<std::size_t>(kMobChest)] = 0.0f;
        mobs.find(id)->invulnerable = 0;
        LCHECK(mobs.hurt(id, 100.0f, 0.0, 0.0, 0.0f, true));
        LCHECK(mobs.find(id)->dead());
        bool helmetDropped = false, chestDropped = false;
        for (const std::string& name : dropped) {
            helmetDropped = helmetDropped || name == "iron_helmet";
            chestDropped = chestDropped || name == "iron_chestplate";
        }
        LCHECK(helmetDropped);
        LCHECK(!chestDropped);
        LCHECK(!dropped.empty());  // (and the zombie's own rotten flesh or iron among them)
    }

    // ---- picking things up off the ground ----
    {
        MobsHost host;
        Mobs mobs(host, 11);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5);
        LCHECK(zombie != nullptr);
        if (zombie == nullptr) return;
        const int id = zombie->id;
        mobs.find(id)->equipment = {};
        mobs.find(id)->canPickUpLoot = true;
        std::vector<ItemEntity> items;
        ItemEntity helmetItem;
        helmetItem.stack = ItemStack(*helmet, 1);
        helmetItem.x = 1.0;
        helmetItem.y = 0.0;
        helmetItem.z = 0.5;
        helmetItem.pickupDelay = 0;
        items.push_back(helmetItem);
        mobs.pickUpItems(items);
        LCHECK(mobs.find(id)->equipment[static_cast<std::size_t>(kMobHead)].type().name == "iron_helmet");
        LCHECK(items.front().stack.isEmpty());  // (the whole of it went: a mob wears one helmet)
        // A mob that takes nothing leaves it lying, and so does one whose item is not better than what it holds.
        mobs.find(id)->canPickUpLoot = false;
        items.front().stack = ItemStack(*sword, 1);
        mobs.pickUpItems(items);
        LCHECK(mobs.find(id)->equipment[static_cast<std::size_t>(kMobHand)].isEmpty());
        LCHECK(!items.front().stack.isEmpty());
        mobs.find(id)->canPickUpLoot = true;
        mobs.find(id)->equipment[static_cast<std::size_t>(kMobHead)] = ItemStack(*helmet, 1);
        items.front().stack = ItemStack(*helmet, 1);
        mobs.pickUpItems(items);
        LCHECK(!items.front().stack.isEmpty());  // (it already wears that helmet)
        // An item that is still in its delay is not touched, and neither is one out of reach.
        items.front().stack = ItemStack(*sword, 1);
        items.front().pickupDelay = 10;
        mobs.pickUpItems(items);
        LCHECK(!items.front().stack.isEmpty());
        items.front().pickupDelay = 0;
        items.front().x = 40.0;
        mobs.pickUpItems(items);
        LCHECK(!items.front().stack.isEmpty());
        items.front().x = 1.0;
        mobs.pickUpItems(items);
        LCHECK(mobs.find(id)->equipment[static_cast<std::size_t>(kMobHand)].type().name == "iron_sword");
    }
}
