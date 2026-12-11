#include "falcon/packs/pack_selection_model.hpp"

#include <algorithm>

namespace falcon {
namespace {

std::ptrdiff_t indexOf(const std::vector<std::string>& v, const std::string& id) {
    const auto it = std::find(v.begin(), v.end(), id);
    return it == v.end() ? -1 : it - v.begin();
}

}  // namespace

PackSelectionModel::PackSelectionModel(const PackRepository& repository,
                                       const std::vector<std::string>& savedIds)
    : repository_(repository) {
    // The packs the server the client is joined to are above everything, and the mods' packs just under them: neither is the player's to order (the reloader puts a
    // server's on top and the mods' over the player's own), so the list shows them there and they cannot be moved or taken off.
    for (const auto& [id, pack] : repository_.packs()) {
        if (pack.server) selected_.push_back(id);
    }
    for (const auto& [id, pack] : repository_.packs()) {
        if (pack.mod) selected_.push_back(id);
    }
    // Saved ids are lowest priority first; the display list is the reverse (top = highest).
    for (auto it = savedIds.rbegin(); it != savedIds.rend(); ++it) {
        if (repository_.find(*it) != nullptr && indexOf(selected_, *it) < 0) selected_.push_back(*it);
    }
    // Required packs are always selected, at the bottom (lowest priority).
    for (const auto& [id, pack] : repository_.packs()) {
        if (pack.required && !pack.server && !pack.mod && indexOf(selected_, id) < 0) selected_.push_back(id);
    }
    // Everything else is available, in id order.
    for (const auto& [id, pack] : repository_.packs()) {
        (void)pack;
        if (indexOf(selected_, id) < 0) available_.push_back(id);
    }
}

bool PackSelectionModel::isSelected(const std::string& id) const { return indexOf(selected_, id) >= 0; }

// A pack that goes with something else (a server the client is on, a mod that is switched on): the player can see it in the list but not order it or take it off.
bool PackSelectionModel::isFixed(const std::string& id) const {
    const PackInfo* pack = repository_.find(id);
    return pack != nullptr && (pack->server || pack->mod);
}

bool PackSelectionModel::canSelect(const std::string& id) const { return indexOf(available_, id) >= 0; }

bool PackSelectionModel::canUnselect(const std::string& id) const {
    const PackInfo* pack = repository_.find(id);
    return pack != nullptr && isSelected(id) && !pack->required;
}

bool PackSelectionModel::canMoveUp(const std::string& id) const {
    const auto i = indexOf(selected_, id);
    // Never over a pack that is not the player's: a mod's pack stays under a server's and over everything of the player's.
    return i > 0 && !isFixed(id) && !isFixed(selected_[static_cast<std::size_t>(i - 1)]);
}

bool PackSelectionModel::canMoveDown(const std::string& id) const {
    const auto i = indexOf(selected_, id);
    return i >= 0 && i < static_cast<std::ptrdiff_t>(selected_.size()) - 1 && !isFixed(id) &&
           !isFixed(selected_[static_cast<std::size_t>(i + 1)]);
}

void PackSelectionModel::select(const std::string& id) {
    const auto i = indexOf(available_, id);
    if (i < 0) return;
    available_.erase(available_.begin() + i);
    // Newly selected packs go to the top of Selected - of the player's own, under a server's packs and the mods'.
    auto at = selected_.begin();
    while (at != selected_.end() && isFixed(*at)) ++at;
    selected_.insert(at, id);
}

void PackSelectionModel::unselect(const std::string& id) {
    if (!canUnselect(id)) return;
    selected_.erase(selected_.begin() + indexOf(selected_, id));
    available_.insert(available_.begin(), id);
}

void PackSelectionModel::moveUp(const std::string& id) {
    if (!canMoveUp(id)) return;
    const auto i = indexOf(selected_, id);
    std::swap(selected_[static_cast<std::size_t>(i)], selected_[static_cast<std::size_t>(i - 1)]);
}

void PackSelectionModel::moveDown(const std::string& id) {
    if (!canMoveDown(id)) return;
    const auto i = indexOf(selected_, id);
    std::swap(selected_[static_cast<std::size_t>(i)], selected_[static_cast<std::size_t>(i + 1)]);
}

std::vector<std::string> PackSelectionModel::commitIds() const {
    // The packs a server sent, and the packs the mods ship, are not the player's selection: they are put above it by the reloader while they are there, and are gone with
    // the connection or with the mod, so they are not written into the options.
    std::vector<std::string> ids;
    for (auto it = selected_.rbegin(); it != selected_.rend(); ++it) {
        const PackInfo* pack = repository_.find(*it);
        if (pack != nullptr && (pack->server || pack->mod)) continue;
        ids.push_back(*it);
    }
    return ids;
}

}  // namespace falcon
