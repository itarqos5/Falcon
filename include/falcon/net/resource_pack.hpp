#pragma once

// The two configuration-phase packets of a server's resource packs, and the answer to them, as 26.3 (protocol 777) writes them:
//
//   ClientboundSelectKnownPacksPacket   the packs the server knows (its own core pack and the data packs it has), so that the client can say
//                                       which of them it already has and the server leaves their registries out (ClientboundRegistryDataPacket)
//   ServerboundSelectKnownPacksPacket   the subset of those the client has
//   ClientboundAddResourcePackPacket    a pack to put on: its id, where to fetch it, its SHA-1, whether it is required, and a prompt
//   ServerboundResourcePackPacket       what became of it (ResourcePackStatus: accepted, downloaded, loaded, declined ...)
//
// The readers and the writer are here rather than in multiplayer_client.cpp so that they can be checked on their own, with no server.

#include "falcon/net/bytes.hpp"
#include "falcon/text/styled_text.hpp"

#include <array>
#include <string>
#include <vector>

namespace falcon::net {

using Uuid = std::array<std::uint8_t, 16>;  // (the same as multiplayer_client.hpp's: a player's or a packet's id)

// One pack the server knows: its identifier ("minecraft:core"), its version and the SHA-1 of the pack it names (KnownPack).
struct KnownPack {
    std::string id;
    std::string version;
    std::string hash;
};

// Reads ClientboundSelectKnownPacksPacket's list; false when the packet does not read (or names more packs than a server could have).
[[nodiscard]] bool readKnownPacks(Reader& r, std::vector<KnownPack>& out);
// Writes the list ServerboundSelectKnownPacksPacket answers with.
void writeKnownPacks(Writer& w, const std::vector<KnownPack>& packs);

// ClientboundAddResourcePackPacket: the id the status packets answer with, where the pack is, its SHA-1 (as the server writes it, in hex),
// whether the server requires it and the prompt it shows (ServerResourcePackInfo on the server's side).
struct ServerResourcePackPush {
    Uuid id{};
    std::string url;
    std::string hash;
    bool required = false;
    StyledText prompt;
};

// Reads it, and checks that it is one: the address has to be http or https, and the hash a SHA-1 in hex (lowercase hex comes back in `hash`).
// False when what was read is not a resource pack at all, which is how a packet that is not this one (a cookie, say) is turned away.
[[nodiscard]] bool readServerResourcePackPush(Reader& r, ServerResourcePackPush& out);

// ServerboundResourcePackPacket.Action, in the order the game numbers it.
enum class ResourcePackStatus : int {
    SuccessfullyLoaded = 0,
    Declined = 1,
    FailedDownload = 2,
    Accepted = 3,
    Downloaded = 4,
    InvalidUrl = 5,
    FailedReload = 6,
    Discarded = 7,
};

// The body of ServerboundResourcePackPacket: the pack's id and what became of it.
void writeResourcePackStatus(Writer& w, const Uuid& id, ResourcePackStatus status);

}  // namespace falcon::net
