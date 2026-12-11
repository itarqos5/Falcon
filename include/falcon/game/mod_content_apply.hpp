#pragma once

#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/key_mappings.hpp"
#include "falcon/jvm/mod_runtime.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/text/language.hpp"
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

}  // namespace falcon
