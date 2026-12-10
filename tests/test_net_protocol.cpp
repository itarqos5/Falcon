// The multiplayer protocol's data: the byte reader and writer and the item stacks as the network writes them (no game data is needed).
#include "test_net_vectors.hpp"

#include "falcon/net/bytes.hpp"
#include "falcon/net/crypto.hpp"
#include "falcon/net/last_seen.hpp"
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/net/server_commands.hpp"
#include "falcon/net/session_auth.hpp"
#include "falcon/net/skin_fetcher.hpp"
#include "falcon/render/mob_renderer.hpp"
#include "falcon/net/protocol_data.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace {
int g_failures = 0;
}

#define CHECK(expr)                                                                        \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " << #expr << '\n'; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

using namespace falcon;
using namespace falcon::net;

namespace {

void test_varints() {
    for (const int v : {0, 1, 127, 128, 255, 300, 25565, 2097151, 2147483647, -1}) {
        Writer w;
        w.varint(v);
        Reader r(w.data);
        CHECK(r.varint() == v);
        CHECK(r.ok);
        CHECK(r.left() == 0);
    }
    Writer w;
    w.varint(300);
    CHECK(w.data.size() == 2);  // 300 takes two bytes
}

void test_reader_runs_out() {
    const Bytes none;
    Reader r(none);
    (void)r.i32();
    CHECK(!r.ok);  // reading past the end is an error, not a crash
}

ComponentIds ids() {
    ComponentIds c;
    c.damage = 3;
    c.enchantments = 9;
    c.customData = 20;
    c.unbreakable = 5;
    c.glintOverride = 11;
    return c;
}

void test_item_stacks() {
    {  // nothing: a count of zero is all there is
        Writer w;
        w.varint(0);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(s.isEmpty());
        CHECK(known);
        CHECK(r.left() == 0);
    }
    {  // a plain stack: five of item 123
        Writer w;
        w.varint(5);
        w.varint(123);
        w.varint(0);
        w.varint(0);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(static_cast<int>(s.item) == 123);
        CHECK(s.count == 5);
        CHECK(known);
        CHECK(r.left() == 0);
    }
    {  // components that can be read are stepped over, and the damage is kept; the removed ones are only a list of numbers
        Writer w;
        w.varint(1);
        w.varint(7);
        w.varint(4);  // four components
        w.varint(2);  // and two removed
        w.varint(3);  // damage
        w.varint(17);
        w.varint(9);  // enchantments: two of them
        w.varint(2);
        w.varint(11);
        w.varint(1);
        w.varint(12);
        w.varint(3);
        w.varint(5);  // unbreakable: a unit, which is nothing
        w.varint(20);  // custom data: an empty compound
        w.u8(10);
        w.u8(0);
        w.varint(40);  // removed
        w.varint(41);
        w.varint(99);  // after the stack: something else
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(known);
        CHECK(s.damage == 17);
        CHECK(r.varint() == 99);  // the reader stands right after the stack
    }
    {  // a component that has no known layout stops the reading and says so
        Writer w;
        w.varint(2);
        w.varint(9);
        w.varint(1);
        w.varint(0);
        w.varint(77);  // not one of the components that can be read
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(!known);
        CHECK(static_cast<int>(s.item) == 9);
        CHECK(s.count == 2);
    }
    {  // what is written (without components) reads back the same
        ItemStack s(static_cast<Item>(55), 32);
        Writer w;
        writeItemStack(w, s);
        Reader r(w.data);
        bool known = true;
        const ItemStack back = readItemStack(r, ids(), known);
        CHECK(known);
        CHECK(back.item == s.item);
        CHECK(back.count == 32);
        Writer none;
        writeItemStack(none, ItemStack());
        CHECK(none.data.size() == 1 && none.data[0] == 0);  // an empty stack is one zero
    }
}

// Which of the 18 default skins a UUID gets: Java's UUID.hashCode and Math.floorMod, worked out by hand.
void test_default_skins() {
    Uuid id{};
    CHECK(defaultSkinOf(id) == 0);  // the nil UUID hashes to 0
    id[7] = 1;                      // most significant half 1
    CHECK(defaultSkinOf(id) == 1);
    id = Uuid{};
    id[15] = 0x80;  // the least significant half 0x80 (the hash's low half is then 0x80 = 128; 128 mod 18 = 2)
    CHECK(defaultSkinOf(id) == 2);
    id = Uuid{};
    for (int i = 8; i < 16; ++i) id[static_cast<std::size_t>(i)] = 0xFF;
    id[15] = 0xFE;  // the least significant half is -2: the hash is (-1) ^ (-2) = 1
    CHECK(defaultSkinOf(id) == 1);
    id = Uuid{};
    id[12] = 0x80;  // the low half of the hash is 0x80000000, which is -2147483648 as a signed number; floorMod(-2147483648, 18) is 16
    CHECK(defaultSkinOf(id) == 16);
}

// Entity data values of the kinds whose layout is known are stepped over; one of another kind stops the reading.
void test_entity_data_skipping() {
    Writer w;
    w.u8(5);  // a byte (kind 0)
    w.varint(300);  // an int (kind 1)
    w.string("abc");  // a string (kind 4)
    w.boolean(false);  // an optional component that is absent (kind 6)
    w.boolean(true);  // an optional block position that is there (kind 11)
    w.i64(123456);
    w.varint(77);  // the marker after them all
    Reader r(w.data);
    CHECK(skipEntityDataValue(0, r));
    CHECK(skipEntityDataValue(1, r));
    CHECK(skipEntityDataValue(4, r));
    CHECK(skipEntityDataValue(6, r));
    CHECK(skipEntityDataValue(11, r));
    CHECK(r.varint() == 77);
    CHECK(!skipEntityDataValue(18, r));  // villager data: not known here
}

Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

std::string hexOf(const Bytes& b) {
    static const char* const kHex = "0123456789abcdef";
    std::string s;
    for (const std::uint8_t v : b) {
        s += kHex[v >> 4];
        s += kHex[v & 15];
    }
    return s;
}

Bytes fromHex(const std::string& s) {
    Bytes b;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(static_cast<std::uint8_t>(std::stoi(s.substr(i, 2), nullptr, 16)));
    return b;
}

// The hash a login tells the session server about: the SHA-1 as a signed hexadecimal number (the three names are the well-known examples).
void test_session_hash() {
    CHECK(hexOf(sha1(bytesOf("abc"))) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(hexOf(sha256(bytesOf("abc"))) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(minecraftDigestHex(sha1(bytesOf("Notch"))) == vectors::kNotchHash);
    CHECK(minecraftDigestHex(sha1(bytesOf("jeb_"))) == vectors::kJebHash);  // (the first bit is set: a minus sign)
    CHECK(minecraftDigestHex(sha1(bytesOf("simon"))) == vectors::kSimonHash);  // (it starts with a zero, which is left out)
    CHECK(sessionHash("Notch", {}, {}) == vectors::kNotchHash);
    // the server id, the secret and the key go in one after the other
    CHECK(sessionHash("No", bytesOf("tc"), bytesOf("h")) == vectors::kNotchHash);
}

// AES-128/CFB8 against another implementation, with the text in pieces (the stream goes on where it stopped) and back.
void test_cfb8() {
    const Bytes key = fromHex("2b7e151628aed2a6abf7158809cf4f3c"), iv = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes plain(70);
    for (std::size_t i = 0; i < plain.size(); ++i) plain[i] = static_cast<std::uint8_t>(i * 37 + 11);
    Cfb8 encrypt, decrypt;
    CHECK(encrypt.init(key.data(), iv.data()));
    CHECK(decrypt.init(key.data(), iv.data()));
    Bytes data = plain;
    encrypt.encrypt(data.data(), 1);
    encrypt.encrypt(data.data() + 1, 33);
    encrypt.encrypt(data.data() + 34, 36);
    CHECK(hexOf(data) == vectors::kCfb8Cipher);
    decrypt.decrypt(data.data(), 20);
    decrypt.decrypt(data.data() + 20, 50);
    CHECK(data == plain);
}

void test_rsa() {
    const Bytes privateKey = base64Decode(vectors::kPrivateKeyBase64), publicKey = base64Decode(vectors::kPublicKeyBase64);
    CHECK(!privateKey.empty() && !publicKey.empty());
    Bytes signature;
    std::string error;
    CHECK(rsaSign(privateKey, bytesOf("a test message that is signed"), signature, error));
    CHECK(hexOf(signature) == vectors::kSignatureHex);  // (PKCS#1 v1.5 signing gives the same bytes every time)
    CHECK(signature.size() == 256);
    {  // a chat message: the bytes the signature covers are put together the way the game does, and signed the same as by another implementation
        std::array<std::uint8_t, 16> sender{}, session{};
        for (std::size_t i = 0; i < 16; ++i) {
            sender[i] = static_cast<std::uint8_t>(i + 1);
            session[i] = static_cast<std::uint8_t>(0x80 + i);
        }
        const Bytes payload = chatSignaturePayload(sender, session, 3, 0x0123456789abcdefLL, 1700000000LL, "héllo ✓", {});
        CHECK(payload.size() == 4 + 16 + 16 + 4 + 8 + 8 + 4 + 10 + 4);  // (the text is 7 characters and 10 bytes)
        CHECK(payload[0] == 0 && payload[3] == 1);
        Bytes chatSignature;
        CHECK(rsaSign(privateKey, payload, chatSignature, error));
        CHECK(hexOf(chatSignature) == vectors::kChatSignatureHex);
        // with two messages of others seen, their signatures are in what is signed
        std::vector<std::array<std::uint8_t, 256>> seen(2);
        for (std::size_t i = 0; i < 256; ++i) {
            seen[0][i] = static_cast<std::uint8_t>(i);
            seen[1][i] = static_cast<std::uint8_t>(255 - i);
        }
        const Bytes withSeen = chatSignaturePayload(sender, session, 3, 0x0123456789abcdefLL, 1700000000LL, "héllo ✓", seen);
        CHECK(withSeen.size() == payload.size() + 2 * 256);
        Bytes seenSignature;
        CHECK(rsaSign(privateKey, withSeen, seenSignature, error));
        CHECK(hexOf(seenSignature) == vectors::kChatSignatureSeenHex);
    }
    Bytes locked;
    CHECK(rsaEncrypt(publicKey, bytesOf("0123456789abcdef"), locked, error));
    CHECK(locked.size() == 256);
    Bytes again;
    CHECK(rsaEncrypt(publicKey, bytesOf("0123456789abcdef"), again, error));
    CHECK(locked != again);  // (the padding is random)
    CHECK(!rsaEncrypt(Bytes{1, 2, 3}, bytesOf("x"), again, error));  // not a key
    if (const char* dump = std::getenv("FALCON_NET_TEST_RSA_DUMP")) {  // (for checking the lock with another implementation: the tests cannot open it)
        std::ofstream(dump) << hexOf(locked);
    }
}

void test_account_texts() {
    CHECK(base64Decode("AQID") == (Bytes{1, 2, 3}));
    CHECK(base64Decode("AQI=") == (Bytes{1, 2}));
    CHECK(base64Decode("AQ I\nD") == (Bytes{1, 2, 3}));  // (whitespace is skipped)
    CHECK(base64Decode("A*ID").empty());
    const std::string pem = "-----BEGIN RSA PRIVATE KEY-----\nAQID\nBAUG\n-----END RSA PRIVATE KEY-----\n";
    CHECK(pemBody(pem) == (Bytes{1, 2, 3, 4, 5, 6}));
    CHECK(parseIsoMillis("1970-01-01T00:00:00Z") == 0);
    CHECK(parseIsoMillis("2020-02-29T12:34:56.789012Z") == 1582979696789LL);
    CHECK(parseIsoMillis("2038-01-19T03:14:08Z") == 2147483648000LL);
    CHECK(parseIsoMillis("not a time") == -1);
    std::array<std::uint8_t, 16> id{};
    CHECK(parseUuid("069a79f4-44e9-4726-a5be-fca90e38aaf5", id));
    CHECK(id[0] == 0x06 && id[15] == 0xf5 && id[7] == 0x26);
    CHECK(uuidWithoutDashes(id) == "069a79f444e94726a5befca90e38aaf5");
    CHECK(!parseUuid("069a79f4-44e9", id));
    CHECK(!parseUuid("zz9a79f444e94726a5befca90e38aaf5", id));
    // the answer of the certificates request
    const std::string body = std::string("{\"keyPair\":{\"privateKey\":\"-----BEGIN RSA PRIVATE KEY-----\\nAQID\\n-----END RSA PRIVATE KEY-----\\n\",") +
                             "\"publicKey\":\"-----BEGIN RSA PUBLIC KEY-----\\nBAUG\\n-----END RSA PUBLIC KEY-----\\n\"}," + "\"publicKeySignature\":\"CQkJ\",\"publicKeySignatureV2\":\"BwgJ\"," +
                             "\"expiresAt\":\"2020-02-29T12:34:56.789012Z\",\"refreshedAfter\":\"2020-02-29T00:00:00Z\"}";
    ChatKeys keys;
    std::string error;
    CHECK(parseChatKeysResponse(body, keys, error));
    CHECK(keys.privateKey == (Bytes{1, 2, 3}) && keys.publicKey == (Bytes{4, 5, 6}));
    CHECK(keys.signature == (Bytes{7, 8, 9}));  // (the one that includes the player's id)
    CHECK(keys.expiresAtMillis == 1582979696789LL);
    CHECK(!parseChatKeysResponse("{}", keys, error));
}

#ifdef _WIN32
// A connection that goes encrypted in the middle: the packet that carries the key is plain, everything after it is AES-CFB8 in both directions. A thread on the other end of a
// socket on this machine plays the server with the same cipher (which is checked against another implementation above); no server is needed.
void test_encrypted_connection() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    CHECK(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    CHECK(::listen(listener, 1) == 0);
    int length = sizeof address;
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    const int port = ntohs(address.sin_port);

    const std::uint8_t secret[16] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 11, 12, 13, 14, 15, 16};
    bool serverSawKey = false, serverSawReply = false;
    std::thread server([&] {
        SOCKET c = ::accept(listener, nullptr, nullptr);
        const DWORD timeout = 5000;
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        const auto readExact = [&](std::uint8_t* out, std::size_t n) {
            std::size_t got = 0;
            while (got < n) {
                const int r = ::recv(c, reinterpret_cast<char*>(out + got), static_cast<int>(n - got), 0);
                if (r <= 0) return false;
                got += static_cast<std::size_t>(r);
            }
            return true;
        };
        std::uint8_t frame[64] = {};
        // 1: the key packet, as it is: its length, the id 1, the body
        if (!readExact(frame, 1) || frame[0] != 4 || !readExact(frame + 1, 4)) return;
        serverSawKey = frame[1] == 1 && frame[2] == 0xAA && frame[3] == 0xBB && frame[4] == 0xCC;
        // 2: from here on both ways are encrypted: the server sends a packet (id 7, "hello") ...
        Cfb8 send, receive;
        if (!send.init(secret, secret) || !receive.init(secret, secret)) return;
        std::uint8_t out[7] = {6, 7, 'h', 'e', 'l', 'l', 'o'};
        send.encrypt(out, sizeof out);
        ::send(c, reinterpret_cast<const char*>(out), sizeof out, 0);
        // ... and reads the answer (id 9, "world")
        std::uint8_t reply[7] = {};
        if (!readExact(reply, sizeof reply)) return;
        receive.decrypt(reply, sizeof reply);
        serverSawReply = reply[0] == 6 && reply[1] == 9 && std::string(reinterpret_cast<char*>(reply + 2), 5) == "world";
        ::closesocket(c);
    });

    Connection connection;
    std::string error;
    CHECK(connection.connect("127.0.0.1", port, error));
    CHECK(connection.sendAndEncrypt(1, Bytes{0xAA, 0xBB, 0xCC}, secret));
    CHECK(connection.encrypted());
    Packet packet;
    bool got = false;
    for (int i = 0; i < 500 && !got; ++i) {
        got = connection.poll(packet);
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got);
    CHECK(packet.id == 7 && std::string(packet.body.begin(), packet.body.end()) == "hello");
    connection.send(9, Bytes{'w', 'o', 'r', 'l', 'd'});
    server.join();
    connection.close();
    ::closesocket(listener);
    CHECK(serverSawKey);    // the key went out as it was, so that the server could read it
    CHECK(serverSawReply);  // and what the client sent after it was encrypted
}
#endif

// Which messages of others were seen (the game's LastSeenMessagesTracker): the ring of twenty, the bits, the checksum of the signatures, the count since the last report.
void test_last_seen() {
    LastSeenTracker tracker;
    LastSeenTracker::Update none = tracker.generateAndApplyUpdate();
    CHECK(none.offset == 0 && none.acknowledged == 0 && none.seen.empty() && none.checksum == 1);  // (the checksum of an empty list is 1)
    MessageSignature first{}, second{};
    first.fill(1);
    second.fill(2);
    CHECK(tracker.addPending(first));
    CHECK(!tracker.addPending(first));  // the same one twice counts once
    CHECK(tracker.offset() == 1);
    LastSeenTracker::Update one = tracker.generateAndApplyUpdate();
    CHECK(one.offset == 1 && one.seen.size() == 1 && one.seen[0] == first);
    CHECK(one.acknowledged == (1u << 19));  // the newest is the last of the twenty places
    CHECK(one.checksum == 32);              // worked out with another implementation (Arrays.hashCode of the bytes, then 31 * 1 + that, the low byte)
    CHECK(tracker.offset() == 0);
    CHECK(tracker.addPending(second));
    LastSeenTracker::Update two = tracker.generateAndApplyUpdate();
    CHECK(two.offset == 1 && two.seen.size() == 2 && two.seen[0] == first && two.seen[1] == second);  // the first stays acknowledged
    CHECK(two.acknowledged == ((1u << 19) | (1u << 18)));
    CHECK(two.checksum == 225);
    // twenty-one messages: the oldest falls out of the window
    LastSeenTracker many;
    for (int i = 0; i < 21; ++i) {
        MessageSignature s{};
        s.fill(static_cast<std::uint8_t>(10 + i));
        CHECK(many.addPending(s));
    }
    const LastSeenTracker::Update window = many.generateAndApplyUpdate();
    CHECK(window.offset == 21 && window.seen.size() == 20 && window.acknowledged == 0xFFFFFu);
    CHECK(window.seen[0][0] == 11 && window.seen[19][0] == 30);  // (the message 10 is gone)
}

// The skin a profile names (only a picture on the game's own texture server is followed), and an old 64x32 skin made into a 64x64 one the way the game does it.
void test_skins() {
    const auto slim = parseTexturesProperty("eyJ0aW1lc3RhbXAiOjEsInByb2ZpbGVJZCI6IngiLCJwcm9maWxlTmFtZSI6InkiLCJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2IiwibWV0YWRhdGEiOnsibW9kZWwiOiJzbGltIn19fX0=");
    CHECK(slim && slim->hash == "abc123def456" && slim->slim);
    const auto wide = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHBzOi8vdGV4dHVyZXMubWluZWNyYWZ0Lm5ldC90ZXh0dXJlLzAxMjM0NTY3ODlhYmNkZWYifX19");
    CHECK(wide && wide->hash == "0123456789abcdef" && !wide->slim);  // (no metadata: the wide model)
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly9ldmlsLmV4YW1wbGUvdGV4dHVyZS9hYmMxMjMifX19"));  // another host
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvLi4vLi4veCJ9fX0="));  // not a hash
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJDQVBFIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzIn19fQ=="));  // a cape, not a skin
    CHECK(!parseTexturesProperty("not base64 at all"));
    {  // a cape next to the skin: its hash is kept (only from the game's own texture server)
        const auto caped = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2In0sIkNBUEUiOnsidXJsIjoiaHR0cHM6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvMDEyMzQ1Njc4OWFiY2RlZiJ9fX0=");
        CHECK(caped && caped->hash == "abc123def456" && caped->capeHash == "0123456789abcdef");
        const auto foreign = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2In0sIkNBUEUiOnsidXJsIjoiaHR0cDovL2V2aWwuZXhhbXBsZS90ZXh0dXJlL2FiYzEyMyJ9fX0=");
        CHECK(foreign && foreign->capeHash.empty());
        CHECK(slim && slim->capeHash.empty());
    }

    // 64x32: every pixel is (x, y, 7) and half transparent, so that what happens to the pixels shows
    Image old;
    old.width = 64;
    old.height = 32;
    old.rgba.resize(64u * 32u * 4u);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 64; ++x) {
            unsigned char* p = &old.rgba[(static_cast<std::size_t>(y) * 64u + static_cast<std::size_t>(x)) * 4u];
            p[0] = static_cast<unsigned char>(x);
            p[1] = static_cast<unsigned char>(y);
            p[2] = 7;
            p[3] = 200;
        }
    }
    const auto at = [](const Image& image, int x, int y) { return &image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4u]; };
    const Image made = prepareSkin(old);
    CHECK(made.width == 64 && made.height == 64);
    // the right leg's top (4,16) 4x4 goes to (20,48) mirrored: its left edge ends up on the right
    CHECK(at(made, 23, 48)[0] == 4 && at(made, 23, 48)[1] == 16);
    CHECK(at(made, 20, 51)[0] == 7 && at(made, 20, 51)[1] == 19);
    // the right arm's front (44,20) 4x12 goes to (36,52) (offset -8, 32) mirrored
    CHECK(at(made, 39, 52)[0] == 44 && at(made, 39, 52)[1] == 20);
    // the base layers are opaque, the copies too; the hat area (all of it was opaque enough: 200 is not under 128) is made see-through
    CHECK(at(made, 10, 5)[3] == 255 && at(made, 30, 20)[3] == 255 && at(made, 23, 48)[3] == 255 && at(made, 40, 5)[3] == 0);
    // a hat area with a transparent pixel is left alone
    Image hatted = old;
    hatted.rgba[(static_cast<std::size_t>(3) * 64u + 40u) * 4u + 3u] = 50;
    const Image kept = prepareSkin(hatted);
    CHECK(at(kept, 41, 5)[3] == 200 && at(kept, 40, 3)[3] == 50);
    // a modern skin keeps its size and gets only the opaque base layers
    Image modern;
    modern.width = 64;
    modern.height = 64;
    modern.rgba.assign(64u * 64u * 4u, 100);
    const Image same = prepareSkin(modern);
    CHECK(same.height == 64 && at(same, 10, 5)[3] == 255 && at(same, 40, 5)[3] == 100 && at(same, 5, 40)[3] == 100);  // (the second layers keep their alpha)
    Image odd;
    odd.width = 128;
    odd.height = 128;
    odd.rgba.assign(128u * 128u * 4u, 255);
    CHECK(prepareSkin(odd).empty());  // (only the two sizes are known)
}

