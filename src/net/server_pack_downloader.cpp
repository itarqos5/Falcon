#include "falcon/net/server_pack_downloader.hpp"

#include "falcon/packs/server_packs.hpp"

#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include "falcon/platform/tls_http.hpp"
#endif

namespace falcon::net {

namespace {

constexpr long kLargestDownload = 128L * 1024L * 1024L;  // a resource pack is megabytes, not gigabytes: a bigger answer is not one

// "https://host:port/path" taken apart. Both schemes are read here; whether one of them can be fetched is said by download().
struct WebAddress {
    bool secure = false;
    std::string host;
    int port = 0;
    std::string path = "/";
};

bool parseAddress(const std::string& url, WebAddress& out) {
    std::size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) return false;
    std::string scheme = url.substr(0, schemeEnd);
    for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (scheme != "http" && scheme != "https") return false;
    out.secure = scheme == "https";
    const std::size_t hostStart = schemeEnd + 3;
    const std::size_t pathStart = url.find_first_of("/?#", hostStart);
    std::string authority = url.substr(hostStart, pathStart == std::string::npos ? std::string::npos : pathStart - hostStart);
    if (authority.empty() || authority.find('@') != std::string::npos) return false;  // (no user names in addresses)
    out.port = out.secure ? 443 : 80;
    if (const std::size_t colon = authority.rfind(':'); colon != std::string::npos && authority.find(']') == std::string::npos) {
        out.port = std::atoi(authority.c_str() + colon + 1);
        authority.resize(colon);
        if (out.port <= 0 || out.port > 65535) return false;
    }
    out.host = authority;
    std::string rest = pathStart == std::string::npos ? "/" : url.substr(pathStart);
    if (const std::size_t fragment = rest.find('#'); fragment != std::string::npos) rest.resize(fragment);
    if (rest.empty() || rest[0] != '/') rest.insert(rest.begin(), '/');
    out.path = rest;
    return !out.host.empty();
}

#ifdef _WIN32

std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), size);
    return wide;
}

// WinHTTP: the system's proxy settings and certificates, no library to ship. The answer is written to `part` as it comes, and a redirect is
// followed (a server's pack is usually a CDN address that redirects).
bool fetchToFile(const WebAddress& address, const std::filesystem::path& part, long& size, std::string& error) {
    HINTERNET session = WinHttpOpen(L"Falcon", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) session = WinHttpOpen(L"Falcon", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        error = "WinHTTP cannot start (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 20000, 60000);
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
    bool ok = false;
    HINTERNET connection = WinHttpConnect(session, widen(address.host).c_str(), static_cast<INTERNET_PORT>(address.port), 0);
    if (connection == nullptr) {
        error = "cannot reach " + address.host + " (error " + std::to_string(GetLastError()) + ")";
    } else {
        const DWORD flags = address.secure ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET request = WinHttpOpenRequest(connection, L"GET", widen(address.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (request == nullptr) {
            error = "cannot ask " + address.host + " for the pack (error " + std::to_string(GetLastError()) + ")";
        } else if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) == FALSE ||
                   WinHttpReceiveResponse(request, nullptr) == FALSE) {
            error = "the pack could not be fetched from " + address.host + " (error " + std::to_string(GetLastError()) + ")";
        } else {
            DWORD status = 0, statusSize = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
            std::ofstream file(part, std::ios::binary | std::ios::trunc);
            if (status < 200 || status >= 300) {
                error = "the server answered " + std::to_string(status) + " for the pack";
            } else if (!file) {
                error = "cannot write " + part.string();
            } else {
                std::vector<char> buffer(64 * 1024);
                ok = true;
                for (;;) {
                    DWORD read = 0;
                    if (WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &read) == FALSE) {
                        error = "the connection broke while the pack was downloading";
                        ok = false;
                        break;
                    }
                    if (read == 0) break;
                    file.write(buffer.data(), read);
                    size += static_cast<long>(read);
                    if (size > kLargestDownload) {
                        error = "the pack is larger than 128 MB, which no resource pack is";
                        ok = false;
                        break;
                    }
                }
                file.close();
                if (!file) {
                    error = "the pack could not be written to " + part.string();
                    ok = false;
                }
            }
        }
        if (request != nullptr) WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
    }
    WinHttpCloseHandle(session);
    return ok;
}

#else

