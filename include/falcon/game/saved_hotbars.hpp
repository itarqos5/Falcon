#pragma once

#include "falcon/world/item_stack.hpp"

#include <array>
#include <filesystem>
#include <vector>

namespace falcon {

// HotbarManager: the nine hotbars a creative player saves (C + number) and brings back (X + number), kept in the game folder.
// Falcon writes its own falcon_hotbar.nbt; before it has one it reads the game's hotbar.nbt, which it never writes.
class SavedHotbars {
public:
    using Hotbar = std::array<ItemStack, 9>;

    static SavedHotbars load(const std::filesystem::path& gameDir);
    void save(const std::filesystem::path& gameDir) const;

    // The items of the Saved Hotbars tab, 81 of them: each saved row, or a named paper that says how to fill an empty one.
    [[nodiscard]] std::vector<ItemStack> tabItems(const std::string& hint) const;

    std::array<Hotbar, 9> rows;
};

}  // namespace falcon
