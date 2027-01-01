#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon::net {

// A world opened to the LAN, as it announces itself.
struct LanWorld {
    std::string motd;
    std::string address;  // host:port
};

// LanServerPinger.parseMotd / parseAddress: "[MOTD]text[/MOTD][AD]port[/AD]" from `host`; the port may be "host:port".
[[nodiscard]] std::optional<LanWorld> parseLanAnnouncement(std::string_view message, const std::string& host);

// LanServerDetection: listens to the multicast group 224.0.2.60:4445 without blocking; poll() once a frame.
class LanScanner {
public:
    LanScanner();
    ~LanScanner();
    LanScanner(const LanScanner&) = delete;
    LanScanner& operator=(const LanScanner&) = delete;

    // Reads what has arrived; true when a world appeared that was not listed yet.
    bool poll();
    [[nodiscard]] const std::vector<LanWorld>& worlds() const { return worlds_; }

private:
    std::intptr_t socket_ = -1;
    std::vector<LanWorld> worlds_;
};

}  // namespace falcon::net
