#pragma once

// The configuration-phase packets of a server's resource packs, and the answers to them, as 26.3 (protocol 777) writes them. The ids and the
// layouts were read out of the game's own bytecode (paper-26.3.jar, Mojang mappings): the configuration protocols are
// net.minecraft.network.protocol.configuration.ConfigurationProtocols, whose addPacket calls fix the numbers:
//
//   clientbound  0 cookie_request      1 custom_payload      2 disconnect          3 finish_configuration  4 keep_alive
//                5 ping                6 reset_chat          7 registry_data       8 resource_pack_pop     9 resource_pack_push
//               10 post_effects       11 store_cookie       12 transfer           13 update_enabled_feat. 14 update_tags
//               15 select_known_packs 16 custom_report_det. 17 server_links       18 clear_dialog         19 show_dialog
//               20 code_of_conduct
//   serverbound  0 client_information  1 cookie_response    2 custom_payload      3 finish_configuration  4 keep_alive
//                5 pong                6 resource_pack       7 select_known_packs  8 custom_click_action   9 accept_code_of_conduct
//
//   ClientboundSelectKnownPacks    the packs the server knows, so that the client can say which it already has and the server leaves their
//                                  registries out (ClientboundRegistryDataPacket)
//   ServerboundSelectKnownPacks    the subset of those the client has
//   ClientboundResourcePackPush    a pack to put on: its id, where to fetch it, its SHA-1, whether it is required, and a prompt
//   ServerboundResourcePack     what became of it (ResourcePackStatus: accepted, downloaded, loaded, declined ...)
//
// The readers and the writer are here rather than in multiplayer_client.cpp so that they can be checked on their own, with no server.

#include "falcon/net/bytes.hpp"
#include "falcon/text/styled_text.hpp"

#include <array>
#include <string>
#include <vector>

namespace falcon::net {

using Uuid = std::array<std::uint8_t, 16>;  // (the same as multiplayer_client.hpp's: a player's or a packet's id)

// One pack the server knows (net.minecraft.server.packs.repository.KnownPack): its namespace ("minecraft"), its id ("core") and its version. It
// carried the pack's SHA-1 in 1.21; 26.3 sends three strings and no hash, in that order (KnownPack.STREAM_CODEC).
struct KnownPack {
    std::string nameSpace;
    std::string id;
    std::string version;
};

// Reads ClientboundSelectKnownPacks's list (a count, then three strings for each); false when the packet does not read (or names more packs
// than a server could have).
[[nodiscard]] bool readKnownPacks(Reader& r, std::vector<KnownPack>& out);
// Writes the list ServerboundSelectKnownPacks answers with.
void writeKnownPacks(Writer& w, const std::vector<KnownPack>& packs);

// ClientboundResourcePackPushPacket (the "add_resource_pack" of older versions): the id the status packets answer with, where the pack is, its
// SHA-1 (as the server writes it, in hex, at most 40 characters), whether the server requires it and the prompt it shows. The wire is
// UUID, string url, string hash, boolean required, optional component prompt (ByteBufCodecs.optional).
struct ServerResourcePackPush {
    Uuid id{};
    std::string url;
    std::string hash;
    bool required = false;
    StyledText prompt;
};

// Reads it, and checks that it is one: the address has to be http or https, and the hash a SHA-1 in hex (lowercase hex comes back in `hash`).
// False when what was read is not a resource pack at all.
[[nodiscard]] bool readServerResourcePackPush(Reader& r, ServerResourcePackPush& out);

// ClientboundResourcePackPopPacket (the "remove_resource_pack" of older versions): the server takes back one of the packs it sent, or — naming
// none — all of them (an optional UUID on the wire).
struct ServerResourcePackPop {
    bool all = false;  // no pack is named: every pack the server sent goes
    Uuid id{};
};
[[nodiscard]] bool readServerResourcePackPop(Reader& r, ServerResourcePackPop& out);

// ServerboundResourcePackPacket.Action, in the order the game numbers it (the enum's constants as declared; the wire is that ordinal as a
// VarInt, FriendlyByteBuf.writeEnum).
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
