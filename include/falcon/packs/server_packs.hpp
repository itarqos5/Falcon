#pragma once

// The resource packs a server sends while the client is joined to it (ClientboundResourcePackPushPacket, the configuration phase's packet 9): where they are kept, and which of
// them the game has to have on.
//
// Minecraft keeps them in <game dir>/server-resource-packs, named after their SHA-1, and they are part of the pack stack only while the
// connection lasts: a required pack cannot be turned off, they go above the player's own packs, and they are gone when the server is left
// (ResourcePackManager with a pack the server pushed). There is one server at a time, so this is one small set of packs for the whole client;
// it is filled by the connection (src/net/multiplayer_client.cpp) and read by the pack repository and the resource reloader.

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

// One pack a server sent: the file it was saved as, and what the server asked of it.
struct ServerPack {
    std::string hash;            // the SHA-1 the server named it by, lowercase hex (the file is named after it)
    std::filesystem::path file;  // <game dir>/server-resource-packs/<hash>.zip
    bool required = false;       // the server will not keep the player without it
    std::string prompt;          // what the server asked to be shown with it (plain text; empty when it gave nothing)
};

class ServerPackStore {
public:
    static ServerPackStore& instance();

    // The folder the packs are kept in (<game dir>/server-resource-packs). The pack repository is what knows the game's folder, so it tells
    // the store at start-up.
    void setDirectory(std::filesystem::path directory);
    [[nodiscard]] std::filesystem::path directory() const;

    void add(ServerPack pack);  // (the same hash twice is the same pack: it is replaced, not added)
    void remove(const std::string& hash);
    void clear();               // the server is gone: no pack of it is on any more
    [[nodiscard]] std::vector<ServerPack> packs() const;
    [[nodiscard]] bool contains(const std::string& hash) const;

    // Counts the changes: every add, remove and clear makes a new one, which is how the resource reloader sees that the stack it has is not
    // the one that should be on (the connection changes it while the game runs).
    [[nodiscard]] std::uint64_t revision() const;

private:
    mutable std::mutex mutex_;
    std::vector<ServerPack> packs_;
    std::filesystem::path directory_;
    std::uint64_t revision_ = 0;
};

// The id the pack repository lists a server's pack by ("server/<hash>.zip", as a pack the player put in a folder is "file/<name>").
[[nodiscard]] std::string serverPackId(const std::string& hash);

// The SHA-1 of a file in lowercase hex, 40 characters; empty when it cannot be read.
[[nodiscard]] std::string sha1HexOfFile(const std::filesystem::path& file);
// Whether a file is the pack the server named: its SHA-1 is the hash the server gave (ResourcePackDownloader checks a pack with this before
// it is ever used). False, with `error`, when the file cannot be read or is another one.
[[nodiscard]] bool verifyPackFile(const std::filesystem::path& file, const std::string& expectedHash, std::string& error);

// Whether a hash is one this can work with: 40 hex characters (and nothing that could step out of the folder it names a file in).
[[nodiscard]] bool isPackHash(const std::string& hash);
// The same hash in lowercase (the server may write it either way).
[[nodiscard]] std::string lowerPackHash(std::string hash);

}  // namespace falcon
