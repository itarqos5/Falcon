#pragma once

#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/recipes.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The work stations besides the anvil, the enchanting table and the brewing stand: the stonecutter, the loom, the grindstone, the smithing table,
// the cartography table (its window only: see below), the beacon, the lectern and the crafter.
//
// The window itself is a RemoteMenu and the work is done by GameSession (game_session_stations.cpp); this file is the rules and the tables alone, so
// they can be tried without a window: the game's own recipes read from data/minecraft, and the arithmetic of a grindstone and a beacon. Every table
// says which of the game's classes it is (StonecutterMenu, LoomMenu, GrindstoneMenu, SmithingMenu, BeaconMenu).

// A stonecutting recipe (the game's "minecraft:stonecutting"): one item in, one stack out, no experience.
struct StonecuttingRecipe {
    std::string id;
    Ingredient ingredient;
    ItemStack result;
};

// A smithing transform ("minecraft:smithing_transform"): a template, a base and an addition make the result, which keeps what the base had.
struct SmithingTransformRecipe {
    std::string id;
    Ingredient templateItem;
    Ingredient base;
    Ingredient addition;
    ItemStack result;
};

// A smithing trim ("minecraft:smithing_trim"): the same three slots, and the base comes out with the pattern of `pattern` in the colour of the material
// the addition item provides (its `provides_trim_material`, "minecraft:iron"). Nothing draws the trim yet; it is kept on the item.
struct SmithingTrimRecipe {
    std::string id;
    Ingredient templateItem;
    Ingredient base;
    Ingredient addition;
    std::string pattern;   // "minecraft:bolt"
};

// One banner pattern (data/minecraft/banner_pattern/<name>.json): its picture (textures/entity/banner/<asset>.png without the namespace) and its name.
// The patterns the player may choose from are the ones in #minecraft:banner_pattern/no_item_required and the ones of the pattern items they hold (each
// pattern item's #minecraft:banner_pattern/pattern_item/<name> tag names them).
struct BannerPattern {
    std::string id;              // "minecraft:bricks"
    std::string assetId;         // "minecraft:bricks"
    std::string translationKey;  // "block.minecraft.banner.bricks"
    bool noItemRequired = false;
    std::uint16_t item = 0;      // the item that unlocks it ("field_masoned_banner_pattern"), 0 when no item unlocks it at all
};

// What a loom made: the banner with one more pattern, and the language key of its new name (the game names a patterned banner after its last layer:
// "Red Field Masoned"). The layer is kept in the item's components ("minecraft:banner_patterns"); nothing draws banners' layers yet.
struct LoomResult {
    ItemStack stack;
    std::string nameKey;
};

// What a grindstone made: the item without its (non-curse) enchantments and a little repaired, and the experience the player is paid for what was
// taken off it (GrindstoneMenu.getExperience: the min_cost of each removed enchantment at its level).
struct GrindstoneResult {
    ItemStack result;
    int experience = 0;
};

// One of the powers a beacon gives, in the order the game's window shows it (two rows of three: the primary row, then the secondary one).
struct BeaconPower {
    std::string id;       // "speed": the effect's id without its namespace
    int level = 1;        // the pyramid level the beacon needs for it
    bool secondary = false;  // in the second row of the window (only a level 4 beacon offers regeneration)
    std::uint32_t color = 0xFFFFFFu;  // MobEffect.getColor: the beam's colour, 0xRRGGBB
};

class StationData {
public:
    // Reads the stonecutting and smithing recipes and the banner patterns of <dataRoot>/data/minecraft, and the item tags a station asks about
    // (#minecraft:beacon_payment_items, #minecraft:loom_dyes, #minecraft:banners). Null and `error` when there is nothing to read.
    [[nodiscard]] static std::shared_ptr<const StationData> loadFromGameData(const std::filesystem::path& dataRoot, const ItemRegistry& items,
                                                                             std::string& error);