// The mobs that can be drawn (the table is checked against the game's files by the run that made it; here only what it says).
void test_mob_table() {
    CHECK(MobRenderer::supports("zombie") && MobRenderer::supports("pig") && MobRenderer::supports("sheep") && MobRenderer::supports("spider"));
    CHECK(MobRenderer::supports("arrow") && MobRenderer::supports("oak_boat") && MobRenderer::supports("bamboo_chest_raft"));
    CHECK(!MobRenderer::supports("item") && !MobRenderer::supports("player") && !MobRenderer::supports("painting") && !MobRenderer::supports(""));
    float width = 0.0f, height = 0.0f;
    CHECK(MobRenderer::sizeOf("zombie", width, height) && width == 0.6f && height == 1.95f);
    CHECK(MobRenderer::sizeOf("oak_boat", width, height) && width == 1.375f && height == 0.5625f);
    CHECK(!MobRenderer::sizeOf("item", width, height));
    CHECK(MobRenderer::attackable("zombie") && MobRenderer::attackable("oak_boat") && !MobRenderer::attackable("arrow") && !MobRenderer::attackable("item"));
    const std::vector<std::string> types = MobRenderer::supportedTypes();
    CHECK(types.size() > 40);
    for (std::size_t i = 0; i < types.size(); ++i) {
        for (std::size_t j = i + 1; j < types.size(); ++j) CHECK(types[i] != types[j]);  // (each type once)
    }
}

