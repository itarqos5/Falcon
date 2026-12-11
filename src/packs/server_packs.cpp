#include "falcon/packs/server_packs.hpp"

#include "falcon/net/crypto.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>

namespace falcon {

namespace {

constexpr std::size_t kLargestPack = 512u * 1024u * 1024u;  // (a sanity bound: nothing bigger is read into memory to be hashed)

char hexDigit(int value) { return static_cast<char>(value < 10 ? '0' + value : 'a' + value - 10); }

}  // namespace

bool isPackHash(const std::string& hash) {
    return hash.size() == 40 && std::all_of(hash.begin(), hash.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::string lowerPackHash(std::string hash) {
    for (char& c : hash) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return hash;
}

std::string serverPackId(const std::string& hash) { return "server/" + hash + ".zip"; }

std::string sha1HexOfFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > kLargestPack) return {};
    in.seekg(0, std::ios::beg);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() != static_cast<std::size_t>(size)) return {};
    const net::Bytes digest = net::sha1(net::Bytes(bytes.begin(), bytes.end()));
    if (digest.size() != 20) return {};
    std::string hex;
    hex.reserve(40);
    for (const std::uint8_t byte : digest) {
        hex.push_back(hexDigit(byte >> 4));
        hex.push_back(hexDigit(byte & 0x0F));
    }
    return hex;
}

bool verifyPackFile(const std::filesystem::path& file, const std::string& expectedHash, std::string& error) {
    if (!isPackHash(expectedHash)) {
        error = "the server named the pack by something that is not a SHA-1 (" + expectedHash + ")";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        error = "there is no file " + file.string();
        return false;
    }
    const std::string actual = sha1HexOfFile(file);
    if (actual.empty()) {
        error = "the file " + file.string() + " cannot be read";
        return false;
    }
    if (actual != lowerPackHash(expectedHash)) {
        error = "the file is not the pack the server sent (its SHA-1 is " + actual + ", not " + lowerPackHash(expectedHash) + ")";
        return false;
    }
    return true;
}

ServerPackStore& ServerPackStore::instance() {
    static ServerPackStore store;  // (one client, one server joined at a time; the connection empties it when it ends)
    return store;
}

void ServerPackStore::setDirectory(std::filesystem::path directory) {
    std::lock_guard<std::mutex> lock(mutex_);
    directory_ = std::move(directory);
}

std::filesystem::path ServerPackStore::directory() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return directory_;
}

void ServerPackStore::add(ServerPack pack) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ServerPack& known : packs_) {
        if (known.hash != pack.hash) continue;
        known = std::move(pack);
        ++revision_;
        return;
    }
    packs_.push_back(std::move(pack));
    ++revision_;
}

void ServerPackStore::remove(const std::string& hash) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = std::find_if(packs_.begin(), packs_.end(), [&hash](const ServerPack& pack) { return pack.hash == hash; });
    if (found == packs_.end()) return;
    packs_.erase(found);
    ++revision_;
}

void ServerPackStore::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (packs_.empty()) return;  // (a revision only goes up when there is something to take off)
    packs_.clear();
    ++revision_;
}

std::vector<ServerPack> ServerPackStore::packs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return packs_;
}

bool ServerPackStore::contains(const std::string& hash) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(packs_.begin(), packs_.end(), [&hash](const ServerPack& pack) { return pack.hash == hash; });
}

std::uint64_t ServerPackStore::revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

}  // namespace falcon