    // Direct definitions, for the tests (and for a data pack that adds one).
    void defineStonecutting(std::string id, Ingredient ingredient, ItemStack result);
    void defineSmithingTransform(std::string id, Ingredient templateItem, Ingredient base, Ingredient addition, ItemStack result);
    void defineSmithingTrim(std::string id, Ingredient templateItem, Ingredient base, Ingredient addition, std::string pattern);
    void defineBannerPattern(BannerPattern pattern);
    void defineTag(std::string name, std::vector<std::uint16_t> items);
    [[nodiscard]] Ingredient tag(std::string_view name) const;

    [[nodiscard]] const std::vector<StonecuttingRecipe>& stonecutting() const { return stonecutting_; }
    // The recipes the item in the stonecutter can be cut by, in the order the game lists them (the file names, sorted).
    [[nodiscard]] std::vector<const StonecuttingRecipe*> stonecuttingFor(Item input) const;
    [[nodiscard]] const StonecuttingRecipe* stonecuttingById(std::string_view id) const;

    [[nodiscard]] const std::vector<SmithingTransformRecipe>& smithingTransform() const { return smithingTransform_; }
    [[nodiscard]] const std::vector<SmithingTrimRecipe>& smithingTrim() const { return smithingTrim_; }
    [[nodiscard]] const SmithingTransformRecipe* findSmithingTransform(const ItemStack& templateStack, const ItemStack& base, const ItemStack& addition) const;
    [[nodiscard]] const SmithingTrimRecipe* findSmithingTrim(const ItemStack& templateStack, const ItemStack& base, const ItemStack& addition) const;
    // The trim material an item provides (its provides_trim_material component, "minecraft:iron"); "" for an item that provides none.
    [[nodiscard]] std::string trimMaterialOf(Item item) const;

    [[nodiscard]] const std::vector<BannerPattern>& bannerPatterns() const { return patterns_; }
    [[nodiscard]] const BannerPattern* bannerPattern(std::string_view id) const;
    // Whether this player may pick the pattern: it needs no item, or they hold the item that unlocks it (`has`).
    [[nodiscard]] bool patternUnlocked(const BannerPattern& pattern, const std::function<bool(Item)>& has) const;
    // The loom's slot rules: BannerItem for the banner, a #minecraft:loom_dyes item for the dye, a pattern item for the pattern slot.
    [[nodiscard]] bool isBanner(Item item) const { return banners_.test(item); }
    [[nodiscard]] bool isLoomDye(Item item) const { return loomDyes_.test(item); }
    [[nodiscard]] bool isPatternItem(Item item) const;
    // A beacon's payment (BeaconMenu: #minecraft:beacon_payment_items).
    [[nodiscard]] bool isBeaconPayment(Item item) const { return beaconPayment_.test(item); }

    [[nodiscard]] std::size_t size() const {
        return stonecutting_.size() + smithingTransform_.size() + smithingTrim_.size() + patterns_.size();
    }
    [[nodiscard]] bool isFromGameData() const { return fromGameData_; }

private:
    friend class StationBuilder;
    bool fromGameData_ = false;
    Ingredient banners_, loomDyes_, beaconPayment_;
    std::vector<StonecuttingRecipe> stonecutting_;
    std::vector<SmithingTransformRecipe> smithingTransform_;
    std::vector<SmithingTrimRecipe> smithingTrim_;
    std::vector<BannerPattern> patterns_;
    std::map<std::string, std::vector<std::uint16_t>, std::less<>> tags_;
    std::map<std::uint16_t, std::string> trimMaterials_;  // item -> the trim material it provides (minecraft:provides_trim_material)
};

// The installed tables (null until installed; the session reads them on a background thread at start-up, as it reads the recipes). Main thread only.
[[nodiscard]] const StationData* stationDataInstalled();
void installStationData(std::shared_ptr<const StationData> data);
[[nodiscard]] std::shared_ptr<const StationData> currentStationData();

// ---- the rules of the windows ----