// A command tree as a server sends it, and which arguments of what is typed are messages to sign.
void test_server_commands() {
    Writer w;
    w.varint(6);
    const auto node = [&](int flags, std::vector<int> children, int redirect, const char* name, int parser) {
        w.u8(flags);
        w.varint(static_cast<std::int32_t>(children.size()));
        for (const int c : children) w.varint(c);
        if (flags & 8) w.varint(redirect);
        if ((flags & 3) != 0) w.string(name);
        if ((flags & 3) == 2) {
            w.varint(parser);
            if (parser == 6) w.u8(0);  // an entity: one or many, players or all
            if (parser == 1) {         // a float with a least and a most
                w.u8(3);
                w.f32(0.0f);
                w.f32(1.0f);
            }
        }
    };
    node(0, {1, 2}, -1, "", -1);           // 0: the root
    node(1, {3}, -1, "msg", -1);            // 1: msg
    node(1, {5}, -1, "say", -1);            // 2: say
    node(2, {4}, -1, "targets", 6);         // 3: <targets> (an entity)
    node(2 | 4, {}, -1, "message", 20);     // 4: <message>, a message
    node(2 | 4, {}, -1, "message", 20);     // 5: <message>
    w.varint(0);                            // the root is node 0
    ServerCommands commands;
    Reader r(w.data);
    CHECK(commands.read(r) && !commands.empty());
    auto args = commands.signableArguments("msg Steve hello world");
    CHECK(args.size() == 1 && args[0].name == "message" && args[0].value == "hello world");
    args = commands.signableArguments("say hi");
    CHECK(args.size() == 1 && args[0].value == "hi");
    args = commands.signableArguments("msg @a[team=red, limit=2] yo");  // a selector with a space in its brackets is one word
    CHECK(args.size() == 1 && args[0].value == "yo");
    CHECK(commands.signableArguments("msg Steve").empty());       // no message yet
    CHECK(commands.signableArguments("gamemode creative").empty());  // not in the tree
    CHECK(commands.signableArguments("").empty());
    // a tree that cannot be read leaves nothing behind
    Writer bad;
    bad.varint(2);
    bad.u8(0);
    bad.varint(1);
    bad.varint(5);  // a child that is not there... and the data ends
    Reader badReader(bad.data);
    ServerCommands none;
    CHECK(!none.read(badReader) && none.empty());
}

