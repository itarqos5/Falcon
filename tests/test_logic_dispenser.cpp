#include "test_logic.hpp"

#include "falcon/world/dispenser.hpp"

#include <array>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

// The dispenser and the dropper (world/dispenser.hpp): the rising edge that starts a firing, the slot a firing takes from, the
// behaviour an item has, and what a plan says for the world in front. No world and no graphics card: the cell in front is a
// lambda, and the block registry is the small built-in one.

namespace {

falcon::DispenseWorld dispenseTestWorld(falcon::Block front, bool canFire = true, bool canGrow = true) {
    using namespace falcon;
    return DispenseWorld{
        blockRegistry(),
        [front](int, int, int) { return front; },
        [canFire](int, int, int) { return canFire; },
        [canGrow](int, int, int) { return canGrow; },
        [] { return 0.5f; },  // (the shot's scatter is zero with both draws the same, so the plan can be checked exactly)
    };
}

}  // namespace

void testDispensers() {
    using namespace falcon;
    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry()));
    const auto item = [](const char* name) { return itemRegistry().find(name).value_or(Item::Air); };
    LCHECK(item("arrow") != Item::Air);
    LCHECK(item("bucket") != Item::Air);

    // ---- DispenserBlock.neighborChanged: a signal that arrives fires, one that stays does nothing, one that goes clears ----
    LCHECK(dispenseEdge(true, false) == DispenseEdge::Fire);
    LCHECK(dispenseEdge(true, true) == DispenseEdge::None);
    LCHECK(dispenseEdge(false, true) == DispenseEdge::Clear);
    LCHECK(dispenseEdge(false, false) == DispenseEdge::None);

    // ---- DispenserBlockEntity.getRandomSlot: every non-empty slot with the same chance, and -1 when all nine are empty ----
    SimpleContainer slots(9);
    std::vector<int> drawn;
    const std::function<int(int)> allZero = [&drawn](int bound) {
        drawn.push_back(bound);
        return 0;
    };
    LCHECK(dispenseRandomSlot(slots, allZero) == -1);
    LCHECK(drawn.empty());  // (an empty container draws no random numbers at all)
    slots.item(1) = ItemStack(item("arrow"), 1);
    slots.item(6) = ItemStack(item("bone_meal"), 3);
    drawn.clear();
    LCHECK(dispenseRandomSlot(slots, allZero) == 6);  // every draw 0: the last non-empty slot wins, as the game's one pass does
    LCHECK(drawn.size() == 2 && drawn[0] == 1 && drawn[1] == 2);  // (nextInt is given the count of non-empty slots seen so far)
    const std::function<int(int)> allLast = [](int bound) { return bound - 1; };
    LCHECK(dispenseRandomSlot(slots, allLast) == 1);  // (nextInt(1) is always 0: the first non-empty slot is always taken)

    // ---- the behaviour table, by item name (DispenserBlock.registerBehavior) ----
    LCHECK(dispenseKindOf("arrow") == DispenseKind::Arrow);
    LCHECK(dispenseKindOf("spectral_arrow") == DispenseKind::Arrow);
    LCHECK(dispenseKindOf("tipped_arrow") == DispenseKind::Arrow);
    LCHECK(dispenseKindOf("splash_potion") == DispenseKind::Potion);
    LCHECK(dispenseKindOf("lingering_potion") == DispenseKind::Potion);
    LCHECK(dispenseKindOf("water_bucket") == DispenseKind::EmptyBucket);
    LCHECK(dispenseKindOf("lava_bucket") == DispenseKind::EmptyBucket);
    LCHECK(dispenseKindOf("bucket") == DispenseKind::FillBucket);
    LCHECK(dispenseKindOf("bone_meal") == DispenseKind::BoneMeal);
    LCHECK(dispenseKindOf("flint_and_steel") == DispenseKind::LightFire);
    LCHECK(dispenseKindOf("tnt") == DispenseKind::PrimeTnt);
    LCHECK(dispenseKindOf("shulker_box") == DispenseKind::PlaceBlock);
    LCHECK(dispenseKindOf("red_shulker_box") == DispenseKind::PlaceBlock);
    // What the game shoots and this client cannot: the game's own fallback is the dropper's throw, and so is this.
    LCHECK(dispenseKindOf("snowball") == DispenseKind::Drop);
    LCHECK(dispenseKindOf("egg") == DispenseKind::Drop);
    LCHECK(dispenseKindOf("ender_pearl") == DispenseKind::Drop);
    LCHECK(dispenseKindOf("fire_charge") == DispenseKind::Drop);
    LCHECK(dispenseKindOf("stone") == DispenseKind::Drop);

    // ---- the six faces, the cell in front and where the item leaves the block (DispenserBlock.getDispensePosition) ----
    LCHECK(dispenseFaceOf("east") == 0);
    LCHECK(dispenseFaceOf("west") == 1);
    LCHECK(dispenseFaceOf("up") == 2);
    LCHECK(dispenseFaceOf("down") == 3);
    LCHECK(dispenseFaceOf("south") == 4);
    LCHECK(dispenseFaceOf("north") == 5);
    LCHECK(dispenseFaceOf("sideways") == -1);
    const std::array<int, 3> east = dispenseCell(0, 10, 64, 20);
    LCHECK(east[0] == 11 && east[1] == 64 && east[2] == 20);
    const std::array<int, 3> down = dispenseCell(3, 10, 64, 20);
    LCHECK(down[0] == 10 && down[1] == 63 && down[2] == 20);
    const std::array<double, 3> eastAt = dispensePosition(0, 10, 64, 20);
    LCHECK(std::abs(eastAt[0] - 11.2) < 1.0e-9 && std::abs(eastAt[1] - 64.5) < 1.0e-9 && std::abs(eastAt[2] - 20.5) < 1.0e-9);

    // ---- what a plan says, with the cell in front empty ----
    const DispenseWorld air = dispenseTestWorld(Block::Air);
    LCHECK(planDispense(ItemStack(), 0, 10, 64, 20, air).kind == DispenseKind::Fail);  // (an empty slot: the game's NOOP)

    const ItemStack arrows(item("arrow"), 5);
    const DispensePlan shot = planDispense(arrows, 0, 10, 64, 20, air);
    LCHECK(shot.kind == DispenseKind::Arrow);
    LCHECK(shot.stack.item == item("arrow") && shot.stack.count == 1);  // (one item out, not the whole stack)
    LCHECK(shot.velocity[0] > 1.05 && shot.velocity[0] < 1.15);         // 1.1 blocks a tick along the facing
    LCHECK(shot.velocity[1] > 0.05 && shot.velocity[1] < 0.15);         // (a tenth of a block up before normalising)
    LCHECK(shot.velocity[2] == 0.0);
    LCHECK(shot.cell[0] == 11 && shot.cell[2] == 20);
    LCHECK(planDispense(arrows, 0, 10, 64, 20, air, /*dropper=*/true).kind == DispenseKind::Drop);  // DropperBlock: always the throw
    LCHECK(planDispense(ItemStack(item("splash_potion"), 1), 5, 10, 64, 20, air).kind == DispenseKind::Potion);

    // A bucket empties where a block can go, and is thrown out against a solid block.
    const DispensePlan poured = planDispense(ItemStack(item("water_bucket"), 1), 0, 10, 64, 20, air);
    LCHECK(poured.kind == DispenseKind::EmptyBucket);
    LCHECK(poured.replacement == item("bucket"));
    const DispenseWorld solid = dispenseTestWorld(*blockRegistry().find("stone"));
    LCHECK(planDispense(ItemStack(item("water_bucket"), 1), 0, 10, 64, 20, solid).kind == DispenseKind::Drop);
    LCHECK(planDispense(ItemStack(item("bucket"), 1), 0, 10, 64, 20, solid).kind == DispenseKind::Drop);  // (no source in front)

    // Bone meal and flint and steel fall back to the throw when there is nothing in front they could work on.
    LCHECK(planDispense(ItemStack(item("bone_meal"), 2), 0, 10, 64, 20, air).kind == DispenseKind::BoneMeal);
    LCHECK(planDispense(ItemStack(item("bone_meal"), 2), 0, 10, 64, 20, dispenseTestWorld(Block::Air, true, false)).kind == DispenseKind::Drop);
    const DispensePlan lit = planDispense(ItemStack(item("flint_and_steel"), 1), 0, 10, 64, 20, air);
    LCHECK(lit.kind == DispenseKind::LightFire && lit.wear == 1);
    LCHECK(planDispense(ItemStack(item("flint_and_steel"), 1), 0, 10, 64, 20, dispenseTestWorld(Block::Air, false, true)).kind == DispenseKind::Drop);

    // TNT is primed in the cell in front whatever is there: the game's TNT behaviour spawns the PrimedTnt without a
    // replaceability test (unlike the game's shulker box behaviour).
    LCHECK(planDispense(ItemStack(item("tnt"), 1), 2, 10, 64, 20, air).kind == DispenseKind::PrimeTnt);
    LCHECK(planDispense(ItemStack(item("tnt"), 1), 2, 10, 64, 20, solid).kind == DispenseKind::PrimeTnt);

    // ---- the sounds of a firing (the game's level events 1000, 1001 and 1002) ----
    LCHECK(std::string(dispenseSound(DispenseKind::Fail)) == "block.dispenser.fail");
    LCHECK(std::string(dispenseSound(DispenseKind::Arrow)) == "block.dispenser.launch");
    LCHECK(std::string(dispenseSound(DispenseKind::Potion)) == "block.dispenser.launch");
    LCHECK(std::string(dispenseSound(DispenseKind::Drop)) == "block.dispenser.dispense");
    LCHECK(std::string(dispenseSound(DispenseKind::PlaceBlock)) == "block.dispenser.dispense");
}
