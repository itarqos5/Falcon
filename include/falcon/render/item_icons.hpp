#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon {

// One drawable part of an item's picture: a model file and the colours of its tint indices.
struct IconPart {
    std::string model;                 // "item/diamond_pickaxe", "block/stone"
    std::vector<std::uint32_t> tints;  // tint index -> 0xRRGGBB (an index past the end is not tinted)
    std::vector<std::uint8_t> fromStack;  // per tint index: 1 when that tint takes the colour of the stack itself (dye, potion) if the stack has one; `tints` then holds the item's own
    // The tints with the colour of the stack (its dyed_color, or the colour of its potion) where a tint takes it.
    [[nodiscard]] std::vector<std::uint32_t> tintsFor(int stackColor) const {
        std::vector<std::uint32_t> out = tints;
        if (stackColor >= 0) {
            for (std::size_t i = 0; i < out.size() && i < fromStack.size(); ++i) {
                if (fromStack[i] != 0) out[i] = static_cast<std::uint32_t>(stackColor) & 0xFFFFFFu;
            }
        }
        return out;
    }
    // A model the game draws with code instead of geometry ("banner", "chest", "shield", "head", ...): `model` is then its
    // base model, and the picture is a stand-in.
    std::string special;
    std::string specialDetail;         // the banner's colour, the head's kind
    std::string specialTexture;        // a chest's texture ("normal", "ender" ...)
    // Composite item models (a bed's head and foot) place each piece with this translation, in block units.
    std::array<float, 3> translation{0.0f, 0.0f, 0.0f};
};

struct ResolvedItemModel {
    std::vector<IconPart> parts;  // drawn in order (a composite has several)
    bool empty = false;           // the "empty" model, or one that shows nothing
    bool missing = false;         // there is no definition for the item at all
};

// The item properties an item model can dispatch on beyond the things a stack carries by its own components: a compass's
// needle (its model asks "minecraft:compass" how far round it points, and whether the stack is bound to a lodestone), and the
// use state of the player holding it (the game's client/renderer/item/properties: "minecraft:using_item", "use_duration",
// "crossbow/pull", "charge_type", "broken"). A model that asks a question Falcon cannot answer takes its off branch, as the
// game's does for a stack with no owner.
struct ItemModelProperties {
    bool hasCompass = false;   // the item is a compass, so its compass model and property are known
    bool lodestone = false;    // the stack carries a lodestone_tracker: the model's on_true branch
    float compassAngle = 0.0f; // 0..1 round the needle (ItemProperties.COMPASS)
    // IsUsingItem.get: the owner is using a stack and it is this one (owner.isUsingItem() && owner.getUseItem() == itemStack).
    bool usingItem = false;
    // UseDuration.get: the ticks the use has run (Item.getUseDuration less getUseItemRemainingTicks) and, for a model that
    // asks for "remaining": true, the ticks it has left. Both 0 when this stack is not the one being used, which is what the
    // game reports without an owner: a bow at rest.
    float useDuration = 0.0f;
    float useRemaining = 0.0f;
    // CrossbowPull.get: how far the wind-up has come, 0..1 (0 for a crossbow that is already loaded, whose use has ended).
    float crossbowPull = 0.0f;
    // Charge.get: the crossbow holds something, and it is an arrow ("arrow"; Falcon's crossbow loads nothing else — a
    // rocket-fired crossbow from a server would be "rocket", which its charged_projectiles is not read for).
    bool charged = false;
    // The stack's custom_model_data (CustomModelDataProperty.get): the select of a model reads the string at its index, the range the float.
    CustomModelValues customModel;
    // FishingRodCast.get: the owner has a bobber out and this stack is the rod in the hand that holds it (the holding hand is the
    // one with the rod in it, the main hand first: FishingHookRenderer.getHoldingArm). The rod's cast model is drawn then.
    bool fishingCast = false;
    bool broken = false;   // Broken.get: ItemStack.nextDamageWillBreak — an elytra one point of wear from tearing
    bool damaged = false;  // Damaged.get: ItemStack.isDamaged
    // ArmorTrim.getTrim: the material of the stack's trim ("quartz", the namespace dropped), "" for a stack with no trim. The armour's
    // trim_material select picks the model with that trim on it.
    std::string trimMaterial;
    // Time.calculate of a clock: the needle's turn (0..1) after the game's wobbler, and the dimension, which picks the overworld's
    // daytime source over the random one the other dimensions take (ContextDimension).
    bool hasClock = false;
    float clockAngle = 0.0f;
    int dimension = 0;  // 0 the Overworld, 1 the Nether, 2 the End
    // What these add to a picture's cache key: two states of one item are two pictures (a bow drawn and a bow at rest) only
    // when the numbers that pick the model differ.
    [[nodiscard]] std::string keySuffix() const;
};