// A villager's offer as the network writes it (what it costs, what it gives, how often it was used, what moves the price) and the packet of several.
void test_trade_offers() {
    ComponentIds ids;
    ids.damage = 3;
    Writer w;
    w.varint(5);   // costA: the item,
    w.varint(3);   // how many,
    w.varint(0);   // no condition on its components
    w.varint(2);   // the result: how many (a stack says this first), then the item, and no components added or removed
    w.varint(9);
    w.varint(0);
    w.varint(0);
    w.boolean(true);  // costB
    w.varint(7);
    w.varint(1);
    w.varint(0);
    w.boolean(false);  // not out of stock
    w.i32(1);          // used once
    w.i32(12);         // of twelve
    w.i32(5);          // experience
    w.i32(-2);         // the price of this player
    w.f32(0.05f);
    w.i32(3);          // demand
    w.varint(99);      // something after
    Reader r(w.data);
    TradeOffer offer;
    CHECK(readTradeOffer(r, ids, offer));
    CHECK(static_cast<int>(offer.costA.item) == 5 && offer.costA.count == 3);
    CHECK(static_cast<int>(offer.result.item) == 9 && offer.result.count == 2);
    CHECK(static_cast<int>(offer.costB.item) == 7 && offer.costB.count == 1);
    CHECK(!offer.outOfStock && offer.uses == 1 && offer.maxUses == 12 && offer.xp == 5 && offer.specialPriceDiff == -2 && offer.demand == 3);
    CHECK(offer.priceMultiplier > 0.049f && offer.priceMultiplier < 0.051f);
    CHECK(r.varint() == 99);  // the reader stands right after the offer
    // a trade of one thing, with a condition on a component that can be read (the damage)
    Writer one;
    one.varint(4);
    one.varint(1);
    one.varint(1);  // one condition: the damage is 17
    one.varint(3);
    one.varint(17);
    one.varint(1);  // the result: 1 of item 8
    one.varint(8);
    one.varint(0);
    one.varint(0);
    one.boolean(false);  // no second cost
    one.boolean(true);   // out of stock
    for (int i = 0; i < 4; ++i) one.i32(0);
    one.f32(0.0f);
    one.i32(0);
    Reader oneReader(one.data);
    TradeOffer second;
    CHECK(readTradeOffer(oneReader, ids, second));
    CHECK(second.costB.isEmpty() && second.outOfStock && static_cast<int>(second.result.item) == 8);
    // a cost with a condition that cannot be read is refused (nothing more can be told after it)
    Writer bad;
    bad.varint(4);
    bad.varint(1);
    bad.varint(1);
    bad.varint(77);
    Reader badReader(bad.data);
    TradeOffer none;
    CHECK(!readTradeOffer(badReader, ids, none));
}

