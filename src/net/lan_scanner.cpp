#include "falcon/net/lan_scanner.hpp"

#include <algorithm>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace falcon::net {

std::optional<LanWorld> parseLanAnnouncement(std::string_view message, const std::string& host) {
    const auto between = [message](std::string_view open, std::string_view close) -> std::optional<std::string_view> {
        const std::size_t from = message.find(open);
        if (from == std::string_view::npos) return std::nullopt;
        const std::size_t start = from + open.size(), to = message.find(close, start);
        if (to == std::string_view::npos) return std::nullopt;
        return message.substr(start, to - start);
    };
    const auto port = between("[AD]", "[/AD]");
    if (!port || port->empty()) return std::nullopt;
    LanWorld world;
    world.motd = std::string(between("[MOTD]", "[/MOTD]").value_or("missing no"));
    world.address = port->find(':') != std::string_view::npos ? std::string(*port) : host + ':' + std::string(*port);
    return world;
}

LanScanner::LanScanner() {
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return;
    const SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
#else
    const int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    const int yes = 1;  // (the game and Falcon can both listen)
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(4445);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    ip_mreq group{};
    group.imr_multiaddr.s_addr = inet_addr("224.0.2.60");
    group.imr_interface.s_addr = htonl(INADDR_ANY);
    socket_ = static_cast<std::intptr_t>(s);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == 0) {
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&group), sizeof(group));
    }
}

LanScanner::~LanScanner() {
    if (socket_ == -1) return;
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(socket_));
#else
    ::close(static_cast<int>(socket_));
#endif
}

bool LanScanner::poll() {
    if (socket_ == -1) return false;
    bool added = false;
    char buffer[1024];
    for (int i = 0; i < 32; ++i) {
        sockaddr_in from{};
#ifdef _WIN32
        int length = sizeof(from);
        const int n = recvfrom(static_cast<SOCKET>(socket_), buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &length);
#else
        socklen_t length = sizeof(from);
        const auto n = recvfrom(static_cast<int>(socket_), buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &length);
#endif
        if (n <= 0) break;
        const auto world = parseLanAnnouncement({buffer, static_cast<std::size_t>(n)}, inet_ntoa(from.sin_addr));
        if (!world || std::any_of(worlds_.begin(), worlds_.end(), [&](const LanWorld& w) { return w.address == world->address; })) continue;
        worlds_.push_back(*world);
        added = true;
    }
    return added;
}

}  // namespace falcon::net
