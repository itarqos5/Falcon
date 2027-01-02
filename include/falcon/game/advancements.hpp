#pragma once

// The advancements of the game, read from its data (data/minecraft/advancement/{story,adventure,husbandry,nether,end}/*.json): what each is called and looks like, which one it
// follows, and what it asks for. The screen (progress_screens.hpp) draws them as trees, one tab for each root; GameSession checks them against what the player has.
//
// What Falcon can check: the criteria that look at the inventory (minecraft:inventory_changed: items and tags of items), the world the player is in (changed_dimension) and the ones
// that are met at once (tick). The rest of the game's triggers (kills, trades, potions, structures ...) need things Falcon does not have yet: those advancements are shown, and
// stay locked.

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace falcon {

// What the world holds at an offset from the block an event is about (placed_block, item_used_on_block): the block's name, its state facts
// ("state:lit=true") and its biome, without namespaces.
struct LocationView {
    std::string block;
    std::set<std::string> facts;
    std::string biome;
};
using LocationLookup = std::function<LocationView(int dx, int dy, int dz)>;

// A location predicate read into a tree (LocationPredicate's all_of / any_of with the terms below). A check looks at the block `dx, dy, dz` from the
// event's block: its blocks, its state and its biome. A tool check is the item that was used: its items, and the facts the event has (jukebox_playable).
struct LocationTerm {
    enum class Kind { Check, Tool, All, Any };
    Kind kind = Kind::Check;
    int dx = 0, dy = 0, dz = 0;
    std::set<std::string> blocks, facts, biomes, items;
    std::vector<LocationTerm> terms;  // All and Any
};

struct AdvancementDef {
    std::string id;           // "story/mine_stone"
    std::string parent;       // "" for the root of a tab
    std::string tab;          // the folder: "story"
    std::string icon;         // "cobblestone" (no "minecraft:")
    std::string frame = "task";  // task, goal or challenge
    std::string background;   // roots: the picture of the tab, "gui/advancements/backgrounds/stone"
    bool hidden = false;      // not shown until it is done
    bool showToast = true;    // display.show_toast: a card comes up when it is made (the roots of the tabs say no)
    // One criterion: its trigger and what it asks for. `itemSets`: for inventory_changed, a set of item names for each thing that must be in the inventory.
    struct Criterion {
        std::string trigger;
        std::vector<std::set<std::string>> itemSets;
        std::string dimension;  // changed_dimension: the world gone to ("the_nether")
        std::set<std::string> entities, items, blocks;  // what an event must be about (empty: anything)
        std::set<std::string> facts;  // what the event's entity must be like, as "is_baby=true" or "minecraft:frog/variant=minecraft:cold" (every one must be given)
    std::set<std::string> potions;                  // brewed_potion: the potions it is about (empty: any)
        std::set<std::string> recipes;
        std::set<std::string> parents, partners;  // bred_animals: the species of each parent (empty: any); they are met by bred(), not happened()
        std::set<std::string> enchantments;       // bee_nest_destroyed: the enchantments the tool must have (each at level 1 or more)
        std::set<std::string> lootTables;  // player_generates_container_loot: the loot tables it is about
        std::set<std::string> biomes;      // location: the biomes the player is in (empty: any); the dimension is `dimension` as for changed_dimension
        std::set<std::string> structures;  // location: a structure the player stands in (its pieces hold the feet), without namespace (empty: not asked)
        std::set<std::string> feetItems, steppingOn;  // location: the item on the feet, and the block the player stands on (both must be named; empty: not asked)
        int slotsMin = 0;  // inventory_changed: how many slots must hold something (conditions.slots.occupied.min; 0: not asked)
        bool hasY = false;                 // location (and fall_from_height's player): position.y is bounded by yMin and yMax
        bool hasStartY = false;            // fall_from_height: the fall began at or above startYMin
        double startYMin = 0.0;
        double yMin = 0.0, yMax = 0.0;
        bool hasLevel = false;             // construct_beacon and target_hit: the value it asks for (levelMin..levelMax)
        std::set<std::string> effects;     // effects_changed: every one of these is on at once (hasEffects: the criterion asks for some)
        bool hasEffects = false;
        double verticalMin = 0.0;          // levitation: how far up or down from where it began (at least this; 0: not asked)
        double horizontalMin = 0.0;        // target_hit: how far the shot is from where it was let go (at least this; 0: not asked)
        int levelMin = 0, levelMax = 0;  // recipe_crafted: the recipe ids it is about (a smithing trim's is its file's name; empty: any)
        std::vector<std::set<std::string>> victims;  // killed_by_arrow: one victim of each of these types, all different victims (empty: none asked)
        int uniqueTypes = 0;                         // killed_by_arrow: how many different types the victims are (0: not asked)
        std::set<std::string> directs;               // killing_blow: the projectile that made the kill, by its entity type (empty: any)
        bool projectileBlow = false;                 // killing_blow: the blow was a projectile's (the is_projectile tag)
        std::optional<LocationTerm> location;           // placed_block, item_used_on_block: a location predicate that is a tree (any_of, offsets, biomes)
        bool unchecked = false;                         // it asks for something Falcon cannot tell, so no event meets it
    };
    std::map<std::string, Criterion> criteria;
    std::vector<std::vector<std::string>> requirements;  // all of these groups, in each one of its criteria
    std::vector<std::string> rewardRecipes;  // recipe advancements only: the recipes it unlocks, by their path ("blaze_powder", rewards.recipes)
    float x = 0.0f, y = 0.0f;  // where it stands in its tab (x: how far from the root, y: the row)
    std::vector<int> children;

    [[nodiscard]] std::string titleKey() const;        // advancements.story.mine_stone.title
    [[nodiscard]] std::string descriptionKey() const;
};

// What the player has and where, for the criteria.
struct AdvancementContext {
    std::set<std::string> items;  // the names of the items in the inventory ("cobblestone")
    std::string dimension = "overworld";
    std::set<std::string> effects;  // the status effects on the player, without their namespace ("levitation")
    std::string biome;  // the biome at the player's feet, without its namespace ("plains")
    std::set<std::string> structures;  // the structures whose pieces hold the player's feet, without namespace ("bastion_remnant")
    double y = 0.0;     // the player's feet
    std::string feet;        // the item in the feet slot, without its namespace ("leather_boots"); "" for none
    std::string steppingOn;  // the block the player stands on, without its namespace ("powder_snow"); "" when they do not stand on the ground
    int occupiedSlots = 0;   // how many inventory slots hold something (inventory_changed's slots)
    bool inWater = false;    // the body touches water (enter_block with water: the boat recipes)
};

class AdvancementTree {
public:
    // Reads the advancements under `dataDir` (the folder that holds minecraft/). Missing data is an empty tree.
    [[nodiscard]] static std::shared_ptr<const AdvancementTree> load(const std::filesystem::path& dataDir);

    [[nodiscard]] const std::vector<AdvancementDef>& all() const { return defs_; }
    [[nodiscard]] const std::vector<int>& roots() const { return roots_; }  // one for each tab, story first
    [[nodiscard]] int indexOf(const std::string& id) const;               // -1 when there is none
    // The advancements of a root's tab, the root first.
    [[nodiscard]] std::vector<int> tabOf(int root) const;

    // Checks every advancement that is not done against `context`. `progress` holds the ids of what is done ("story/mine_stone") and of the criteria that are met
    // ("story/mine_stone#cobblestone"); what becomes done is added to it and told to `onDone`.
    void evaluate(std::set<std::string>& progress, const AdvancementContext& context, const std::function<void(const AdvancementDef&)>& onDone) const;
    // Something happened in the game ("consume_item" of an "apple"): the criteria of that trigger which it satisfies are met.
    void happened(std::set<std::string>& progress, const std::string& trigger, const std::string& entity, const std::string& item, const std::string& block,
                  const std::function<void(const AdvancementDef&)>& onDone, const std::string& potion = {}, const std::string& recipe = {}, const std::string& lootTable = {}, int value = -1, double distance = -1.0, const std::string& direct = {},
                  const std::set<std::string>& facts = {}, const LocationLookup& around = {}) const;
    // A pair was bred (BredAnimalsTrigger): the child's species, and the species of each parent. Criteria that name a parent or a partner are met here only.
    void bred(std::set<std::string>& progress, const std::string& child, const std::string& parent, const std::string& partner,
              const std::function<void(const AdvancementDef&)>& onDone) const;
    // An arrow the player shot killed a mob: `victims` is every species its arrow has killed so far (a piercing arrow keeps counting), `weapon` what fired it.
    void killedByArrow(std::set<std::string>& progress, const std::vector<std::string>& victims, const std::string& weapon,
                       const std::function<void(const AdvancementDef&)>& onDone) const;
    // A bee nest or hive was taken down by a player (BeehiveBlock.playerDestroy): its block, the enchantments of the tool and how many bees were inside.
    void beeNestDestroyed(std::set<std::string>& progress, const std::string& block, const std::set<std::string>& enchantments, int bees,
                          const std::function<void(const AdvancementDef&)>& onDone) const;
    // A villager was traded with by a player standing at height `y` (VillagerTradeTrigger): the criteria that name a height are met here only.
    void traded(std::set<std::string>& progress, double y, const std::function<void(const AdvancementDef&)>& onDone) const;
    // A fall that ended (FallFromHeightTrigger): from the height it began at, to the height it ended at, `distance` blocks down.
    void fell(std::set<std::string>& progress, double startY, double endY, double distance, const std::function<void(const AdvancementDef&)>& onDone) const;
    // The recipe advancements (data/minecraft/advancement/recipes): checks the ones not done yet against `context`, as evaluate() does. They are kept apart from
    // the tabs: a recipe is not shown as an advancement, it is unlocked (see unlockedRecipes).
    void evaluateRecipes(std::set<std::string>& progress, const AdvancementContext& context) const;
    // The recipes (by path) that the done recipe advancements unlock (rewards.recipes).
    [[nodiscard]] std::set<std::string> unlockedRecipes(const std::set<std::string>& progress) const;
    // Whether the advancement shows in its tab: a root does, a done one does, and so do the ones next to what is done (vanilla shows two steps ahead).
    [[nodiscard]] bool visible(int index, const std::set<std::string>& progress) const;
    // How many of the tab's advancements are done, and how many there are.
    [[nodiscard]] std::pair<int, int> count(int root, const std::set<std::string>& progress) const;

private:
    void complete(std::set<std::string>& progress, const AdvancementDef& d, const std::function<void(const AdvancementDef&)>& onDone) const;
    std::vector<AdvancementDef> defs_;
    std::vector<AdvancementDef> recipes_;  // the recipe advancements, "recipes/brewing/blaze_powder" (not in defs_: they have no tab)
    std::vector<int> roots_;
};

}  // namespace falcon
