#pragma once

// Fetching the resource packs a server sends, on a thread of its own, so that the game goes on drawing while a pack downloads (the game's
// DownloadQueue for the one kind of file the protocol hands it). The finished downloads are handed back by takeFinished() on the thread that
// pumps the connection.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace falcon::net {

class ServerPackDownloader {
public:
    struct Done {
        std::uint64_t tag = 0;       // what the caller called the download (the pack the server pushed)
        std::string hash;            // the SHA-1 it was asked for
        std::filesystem::path file;  // where it is (nothing is left behind when it failed)
        long size = 0;               // how many bytes
        bool ok = false;
        bool reused = false;  // the file was already there and was the right pack: nothing was downloaded
        std::string error;    // why it failed, in plain words
    };

    ServerPackDownloader();
    ~ServerPackDownloader();
    ServerPackDownloader(const ServerPackDownloader&) = delete;
    ServerPackDownloader& operator=(const ServerPackDownloader&) = delete;

    // Fetches `url` into `file`. False is not returned here: what became of it comes back from takeFinished().
    void request(std::uint64_t tag, std::string url, std::string hash, std::filesystem::path file);
    [[nodiscard]] bool busy() const;                  // a download is still running
    [[nodiscard]] std::vector<Done> takeFinished();   // the ones that finished since the last call

    // The whole download of one address: the file is only in place when it is complete, and only when its SHA-1 is `expectedHash`
    // (a file that is already there and right is not fetched again: `reused`). http and https; false with `error` when it cannot be had.
    [[nodiscard]] static bool download(const std::string& url, const std::filesystem::path& file, const std::string& expectedHash, bool& reused, long& size, std::string& error);

private:
    struct State;
    std::shared_ptr<State> state_;
    void post(std::function<void()> job);
};

}  // namespace falcon::net
