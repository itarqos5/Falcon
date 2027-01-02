#include "falcon/game/spectator_gui.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace falcon {
namespace {

constexpr std::int64_t kFadeOutDelay = 5000;  // SpectatorGui.FADE_OUT_DELAY (ms)
constexpr std::int64_t kFadeOutTime = 2000;   // SpectatorGui.FADE_OUT_TIME (ms)
constexpr int kSpectatorGameType = 3;         // GameType.SPECTATOR

// UUID.compareTo: the most significant 64 bits, then the least significant, both compared as signed longs.
std::int64_t bitsFrom(const net::Uuid& id, std::size_t from) {
    std::uint64_t v = 0;
    for (std::size_t i = from; i < from + 8; ++i) v = (v << 8) | id[i];
    return static_cast<std::int64_t>(v);
}

bool uuidLess(const net::Uuid& a, const net::Uuid& b) {
    const std::int64_t ah = bitsFrom(a, 0), bh = bitsFrom(b, 0);
    if (ah != bh) return ah < bh;
    return bitsFrom(a, 8) < bitsFrom(b, 8);
}

using Item = SpectatorGui::Item;
using ItemKind = SpectatorGui::ItemKind;

Item scrollItem(ItemKind kind, bool enabled) {
    Item item;
    item.kind = kind;
    item.name = kind == ItemKind::ScrollLeft ? "spectatorMenu.previous_page" : "spectatorMenu.next_page";
    item.sprite = kind == ItemKind::ScrollLeft ? "spectator/scroll_left" : "spectator/scroll_right";
    item.enabled = enabled;
    return item;
}

Item closeItem() {
    Item item;
    item.kind = ItemKind::Close;
    item.name = "spectatorMenu.close";
    item.sprite = "spectator/close";
    return item;
}

// A category entry of the root: it is enabled only when it has something to show (Teleport*MenuCategory.isEnabled).
Item categoryEntry(const char* name, const char* prompt, const char* sprite, std::vector<Item> list) {
    Item item;
    item.kind = ItemKind::Category;
    item.name = name;
    item.sprite = sprite;
    item.enabled = !list.empty();
    item.list = std::move(list);
    item.prompt = prompt;
    return item;
}

// TeleportToPlayerMenuCategory's entries: one per player, each enabled (PlayerMenuItem.isEnabled: not a spectator).
std::vector<Item> playerItems(const std::vector<net::TabEntry>& players) {
    std::vector<Item> items;
    items.reserve(players.size());
    for (const net::TabEntry& player : players) {
        Item item;
        item.kind = ItemKind::Player;
        item.name = player.name;
        item.literal = true;
        item.id = player.id;
        items.push_back(std::move(item));
    }
    return items;
}

// TeleportToTeamMenuCategory.createTeamEntries: a team with a member who is online and not a spectator. Its icon is a face of a member
// (the game picks one at random; this takes the first of the list, so the icon is the same each time it is opened).
std::vector<Item> teamItems(const net::MultiplayerClient* remote) {
    std::vector<Item> items;
    if (remote == nullptr) return items;
    const std::vector<net::TabEntry> tab = remote->tabList(std::numeric_limits<std::size_t>::max());
    for (const auto& [key, team] : remote->teams()) {
        std::vector<net::Uuid> members;
        for (const net::TabEntry& entry : tab) {
            if (entry.gameMode != kSpectatorGameType && team.members.count(entry.name) != 0) members.push_back(entry.id);
        }
        if (members.empty()) continue;
        Item item;
        item.kind = ItemKind::Team;
        item.name = team.name;
        item.literal = true;
        item.teamColor = team.color;
        item.id = members.front();
        item.prompt = "spectatorMenu.teleport.prompt";
        item.list = playerItems(teleportablePlayers(remote, members));
        items.push_back(std::move(item));
    }
    return items;
}

}  // namespace

std::vector<net::TabEntry> teleportablePlayers(const net::MultiplayerClient* remote, const std::vector<net::Uuid>& only) {
    std::vector<net::TabEntry> players;
    if (remote == nullptr) return players;
    for (const net::TabEntry& entry : remote->tabList(std::numeric_limits<std::size_t>::max())) {
        if (entry.gameMode == kSpectatorGameType) continue;
        if (!only.empty() && std::find(only.begin(), only.end(), entry.id) == only.end()) continue;
        players.push_back(entry);
    }
    std::sort(players.begin(), players.end(), [](const net::TabEntry& a, const net::TabEntry& b) { return uuidLess(a.id, b.id); });
    return players;
}