// HTTP/1.1 over OpenSSL (platform/tls_http.cpp), one connection for one download. Only https: a plain address is what the game's own client
// could fetch, but nothing here can (there is no HTTP stack of the system to borrow on these systems).
bool fetchToFile(const WebAddress& address, const std::filesystem::path& part, long& size, std::string& error) {
    if (!address.secure) {
        error = "Falcon can only fetch resource packs over https on this system (the server gave " + address.host + ")";
        return false;
    }
    TlsStream stream;
    if (!stream.connect(address.host, address.port, 10000, 20000, error)) return false;
    const HttpHeaderList headers = {{"User-Agent", "Falcon"}, {"Accept", "*/*"}};
    if (!sendHttpRequest(stream, "GET", address.host, address.path, headers, {}, false, error)) return false;
    HttpHead head;
    if (!readHttpHead(stream, head, error)) return false;
    if (head.status < 200 || head.status >= 300) {
        error = "the server answered " + std::to_string(head.status) + " for the pack";
        return false;
    }
    std::ofstream file(part, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "cannot write " + part.string();
        return false;
    }
    bool tooBig = false, wrote = true;
    bool reusable = false;
    std::string bodyError;
    readHttpBody(
        stream, head,
        [&](const char* data, std::size_t count) {
            if (size > kLargestDownload) {
                tooBig = true;
                return false;
            }
            file.write(data, static_cast<std::streamsize>(count));
            if (!file) wrote = false;
            size += static_cast<long>(count);
            return wrote;
        },
        reusable, bodyError);
    file.close();
    if (tooBig) error = "the pack is larger than 128 MB, which no resource pack is";
    else if (!wrote) error = "the pack could not be written to " + part.string();
    else if (!bodyError.empty() && bodyError != "cancelled") error = bodyError;  // (the connection broke part way: the hash will not match either)
    else if (size == 0) error = "the server sent an empty pack";
    return error.empty();
}

#endif

}  // namespace

struct ServerPackDownloader::State {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    std::vector<Done> finished;
    int running = 0;  // downloads that have been asked for and not finished yet
    bool stop = false;
};

ServerPackDownloader::ServerPackDownloader() : state_(std::make_shared<State>()) {
    // One thread takes the downloads one after the other; it is let go of (not waited for) when the downloader goes, so closing the game
    // never waits for a pack.
    std::thread([state = state_] {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(state->mutex);
                state->wake.wait(lock, [&] { return state->stop || !state->jobs.empty(); });
                if (state->stop) return;
                job = std::move(state->jobs.front());
                state->jobs.pop_front();
            }
            job();
        }
    }).detach();
}

ServerPackDownloader::~ServerPackDownloader() {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->stop = true;
    state_->wake.notify_all();
}

void ServerPackDownloader::post(std::function<void()> job) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->jobs.push_back(std::move(job));
    state_->wake.notify_one();
}

void ServerPackDownloader::request(std::uint64_t tag, std::string url, std::string hash, std::filesystem::path file) {
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        ++state_->running;
    }
    post([state = state_, tag, url = std::move(url), hash = std::move(hash), file = std::move(file)] {
        Done done;
        done.tag = tag;
        done.hash = hash;
        done.file = file;
        done.ok = download(url, file, hash, done.reused, done.size, done.error);
        if (!done.ok) done.file.clear();
        std::lock_guard<std::mutex> lock(state->mutex);
        --state->running;
        state->finished.push_back(std::move(done));
    });
}

bool ServerPackDownloader::busy() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->running > 0;
}

std::vector<ServerPackDownloader::Done> ServerPackDownloader::takeFinished() {
    std::lock_guard<std::mutex> lock(state_->mutex);
    std::vector<Done> out = std::move(state_->finished);
    state_->finished.clear();
    return out;
}

bool ServerPackDownloader::download(const std::string& url, const std::filesystem::path& file, const std::string& expectedHash, bool& reused, long& size,
                                    std::string& error) {
    reused = false;
    size = 0;
    error.clear();
    WebAddress address;
    if (!parseAddress(url, address)) {
        error = "the address is not one the pack can be fetched from (" + url + ")";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    // A pack that is already here under its own hash was checked when it was first saved (and by the caller since): it is not fetched again.
    if (verifyPackFile(file, expectedHash, error)) {
        reused = true;
        std::error_code sizeError;
        const std::uintmax_t bytes = std::filesystem::file_size(file, sizeError);
        size = sizeError ? 0 : static_cast<long>(bytes);
        error.clear();
        return true;
    }
    error.clear();
    std::filesystem::path part = file;
    part += ".part";
    std::filesystem::remove(part, ec);
    if (!fetchToFile(address, part, size, error)) {
        std::filesystem::remove(part, ec);
        return false;
    }
    if (!verifyPackFile(part, expectedHash, error)) {  // (the SHA-1 is what the server named it by: another file is not put in its place)
        std::filesystem::remove(part, ec);
        return false;
    }
    std::filesystem::remove(file, ec);
    std::filesystem::rename(part, file, ec);
    if (ec) {
        std::filesystem::remove(part, ec);
        error = "the pack could not be put in place";
        return false;
    }
    return true;
}

}  // namespace falcon::net
