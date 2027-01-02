#include "falcon/game/remote_menu.hpp"

#include "falcon/world/anvil.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/stations.hpp"

#include <algorithm>
#include <cstdlib>
#include <memory>

namespace falcon {

namespace {

// A slot that only gives (a furnace's output, a crafting table's result).
class ResultOnlySlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
};

// A furnace's fuel slot: only a fuel (or an empty bucket, to swap with a lava bucket) goes in.
class FuelSlot final : public Slot {
public:
    FuelSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        if (!menu_.isFuel) return true;
        return menu_.isFuel(stack) || (stack.type().name == "bucket" && getItem().type().name != "bucket");
    }

private:
    const RemoteMenu& menu_;
};

// A furnace's output: nothing goes in; taking from it pays the experience of what was made.
class FurnaceOutputSlot final : public Slot {
public:
    FurnaceOutputSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        Slot::onTake(player, taken);
        if (menu_.onOutputTaken) menu_.onOutputTaken();
    }

private:
    const RemoteMenu& menu_;
};

// CartographyTableMenu's two inputs: the first takes only a filled map (a stack with MAP_ID), the second paper, an empty map or a glass pane.
class CartographyInputSlot final : public Slot {
public:
    CartographyInputSlot(Container& owner, int slotNumber, int px, int py, bool mapSlot) : Slot(owner, slotNumber, px, py), mapSlot_(mapSlot) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        const std::string& name = stack.type().name;
        if (mapSlot_) return name == "filled_map";
        return name == "paper" || name == "map" || name == "glass_pane";
    }

private:
    bool mapSlot_;
};

// A shulker box takes anything but another shulker box.
class ShulkerSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        const std::string& name = stack.type().name;
        return name.size() < 11 || name.compare(name.size() - 11, 11, "shulker_box") != 0;
    }
};

// An anvil's result: it can be taken when the player has the levels it costs (or builds freely), and never when the operation is one of
// the 40 levels the game calls too expensive (AnvilMenu.mayPickup).
class AnvilResultSlot final : public Slot {
public:
    AnvilResultSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    [[nodiscard]] bool mayPickup(const MenuPlayer& player) const override {
        return anvilTakeable(menu_.data(0), menu_.experienceLevel ? menu_.experienceLevel() : 0, player.infiniteMaterials);
    }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        Slot::onTake(player, taken);
        if (menu_.onAnvilTaken) menu_.onAnvilTaken();  // (AnvilMenu.onTake)
    }

private:
    const RemoteMenu& menu_;
};

// A villager's two cost slots (MerchantMenu): the offer's own costs, which the game fills in when the offer is chosen (updateSellingItem). They
// are not the player's to move: nothing goes in and nothing comes out, what is paid leaves the inventory when the result is taken.
class TradeCostSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    [[nodiscard]] bool mayPickup(const MenuPlayer&) const override { return false; }
};

// A villager's result (MerchantResultSlot): nothing goes in; it can be taken when the player can pay for the chosen offer, and taking it is the
// trade itself (the costs leave the inventory, the offer is one use further, the villager is paid its experience).
class TradeResultSlot final : public Slot {
public:
    TradeResultSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    [[nodiscard]] bool mayPickup(const MenuPlayer&) const override { return menu_.canTakeTrade ? menu_.canTakeTrade() : true; }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        Slot::onTake(player, taken);
        if (menu_.onTradeTaken) menu_.onTradeTaken();
    }

private:
    const RemoteMenu& menu_;
};

// An enchanting table's slots: the thing to enchant (one at a time) and the lapis (nothing else goes there).
class OneItemSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] int maxStackSize() const override { return 1; }
};
class LapisSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return !stack.isEmpty() && stack.type().name == "lapis_lazuli"; }
};

// A brewing stand's bottle slots: a potion, a splash potion or a lingering potion, nothing else (BrewingStandMenu.PotionSlot).
class BottleSlot final : public Slot {
public:
    BottleSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return !stack.isEmpty() && isPotionBottle(stack.item); }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        Slot::onTake(player, taken);
        // PotionSlot.onTake: a bottle that holds a potion tells BREWED_POTION (a bottle with nothing in it tells nothing).
        const PotionContents potion = potionOfStack(taken);
        if (menu_.onBottleTaken && !potion.isEmpty()) menu_.onBottleTaken(potion.type);
    }

private:
    const RemoteMenu& menu_;
};

// Its ingredient slot: something a brewing recipe uses.
class BrewingIngredientSlot final : public Slot {
public:
    BrewingIngredientSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return menu_.isBrewIngredient ? menu_.isBrewIngredient(stack) : !stack.isEmpty(); }

private:
    const RemoteMenu& menu_;
};

// Its fuel slot: blaze powder and nothing else (BrewingStandBlockEntity.isFuel).
class BlazePowderSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return !stack.isEmpty() && stack.type().name == "blaze_powder"; }
};

// A result that tells the menu it was taken (the game gives each of its result slots an onTake: the inputs are spent there, and the
// grindstone pays its experience).
class HookResultSlot final : public Slot {
public:
    using Slot::Slot;
    std::function<void()> onTaken;
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        Slot::onTake(player, taken);
        if (onTaken) onTaken();
    }
};

