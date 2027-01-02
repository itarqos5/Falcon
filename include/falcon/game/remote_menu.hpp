#pragma once

#include "falcon/net/protocol_data.hpp"
#include "falcon/world/menu.hpp"

#include <string>

namespace falcon {

// The containers of a server that Falcon can show: a chest, a barrel, an ender chest or a shulker box (rows of nine), a dispenser or dropper (3 x 3), a hopper, a furnace, a blast
// furnace, a smoker, a brewing stand, a crafting table, an anvil, an enchanting table and a villager's trades; and the work stations of a world played here: the
// stonecutter, the loom, the grindstone, the smithing table, the cartography table and the beacon; and the books: the lectern's page and a book read or
// written in the hand. Each is drawn from the game's own picture, with slots where the game puts them.
enum class RemoteMenuKind {
    Chest,
    Shulker,
    Dispenser,
    Hopper,
    Furnace,
    BlastFurnace,
    Smoker,
    BrewingStand,
    Crafting,
    Anvil,
    Enchanting,
    Merchant,
    Stonecutter,
    Loom,
    Grindstone,
    Smithing,
    Cartography,
    Beacon,
    Lectern,
    Crafter,
    Book,
};

// The kind (and for a chest the number of rows) of a menu type of the game's registry ("generic_9x3", "furnace", ...); false for a type that is not shown.
[[nodiscard]] bool remoteMenuKindOf(const std::string& typeName, RemoteMenuKind& kind, int& rows);

// (The same windows are used for the blocks of a world played here: then `storage` is the block's own container, and a crafting table or a furnace works things out itself, see below.)
//
// A menu whose contents are the server's: the slots of the container then the player's own 27 and the hotbar, numbered as the server numbers them. A click is played out here at
// once by the menu's own rules (which are the game's) and told to the server (the onClicked hook); what the server says about a slot overwrites it. A result slot (a furnace's, a
// crafting table's) takes nothing put in.
class RemoteMenu final : public ContainerMenu {
public:
    // `storage` (not null): the slots of the container are those of this container (a chest of the world, a double chest as one), not a copy that a server fills.
    // `local`: no server: a crafting table works out its result itself and gives the grid back when closed.
    RemoteMenu(MenuPlayer player, RemoteMenuKind kind, int rows, int containerId, Container* storage = nullptr, bool local = false);

    [[nodiscard]] int containerId() const { return containerId_; }
    [[nodiscard]] RemoteMenuKind kind() const { return kind_; }
    [[nodiscard]] int rows() const { return rows_; }
    [[nodiscard]] int containerSlots() const { return containerSlots_; }
    [[nodiscard]] int imageHeight() const;
    [[nodiscard]] int imageWidth() const {
        return kind_ == RemoteMenuKind::Merchant ? 276
               : kind_ == RemoteMenuKind::Beacon ? 230
               : (kind_ == RemoteMenuKind::Lectern || kind_ == RemoteMenuKind::Book) ? 192  // (the book picture the game draws the page on)
                                                 : 176;
    }

    // A crafting table this game works out itself (a world played here): its own 3 x 3 grid, which the recipe book's page fills. A server's crafting table has no such grid
    // here (the server holds it), so it has no page either.
    [[nodiscard]] bool localCrafting() const { return localCrafting_; }
    [[nodiscard]] SimpleContainer& craftSlots() { return craftSlots_; }

    // The server says what a slot holds (the menu's own numbering). When it is one of the player's slots, the number of that slot in the Inventory is returned (so that what the
    // game keeps about the inventory can follow); otherwise -1.
    int setFromServer(int menuSlot, ItemStack stack);
    // The numbers a menu shows (ContainerData): a furnace's burn time left, its total, cooking progress and its total; a brewing stand's
    // brew time left and how much fuel there is; an anvil's cost; an enchanting table's three costs, the seed and the clue of each of the
    // three (which enchantment, which level).
    void setData(int index, int value) {
        if (index >= 0 && index < kDataSize) data_[index] = value;
    }
    [[nodiscard]] int data(int index) const { return index >= 0 && index < kDataSize ? data_[index] : 0; }
    static constexpr int kDataSize = 12;