// What the player is doing with an item, as the use-state item properties above ask it: the stack being used
// (LivingEntity.useItem) and how far the use has run. The game hands the local player to the item model resolver for every
// icon its GUI draws (GuiGraphicsExtractor.item(ItemStack, int, int) resolves with this.minecraft.player as the owner), so
// one of these covers the hotbar, the container screens and the creative tabs alike. The frame an item is in, and another
// player's hand, have an owner of their own and never this one.
struct ItemUseState {
    ItemStack used;          // the stack being used; empty for nothing
    float elapsed = 0.0f;    // ticks the use has run
    float remaining = 0.0f;  // ticks the use has left
    float pull = 0.0f;       // a crossbow's wind-up, 0..1
    // Whether the stack is the one being used. The game compares the stack itself (the same object), which a value
    // comparison cannot tell from the other copy of an item in the inventory; both copies then show the state.
    [[nodiscard]] bool appliesTo(const ItemStack& stack) const { return !used.isEmpty() && isSameItemSameComponents(used, stack); }
};

// What an items/<name>.json definition shows in a menu: the "model" itself; for a condition its on or off branch (by what the
// properties say of the stack and its owner), for a select on the display context its "gui" case, for any other select its
// fallback (else the first case, or the case of a loaded crossbow); a range_dispatch its entry for the property's value (a
// compass's needle, a bow's draw, a crossbow's wind-up); a composite is all its models. `colors` (may be null) gives the grass
// colour of "grass" tints. `properties` carries a compass's needle angle and whether it tracks a lodestone, and the use state of
// the player holding the stack; without them a compass shows its default (north) picture and a bow its rest model.
// `context` is the display context being rendered for: "gui" for the menu/hotbar icon, "firstperson_righthand" /
// "firstperson_lefthand" for the held item (a spear, for instance, has a flat icon but a 3D in-hand model).
[[nodiscard]] ResolvedItemModel resolveItemModel(const nlohmann::json& definition, const BlockModels* colors, const std::string& context = "gui",
                                                 const ItemModelProperties& properties = {});

// ItemProperties.COMPASS: the needle's 0..1 position for a player at (px, pz) looking `yawDegrees` towards (tx, tz). The game's
// CompassAngleState.getRotationTowardsCompassTarget: the angle to the target less the way the player faces (the wobble is skipped).
[[nodiscard]] float compassAngleFor(double px, double pz, double tx, double tz, float yawDegrees);

// The item the inventory figure holds: the same 3D mesh the hand draws (a generated item pushed out one pixel, a block as its
// cube), with the third-person display transform that places it in the fist.
struct HeldItemInHand {
    struct Piece {
        std::vector<ModelQuad> quads;
        Image picture;
        std::array<float, 3> translation{0.0f, 0.0f, 0.0f};
    };
    std::vector<Piece> pieces;
    DisplayTransform transform;
    [[nodiscard]] bool empty() const {
        for (const Piece& piece : pieces) {
            if (!piece.quads.empty() && !piece.picture.empty()) return false;
        }
        return true;
    }
};