// The point of a click on an entity (LpVec3): what is written is read back to within the precision of 15 bits of a scale, nothing at rest is one byte, and a big one has the
// scale's second part.
void test_lp_vec3() {
    const auto roundTrip = [](double x, double y, double z, double& rx, double& ry, double& rz) {
        Writer w;
        writeLpVec3(w, x, y, z);
        Reader r(w.data);
        readLpVec3(r, rx, ry, rz);
        return w.data.size();
    };
    double x = 9, y = 9, z = 9;
    CHECK(roundTrip(0, 0, 0, x, y, z) == 1 && x == 0 && y == 0 && z == 0);
    CHECK(roundTrip(0.25, -0.5, 0.125, x, y, z) == 6);
    CHECK(std::abs(x - 0.25) < 1e-4 && std::abs(y + 0.5) < 1e-4 && std::abs(z - 0.125) < 1e-4);
    CHECK(roundTrip(-0.3, 0.7, -0.9, x, y, z) == 6 && std::abs(x + 0.3) < 1e-4 && std::abs(y - 0.7) < 1e-4 && std::abs(z + 0.9) < 1e-4);
    CHECK(roundTrip(7.5, -3.0, 0.5, x, y, z) > 6);  // scale 8: more than three, so the scale goes on in a VarInt
    CHECK(std::abs(x - 7.5) < 8 * 1e-4 && std::abs(y + 3.0) < 8 * 1e-4 && std::abs(z - 0.5) < 8 * 1e-4);
    // the bytes of a known value: (1, 0, -1) is scale 1 and packs to 32766, 16383 and 0 at bits 3, 18 and 33
    Writer one;
    writeLpVec3(one, 1.0, 0.0, -1.0);
    const std::uint64_t expected = 1ull | (32766ull << 3) | (16383ull << 18) | (0ull << 33);
    CHECK(one.data.size() == 6 && one.data[0] == (expected & 0xFF) && one.data[1] == ((expected >> 8) & 0xFF));  // (then a big-endian int of the bits from the sixteenth up)
    CHECK(one.data[2] == ((expected >> 40) & 0xFF) && one.data[3] == ((expected >> 32) & 0xFF) && one.data[4] == ((expected >> 24) & 0xFF) && one.data[5] == ((expected >> 16) & 0xFF));
}

// The components that come with items from a server: each is read to its end (the reader stands right after the stack, so the next stack in a list is where it should be),
// and the colours that decide how an item looks are kept in the stack. The layouts are the game's codecs, read from its bytecode.
void test_item_components() {
    ComponentIds ids;
    ids.damage = 1;
    ids.kinds[10] = ComponentKind::DyedColor;
    ids.kinds[11] = ComponentKind::Lore;
    ids.kinds[12] = ComponentKind::PotionContents;
    ids.kinds[13] = ComponentKind::ItemTemplateList;
    ids.kinds[14] = ComponentKind::Profile;
    ids.kinds[15] = ComponentKind::AttributeModifiers;
    ids.kinds[16] = ComponentKind::CustomModelData;
    ids.kinds[17] = ComponentKind::Tool;
    ids.kinds[18] = ComponentKind::Equippable;
    ids.kinds[19] = ComponentKind::Consumable;
    ids.kinds[20] = ComponentKind::Identifier;
    const auto text = [](Writer& w, const std::string& s) { w.string(s); };
    const auto component = [&](Writer& w, const std::string& s) {  // a text component on the network: a string tag (type 8) with its text
        w.u8(8);
        w.u8(static_cast<std::uint8_t>(s.size() >> 8));
        w.u8(static_cast<std::uint8_t>(s.size() & 0xFF));
        for (const char c : s) w.u8(static_cast<std::uint8_t>(c));
    };
    {  // dyed leather: the colour is kept
        Writer w;
        w.varint(1); w.varint(7);  // one of item 7
        w.varint(1); w.varint(0);  // one component added
        w.varint(10); w.i32(0x00A06540);
        w.varint(99);              // what follows the stack
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.tintColor == 0xA06540 && r.varint() == 99);
    }
    {  // a potion with a colour of its own, with an effect, and a name; lore; then the next stack is where it should be
        Writer w;
        w.varint(1); w.varint(8);
        w.varint(3); w.varint(0);
        w.varint(12);
        w.boolean(true); w.varint(5);                 // the potion
        w.boolean(true); w.i32(0x112233);             // its own colour
        w.varint(1);                                  // one effect: number, amplifier, duration, three flags, nothing hidden
        w.varint(3); w.varint(0); w.varint(600); w.boolean(false); w.boolean(true); w.boolean(true); w.boolean(false);
        w.boolean(true); text(w, "custom");           // a name
        w.varint(11); w.varint(2); component(w, "line one"); component(w, "line two");  // the lore
        w.varint(20); text(w, "minecraft:thing");     // an item model
        w.varint(99);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.tintColor == 0x112233 && r.varint() == 99);
    }
    {  // items inside an item (a bundle's), a head with a profile, attribute modifiers, custom model data, a tool and an equippable piece
        Writer w;
        w.varint(2); w.varint(9);
        w.varint(6); w.varint(0);  // six components
        w.varint(13); w.varint(1); w.varint(4); w.varint(3); w.varint(1); w.varint(0); w.varint(10); w.i32(0x00FF0000);  // one thing inside: dyed red
        w.varint(14); w.boolean(true); for (int i = 0; i < 16; ++i) w.u8(static_cast<std::uint8_t>(i)); text(w, "Notch"); w.varint(1); text(w, "textures"); text(w, "e30="); w.boolean(false);
        w.boolean(false); w.boolean(false); w.boolean(false); w.boolean(false);  // (no skin pictures of its own, no arm model)
        w.varint(15); w.varint(1); w.varint(3); text(w, "minecraft:base_attack_damage"); w.u8(0x40); for (int i = 0; i < 7; ++i) w.u8(0); w.varint(0); w.varint(1); w.varint(0);
        w.varint(16); w.varint(1); w.u8(0x3F); w.u8(0x80); w.u8(0); w.u8(0); w.varint(0); w.varint(1); text(w, "red"); w.varint(0);
        w.varint(17); w.varint(1); w.varint(2); w.varint(8); w.boolean(true); w.f32(5.0f); w.boolean(false); w.f32(1.0f); w.varint(1); w.boolean(true);
        w.varint(18); w.varint(5); w.varint(3); w.boolean(false); w.boolean(false); w.boolean(false); for (int i = 0; i < 5; ++i) w.boolean(i == 0); w.varint(2);
        w.varint(99);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.count == 2 && r.varint() == 99);
        CHECK(r.ok);
    }
    {  // a type that is not known stops the reading, and says so
        Writer w;
        w.varint(1); w.varint(7);
        w.varint(1); w.varint(0);
        w.varint(77);  // no such type in the table
        Reader r(w.data);
        bool known = true;
        (void)readItemStack(r, ids, known);
        CHECK(!known);
    }
    CHECK(componentKindOf("minecraft:dyed_color") == ComponentKind::DyedColor && componentKindOf("lore") == ComponentKind::Lore && componentKindOf("minecraft:no_such") == ComponentKind::Unknown);
}

}  // namespace

