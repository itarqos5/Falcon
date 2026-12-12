#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace falcon {

inline constexpr int kDefaultServerPort = 25565;

struct ServerAddress {
    std::string host;
    int port = kDefaultServerPort;
};

// Splits what the player typed into a host and a port: "host", "host:port", "[ipv6]" and
// "[ipv6]:port" (a bare IPv6 address with several colons is all host). The port defaults to 25565.
// Nullopt when the host is empty, a bracket is unbalanced or the port is not a number in 0..65535.
[[nodiscard]] std::optional<ServerAddress> parseServerAddress(std::string_view text);

// Whether the Done / Join Server buttons of the server screens are enabled for `text`.
[[nodiscard]] inline bool isValidServerAddress(std::string_view text) { return parseServerAddress(text).has_value(); }

// Whether the text is an IPv4 or IPv6 address rather than a name (a name is what an SRV record is looked up for).
[[nodiscard]] bool isIpLiteral(const std::string& host);

// Where a server really is: the `_minecraft._tcp.<host>` SRV record, which the game follows when the player names the server without a port.
// Nullopt when there is no such record, the system has no way to ask, or the record is unusable; the address the player typed is then used as it is.
// (The pinger and the connection both ask this, so a server that lives behind an SRV record can be pinged AND joined by name.)
[[nodiscard]] std::optional<ServerAddress> lookupSrv(const std::string& host);

}  // namespace falcon
