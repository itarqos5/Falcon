#pragma once

#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/key_mappings.hpp"
#include "falcon/game/mod_registration.hpp"
#include "falcon/jvm/mod_runtime.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/text/language.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"

#include <vector>

// What the mods added (jvm/mod_content.hpp), turned into what the game's own tables take: the blocks, items and creative entries the registries are extended with, and the keys the Key Binds
// screen lists. Nothing here runs a mod; it only reads what the VM found.
namespace falcon {

[[nodiscard]] std::vector<ExtraBlock> modExtraBlocks(const jvm::ModHost* host);
[[nodiscard]] std::vector<ExtraItem> modExtraItems(const jvm::ModHost* host);
// Every mod item in the tab its mod gave it, named by the language (for the search tab).
[[nodiscard]] std::vector<CreativeTabs::ExtraEntry> modCreativeEntries(const jvm::ModHost* host, const Language& language);
[[nodiscard]] std::vector<ModKeyMapping> modKeyMappings(const jvm::ModHost* host);

// The same for Falcon's own mods (mods/wasm/): what the loaded .wasm mods registered, in exactly the shapes above. They land in the same registries, so a block is a
// block and an item is an item whichever kind of mod made it - and unloading one takes it out again (the record is per mod).
[[nodiscard]] std::vector<ExtraBlock> modExtraBlocks(const wasm::ModHost* host);
[[nodiscard]] std::vector<ExtraItem> modExtraItems(const wasm::ModHost* host);
[[nodiscard]] std::vector<CreativeTabs::ExtraEntry> modCreativeEntries(const wasm::ModHost* host, const Language& language);
[[nodiscard]] std::vector<ModKeyMapping> modKeyMappings(const wasm::ModHost* host);
// What a .wasm mod's blocks do with themselves (what mines them, what they drop, how they burn, tick and hold items): BlockBehaviours::withModBlocks, the same
// table the game's own block classes answer from, so a mod block is a block of the game's own kind once it is in it.
[[nodiscard]] std::vector<ModBlockBehaviour> modBlockBehaviours(const wasm::ModHost* host);

// The recipes the mods added (RecipeManager::extended, world/recipes.hpp): the .wasm mods' own (their record goes with them when one is unloaded) and the
// capture aid's below. The recipe table is built on a background thread, so what this answers is handed to it by value.
[[nodiscard]] ExtraRecipes modExtraRecipes(const wasm::ModHost* host);

// The capture aid (FALCON_MOD_DEMO=1): what one example mod registers - an item with a diamond's durability and a pickaxe's rules, a food, a block that gives off
// light, and one recipe of each kind over them and over the game's own things - in the record shape a mod's host keeps. Null unless the variable is set, and nothing
// of it is in the client then. It exists so that a capture can show the whole path from a registration to the registry, the recipe book and the furnace without a
// toolchain, and it is the same shape the ABI's calls fill in.
[[nodiscard]] const ModRegistrations* demoModRegistrations();

}  // namespace falcon