// A chunk as a server sends it: the blocks and the biomes of each section are paletted containers, and the biome numbers are the server's own registry (the order of the names it
// sends in its registry_data packet). The biomes are what colours the grass, the leaves and the water, so they have to come out as Falcon's own biome numbers.
void test_chunk_biomes() {
    auto chunkBody = [](int grassState, int serverBiome, int sectionCount = kSectionCount) {
        Writer sections;
        for (int s = 0; s < sectionCount; ++s) {
            const bool solid = s == 0 && grassState != 0;
            sections.i16(solid ? 4096 : 0);  // the blocks that are not air
            sections.i16(0);                 // and the fluids
            sections.u8(0);                  // a single value, no palette and no packed data
            sections.varint(solid ? grassState : 0);
            sections.u8(0);                  // the biomes, the same way
            sections.varint(serverBiome);
        }
        Writer body;
        body.varint(0);  // no heightmaps
        body.varint(static_cast<std::int32_t>(sections.data.size()));
        body.raw(sections.data);
        return body.data;
    };

    std::vector<std::uint16_t> biomes(8, 0);
    biomes[7] = 42;  // the server's biome 7 is Falcon's 42 (a name both registries have)
    {
        const Bytes body = chunkBody(9, 7);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, &biomes, error);
        if (chunk == nullptr) std::cerr << "biome chunk: " << error << '\n';
        CHECK(chunk != nullptr);
        CHECK(error.empty());
        CHECK(chunk && chunk->sections[0] != nullptr);            // the grass
        CHECK(chunk && chunk->sections[0]->at(0, 0, 0) == static_cast<Block>(9));
        CHECK(chunk && chunk->sections[1] == nullptr);            // air
        CHECK(chunk && chunk->biomes != nullptr);
        CHECK(chunk && chunk->biomes->at(0, kMinY, 0) == 42);     // the first cell of the first section
        CHECK(chunk && chunk->biomes->at(15, kMinY + 63, 15) == 42);  // the last one of the section above
        CHECK(chunk && chunk->biomes->at(0, 200, 0) == 42);       // and the top of the world
    }
    {   // a biome the two registries do not share keeps the first of Falcon's (the file the colours come from is not empty)
        std::vector<std::uint16_t> partial(8, 0);
        const Bytes body = chunkBody(0, 3);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, &partial, error);
        CHECK(chunk != nullptr);
        CHECK(chunk && chunk->biomes != nullptr);
        CHECK(chunk && chunk->biomes->at(4, 4, 4) == 0);
    }
    {   // no table at all (a server that sent no biome registry): still a chunk, with no colour of its own
        const Bytes body = chunkBody(9, 7);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, nullptr, error);
        CHECK(chunk != nullptr);
        CHECK(chunk && chunk->biomes != nullptr);
    }
    {   // cut short: the sections cannot be read, and nothing is made up
        const Bytes body = chunkBody(9, 7, kSectionCount - 1);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, &biomes, error);
        CHECK(chunk == nullptr);
        CHECK(!error.empty());
    }
}

// The light a server sends with a chunk: four masks and then a layer of 2048 bytes for each bit that is set, the sky's layers all before the block light's.
void test_chunk_light() {
    Writer w;
    // the sky: the layer below the world (index 0, skipped), the first two sections of the world and the last one. The block light: nothing sent, the first and the last
    // section called empty.
    const std::uint64_t skySent = (1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << kSectionCount);
    w.varint(1);
    w.i64(static_cast<std::int64_t>(skySent));
    w.varint(0);  // no block light sent
    w.varint(0);  // no empty sky layers
    const std::uint64_t blockEmpty = (1ull << 1) | (1ull << kSectionCount);
    w.varint(1);
    w.i64(static_cast<std::int64_t>(blockEmpty));
    for (const int v : {0x00, 0xFF, 0x5A, 0x11}) {  // (in the order of the bits: below the world, section 0, section 1, the last)
        for (int i = 0; i < 2048; ++i) w.u8(v);
    }
    Reader r(w.data);
    ChunkLightPatch patch;
    CHECK(readLight(r, patch));
    CHECK(r.left() == 0);
    CHECK(!patch.empty());
    CHECK(patch.skyState[0] == ChunkLightPatch::kSent && patch.sky[0] && patch.sky[0]->get(0) == 15);
    CHECK(patch.skyState[1] == ChunkLightPatch::kSent && patch.sky[1] && patch.sky[1]->get(0) == 10);  // (0x5A: the low nibble comes first)
    const auto last = static_cast<std::size_t>(kSectionCount - 1);
    CHECK(patch.skyState[last] == ChunkLightPatch::kSent && patch.sky[last] && patch.sky[last]->get(0) == 1);
    CHECK(patch.skyState[2] == ChunkLightPatch::kUnchanged);  // (a section the packet says nothing about keeps its light)
    CHECK(patch.blockState[0] == ChunkLightPatch::kDark && patch.blockState[last] == ChunkLightPatch::kDark);
    CHECK(patch.blockState[2] == ChunkLightPatch::kUnchanged);
    ChunkLight light;
    patch.applyTo(light);
    CHECK(light.sky[0] && light.sky[0]->get(0) == 15);
    CHECK(light.sky[2] == nullptr && light.skyFill[2] == 0);
    CHECK(light.blockFill[0] == 0);  // an empty layer is dark
    {   // a later update that names one section touches only that one: the sky the chunk had stays
        Writer u;
        u.varint(0);  // no sky layers in it
        u.varint(1);
        u.i64(static_cast<std::int64_t>(1ull << 1));  // the block light of the first section
        u.varint(0);
        u.varint(0);
        for (int i = 0; i < 2048; ++i) u.u8(0x77);
        Reader ur(u.data);
        ChunkLightPatch update;
        CHECK(readLight(ur, update));
        CHECK(update.skyState[0] == ChunkLightPatch::kUnchanged);
        update.applyTo(light);
        CHECK(light.sky[0] && light.sky[0]->get(0) == 15);  // (the sky is what it was)
        CHECK(light.block[0] && light.block[0]->get(0) == 7);
    }
    {   // cut short: a layer that is not all there
        const Bytes body(w.data.begin(), w.data.end() - 100);
        Reader cut(body);
        ChunkLightPatch broken;
        CHECK(!readLight(cut, broken));
    }
}

