#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The class of tool a block is mined with. The game's own blocks say this through their tags (mineable/pickaxe); a mod block says it here.
enum class ModToolClass : std::uint8_t { None, Pickaxe, Axe, Shovel, Hoe, Shears, Sword };
// The weakest tier of that tool that gets drops from the block (the game's needs_stone_tool and incorrect_for_wooden_tool). Any: everything works.
enum class ModToolTier : std::uint8_t { Any, Wood, Gold, Stone, Copper, Iron, Diamond, Netherite };
// What the block gives when it is broken.
enum class ModDropKind : std::uint8_t { Self, Nothing, Table };
// The one thing a random tick does to it, kept to the kinds of the game's growable blocks that a block of a single state can be (no age property yet).
enum class ModGrowKind : std::uint8_t { None, Cane, Spread, Tree, Leaves };

// One line of a mod block's drop table: an item and a count range, or nothing at all with a chance.
struct ModBlockDrop {
    std::string item;      // "minecraft:diamond" or "examplemod:ruby"
    int min = 1, max = 1;
    float chance = 1.0f;   // 0..1: the chance the entry is there at all; the count is picked evenly between min and max
};

// Everything a block a mod registered does with itself, in one place (the game's own blocks have a class for each of these; a mod block has nobody to ask,
// so it says it in its definition and the client answers for it). The defaults are a plain full cube that does nothing by itself, which is what a mod block
// used to be whatever it declared.
struct ModBlockBehaviour {
    std::string name;                         // the block's own name with its namespace ("examplemod:ruby_block")
    // What mines it. The hardness, and whether any tool is needed at all, are the state's own (ExtraBlock::hardness and requiresTool).
    ModToolClass tool = ModToolClass::None;   // None: by hand, and no tool digs it any faster
    ModToolTier tier = ModToolTier::Any;      // the weakest tool that gets drops from it
    // What it gives.
    ModDropKind dropKind = ModDropKind::Self;
    std::vector<ModBlockDrop> drops;          // dropKind == Table
    // Fire: FireBlock's igniteOdds and burnOdds, in hundredths (planks are 5 and 20). A flammable block that gives no odds burns like planks.
    bool flammable = false;
    int igniteOdds = 0;
    int burnOdds = 0;
    // The world around it.
    bool collision = true;                    // solid to walk into (a full cube's collision box)
    bool replaceable = false;                 // a block placed on it takes its place (grass, snow, water)
    bool supportsAttachments = true;          // a torch may stand on it and a block may hang under it
    bool conductsRedstone = true;             // power runs through it as through a solid block
    // Ticking.
    ModGrowKind randomTick = ModGrowKind::None;
    std::string spreadTo;                     // Spread: the block it reaches out to ("minecraft:dirt"), which turns into it
    std::string treeSpecies = "oak";          // Tree: whose log and leaves it grows ("oak", "birch")
    bool ticksEveryTick = false;              // a machine: the mod answers for every one of them, every game tick (block_physics.hpp's ModBlockTickHost)
    // Items it holds: a container with this many slots, opening a window titled by `containerTitle`.
    int containerSlots = 0;                   // 0: it holds nothing
    std::string containerTitle;               // the language key of the window ("container.examplemod.crate")
};

// What the game's block classes are, from its exported block-behaviours.json: which blocks fall (sand, gravel, concrete powder, anvils), which are fire, TNT or
// anvils, which concrete a powder turns into, and how easily each block catches fire and burns away (FireBlock's igniteOdds and burnOdds tables). It holds the
// blocks the mods registered too (withModBlocks): what mines them, what they drop, how they burn, tick and hold items.
class BlockBehaviours {
public:
    // Reads <gameDataDir>/block-behaviours.json (the big "states" list in it is skipped). Null and `error` when the file is unusable.
    [[nodiscard]] static std::shared_ptr<const BlockBehaviours> loadFromGameData(const std::filesystem::path& gameDataDir, const BlockRegistry& registry, std::string& error);

