#include "falcon/net/resource_pack.hpp"

#include "falcon/net/protocol_data.hpp"
#include "falcon/packs/server_packs.hpp"

#include <algorithm>
#include <cctype>

namespace falcon::net {

namespace {

// A pack address has to be one the client can fetch: http or https, and something after the scheme (ResourcePackUrlValidator: any http
// address is fine, and one that is not is refused with INVALID_URL).
bool isFetchableUrl(const std::string& url) {
    const auto schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) return false;
    std::string scheme = url.substr(0, schemeEnd);
    for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (scheme != "http" && scheme != "https") return false;
    return url.size() > schemeEnd + 3;
}

}  // namespace

bool readKnownPacks(Reader& r, std::vector<KnownPack>& out) {
    out.clear();
    const int count = r.varint();
    if (!r.ok || count < 0 || count > 256) return false;  // (a server knows a handful: its core pack and its data packs)
    for (int i = 0; i < count && r.ok; ++i) {
        KnownPack pack;
        pack.nameSpace = r.string();  // (26.3's KnownPack is namespace, id, version; there is no hash on the wire any more)
        pack.id = r.string();
        pack.version = r.string();
        if (pack.nameSpace.size() > 128 || pack.id.empty() || pack.id.size() > 128 || pack.version.size() > 128) return false;
        out.push_back(std::move(pack));
    }
    return r.ok;
}

void writeKnownPacks(Writer& w, const std::vector<KnownPack>& packs) {
    w.varint(static_cast<std::int32_t>(packs.size()));
    for (const KnownPack& pack : packs) {
        w.string(pack.nameSpace);
        w.string(pack.id);
        w.string(pack.version);
    }
}

bool readServerResourcePackPush(Reader& r, ServerResourcePackPush& out) {
    out = ServerResourcePackPush{};
    const Uuid id = r.uuid();
    const std::string url = r.string();
    const std::string hash = r.string();
    const bool required = r.boolean();
    const bool hasPrompt = r.boolean();
    StyledText prompt;
    if (hasPrompt && r.ok) prompt = readComponent(r);
    if (!r.ok) return false;
    // A packet that names no pack is another packet (a store_cookie, say) or one that cannot be used: either way it is not put on.
    if (!isFetchableUrl(url) || url.size() > 2048) return false;
    if (!isPackHash(hash)) return false;
    out.id = id;
    out.url = url;
    out.hash = lowerPackHash(hash);
    out.required = required;
    out.prompt = std::move(prompt);
    return true;
}

bool readServerResourcePackPop(Reader& r, ServerResourcePackPop& out) {
    out = ServerResourcePackPop{};
    const bool named = r.boolean();  // (ByteBufCodecs.optional: a boolean, then the UUID when there is one)
    if (!r.ok) return false;
    if (!named) {
        out.all = true;
        return true;
    }
    out.id = r.uuid();
    return r.ok;
}

void writeResourcePackStatus(Writer& w, const Uuid& id, ResourcePackStatus status) {
    w.uuid(id);
    w.varint(static_cast<std::int32_t>(status));
}

}  // namespace falcon::net