// The smithing table's three inputs, and what each takes (SmithingMenu's withSlot tests, which are RecipeManager's RECIPE_PROPERTY_SETS: every
// smithing recipe's template, base or addition ingredient). Without the game's recipes any item goes in.
enum class SmithingRole { Template, Base, Addition };

bool smithingTakes(SmithingRole role, const ItemStack& stack) {
    if (stack.isEmpty()) return false;
    const std::shared_ptr<const StationData> data = currentStationData();
    if (!data || !data->isFromGameData()) return true;
    for (const SmithingTransformRecipe& recipe : data->smithingTransform()) {
        const Ingredient& ingredient = role == SmithingRole::Template ? recipe.templateItem : role == SmithingRole::Base ? recipe.base : recipe.addition;
        if (ingredient.test(stack.item)) return true;
    }
    for (const SmithingTrimRecipe& recipe : data->smithingTrim()) {
        const Ingredient& ingredient = role == SmithingRole::Template ? recipe.templateItem : role == SmithingRole::Base ? recipe.base : recipe.addition;
        if (ingredient.test(stack.item)) return true;
    }
    return false;
}

class SmithingInputSlot final : public Slot {
public:
    SmithingInputSlot(Container& owner, int slotNumber, int px, int py, SmithingRole role) : Slot(owner, slotNumber, px, py), role_(role) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return smithingTakes(role_, stack); }

private:
    SmithingRole role_;
};

// StonecutterMenu.acceptsInput: an item that some stonecutting recipe takes. The one input slot takes anything (the game's plain slot); only a
// shift-click asks this.
bool stonecutterAccepts(const ItemStack& stack) {
    const std::shared_ptr<const StationData> data = currentStationData();
    if (!data || !data->isFromGameData()) return true;
    return std::any_of(data->stonecutting().begin(), data->stonecutting().end(),
                       [&](const StonecuttingRecipe& recipe) { return recipe.ingredient.test(stack.item); });
}

// The loom's first slot: a banner.
class LoomBannerSlot final : public Slot {
public:
    LoomBannerSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return menu_.isBannerItem ? menu_.isBannerItem(stack) : !stack.isEmpty(); }

private:
    const RemoteMenu& menu_;
};

// Its second slot: a dye (#minecraft:loom_dyes).
class LoomDyeSlot final : public Slot {
public:
    LoomDyeSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return menu_.isLoomDyeItem ? menu_.isLoomDyeItem(stack) : !stack.isEmpty(); }

private:
    const RemoteMenu& menu_;
};

// Its third slot: the pattern item that the chosen pattern needs (the patterns of #minecraft:banner_pattern/no_item_required need none).
class LoomPatternSlot final : public Slot {
public:
    LoomPatternSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return menu_.isPatternItem ? menu_.isPatternItem(stack) : !stack.isEmpty(); }

private:
    const RemoteMenu& menu_;
};

// A beacon's payment slot: an ingot, a gem or a netherite ingot (#minecraft:beacon_payment_items).
class BeaconPaymentSlot final : public Slot {
public:
    BeaconPaymentSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return menu_.isBeaconPayment ? menu_.isBeaconPayment(stack) : !stack.isEmpty(); }

private:
    const RemoteMenu& menu_;
};

// A lectern's book (LecternMenu's one slot): a written or a writable book, and nothing else (#minecraft:lectern_books).
class LecternBookSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        return !stack.isEmpty() && (stack.type().name == "written_book" || stack.type().name == "writable_book");
    }
    [[nodiscard]] int maxStackSize() const override { return 1; }
};

}  // namespace

bool remoteMenuKindOf(const std::string& typeName, RemoteMenuKind& kind, int& rows) {
    rows = 0;
    if (typeName.compare(0, 8, "generic_") == 0 && typeName.size() == 11 && typeName[8] == '9' && typeName[9] == 'x' && typeName[10] >= '1' && typeName[10] <= '6') {
        kind = RemoteMenuKind::Chest;
        rows = typeName[10] - '0';
        return true;
    }
    if (typeName == "generic_3x3") { kind = RemoteMenuKind::Dispenser; return true; }
    if (typeName == "shulker_box") { kind = RemoteMenuKind::Shulker; return true; }
    if (typeName == "hopper") { kind = RemoteMenuKind::Hopper; return true; }
    if (typeName == "furnace") { kind = RemoteMenuKind::Furnace; return true; }
    if (typeName == "blast_furnace") { kind = RemoteMenuKind::BlastFurnace; return true; }
    if (typeName == "smoker") { kind = RemoteMenuKind::Smoker; return true; }
    if (typeName == "brewing_stand") { kind = RemoteMenuKind::BrewingStand; return true; }
    if (typeName == "crafting") { kind = RemoteMenuKind::Crafting; return true; }
    if (typeName == "anvil") { kind = RemoteMenuKind::Anvil; return true; }
    if (typeName == "enchantment") { kind = RemoteMenuKind::Enchanting; return true; }
    if (typeName == "merchant") { kind = RemoteMenuKind::Merchant; return true; }
    if (typeName == "stonecutter") { kind = RemoteMenuKind::Stonecutter; return true; }
    if (typeName == "loom") { kind = RemoteMenuKind::Loom; return true; }
    if (typeName == "grindstone") { kind = RemoteMenuKind::Grindstone; return true; }
    if (typeName == "smithing") { kind = RemoteMenuKind::Smithing; return true; }
    if (typeName == "cartography_table") { kind = RemoteMenuKind::Cartography; return true; }
    if (typeName == "beacon") { kind = RemoteMenuKind::Beacon; return true; }
    if (typeName == "lectern") { kind = RemoteMenuKind::Lectern; return true; }
    if (typeName == "crafter_3x3") { kind = RemoteMenuKind::Crafter; return true; }
    return false;
}