    // What the window of a menu can ask of the game around it: the player's experience level, the name typed into an anvil, a button pressed in an enchanting table.
    std::function<int()> experienceLevel;
    std::function<void(const std::string&)> onRename;
    std::function<void(int)> onButton;
    std::function<void(int)> onSelectTrade;  // an offer of a villager is chosen
    // A container of this menu changed (EnchantmentMenu.slotsChanged: the offers of a table are worked out again for what is in the
    // item slot; ItemCombinerMenu.slotsChanged: so is an anvil's result). The game's own menus use it; a server's says nothing until the
    // server does.
    std::function<void()> onSlotsChanged;

    // A villager's window (RemoteMenuKind::Merchant): the offers it makes and how far it is in its levels.
    std::vector<net::TradeOffer> offers;
    int traderLevel = 0, traderXp = 0;
    bool showProgress = false;
    // A villager of this world (MerchantMenu): an offer is chosen by a click in the list, which fills the two cost slots with what it costs
    // (updateSellingItem); the result can be taken when the player can pay for it (canTakeTrade), and taking it trades (onTradeTaken).
    std::function<bool()> canTakeTrade;
    std::function<void()> onTradeTaken;
    [[nodiscard]] bool localMerchant() const { return localMerchant_; }

    // A furnace that the game runs here: what its fuel slot and shift-click accept (AbstractFurnaceMenu.isFuel / canSmelt), and what happens when something is taken out of the output (the
    // player is paid the experience of what was made). Unset (a server's furnace): anything goes into the input and the fuel slots.
    std::function<bool(const ItemStack&)> isFuel;
    std::function<bool(const ItemStack&)> canSmelt;
    std::function<void()> onOutputTaken;

    // A brewing stand that the game runs here: what its ingredient slot takes (BrewingStandBlockEntity.canPlaceItem: an item some
    // brewing recipe uses). Unset (a server's): anything goes in.
    std::function<bool(const ItemStack&)> isBrewIngredient;

    // An anvil that the game runs here (AnvilMenu): the session works the result out and puts it in (setAnvilResult), and is told when
    // it is taken (onAnvilTaken: the levels, the materials the result spends and the anvil's own wear). `onSlotsChanged` is how the
    // menu says that one of its two input slots changed, so that the result is worked out again.
    [[nodiscard]] bool localAnvil() const { return localAnvil_; }
    void setAnvilResult(const ItemStack& result, int cost, int materialsUsed);
    std::function<void()> onAnvilTaken;
    // A potion taken out of a brewing stand's bottle slot (BrewingStandMenu.PotionSlot.onTake: BREWED_POTION), with its potion's name.
    std::function<void(const std::string& potion)> onBottleTaken;
    // How many of the second slot the result in it spends (AnvilMenu's repairItemCountCost), for AnvilMenu.onTake.
    [[nodiscard]] int anvilMaterialsUsed() const { return anvilMaterialsUsed_; }

    // ---- the work stations of a world played here (game_session_stations.cpp): the stonecutter, the loom, the grindstone, the smithing table and the beacon ----
    //
    // Each of them is a window the game itself does the work of, so the session works its result out and puts it in (setCutterResult, ...), and is
    // told when it is taken (onCutterTaken, ...): the levels, the items spent and anything the player is paid.
    [[nodiscard]] bool localStonecutter() const { return localStonecutter_; }
    // What the stonecutter's list shows, in the game's order (what each recipe makes), and which one is chosen (the result slot shows it).
    std::vector<ItemStack> cutterResults;
    int cutterSelected = -1;
    std::function<void(int)> onRecipeSelected;  // a click in the stonecutter's list (StonecutterMenu's setSelectedRecipeIndex)
    std::function<void()> onCutterTaken;        // the result was taken (the recipe's input is spent)
    void setCutterResult(const ItemStack& result);