namespace {

// A text component as the network writes one: a compound with a single "text" string (readComponent can read it).
void writeComponent(Writer& w, const std::string& text) {
    w.u8(10);  // a compound
    w.u8(8);   // and a string
    w.i16(4);
    for (const char c : std::string("text")) w.u8(static_cast<unsigned char>(c));
    w.i16(static_cast<int>(text.size()));
    for (const char c : text) w.u8(static_cast<unsigned char>(c));
    w.u8(0);  // the end of the compound
}

Uuid uuidOf(int n) {
    Uuid id{};
    id[15] = static_cast<std::uint8_t>(n);
    return id;
}

// The packets of the server's on-screen lists (boss bars, titles, the action bar, the tab list, the scoreboard and its teams), fed through
// injectPlayPacket as a server would send them. No connection and no game data: the minimal block registry is all the client asks for.
void test_server_lists() {
    const auto registry = BlockRegistry::makeMinimal();
    MultiplayerClient client(*registry);
    RemoteHandler h;  // (nothing of the world is followed here)
    const Uuid first = uuidOf(1), second = uuidOf(2);

    {  // a boss bar is added, changed part by part, and removed; a second one keeps the order the server added them in
        Writer w;
        w.uuid(first);
        w.varint(0);  // add
        writeComponent(w, "Ender Dragon");
        w.f32(0.5f);
        w.varint(2);  // red
        w.varint(1);  // six notches
        w.u8(3);      // darken the sky and the dragon's music
        client.injectPlayPacket(9, w.data, h);
        CHECK(client.bossBars().size() == 1);
        if (!client.bossBars().empty()) {
            const BossBar& bar = client.bossBars().front();
            CHECK(bar.id == first);
            CHECK(plainText(bar.name) == "Ender Dragon");
            CHECK(bar.progress == 0.5f);
            CHECK(bar.color == 2);
            CHECK(bar.overlay == 1);
            CHECK(bar.flags == 3);
        }
        w = Writer{};
        w.uuid(second);
        w.varint(0);
        writeComponent(w, "Boss");
        w.f32(1.0f);
        w.varint(0);
        w.varint(0);
        w.u8(0);
        client.injectPlayPacket(9, w.data, h);
        CHECK(client.bossBars().size() == 2);
        CHECK(client.bossBars()[0].id == first);
        CHECK(client.bossBars()[1].id == second);
        w = Writer{};
        w.uuid(first);
        w.varint(2);  // update health
        w.f32(0.75f);
        client.injectPlayPacket(9, w.data, h);
        CHECK(client.bossBars()[0].progress == 0.75f);
        w = Writer{};
        w.uuid(first);
        w.varint(3);  // update title
        writeComponent(w, "Renamed");
        client.injectPlayPacket(9, w.data, h);
        CHECK(plainText(client.bossBars()[0].name) == "Renamed");
        w = Writer{};
        w.uuid(first);
        w.varint(4);  // update style
        w.varint(5);
        w.varint(2);
        client.injectPlayPacket(9, w.data, h);
        CHECK(client.bossBars()[0].color == 5);
        CHECK(client.bossBars()[0].overlay == 2);
        w = Writer{};
        w.uuid(first);
        w.varint(5);  // update properties
        w.u8(4);
        client.injectPlayPacket(9, w.data, h);
        CHECK(client.bossBars()[0].flags == 4);
        w = Writer{};
        w.uuid(first);
        w.varint(1);  // remove
        client.injectPlayPacket(9, w.data, h);
        CHECK(client.bossBars().size() == 1);
        CHECK(client.bossBars()[0].id == second);
        w = Writer{};
        w.uuid(first);
        w.varint(2);
        w.f32(0.1f);
        client.injectPlayPacket(9, w.data, h);  // (a bar that is not there: nothing happens)
        CHECK(client.bossBars().size() == 1);
    }

    {  // a title: the game's times, the server's times, where the animation is, and clearing
        Writer w;
        writeComponent(w, "Hello");
        client.injectPlayPacket(116, w.data, h);
        CHECK(plainText(client.title().title) == "Hello");
        CHECK(client.title().fadeIn == 10);
        CHECK(client.title().stay == 70);
        CHECK(client.title().fadeOut == 20);
        CHECK(client.title().ticksLeft == 100);
        CHECK(client.title().elapsed == 0);
        client.tick();
        CHECK(client.title().ticksLeft == 99);
        w = Writer{};
        w.i32(5);
        w.i32(10);
        w.i32(15);
        client.injectPlayPacket(117, w.data, h);
        CHECK(client.title().fadeIn == 5 && client.title().stay == 10 && client.title().fadeOut == 15);
        CHECK(client.title().ticksLeft == 29);  // (thirty ticks of animation, one of them spent)
        w = Writer{};
        writeComponent(w, "World");
        client.injectPlayPacket(114, w.data, h);
        CHECK(plainText(client.title().subtitle) == "World");
        CHECK(client.title().ticksLeft == 29);  // (a subtitle does not restart the title)
        w = Writer{};
        w.boolean(false);  // clear_titles: fade out from here
        client.injectPlayPacket(14, w.data, h);
        CHECK(client.title().ticksLeft == 15);  // (15 ticks left: the fade out itself)
        for (int i = 0; i < 15; ++i) client.tick();
        CHECK(client.title().ticksLeft == 0);
        CHECK(client.title().title.empty());
        CHECK(client.title().subtitle.empty());
        w = Writer{};
        writeComponent(w, "Again");
        client.injectPlayPacket(116, w.data, h);
        CHECK(client.title().fadeIn == 10 && client.title().stay == 70 && client.title().fadeOut == 20);  // (a new title puts the times back)
        CHECK(client.title().ticksLeft == 100);
        w = Writer{};
        w.boolean(true);  // clear_titles: gone at once
        client.injectPlayPacket(14, w.data, h);
        CHECK(client.title().ticksLeft == 0);
        CHECK(client.title().title.empty());
    }

    {  // the action bar: sixty ticks, replaced by the next one, and set by either of the two packets
        Writer w;
        writeComponent(w, "Picked up");
        client.injectPlayPacket(89, w.data, h);
        CHECK(plainText(client.actionBar().component) == "Picked up");
        CHECK(client.actionBar().ticksLeft == 60);
        for (int i = 0; i < 59; ++i) client.tick();
        CHECK(client.actionBar().ticksLeft == 1);
        client.tick();
        CHECK(client.actionBar().ticksLeft == 0);
        w = Writer{};
        writeComponent(w, "Overlay");
        w.boolean(true);  // system_chat as an overlay message: the action bar
        client.injectPlayPacket(124, w.data, h);
        CHECK(plainText(client.actionBar().component) == "Overlay");
        CHECK(client.actionBar().ticksLeft == 60);
        w = Writer{};
        writeComponent(w, "Chat line");
        w.boolean(false);  // (a chat line leaves the action bar alone)
        client.injectPlayPacket(124, w.data, h);
        CHECK(plainText(client.actionBar().component) == "Overlay");
    }

    {  // the tab list: the header and the footer, and one player added and removed
        Writer w;
        writeComponent(w, "Header");
        writeComponent(w, "Footer");
        client.injectPlayPacket(125, w.data, h);
        CHECK(plainText(client.tabListState().header) == "Header");
        CHECK(plainText(client.tabListState().footer) == "Footer");
        w = Writer{};
        w.u8(0x01 | 0x04 | 0x08 | 0x10 | 0x20 | 0x40 | 0x80);  // add, game mode, listed, latency, display name, order, hat
        w.varint(1);
        w.uuid(first);
        w.string("Alex");
        w.varint(0);  // no properties
        w.varint(1);  // creative
        w.boolean(true);
        w.varint(42);
        w.boolean(true);
        writeComponent(w, "Alex!");
        w.varint(7);
        w.boolean(false);
        client.injectPlayPacket(71, w.data, h);
        const TabEntry* entry = client.tabEntry(first);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            CHECK(entry->name == "Alex");
            CHECK(entry->gameMode == 1);
            CHECK(entry->listed);
            CHECK(entry->latency == 42);
            CHECK(plainText(entry->display) == "Alex!");
            CHECK(entry->order == 7);
            CHECK(!entry->hat);
        }
        CHECK(client.tabListState().entries.size() == 1);
        w = Writer{};
        w.varint(1);
        w.uuid(first);
        client.injectPlayPacket(70, w.data, h);
        CHECK(client.tabEntry(first) == nullptr);
        CHECK(client.tabListState().entries.empty());
    }