// SpectatorMenu's constructor: the root category, which builds both of its categories' entries at once.
void SpectatorGui::open(const net::MultiplayerClient* remote) {
    open_ = true;
    selected_ = -1;
    page_ = 0;
    std::vector<Item> root;
    root.push_back(categoryEntry("spectatorMenu.teleport", "spectatorMenu.teleport.prompt", "spectator/teleport_to_player", playerItems(teleportablePlayers(remote, {}))));
    root.push_back(categoryEntry("spectatorMenu.team_teleport", "spectatorMenu.team_teleport.prompt", "spectator/teleport_to_team", teamItems(remote)));
    category_ = std::move(root);
    prompt_ = "spectatorMenu.root.prompt";
}

void SpectatorGui::onHotbarSelected(const net::MultiplayerClient* remote, int slot, std::int64_t nowMillis, Choice& out) {
    lastSelection_ = nowMillis;
    if (open_) {
        selectSlot(slot, out);
    } else {
        open(remote);
    }
}

void SpectatorGui::onHotbarActionKeyPressed(const net::MultiplayerClient* remote, std::int64_t nowMillis, Choice& out) {
    lastSelection_ = nowMillis;
    if (open_) {
        if (selected_ != -1) selectSlot(selected_, out);
    } else {
        open(remote);
    }
}

void SpectatorGui::onMouseScrolled(int wheel, std::int64_t nowMillis) {
    if (!open_ || wheel == 0) return;
    int newSlot = selected_ + wheel;
    while (newSlot >= 0 && newSlot <= 8 && (item(newSlot).kind == ItemKind::Empty || !item(newSlot).enabled)) newSlot += wheel;
    if (newSlot >= 0 && newSlot <= 8) {
        Choice ignored;  // (the slot is not the selected one, so nothing is chosen: a choice needs the same slot again)
        selectSlot(newSlot, ignored);
        lastSelection_ = nowMillis;
    }
}

float SpectatorGui::alpha(std::int64_t nowMillis) const {
    const std::int64_t delta = lastSelection_ - nowMillis + kFadeOutDelay;
    return std::clamp(static_cast<float>(delta) / static_cast<float>(kFadeOutTime), 0.0f, 1.0f);
}

void SpectatorGui::update(std::int64_t nowMillis) {
    if (open_ && alpha(nowMillis) <= 0.0f) close();
}

// SpectatorMenu.getItem: six entries a page, with the previous-page arrow in slot 0 (from the second page) and the next-page arrow in slot 7,
// and the close button in slot 8. A slot of -1 (nothing selected) reads the same index sum the game reads, so from the second page it is an item.
SpectatorGui::Item SpectatorGui::item(int slot) const {
    const int index = slot + page_ * 6;
    const int size = static_cast<int>(category_.size());
    if (page_ > 0 && slot == 0) return scrollItem(ItemKind::ScrollLeft, true);
    if (slot == 7) return scrollItem(ItemKind::ScrollRight, index < size);
    if (slot == 8) return closeItem();
    if (index >= 0 && index < size) return category_[static_cast<std::size_t>(index)];
    return Item{};
}

SpectatorGui::Item SpectatorGui::selectedItem() const { return item(selected_); }

// SpectatorMenu.selectSlot: a slot that is not selected is selected; the selected one again is used (its enabled action runs).
void SpectatorGui::selectSlot(int slot, Choice& out) {
    const Item chosen = item(slot);
    if (chosen.kind == ItemKind::Empty) return;
    if (selected_ != slot || !chosen.enabled) {
        selected_ = slot;
        return;
    }
    switch (chosen.kind) {
        case ItemKind::Category:
        case ItemKind::Team:
            selectCategory(chosen.list, chosen.prompt);  // TeleportToPlayer/TeamMenuCategory.selectItem: SpectatorMenu.selectCategory
            break;
        case ItemKind::Player:
            // PlayerMenuItem.selectItem: the server is asked to move the player to them; the menu stays open.
            out.teleportTo = chosen.id;
            break;
        case ItemKind::Close:
            close();
            break;
        case ItemKind::ScrollLeft:
            page_ -= 1;
            break;
        case ItemKind::ScrollRight:
            page_ += 1;
            break;
        case ItemKind::Empty:
            break;
    }
}

void SpectatorGui::selectCategory(std::vector<Item> list, std::string prompt) {
    category_ = std::move(list);
    prompt_ = std::move(prompt);
    selected_ = -1;
    page_ = 0;
}

void SpectatorGui::close() {
    open_ = false;
    selected_ = -1;
    page_ = 0;
    lastSelection_ = 0;  // SpectatorGui.onSpectatorMenuClosed
    category_.clear();
}

}  // namespace falcon