    [[nodiscard]] bool localLoom() const { return localLoom_; }
    // The patterns the window offers, with what draws each (textures/entity/banner/<asset>.png) and what names it, and which is chosen.
    struct PatternChoice {
        std::string id;        // "minecraft:bricks"
        std::string assetId;   // "bricks"
        std::string nameKey;   // "block.minecraft.banner.bricks"
        bool unlocked = true;  // (the list holds the patterns the player may pick; a data pack's pattern the game does not give away is not here)
    };
    std::vector<PatternChoice> loomChoices;
    int loomSelected = -1;
    std::function<void(int)> onPatternSelected;  // a click in the loom's list (LoomMenu's selectedBannerPatternIndex)
    std::function<void()> onLoomTaken;           // the result was taken (a banner, a dye and, if it needs one, a pattern item are spent)
    void setLoomResult(const ItemStack& result, const std::string& variantName);
    // The loom's three slot rules (BannerItem, #minecraft:loom_dyes, and a pattern item), set by the session: unset (a server's loom) takes anything.
    std::function<bool(const ItemStack&)> isBannerItem;
    std::function<bool(const ItemStack&)> isLoomDyeItem;
    std::function<bool(const ItemStack&)> isPatternItem;

    [[nodiscard]] bool localGrindstone() const { return localGrindstone_; }
    std::function<void()> onGrindstoneTaken;   // the result was taken: the two inputs go, the experience is paid
    void setGrindstoneResult(const ItemStack& result, int experience);
    [[nodiscard]] int grindstoneExperience() const { return grindstoneExperience_; }

    [[nodiscard]] bool localSmithing() const { return localSmithing_; }
    std::function<void()> onSmithingTaken;     // the result was taken: one of each of the three inputs goes
    void setSmithingResult(const ItemStack& result);

    // A beacon of this world (BeaconMenu): the payment slot is the block's, and the numbers the window shows are the game's: 0 the pyramid level,
    // 1 the chosen primary power and 2 the secondary one (0 for none; otherwise the power's number in the list of the session, plus one).
    [[nodiscard]] bool localBeacon() const { return localBeacon_; }
    std::function<void(int)> onBeaconPower;  // a click on one of the six power buttons (its number in beaconPowers())
    std::function<void()> onBeaconConfirm;   // the confirm button: the payment is spent and the powers applied
    // What the beacon's payment slot takes (#minecraft:beacon_payment_items), set by the session: unset takes anything.
    std::function<bool(const ItemStack&)> isBeaconPayment;
    void setBeaconData(int level, int primary, int secondary) {
        data_[0] = level;
        data_[1] = primary;
        data_[2] = secondary;
    }

    // ---- the cartography table (CartographyTableMenu): the map, what is put with it, and what it becomes ----
    [[nodiscard]] bool localCartography() const { return localCartography_; }
    std::function<void()> onCartographyTaken;  // the result was taken: one of the map and of what was put with it is spent
    void setCartographyResult(const ItemStack& result);
    // What putting the second slot with the first would do (CartographyTableScreen's hint over the second slot): "clone", "zoom" or
    // "lock"; "" when the two slots make nothing.
    std::string cartographyOperation;

    // ---- a book's window (LecternScreen and BookViewScreen): the page, and the arrows that turn it ----
    // A book lying on a lectern and one opened from the hand are drawn the same way; the kind of the window decides which slots it has and
    // which buttons are under it (the lectern's "Take Book" and "Done", the book's "Done" and, for a writable one, "Sign").
    [[nodiscard]] bool localBook() const { return localBook_; }
    int bookPage = 0, bookPages = 0;   // the page shown (0-based) and how many the book has
    StyledText bookText;               // the page's own text, with the colours and styles it was written in
    std::string bookTitle, bookAuthor; // the book's title and who wrote it ("" for a book nobody has signed)
    bool bookEditable = false;         // a writable book: its page can be typed and the book signed
    std::function<void(int)> onBookPageTurned;               // -1 back, +1 forward (the arrows, or the wheel)
    std::function<void(const std::string&)> onBookPageTyped;  // the page as it now reads (the edit box of a writable book)
    std::function<void(const std::string&)> onBookSigned;     // the title that was typed, then Sign: the book becomes a written one
    std::function<void()> onBookDone;                         // Done: the window shuts (a book in the hand is put away)
    std::function<void()> onTakeBook;                         // Take Book: the lectern's book goes into the player's inventory
    void setBookPage(int page, int pages, StyledText text, std::string title, std::string author) {
        bookPage = page;
        bookPages = pages;
        bookText = std::move(text);
        bookTitle = std::move(title);
        bookAuthor = std::move(author);
    }

