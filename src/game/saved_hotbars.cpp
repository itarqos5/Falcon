#include "falcon/game/saved_hotbars.hpp"

#include "falcon/assets/nbt.hpp"
#include "falcon/world/vanilla_world.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>

namespace falcon {

SavedHotbars SavedHotbars::load(const std::filesystem::path& gameDir) {
    SavedHotbars out;
    std::ifstream in(gameDir / "falcon_hotbar.nbt", std::ios::binary);
    const bool own = static_cast<bool>(in);
    if (!own) {
        in.clear();
        in.open(gameDir / "hotbar.nbt", std::ios::binary);
    }
    if (!in) return out;
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const std::optional<NbtTag> root = parseNbt(bytes);
    if (!root) return out;
    for (std::size_t row = 0; row < out.rows.size(); ++row) {
        const NbtTag* list = root->get(std::to_string(row));
        if (list == nullptr) continue;
        for (std::size_t i = 0; i < std::min<std::size_t>(list->items.size(), 9); ++i) {
            out.rows[row][i] = stackFromNbt(own ? list->items[i] : savedItemStack(list->items[i]));
        }
    }
    return out;
}

void SavedHotbars::save(const std::filesystem::path& gameDir) const {
    NbtTag root = NbtTag::compound();
    for (std::size_t row = 0; row < rows.size(); ++row) {
        std::vector<NbtTag> list;
        // (a list's entries are all compounds: an empty slot is one that names air)
        for (const ItemStack& stack : rows[row]) {
            NbtTag tag = NbtTag::compound();
            if (!stack.isEmpty()) tag = stackToNbt(stack);
            list.push_back(std::move(tag));
        }
        root.put(std::to_string(row), NbtTag::ofList(std::move(list)));
    }
    const std::vector<unsigned char> bytes = gzipStored(serializeNbt(root));
    std::ofstream out(gameDir / "falcon_hotbar.nbt", std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<ItemStack> SavedHotbars::tabItems(const std::string& hint) const {
    std::vector<ItemStack> items;
    items.reserve(81);
    const std::optional<Item> paper = itemRegistry().find("paper");
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const bool empty = std::all_of(rows[row].begin(), rows[row].end(), [](const ItemStack& s) { return s.isEmpty(); });
        for (std::size_t i = 0; i < 9; ++i) {
            if (!empty) {
                items.push_back(rows[row][i]);
            } else if (i == row && paper) {
                ItemStack note(*paper, 1);
                note.customName = {TextSpan{hint}};
                items.push_back(std::move(note));
            } else {
                items.emplace_back();
            }
        }
    }
    return items;
}

}  // namespace falcon
