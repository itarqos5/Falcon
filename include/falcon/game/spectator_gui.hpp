#pragma once

#include "falcon/net/multiplayer_client.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// The spectator's hotbar menu (client/gui/components/spectator/SpectatorGui with client/gui/spectator/SpectatorMenu and its categories):
// the number keys open it and choose in it, the middle button (key.spectatorHotbar) opens it or chooses the selected slot, the wheel
// moves the selection, and the menu fades out five seconds after the last choice (two more seconds to vanish). Its categories are the
// root (teleport to a player, teleport to a team), the players (TeleportToPlayerMenuCategory: listed players who are not spectators,
// by UUID) and the teams (TeleportToTeamMenuCategory: teams with a member online who is not a spectator). Choosing a player sends the
// server ServerboundTeleportToEntityPacket; on a world of this computer there is nobody else to teleport to.
class SpectatorGui {
public:
    enum class ItemKind { Empty, Category, Player, Team, Close, ScrollLeft, ScrollRight };

    // One of the nine slots of a page (SpectatorMenuItem).
    struct Item {
        ItemKind kind = ItemKind::Empty;
        std::string name;           // the text of the action line: a translation key when `literal` is false, else the player's or team's name
        bool literal = false;
        bool enabled = true;
        net::Uuid id{};             // Player: who to teleport to. Team: a member, whose face is its icon.
        int teamColor = -1;         // Team: ChatFormatting index, -1 for none (its icon is filled with this colour)
        std::vector<Item> list;     // Category: the items it opens (built when it is chosen, as the game builds it in the constructor)
        std::string prompt;         // Category: the translation key of its prompt (the action line when nothing is selected)
        std::string sprite;         // the icon's sprite (the category's, the close button's, the arrows')
    };

    // The outcome of a choice: a player was chosen (the caller sends the teleport), and whether the menu is gone afterwards.
    struct Choice {
        std::optional<net::Uuid> teleportTo;
    };

    // Called with the remote server (null on a world of this computer), every time the hotbar key, the middle button or the wheel is used.
    void onHotbarSelected(const net::MultiplayerClient* remote, int slot, std::int64_t nowMillis, Choice& out);
    void onHotbarActionKeyPressed(const net::MultiplayerClient* remote, std::int64_t nowMillis, Choice& out);
    // SpectatorGui.onMouseScrolled: `wheel` steps the selection, skipping empty or disabled slots; only while the menu is open.
    void onMouseScrolled(int wheel, std::int64_t nowMillis);

    // SpectatorGui.getHotbarAlpha: 1 for five seconds after the last choice, then fading to 0 over two seconds. The menu closes at 0.
    [[nodiscard]] float alpha(std::int64_t nowMillis) const;
    // Closes the menu once it has faded out (SpectatorGui.extractHotbar: menu.exit()). Call once a frame.
    void update(std::int64_t nowMillis);

    [[nodiscard]] bool isMenuActive() const { return open_; }
    // The slot's item as the page shows it (SpectatorMenu.getItem), for slot 0..8.
    [[nodiscard]] Item item(int slot) const;
    [[nodiscard]] int selectedSlot() const { return selected_; }
    // The action line (SpectatorGui.extractAction): the selected item, or the category's prompt when that is empty.
    [[nodiscard]] Item selectedItem() const;
    [[nodiscard]] const std::string& prompt() const { return prompt_; }

private:
    void open(const net::MultiplayerClient* remote);
    void selectSlot(int slot, Choice& out);
    void selectCategory(std::vector<Item> list, std::string prompt);
    void close();

    bool open_ = false;
    int selected_ = -1;
    int page_ = 0;
    std::int64_t lastSelection_ = 0;
    std::vector<Item> category_;  // the items of the current category
    std::string prompt_ = "spectatorMenu.root.prompt";
};

// The players a teleport can go to, in the game's order: listed players who are not spectators, by UUID (Comparator.comparing(uuid)).
// `only`, when not empty, limits them to those (a team's members). Empty without a server.
[[nodiscard]] std::vector<net::TabEntry> teleportablePlayers(const net::MultiplayerClient* remote, const std::vector<net::Uuid>& only);

}  // namespace falcon