// The pictures of items that menus and the hotbar show. Flat items (the "generated" models) are their layer textures put on top
// of each other and tinted; block models are rasterised like the game's "gui" display transform says (30 degrees tilt, 225 turn,
// 0.625 scale for a block), on the CPU, from the same baked models the world uses; models the game draws with code (banners,
// chests, beds, skulls, shields...) get a stand-in picture. A model that cannot be found shows the missing texture.
// Pictures are made the first time they are asked for and kept in one texture atlas.
class ItemIcons {
public:
    static constexpr int kMaxSize = 64;  // the atlas cell stride; an icon renders at 16 * guiScale pixels, up to this
    static constexpr int kColumns = 32;
    static constexpr int kRows = 16;  // room for 512 icons; the oldest are reused after that

    explicit ItemIcons(BlockModels& models);
    ~ItemIcons();
    ItemIcons(const ItemIcons&) = delete;
    ItemIcons& operator=(const ItemIcons&) = delete;

    struct Slot {
        float u = 0.0f;  // top-left of the icon in the atlas texture, in pixels
        float v = 0.0f;
        int cell = 0;
    };
    // The opaque stretches of each row of a picture (row y, from x0 up to x1, in its own pixels): where the enchantment glint is drawn.
    struct Span {
        std::uint8_t y = 0, x0 = 0, x1 = 0;
    };
    [[nodiscard]] const std::vector<Span>& opaqueSpans(int cell) const;
    // The Glint Speed and Glint Strength options.
    void setGlint(double speed, double strength) { glintSpeed_ = speed, glintStrength_ = strength; }
    [[nodiscard]] double glintSpeed() const { return glintSpeed_; }
    [[nodiscard]] double glintStrength() const { return glintStrength_; }
    // Where the picture of an item is (made now if it is new). Needs a GL context (the atlas is made with the first picture).
    [[nodiscard]] Slot slot(const ItemStack& stack);
    // The state of the item the player is using, which every picture made from here on reads (the game's GUI resolves each
    // item against the local player). Call once a frame, before anything draws an item.
    void setUseState(const ItemUseState& state) { useState_ = state; }
    [[nodiscard]] const ItemUseState& useState() const { return useState_; }
    [[nodiscard]] const Texture2D& texture() const { return atlas_; }
    // The GUI scale in use: icons are rendered at 16 * guiScale pixels so they draw at 1:1 (crisp, not resampled). When the
    // scale changes the icons are re-made at the new size. Call once a frame before drawing items.
    void setScale(int guiScale);
    // Main thread, after the resource packs changed: every picture and model read so far is forgotten, and made again when next asked for.
    void reload();
    // How many pixels of the atlas one icon fills now (the source size to blit from: see drawItem).
    [[nodiscard]] int iconPixels() const { return iconPixels_.load(std::memory_order_relaxed); }

    // Asks for the picture of an item to be made in the background, so that slot() finds it ready. Reading an item's files costs
    // some milliseconds, a whole creative tab some dozens of them, which would show as a hitch if it were all done in one frame.
    // Cheap to call every frame for items that are on screen or about to be.
    void prefetch(const ItemStack& stack);
    // For tests: waits until everything asked for with prefetch() is made, and how many pictures wait to be put in the atlas.
    void waitForPrefetch();
    [[nodiscard]] std::size_t readyCount();