    // The same tables with the blocks the mods registered added. The blocks are found by name in `registry` (which has them once BlockRegistry::extended has
    // run); a name it does not have, or one the game already filled, is skipped. `base` may be null: then every answer is a mod block's or a default.
    [[nodiscard]] static std::shared_ptr<const BlockBehaviours> withModBlocks(std::shared_ptr<const BlockBehaviours> base, const BlockRegistry& registry,
                                                                              std::vector<ModBlockBehaviour> mods);

    [[nodiscard]] bool isFallable(int blockIndex) const { return has(blockIndex, kFallable); }
    [[nodiscard]] bool isFire(int blockIndex) const { return has(blockIndex, kFire); }      // fire and soul fire (BaseFireBlock)
    [[nodiscard]] bool isSpreadingFire(int blockIndex) const { return has(blockIndex, kSpreadingFire); }  // fire only (FireBlock)
    [[nodiscard]] bool isTnt(int blockIndex) const { return has(blockIndex, kTnt); }
    [[nodiscard]] bool isAnvil(int blockIndex) const { return has(blockIndex, kAnvil); }
    [[nodiscard]] bool isConcretePowder(int blockIndex) const { return has(blockIndex, kPowder); }
    // The block a concrete powder sets into when it touches water; -1 for any other block.
    [[nodiscard]] int concreteOf(int blockIndex) const { return static_cast<std::size_t>(blockIndex) < concrete_.size() ? concrete_[static_cast<std::size_t>(blockIndex)] : -1; }
    // 0 for a block that cannot burn.
    [[nodiscard]] int igniteOdds(int blockIndex) const { return static_cast<std::size_t>(blockIndex) < ignite_.size() ? ignite_[static_cast<std::size_t>(blockIndex)] : 0; }
    [[nodiscard]] int burnOdds(int blockIndex) const { return static_cast<std::size_t>(blockIndex) < burn_.size() ? burn_[static_cast<std::size_t>(blockIndex)] : 0; }

    // The behaviour a mod block declared; null for one of the game's blocks (its class and tags answer instead).
    [[nodiscard]] const ModBlockBehaviour* modBlock(int blockIndex) const;
    // A mod block that asked for random ticks (the game's own answer is its kStateRandomTicks flag, which the caller checks as well).
    [[nodiscard]] bool randomTicks(int blockIndex) const;
    // A mod block that ticks every game tick (a machine).
    [[nodiscard]] bool ticksEveryTick(int blockIndex) const;
    [[nodiscard]] bool anyEveryTickBlock() const { return hasEveryTick_; }
    [[nodiscard]] bool replaceable(int blockIndex) const;
    // A block tag as a mod block answers it, from the tool class and tier it declared: 1 yes, 0 no, -1 for one of the game's blocks (the tag files answer).
    [[nodiscard]] int modTagAnswer(int blockIndex, std::string_view tag) const;

private:
    enum Flag : std::uint8_t { kFallable = 1, kFire = 2, kSpreadingFire = 4, kTnt = 8, kAnvil = 16, kPowder = 32 };
    [[nodiscard]] bool has(int blockIndex, Flag f) const { return static_cast<std::size_t>(blockIndex) < flags_.size() && (flags_[static_cast<std::size_t>(blockIndex)] & f) != 0; }

    std::vector<std::uint8_t> flags_;
    std::vector<std::uint16_t> ignite_, burn_;
    std::vector<int> concrete_;
    std::vector<ModBlockBehaviour> mods_;  // the ones the mods declared, as given
    std::vector<int> modIndex_;            // per block index: an index into mods_, or -1
    bool hasEveryTick_ = false;
};

// What a block a mod registered gives when it is broken: itself (the item that stands for it), nothing, or the table it declared. The caller asks
// MiningRules::correctForDrops first, as it does for the game's own blocks, so the wrong tool gives nothing at all. Empty for one of the game's blocks (its
// loot table is the answer) and for a mod block that drops an item this build does not have.
[[nodiscard]] std::vector<ItemStack> modBlockDrops(const BlockRegistry& registry, const BlockBehaviours& behaviours, Block block, std::mt19937& random);

}  // namespace falcon