// LoomMenu.getResult: the banner with `pattern` in the colour of `dye` (one layer more). Nothing when the banner or the dye is missing, the dye gives
// no colour, or the banner already carries as many layers as the game keeps (20). `items` is read for the two items' names.
[[nodiscard]] std::optional<LoomResult> loomResult(const ItemStack& banner, const ItemStack& dye, const BannerPattern& pattern, const ItemRegistry& items);

// The colour a dye gives ("red"), from the item's name ("red_dye": the dye colours are the game's DyeColor names). "" for an item that is no dye. The
// game reads the item's own minecraft:dye component, which the item registry keeps no field for; the two agree on every dye the game has.
[[nodiscard]] std::string dyeColour(std::string_view itemName);
// The colour of a plain banner item ("red_banner" -> "red"), "" for anything else.
[[nodiscard]] std::string bannerColour(std::string_view itemName);
// The banner_patterns component with one layer added, as the game writes it ("{banner_patterns:[{pattern:\"minecraft:bricks\",color:\"red\"}]}").
[[nodiscard]] std::string withBannerPattern(const std::string& components, const std::string& patternId, const std::string& colour);
// The pattern and the material of a trim, as the item's components write it ("{trim:{material:\"minecraft:iron\",pattern:\"minecraft:bolt\"}}"):
// added to whatever the item already carries.
[[nodiscard]] std::string withTrim(const std::string& components, const std::string& pattern, const std::string& material);

// GrindstoneMenu.createResult and getExperience. Two inputs of the same damageable item wear into one; one input is repaired by a twentieth of its
// maximum durability. Every non-curse enchantment of both goes, and pays its min_cost at its level in experience. An enchanted book makes nothing
// (it is not damageable), which is the game's rule. `enchantments` may be null: then only the wear is worked out and no experience is paid.
[[nodiscard]] GrindstoneResult grindstoneResult(const ItemStack& first, const ItemStack& second, const EnchantmentRegistry* enchantments);

// SmithingMenu: the transform's result with what the base already had (its name, its wear, the repair cost it carries and its enchantments: smithing
// a worn, enchanted diamond sword into a netherite one keeps all of it), and the trim's result (the base with the trim added, in the colour of the
// material the addition provides).
[[nodiscard]] ItemStack smithingTransformResult(const SmithingTransformRecipe& recipe, const ItemStack& base);
[[nodiscard]] ItemStack smithingTrimResult(const SmithingTrimRecipe& recipe, const ItemStack& base, const std::string& material);

// ---- the beacon ----

// The six powers, in the order of the window: three in the primary row, three in the secondary one.
[[nodiscard]] const std::vector<BeaconPower>& beaconPowers();
[[nodiscard]] const BeaconPower* beaconPowerById(std::string_view id);
// Whether a beacon of this pyramid level may give that power at all.
[[nodiscard]] bool beaconPowerAllowed(const BeaconPower& power, int level);

// BeaconBlockEntity.updateBase: how many of the four layers of the pyramid under the beacon are whole, 0..4. `isBase` is asked for a cell of a layer as
// an offset from the block under the beacon (dx, dy, dz), `dy` being the layer (1 for the bottom one). Only the ring of each layer from the second one
// up is asked (its inside is the layer above it); the bottom layer is all nine cells, the one the beacon stands on included.
[[nodiscard]] int beaconLevelOf(const std::function<bool(int dx, int dy, int dz)>& isBase);

// The reach of a beacon's effects: level * 10 + 10 blocks, horizontally (BeaconBlockEntity.applyEffects).
[[nodiscard]] int beaconRadius(int level);
// How long an effect lasts: (9 + level * 2) * 20 ticks.
[[nodiscard]] int beaconDuration(int level);
// The amplifier a level 4 beacon gives when it hands out the same power twice (II), else 0.
[[nodiscard]] int beaconAmplifier(int level, std::string_view primary, std::string_view secondary);

}  // namespace falcon