    {  // the scoreboard: an objective, its scores in the sidebar's order, a score's own name and number format, and removing it
        Writer w;
        w.string("obj");
        w.u8(0);  // create
        writeComponent(w, "Sidebar");
        w.varint(0);     // an integer
        w.boolean(false);  // no number format of its own
        client.injectPlayPacket(108, w.data, h);
        const auto score = [&client, &h](const std::string& owner, int value, const char* name, const char* fixed) {
            Writer s;
            s.string(owner);
            s.string("obj");
            s.varint(value);
            s.boolean(name != nullptr);
            if (name != nullptr) writeComponent(s, name);
            s.boolean(fixed != nullptr);
            if (fixed != nullptr) {
                s.varint(2);  // a fixed text
                writeComponent(s, fixed);
            }
            client.injectPlayPacket(112, s.data, h);
        };
        score("A", 10, nullptr, nullptr);
        score("B", 30, "Bee", "#30");
        score("C", 10, nullptr, nullptr);
        w = Writer{};
        w.varint(1);
        w.string("obj");
        client.injectPlayPacket(100, w.data, h);
        CHECK(client.sidebarObjective() == "obj");
        CHECK(client.displayObjective(1) != nullptr && *client.displayObjective(1) == "obj");
        CHECK(client.displayObjective(0) == nullptr);
        const std::vector<ScoreEntry> sidebar = client.sidebarScores();
        CHECK(sidebar.size() == 3);
        if (sidebar.size() == 3) {
            CHECK(sidebar[0].owner == "B" && sidebar[0].value == 30);  // (the highest first)
            CHECK(sidebar[1].owner == "A" && sidebar[1].value == 10);  // (a tie by name)
            CHECK(sidebar[2].owner == "C");
        }
        const auto objective = client.objectives().find("obj");
        CHECK(objective != client.objectives().end());
        if (objective != client.objectives().end()) {
            CHECK(plainText(objective->second.display) == "Sidebar");
            const auto bee = objective->second.scores.find("B");
            CHECK(bee != objective->second.scores.end());
            if (bee != objective->second.scores.end()) {
                CHECK(bee->second.hasDisplayName);
                CHECK(plainText(bee->second.displayName) == "Bee");
                CHECK(bee->second.numberFormat.kind == 2);
                CHECK(plainText(bee->second.numberFormat.text) == "#30");
            }
        }
        w = Writer{};
        w.string("A");
        w.boolean(true);
        w.string("obj");
        client.injectPlayPacket(80, w.data, h);  // reset one score
        CHECK(client.sidebarScores().size() == 2);
        w = Writer{};
        w.string("C");
        w.boolean(false);
        client.injectPlayPacket(80, w.data, h);  // reset a score in every objective
        CHECK(client.sidebarScores().size() == 1);
        w = Writer{};
        w.string("obj");
        w.u8(2);  // update the display text, and keep the scores
        writeComponent(w, "Sidebar 2");
        w.varint(0);
        w.boolean(false);
        client.injectPlayPacket(108, w.data, h);
        CHECK(client.sidebarScores().size() == 1);
        w = Writer{};
        w.string("obj");
        w.u8(1);  // remove the objective
        client.injectPlayPacket(108, w.data, h);
        CHECK(client.objectives().empty());
        CHECK(client.sidebarObjective().empty());
        CHECK(client.displayObjective(1) == nullptr);
        CHECK(client.sidebarScores().empty());
    }

    {  // a team: its name, display name, prefix, suffix, colour, flags, rules and members; and the change and removal of it
        Writer w;
        w.string("red");
        w.u8(0);  // create
        writeComponent(w, "Red Team");
        writeComponent(w, "[");
        writeComponent(w, "]");
        w.varint(1);      // name tags: never
        w.varint(2);      // bodies: push other teams
        w.varint(12);     // red
        w.u8(3);          // friendly fire, and teammates who are invisible can be seen
        w.varint(2);
        w.string("Alex");
        w.string("Steve");
        client.injectPlayPacket(111, w.data, h);
        const auto team = client.teams().find("red");
        CHECK(team != client.teams().end());
        if (team != client.teams().end()) {
            CHECK(plainText(team->second.displayName) == "Red Team");
            CHECK(plainText(team->second.prefix) == "[");
            CHECK(plainText(team->second.suffix) == "]");
            CHECK(team->second.color == 12);
            CHECK(team->second.nameTagVisibility == "never");
            CHECK(team->second.collisionRule == "pushOtherTeams");
            CHECK(team->second.friendlyFlags == 3);
            CHECK(team->second.members.size() == 2);
        }
        CHECK(client.teamOfPlayer("Alex") != nullptr);
        w = Writer{};
        w.string("red");
        w.u8(3);  // add a member
        w.varint(1);
        w.string("Herobrine");
        client.injectPlayPacket(111, w.data, h);
        CHECK(client.teams().at("red").members.size() == 3);
        w = Writer{};
        w.string("red");
        w.u8(4);  // remove a member
        w.varint(1);
        w.string("Alex");
        client.injectPlayPacket(111, w.data, h);
        CHECK(client.teams().at("red").members.size() == 2);
        CHECK(client.teamOfPlayer("Alex") == nullptr);
        w = Writer{};
        w.string("red");
        w.u8(2);  // update
        writeComponent(w, "Red 2");
        writeComponent(w, "!");
        writeComponent(w, "?");
        w.varint(3);
        w.varint(3);
        w.varint(1);  // blue
        w.u8(1);
        client.injectPlayPacket(111, w.data, h);
        CHECK(plainText(client.teams().at("red").displayName) == "Red 2");
        CHECK(plainText(client.teams().at("red").prefix) == "!");
        CHECK(client.teams().at("red").color == 1);
        CHECK(client.teams().at("red").collisionRule == "pushOwnTeam");
        CHECK(client.teams().at("red").friendlyFlags == 1);
        CHECK(client.teams().at("red").members.size() == 2);  // (an update leaves the members alone)
        w = Writer{};
        w.string("red");
        w.u8(1);  // remove the team
        client.injectPlayPacket(111, w.data, h);
        CHECK(client.teams().empty());
        CHECK(client.teamOfPlayer("Steve") == nullptr);
    }
}

}  // namespace

int main() {
    test_varints();
    test_reader_runs_out();
    test_item_stacks();
    test_default_skins();
    test_entity_data_skipping();
    test_session_hash();
    test_cfb8();
    test_rsa();
    test_account_texts();
    test_last_seen();
    test_skins();
    test_mob_table();
    test_server_commands();
    test_trade_offers();
    test_lp_vec3();
    test_item_components();
    test_chunk_biomes();
    test_chunk_light();
    test_server_lists();
#ifdef _WIN32
    test_encrypted_connection();
#endif
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "net protocol tests passed\n";
    return 0;
}