    // The picture itself, `size` x `size`, transparent around the item (no GL needed). Drawn for the local player: a bow they
    // are drawing shows the frame of its draw, as it does in the game's own GUI.
    [[nodiscard]] Image render(const ItemStack& stack, int size);
    // The item as it sits in a hand: the third-person model and display transform, not the flat GUI icon.
    [[nodiscard]] Image renderHeld(const ItemStack& stack, int size);
    // The same item as geometry the inventory figure can draw in the hand, sharing the player's depth.
    [[nodiscard]] HeldItemInHand heldInHand(const ItemStack& stack);
    // The same for an item drawn out in the world, where the player is not its owner: an item frame's contents (ItemFrameRenderer
    // resolves with no entity, so what it holds is never in a state the player is in — a shield is not raised, a bow not drawn).
    [[nodiscard]] Image renderInWorld(const ItemStack& stack, int size);
    // The same for an item model by name (the items/<name>.json that an item's "item_model" component names): a name that has no
    // definition gives the missing texture on a cube, like the game. No owner, so no use state: the item at rest.
    [[nodiscard]] Image renderModel(const std::string& itemModel, int size, int stackColor = -1);
    // What an item's definition resolves to for a display context (default "gui"; held items pass a first-person context so a
    // spear uses its 3D in-hand model instead of its flat icon). Cached per (item, context, and the state a model can dispatch
    // on: a compass's needle, a bow's draw).
    [[nodiscard]] const ResolvedItemModel& resolved(const std::string& itemModel, const std::string& context = "gui", const ItemModelProperties& properties = {});
    // The item properties of a stack for this frame: what it is worn down to, whether it is loaded, and what the player is doing
    // with it (ItemUseState above).
    [[nodiscard]] ItemModelProperties propertiesFor(const ItemStack& stack) const;
    // What the stack alone says, with no owner: worn down, loaded, broken.
    [[nodiscard]] static ItemModelProperties stackProperties(const ItemStack& stack);
    // ArmorTrim.getTrim of a worn piece: "<material>/<pattern>" with the namespaces dropped (the pictures EquipmentLayerRenderer draws the
    // trim with), or "" for a piece with no trim.
    [[nodiscard]] static std::string armorTrimKey(const ItemStack& stack);
    // The world a frame is drawn in, for a clock: the game time in ticks, the sun's turn (0 at noon, 0..1) and the dimension. Set once
    // a frame, before the pictures and the hand are made.
    static void setWorldContext(long long gameTick, float sunTurn, int dimension);
    // The item and its own colour, without any state: the key a held model of it is built under (HandRenderer).
    [[nodiscard]] static std::string iconKey(const ItemStack& stack);
    [[nodiscard]] std::string kindOfModel(const std::string& itemModel);
    // How a picture was made, for the report: "flat", "block", "stand-in", "missing", "empty".
    [[nodiscard]] std::string kindOf(const ItemStack& stack);
    [[nodiscard]] std::size_t cachedCount() const { return cell_.size(); }

private:
    struct Rendered;
    [[nodiscard]] Rendered renderPart(const IconPart& part, int size, int stackColor = -1, const std::string& context = "gui");
    // A picture is kept under the model it resolves to rather than under the numbers that picked it: two states that come to
    // the same model (a crossbow's wind-up either side of a threshold's neighbour) are one picture.
    [[nodiscard]] std::string pictureKey(const ItemStack& stack, const ItemModelProperties& properties);
    [[nodiscard]] Image renderWith(const ItemStack& stack, int size, const ItemModelProperties& properties);
    [[nodiscard]] Image renderModelWith(const std::string& itemModel, int size, int stackColor, const ItemModelProperties& properties, const std::string& context = "gui", const std::string& art = {});
    // One picture asked for in the background: the stack and the state it was asked for in.
    struct Queued {
        ItemStack stack;
        ItemModelProperties properties;
    };

    void workerLoop();

    BlockModels& models_;
    Texture2D atlas_;
    std::unordered_map<std::string, int> cell_;  // main thread only
    std::unordered_map<int, std::vector<Span>> spans_;  // by cell, main thread only
    double glintSpeed_ = 0.5, glintStrength_ = 0.75;
    int next_ = 0;
    std::atomic<int> iconPixels_{48};  // read by the background worker too
    ItemUseState useState_;           // main thread only (what every picture made this frame is drawn for)

    // Making a picture touches these: one picture at a time, from the main thread or the worker.
    std::mutex renderMutex_;
    std::unordered_map<std::string, ResolvedItemModel> resolved_;
    std::unordered_map<std::string, Image> textures_;  // item textures, first animation frame
    std::optional<EntityPart> chestModel_;  // the game's chest model ("minecraft:chest#main"), read the first time a chest icon is made
    bool chestModelTried_ = false;
    std::optional<EntityPart> tridentModel_;  // and its trident ("minecraft:trident#main"), for the trident's picture
    bool tridentModelTried_ = false;

    // The background work.
    std::mutex queueMutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::deque<Queued> queue_;
    std::unordered_set<std::string> queued_;  // asked for and not yet in ready_
    std::unordered_map<std::string, Image> ready_;
    bool busy_ = false;
    bool stopping_ = false;
    std::thread worker_;
};

}  // namespace falcon