    // ---- the crafter (CrafterMenu): a 3 x 3 grid, the switch on each slot, and what a pulse would make ----
    [[nodiscard]] bool localCrafter() const { return localCrafter_; }
    std::function<void(int)> onCrafterToggle;  // an empty slot of the grid was clicked: its switch flips (CrafterScreen.slotClicked)
    // What the grid makes right now (the preview over the arrow) and whether the block is being pulsed (the arrow's colour). The session
    // works it out; the window draws it.
    ItemStack crafterPreview;
    bool crafterTriggered = false;
    [[nodiscard]] bool crafterSlotDisabled(int slot) const { return slot >= 0 && slot < 9 && (crafterDisabled_ & (1u << slot)) != 0; }
    void setCrafterSlotDisabled(int slot, bool disabled) {
        if (slot < 0 || slot >= 9) return;
        crafterDisabled_ = disabled ? static_cast<std::uint16_t>(crafterDisabled_ | (1u << slot)) : static_cast<std::uint16_t>(crafterDisabled_ & ~(1u << slot));
    }
    [[nodiscard]] std::uint16_t crafterDisabled() const { return crafterDisabled_; }
    void setCrafterDisabled(std::uint16_t mask) { crafterDisabled_ = static_cast<std::uint16_t>(mask & 0x1FF); }

    ItemStack quickMoveStack(int index) override;
    void slotsChanged() override;
    void removed() override;

    // The container the container slots show (null for a menu with none); points inside the menu until detachStorage().
    [[nodiscard]] const Container* boundStorage() const { return store_; }
    // A container the menu shows is about to be destroyed: copy what it holds into the menu's own container and point every
    // slot that showed it there. The menu stays safe to draw until its screen is gone.
    void detachStorage();

private:
    RemoteMenuKind kind_;
    int rows_;
    int containerId_;
    int containerSlots_ = 0;
    void bindContainer(Container* storage);
    ItemStack quickMoveLocal(int index);
    ItemStack quickMoveMerchant(int index);
    void updateCraftingResult();

    Container* store_ = nullptr;  // the container the first containerSlots_ slots show
    SimpleContainer owned_;       // what a server's menu fills (store_ points here unless there is a storage)
    SimpleContainer craftSlots_{9};
    ResultContainer resultSlots_;
    bool localCrafting_ = false;
    bool localEnchanting_ = false;  // an enchanting table of this world: its two slots go back to the player when it is closed
    bool localAnvil_ = false;       // an anvil of this world: its two inputs go back to the player when it is closed, its result does not
    bool localMerchant_ = false;    // a villager of this world: its two cost slots are the offer's, and cannot be touched
    bool localStonecutter_ = false;  // a stonecutter of this world: one input slot, and a result the session works out from the chosen recipe
    bool localLoom_ = false;         // a loom of this world: a banner, a dye, a pattern item and the banner they make
    bool localGrindstone_ = false;   // a grindstone of this world: two inputs and the worn, unenchanted item they make
    bool localSmithing_ = false;     // a smithing table of this world: a template, a base, an addition and what they make
    bool localBeacon_ = false;       // a beacon of this world: its payment slot is the block's, its powers are chosen here
    bool localCartography_ = false;  // a cartography table of this world: a map, what is put with it, and what it becomes
    bool localBook_ = false;         // a book of this world's: the lectern's, or the one the player opened from their hand
    bool localCrafter_ = false;      // a crafter of this world: its grid is the block's, and each slot has a switch
    std::uint16_t crafterDisabled_ = 0;  // the crafter's switch per slot (bit i: slot i takes no part)
    int anvilMaterialsUsed_ = 0;    // what the result in the anvil's result slot spends of the second slot
    int grindstoneExperience_ = 0;  // what taking the grindstone's result pays
    bool updating_ = false;
    bool removed_ = false;          // removed() runs once (a window forced shut may be closed again by its screen)
    int data_[kDataSize] = {};
};

}  // namespace falcon