RemoteMenu::RemoteMenu(MenuPlayer player, RemoteMenuKind kind, int rows, int containerId, Container* storage, bool local)
    : ContainerMenu(std::move(player)), kind_(kind), rows_(rows), containerId_(containerId) {
    // The slots as the game's menus lay them out (ChestMenu, ShulkerBoxMenu, DispenserMenu, HopperMenu, AbstractFurnaceMenu, CraftingMenu): the container's, then the inventory's.
    int inventoryTop = 84;
    switch (kind) {
        case RemoteMenuKind::Chest:
            containerSlots_ = rows * 9;
            bindContainer(storage);
            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < 9; ++c) addSlot(std::make_unique<Slot>(*store_, r * 9 + c, 8 + c * 18, 18 + r * 18));
            }
            inventoryTop = 103 + (rows - 4) * 18;
            break;
        case RemoteMenuKind::Shulker:
            containerSlots_ = 27;
            bindContainer(storage);
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 9; ++c) addSlot(std::make_unique<ShulkerSlot>(*store_, r * 9 + c, 8 + c * 18, 18 + r * 18));
            }
            break;
        case RemoteMenuKind::Dispenser:
            containerSlots_ = 9;
            bindContainer(storage);
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) addSlot(std::make_unique<Slot>(*store_, r * 3 + c, 62 + c * 18, 17 + r * 18));
            }
            break;
        case RemoteMenuKind::Hopper:
            containerSlots_ = 5;
            bindContainer(storage);
            for (int i = 0; i < 5; ++i) addSlot(std::make_unique<Slot>(*store_, i, 44 + i * 18, 20));
            inventoryTop = 51;
            break;
        case RemoteMenuKind::Furnace:
        case RemoteMenuKind::BlastFurnace:
        case RemoteMenuKind::Smoker:
            containerSlots_ = 3;
            bindContainer(storage);
            addSlot(std::make_unique<Slot>(*store_, 0, 56, 17));            // what is cooked
            addSlot(std::make_unique<FuelSlot>(*store_, 1, 56, 53, *this));  // the fuel
            addSlot(std::make_unique<FurnaceOutputSlot>(*store_, 2, 116, 35, *this));  // what comes out
            break;
        case RemoteMenuKind::BrewingStand:  // BrewingStandMenu: the three bottles in an arc, the ingredient above the middle one, the powder on the left
            containerSlots_ = 5;
            bindContainer(storage);
            addSlot(std::make_unique<BottleSlot>(*store_, 0, 56, 51, *this));
            addSlot(std::make_unique<BottleSlot>(*store_, 1, 79, 58, *this));
            addSlot(std::make_unique<BottleSlot>(*store_, 2, 102, 51, *this));
            addSlot(std::make_unique<BrewingIngredientSlot>(*store_, 3, 79, 17, *this));
            addSlot(std::make_unique<BlazePowderSlot>(*store_, 4, 17, 17));
            break;
        case RemoteMenuKind::Anvil:  // AnvilMenu: the thing, what is added to it, and the result
            containerSlots_ = 3;
            bindContainer(storage);
            if (local) {  // the slots are this world's, and every change to the two inputs works the result out again (ItemCombinerMenu.slotsChanged)
                localAnvil_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
                addSlot(std::make_unique<Slot>(*store_, 0, 27, 47));
                addSlot(std::make_unique<Slot>(*store_, 1, 76, 47));
                // The result has a container of its own (the game's ResultContainer), so that putting it in does not ask for it again.
                addSlot(std::make_unique<AnvilResultSlot>(resultSlots_, 0, 134, 47, *this));
                break;
            }
            addSlot(std::make_unique<Slot>(*store_, 0, 27, 47));
            addSlot(std::make_unique<Slot>(*store_, 1, 76, 47));
            addSlot(std::make_unique<AnvilResultSlot>(*store_, 2, 134, 47, *this));
            break;
        case RemoteMenuKind::Enchanting:  // EnchantmentMenu: the thing and the lapis
            containerSlots_ = 2;
            bindContainer(storage);
            if (local) {  // the slots are this world's, and every change to them makes the menu work the offers out again
                localEnchanting_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            addSlot(std::make_unique<OneItemSlot>(*store_, 0, 15, 47));
            addSlot(std::make_unique<LapisSlot>(*store_, 1, 35, 47));
            break;
        case RemoteMenuKind::Merchant:  // MerchantMenu: the two things that are paid and the result, on the right of the list of offers
            containerSlots_ = 3;
            bindContainer(storage);
            if (local) localMerchant_ = true;
            if (localMerchant_) {
                addSlot(std::make_unique<TradeCostSlot>(*store_, 0, 136, 37));
                addSlot(std::make_unique<TradeCostSlot>(*store_, 1, 162, 37));
                addSlot(std::make_unique<TradeResultSlot>(*store_, 2, 220, 37, *this));
                break;
            }
            addSlot(std::make_unique<Slot>(*store_, 0, 136, 37));
            addSlot(std::make_unique<Slot>(*store_, 1, 162, 37));
            addSlot(std::make_unique<ResultOnlySlot>(*store_, 2, 220, 37));
            break;
        case RemoteMenuKind::Crafting:
            containerSlots_ = 10;
            if (local) {  // the grid and the result are this game's own
                localCrafting_ = true;
                craftSlots_.onChanged = [this] { slotsChanged(); };
                addSlot(std::make_unique<ResultSlot>(resultSlots_, craftSlots_, 3, 3, 124, 35));
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) addSlot(std::make_unique<Slot>(craftSlots_, r * 3 + c, 30 + c * 18, 17 + r * 18));
                }
                break;
            }
            bindContainer(storage);
            addSlot(std::make_unique<ResultOnlySlot>(*store_, 0, 124, 35));
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) addSlot(std::make_unique<Slot>(*store_, 1 + r * 3 + c, 30 + c * 18, 17 + r * 18));
            }
            break;
        case RemoteMenuKind::Stonecutter:  // StonecutterMenu: the item on the left, what the chosen recipe makes on the right
            containerSlots_ = 2;
            bindContainer(storage);
            if (local) {
                localStonecutter_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            addSlot(std::make_unique<Slot>(*store_, 0, 20, 33));
            if (local) {
                auto result = std::make_unique<HookResultSlot>(resultSlots_, 0, 143, 33);
                result->onTaken = [this] {
                    if (onCutterTaken) onCutterTaken();
                };
                addSlot(std::move(result));
            } else {
                addSlot(std::make_unique<ResultOnlySlot>(*store_, 1, 143, 33));
            }
            break;
        case RemoteMenuKind::Loom:  // LoomMenu: the banner, the dye and the pattern item on the left, what they make on the right
            containerSlots_ = 4;
            bindContainer(storage);
            if (local) {
                localLoom_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            addSlot(std::make_unique<LoomBannerSlot>(*store_, 0, 13, 26, *this));
            addSlot(std::make_unique<LoomDyeSlot>(*store_, 1, 33, 26, *this));
            addSlot(std::make_unique<LoomPatternSlot>(*store_, 2, 23, 45, *this));
            if (local) {
                auto result = std::make_unique<HookResultSlot>(resultSlots_, 0, 143, 57);
                result->onTaken = [this] {
                    if (onLoomTaken) onLoomTaken();
                };
                addSlot(std::move(result));
            } else {
                addSlot(std::make_unique<ResultOnlySlot>(*store_, 3, 143, 57));
            }
            break;
        case RemoteMenuKind::Grindstone:  // GrindstoneMenu: the two things ground on the left, the one they make on the right
            containerSlots_ = 3;
            bindContainer(storage);
            if (local) {
                localGrindstone_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            addSlot(std::make_unique<Slot>(*store_, 0, 49, 19));
            addSlot(std::make_unique<Slot>(*store_, 1, 49, 40));
            if (local) {
                auto result = std::make_unique<HookResultSlot>(resultSlots_, 0, 129, 34);
                result->onTaken = [this] {
                    if (onGrindstoneTaken) onGrindstoneTaken();
                };
                addSlot(std::move(result));
            } else {
                addSlot(std::make_unique<ResultOnlySlot>(*store_, 2, 129, 34));
            }
            break;
        case RemoteMenuKind::Smithing:  // SmithingMenu: the template, the base and the addition in a row, what they make beside them
            containerSlots_ = 4;
            bindContainer(storage);
            if (local) {
                localSmithing_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            addSlot(std::make_unique<SmithingInputSlot>(*store_, 0, 8, 48, SmithingRole::Template));
            addSlot(std::make_unique<SmithingInputSlot>(*store_, 1, 26, 48, SmithingRole::Base));
            addSlot(std::make_unique<SmithingInputSlot>(*store_, 2, 44, 48, SmithingRole::Addition));
            if (local) {
                auto result = std::make_unique<HookResultSlot>(resultSlots_, 0, 98, 48);
                result->onTaken = [this] {
                    if (onSmithingTaken) onSmithingTaken();
                };
                addSlot(std::move(result));
            } else {
                addSlot(std::make_unique<ResultOnlySlot>(*store_, 3, 98, 48));
            }
            break;
        case RemoteMenuKind::Cartography:  // CartographyTableMenu: the map, what is added to it, and what it becomes
            containerSlots_ = 3;
            bindContainer(storage);
            if (local) {
                localCartography_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            addSlot(std::make_unique<CartographyInputSlot>(*store_, 0, 15, 15, true));
            addSlot(std::make_unique<CartographyInputSlot>(*store_, 1, 15, 52, false));
            if (local) {
                auto result = std::make_unique<HookResultSlot>(resultSlots_, 0, 145, 39);
                result->onTaken = [this] {
                    if (onCartographyTaken) onCartographyTaken();
                };
                addSlot(std::move(result));
            } else {
                addSlot(std::make_unique<ResultOnlySlot>(*store_, 2, 145, 39));
            }
            break;
        case RemoteMenuKind::Beacon:  // BeaconMenu: one payment slot under the picture, the rest of the window is the powers
            containerSlots_ = 1;
            bindContainer(storage);
            if (local) localBeacon_ = true;
            addSlot(std::make_unique<BeaconPaymentSlot>(*store_, 0, 136, 110, *this));
            break;
        case RemoteMenuKind::Lectern:  // LecternMenu: one slot, the book, which the window draws rather than shows as a slot
            containerSlots_ = 1;
            bindContainer(storage);
            if (local) localBook_ = true;
            // (the slot is placed outside the window: the book is drawn as the page, and nothing may be put in or taken out of the lectern
            // by clicking its slot; "Take Book" is the button that empties it)
            addSlot(std::make_unique<LecternBookSlot>(*store_, 0, -1000, -1000));
            break;
        case RemoteMenuKind::Crafter:  // CrafterMenu: the 3 x 3 grid, a switch on each slot, and the player's inventory below
            containerSlots_ = 9;
            bindContainer(storage);
            if (local) {
                localCrafter_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) addSlot(std::make_unique<Slot>(*store_, r * 3 + c, 26 + c * 18, 17 + r * 18));
            }
            break;
        case RemoteMenuKind::Book:  // BookViewScreen / BookEditScreen: a book in the hand, which the window itself shows (no slots at all)
            containerSlots_ = 0;
            localBook_ = true;
            break;
    }
    const int inventoryX = kind == RemoteMenuKind::Merchant ? 108 : kind == RemoteMenuKind::Beacon ? 36 : 8;
    if (kind == RemoteMenuKind::Beacon) inventoryTop = 137;
    if (kind == RemoteMenuKind::Lectern || kind == RemoteMenuKind::Book) return;  // (no player slots: the window is the book and its buttons)
    addStandardInventorySlots(*player_.inventory, inventoryX, inventoryTop);
}

void RemoteMenu::bindContainer(Container* storage) {
    if (storage != nullptr) {
        store_ = storage;
    } else {
        owned_ = SimpleContainer(containerSlots_);
        store_ = &owned_;
    }
}

void RemoteMenu::detachStorage() {
    if (store_ == nullptr || store_ == &owned_) return;
    Container* const old = store_;
    owned_ = SimpleContainer(old->size());
    for (int slot = 0; slot < old->size(); ++slot) owned_.item(slot) = old->item(slot);
    for (const std::unique_ptr<Slot>& slot : slots_) {
        if (slot->container == old) slot->container = &owned_;
    }
    store_ = &owned_;
}

// CraftingMenu.slotChangedCraftingGrid: the result is what the recipes make of the grid.
void RemoteMenu::updateCraftingResult() {
    if (updating_) return;
    updating_ = true;
    std::vector<ItemStack> grid;
    for (int i = 0; i < 9; ++i) grid.push_back(craftSlots_.item(i));
    ItemStack result;
    if (const auto recipes = currentRecipeManager()) {
        if (const auto match = recipes->find(CraftingInput::fromGrid(3, 3, grid))) result = match->result;
    }
    resultSlots_.item(0) = std::move(result);
    updating_ = false;
}

void RemoteMenu::slotsChanged() {
    if (localCrafting_) updateCraftingResult();
    if (updating_) return;  // (putting the result in must not ask for the result again)
    if ((localEnchanting_ || localAnvil_ || localStonecutter_ || localLoom_ || localGrindstone_ || localSmithing_ || localCartography_ || localCrafter_) && onSlotsChanged) {
        onSlotsChanged();
    }
}

// StonecutterMenu: the result slot shows the chosen recipe's result (the session works it out from the input and the recipe).
void RemoteMenu::setCutterResult(const ItemStack& result) {
    updating_ = true;
    slots_[1]->set(result);
    updating_ = false;
}

// LoomMenu: the banner the three slots make, named after its last layer (BannerItem's name). `variantName` is what the item is called
// once the pattern is on it; nothing draws the layers yet.
void RemoteMenu::setLoomResult(const ItemStack& result, const std::string& variantName) {
    updating_ = true;
    slots_[3]->set(result);
    if (!result.isEmpty()) slots_[3]->getItem().variantName = variantName;
    updating_ = false;
}

void RemoteMenu::setGrindstoneResult(const ItemStack& result, int experience) {
    updating_ = true;
    slots_[2]->set(result);
    grindstoneExperience_ = result.isEmpty() ? 0 : experience;
    updating_ = false;
}

void RemoteMenu::setSmithingResult(const ItemStack& result) {
    updating_ = true;
    slots_[3]->set(result);
    updating_ = false;
}

// CartographyTableMenu: what the two slots make sits in the result slot; the operation it is (for the window's hint) comes with it.
void RemoteMenu::setCartographyResult(const ItemStack& result) {
    updating_ = true;
    slots_[2]->set(result);
    updating_ = false;
}

// AnvilMenu.createResult's answer: the result slot, the levels it costs (the window's first ContainerData number) and how many of the
// second slot taking it spends. The result sits in a container of its own (see the constructor), so this does not ask for it again.
void RemoteMenu::setAnvilResult(const ItemStack& result, int cost, int materialsUsed) {
    updating_ = true;
    slots_[2]->set(result);
    data_[0] = cost;
    anvilMaterialsUsed_ = materialsUsed;
    updating_ = false;
}

// CraftingMenu.removed: what is left in the grid goes back to the player. The same for an enchanting table's two slots (the game's
// ItemCombinerMenu.removed does it for the anvil and the grindstone; a table has no block entity to keep them), and for an anvil's two
// inputs — but not for its result, which the game's ResultContainer throws away with the window.
void RemoteMenu::removed() {
    if (removed_) return;
    removed_ = true;
    ContainerMenu::removed();
    if (!localCrafting_ && !localEnchanting_ && !localAnvil_ && !localStonecutter_ && !localLoom_ && !localGrindstone_ && !localSmithing_ && !localCartography_ &&
        !localCrafter_) {
        return;
    }
    resultSlots_.clearContent();
    const auto clearOwned = [this] {
        owned_.onChanged = nullptr;
        clearContainer(owned_);
        owned_.onChanged = [this] { slotsChanged(); };
    };
    if (localCrafting_) {
        craftSlots_.onChanged = nullptr;  // (putting the grid back away must not work out recipes)
        clearContainer(craftSlots_);
        craftSlots_.onChanged = [this] { slotsChanged(); };
    }
    // (a crafter's grid is the block's and stays in it, as a furnace's slots do)
    if (localEnchanting_ || localStonecutter_ || localLoom_ || localGrindstone_ || localSmithing_ || localCartography_) clearOwned();
    if (localAnvil_) {
        clearOwned();
        anvilMaterialsUsed_ = 0;
        data_[0] = 0;
    }
    grindstoneExperience_ = 0;
    cutterSelected = -1;
    loomSelected = -1;
    cutterResults.clear();
    loomChoices.clear();
    cartographyOperation.clear();
    crafterPreview = ItemStack();
}

int RemoteMenu::imageHeight() const {
    switch (kind_) {
        case RemoteMenuKind::Chest: return 114 + rows_ * 18;
        case RemoteMenuKind::Shulker: return 167;
        case RemoteMenuKind::Hopper: return 133;
        case RemoteMenuKind::Beacon: return 219;
        case RemoteMenuKind::Lectern:
        case RemoteMenuKind::Book: return 192;  // (the book picture: LecternScreen draws no window round it)
        default: return 166;
    }
}

int RemoteMenu::setFromServer(int menuSlot, ItemStack stack) {
    if (menuSlot < 0 || menuSlot >= slotCount()) return -1;
    Slot& s = *slots_[static_cast<std::size_t>(menuSlot)];
    const bool players = menuSlot >= containerSlots_;
    s.set(std::move(stack));
    return players ? s.slot : -1;
}

// AbstractContainerMenu.quickMoveStack in its plain form: from the container into the inventory (the end first), from the inventory into the container (a furnace takes the input
// and the fuel, a crafting table its grid, never the result). The server does the same and says what it really came to.
// CraftingMenu.quickMoveStack and AbstractFurnaceMenu.quickMoveStack, for the menus this game runs itself.
ItemStack RemoteMenu::quickMoveLocal(int index) {
    ItemStack original;
    Slot& slot = *slots_[static_cast<std::size_t>(index)];
    if (!slot.hasItem()) return original;
    ItemStack& stack = slot.getItem();
    original = stack;
    if (localCrafting_) {
        if (index == 0) {
            if (!moveItemStackTo(stack, 10, 46, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index >= 10 && index < 46) {
            if (!moveItemStackTo(stack, 1, 10, false)) {
                if (index < 37) {
                    if (!moveItemStackTo(stack, 37, 46, false)) return ItemStack();
                } else if (!moveItemStackTo(stack, 10, 37, false)) {
                    return ItemStack();
                }
            }
        } else if (!moveItemStackTo(stack, 10, 46, false)) {
            return ItemStack();
        }
    } else if (localEnchanting_) {
        // EnchantmentMenu.quickMoveStack: out of the table into the inventory; into the table, lapis to its own slot and anything
        // else to the item slot.
        if (index < 2) {
            if (!moveItemStackTo(stack, 2, 41, true)) return ItemStack();
        } else if (stack.type().name == "lapis_lazuli") {
            if (!moveItemStackTo(stack, 1, 2, false)) return ItemStack();
        } else if (!moveItemStackTo(stack, 0, 1, false)) {
            return ItemStack();
        }
    } else if (localAnvil_) {
        // ItemCombinerMenu.quickMoveStack: the result into the inventory, the inventory into the two slots (the first it fits), and an
        // input back into the inventory.
        if (index == 2) {
            if (!moveItemStackTo(stack, 3, 39, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index >= 3 && index < 39) {
            if (!moveItemStackTo(stack, 0, 2, false)) return ItemStack();
        } else if (!moveItemStackTo(stack, 3, 39, false)) {
            return ItemStack();
        }
    } else if (localStonecutter_) {
        // StonecutterMenu.quickMoveStack: the result into the inventory; what a stonecutting recipe takes into the input; the inventory's main
        // part and its hotbar to each other. Anything else stays where it is.
        if (index == 1) {
            if (!moveItemStackTo(stack, 2, 38, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index == 0) {
            if (!moveItemStackTo(stack, 2, 38, false)) return ItemStack();
        } else if (stonecutterAccepts(stack)) {
            if (!moveItemStackTo(stack, 0, 1, false)) return ItemStack();
        } else if (index >= 2 && index < 29) {
            if (!moveItemStackTo(stack, 29, 38, false)) return ItemStack();
        } else if (index >= 29 && index < 38 && !moveItemStackTo(stack, 2, 29, false)) {
            return ItemStack();
        }
    } else if (localLoom_) {
        // LoomMenu.quickMoveStack: the result into the inventory, and the inventory into the banner, dye or pattern slot by what the stack is.
        if (index == 3) {
            if (!moveItemStackTo(stack, 4, 40, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index < 3) {
            if (!moveItemStackTo(stack, 4, 40, false)) return ItemStack();
        } else if (isBannerItem && isBannerItem(stack)) {
            if (!moveItemStackTo(stack, 0, 1, false)) return ItemStack();
        } else if (isLoomDyeItem && isLoomDyeItem(stack)) {
            if (!moveItemStackTo(stack, 1, 2, false)) return ItemStack();
        } else if (isPatternItem && isPatternItem(stack)) {
            if (!moveItemStackTo(stack, 2, 3, false)) return ItemStack();
        } else if (index < 31) {
            if (!moveItemStackTo(stack, 31, 40, false)) return ItemStack();
        } else if (!moveItemStackTo(stack, 4, 31, false)) {
            return ItemStack();
        }
    } else if (localGrindstone_) {
        // ItemCombinerMenu.quickMoveStack (as the anvil's): the result out, the inventory into the two inputs, an input back out.
        if (index == 2) {
            if (!moveItemStackTo(stack, 3, 39, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index < 2) {
            if (!moveItemStackTo(stack, 3, 39, false)) return ItemStack();
        } else if (slots_[0]->hasItem() && slots_[1]->hasItem()) {
            // (both inputs full: nothing more goes into them, so the inventory's own rules apply, as in the game's branch)
            if (index >= 3 && index < 30) {
                if (!moveItemStackTo(stack, 30, 39, false)) return ItemStack();
            } else if (index >= 30 && index < 39 && !moveItemStackTo(stack, 3, 30, false)) {
                return ItemStack();
            }
        } else if (!moveItemStackTo(stack, 0, 2, false)) {
            return ItemStack();
        }
    } else if (localSmithing_) {
        // SmithingMenu.quickMoveStack: the result out, the inventory into the three inputs (the first that takes it), an input back out.
        if (index == 3) {
            if (!moveItemStackTo(stack, 4, 40, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index < 3) {
            if (!moveItemStackTo(stack, 4, 40, false)) return ItemStack();
        } else if (!moveItemStackTo(stack, 0, 3, false)) {
            return ItemStack();
        }
    } else if (localBeacon_) {
        // BeaconMenu.quickMoveStack: the payment goes out of its slot from the end of the inventory; one item goes into an empty payment slot;
        // the inventory's main part and its hotbar go to each other, and anything else is moved within the inventory.
        if (index == 0) {
            if (!moveItemStackTo(stack, 1, 37, true)) return ItemStack();
        } else if (!slots_[0]->hasItem() && isBeaconPayment && isBeaconPayment(stack) && stack.count == 1) {
            if (!moveItemStackTo(stack, 0, 1, false)) return ItemStack();
        } else if (index >= 1 && index < 28) {
            if (!moveItemStackTo(stack, 28, 37, false)) return ItemStack();
        } else if (index >= 28 && index < 37) {
            if (!moveItemStackTo(stack, 1, 28, false)) return ItemStack();
        } else if (!moveItemStackTo(stack, 1, 37, false)) {
            return ItemStack();
        }
    } else if (localCartography_) {
        // CartographyTableMenu.quickMoveStack: the result into the inventory, the map and what goes with it out of it, and everything else
        // into the first two slots (the map goes to the first).
        if (index == 2) {
            if (!moveItemStackTo(stack, 3, 39, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index < 2) {
            if (!moveItemStackTo(stack, 3, 39, false)) return ItemStack();
        } else if (stack.type().name == "filled_map") {
            if (!moveItemStackTo(stack, 0, 1, false)) return ItemStack();
        } else if (stack.type().name == "paper" || stack.type().name == "map" || stack.type().name == "glass_pane") {
            if (!moveItemStackTo(stack, 1, 2, false)) return ItemStack();
        } else if (index >= 3 && index < 30) {  // (anything else moves within the inventory, the main part to the hotbar and back)
            if (!moveItemStackTo(stack, 30, 39, false)) return ItemStack();
        } else if (index >= 30 && index < 39 && !moveItemStackTo(stack, 3, 30, false)) {
            return ItemStack();
        }
    } else if (localCrafter_) {
        // CrafterMenu.quickMoveStack: a slot of the grid out into the inventory, and the inventory into the grid (the first slot that takes
        // what it holds).
        if (index < 9) {
            if (!moveItemStackTo(stack, 9, 45, true)) return ItemStack();
        } else if (!moveItemStackTo(stack, 0, 9, false)) {
            return ItemStack();
        }
    } else if (kind_ == RemoteMenuKind::BrewingStand) {
        // BrewingStandMenu.quickMoveStack: from a slot of the stand into the inventory, and from the inventory into the powder
        // slot, the ingredient slot or a bottle slot, whichever takes it first.
        if (index < 5) {
            if (!moveItemStackTo(stack, 5, 41, true)) return ItemStack();
        } else if (isBrewIngredient && isBrewIngredient(stack)) {
            if (!moveItemStackTo(stack, 3, 4, false)) return ItemStack();
        } else if (stack.type().name == "blaze_powder") {
            if (!moveItemStackTo(stack, 4, 5, false)) return ItemStack();
        } else if (isPotionBottle(stack.item)) {
            if (!moveItemStackTo(stack, 0, 3, false)) return ItemStack();
        } else if (index < 32) {
            if (!moveItemStackTo(stack, 32, 41, false)) return ItemStack();
        } else if (!moveItemStackTo(stack, 5, 32, false)) {
            return ItemStack();
        }
    } else {  // a furnace
        if (index == 2) {
            if (!moveItemStackTo(stack, 3, 39, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index > 2) {
            if (canSmelt && canSmelt(stack)) {
                if (!moveItemStackTo(stack, 0, 1, false)) return ItemStack();
            } else if (isFuel && isFuel(stack)) {
                if (!moveItemStackTo(stack, 1, 2, false)) return ItemStack();
            } else if (index < 30) {
                if (!moveItemStackTo(stack, 30, 39, false)) return ItemStack();
            } else if (!moveItemStackTo(stack, 3, 30, false)) {
                return ItemStack();
            }
        } else if (!moveItemStackTo(stack, 3, 39, false)) {
            return ItemStack();
        }
    }
    if (stack.isEmpty()) slot.setByPlayer(ItemStack());
    else slot.setChanged();
    if (stack.count == original.count) return ItemStack();
    // `stack` is the slot's own storage, and taking from the result slot works the next result out into that same stack (InventoryMenu.quickMoveStack copies it first for the
    // same reason): what the player is handed - and what goes on the ground when it will not fit - is the result that was there, not the one that replaced it.
    const ItemStack leftover = stack;
    slot.onTake(player_, leftover);
    if (index == 0 && localCrafting_) player_.drop(leftover);
    return original;
}

ItemStack RemoteMenu::quickMoveMerchant(int index) {
    // MerchantMenu.quickMoveStack: the result into the inventory (the hotbar last), the inventory's own slots between the two rows, and the two
    // cost slots back into the inventory (the hotbar last, as any other slot out of it).
    ItemStack original;
    if (index < 0 || index >= slotCount()) return original;
    Slot& slot = *slots_[static_cast<std::size_t>(index)];
    if (!slot.hasItem()) return original;
    ItemStack& stack = slot.getItem();
    original = stack;
    if (index == 2) {
        if (!moveItemStackTo(stack, 3, 39, true)) return ItemStack();
        slot.onQuickCraft(stack, original);
    } else if (index == 0 || index == 1) {
        if (!moveItemStackTo(stack, 3, 39, false)) return ItemStack();
    } else if (index >= 3 && index < 30) {
        if (!moveItemStackTo(stack, 30, 39, false)) return ItemStack();
    } else if (index >= 30 && index < 39 && !moveItemStackTo(stack, 3, 30, false)) {
        return ItemStack();
    }
    if (stack.isEmpty()) slot.set(ItemStack());
    else slot.setChanged();
    if (stack.count == original.count) return ItemStack();
    const ItemStack leftover = stack;
    slot.onTake(player_, leftover);
    return original;
}

ItemStack RemoteMenu::quickMoveStack(int index) {
    ItemStack original;
    if (index < 0 || index >= slotCount()) return original;
    const bool furnaceKind = kind_ == RemoteMenuKind::Furnace || kind_ == RemoteMenuKind::BlastFurnace || kind_ == RemoteMenuKind::Smoker;
    const bool brewingKind = kind_ == RemoteMenuKind::BrewingStand;
    if (localMerchant_) return quickMoveMerchant(index);
    if (localCrafting_ || localEnchanting_ || localAnvil_ || localStonecutter_ || localLoom_ || localGrindstone_ || localSmithing_ || localBeacon_ || localCartography_ ||
        localCrafter_ || (furnaceKind && (isFuel || canSmelt)) || (brewingKind && isBrewIngredient)) {
        return quickMoveLocal(index);
    }
    Slot& slot = *slots_[static_cast<std::size_t>(index)];
    if (!slot.hasItem()) return original;
    ItemStack& stack = slot.getItem();
    original = stack;
    if (index < containerSlots_) {
        if (!moveItemStackTo(stack, containerSlots_, slotCount(), true)) return ItemStack();
    } else {
        int from = 0, to = containerSlots_;
        if (kind_ == RemoteMenuKind::Furnace || kind_ == RemoteMenuKind::BlastFurnace || kind_ == RemoteMenuKind::Smoker) to = 2;
        if (kind_ == RemoteMenuKind::Crafting) from = 1;
        if (!moveItemStackTo(stack, from, to, false)) return ItemStack();
    }
    if (stack.isEmpty()) slot.set(ItemStack());
    else slot.setChanged();
    return original;
}

}  // namespace falcon
