// Falcon's own mods (mods/wasm/): the manifest in a module's custom section, the sandbox checks read from the bytes, and - with a WebAssembly runtime in the build - a whole
// mod that the test builds from bytes: it registers a block and a key, draws a line of HUD text, and is switched off and on again.
//
// The module is written here by hand (no C or Rust toolchain, nothing to download): a section writer a dozen lines long, and a body that is a straight line of calls.
#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/manifest.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/mods/wasm/module_file.hpp"
#include "falcon/mods/wasm/runtime.hpp"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (false)

// ---- a .wasm written by hand ---------------------------------------------------------------------------------------------------------

using Bytes = std::vector<std::uint8_t>;

void uleb(Bytes& out, std::uint32_t value) {
    do {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
        value >>= 7;
        if (value != 0) byte |= 0x80u;
        out.push_back(byte);
    } while (value != 0);
}

void sleb(Bytes& out, std::int32_t value) {  // (only small values are needed here)
    bool more = true;
    while (more) {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7F);
        value >>= 7;
        more = !((value == 0 && (byte & 0x40) == 0) || (value == -1 && (byte & 0x40) != 0));
        if (more) byte |= 0x80u;
        out.push_back(byte);
    }
}

void f32(Bytes& out, float value) {
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    out.push_back(static_cast<std::uint8_t>(bits & 0xFF));
    out.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((bits >> 24) & 0xFF));
}

void string(Bytes& out, const std::string& text) {
    uleb(out, static_cast<std::uint32_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

// One section: its id, its length, its contents.
void section(Bytes& out, std::uint8_t id, const Bytes& contents) {
    out.push_back(id);
    uleb(out, static_cast<std::uint32_t>(contents.size()));
    out.insert(out.end(), contents.begin(), contents.end());
}

// The import type of every host function the test module uses: register_block is (i32,i32,f32,f32,i32,i32)->i32, hud_text and register_key are i32s -> i32.
Bytes funcType(const Bytes& params) {
    Bytes type;
    type.push_back(0x60);  // func
    uleb(type, static_cast<std::uint32_t>(params.size()));
    for (const std::uint8_t param : params) type.push_back(param);
    uleb(type, 1);        // one result
    type.push_back(0x7F);  // i32
    return type;
}

constexpr std::uint8_t kI32 = 0x7F, kF32 = 0x7D;

struct Import {
    const char* module;
    const char* name;
    std::uint32_t type;
};

// The module the tests use. `body` decides what it does; `manifest` (JSON) goes in its falcon.mod custom section when it is not empty.
const char* const kBlockName = "test_block";        // data segment at 0
const char* const kHudText = "Hello from a mod";    // at 16
const char* const kKeyName = "key.test.one";         // at 40
const char* const kKeyCategory = "key.categories.misc";  // at 64

// The four strings the module's data segments hold, named once so that their lengths are never hand-counted.
Bytes buildModule(const std::string& manifest, const Bytes& body, const std::vector<Import>& imports, bool declareMemory = true, bool withStart = false) {
    Bytes out{0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};  // "\0asm", version 1

    // types: 0 = (i32,i32,i32)->i32 (the export), then one per import kind the test uses
    Bytes types;
    uleb(types, 4);
    const Bytes eventType = funcType({kI32, kI32, kI32});
    types.insert(types.end(), eventType.begin(), eventType.end());
    const Bytes blockType = funcType({kI32, kI32, kF32, kF32, kI32, kI32});
    types.insert(types.end(), blockType.begin(), blockType.end());
    const Bytes seven = funcType({kI32, kI32, kI32, kI32, kI32, kI32, kI32});
    types.insert(types.end(), seven.begin(), seven.end());
    const Bytes six = funcType({kI32, kI32, kI32, kI32, kI32, kI32});  // register_key
    types.insert(types.end(), six.begin(), six.end());
    section(out, 1, types);

    Bytes importSection;
    uleb(importSection, static_cast<std::uint32_t>(imports.size()));
    for (const Import& entry : imports) {
        string(importSection, entry.module);
        string(importSection, entry.name);
        importSection.push_back(0x00);  // a function
        uleb(importSection, entry.type);
    }
    section(out, 2, importSection);

    Bytes functions;
    uleb(functions, 1);
    uleb(functions, 0);  // the export's type
    section(out, 3, functions);

    if (declareMemory) {
        Bytes memory;
        uleb(memory, 1);
        memory.push_back(0x01);  // (it has a maximum)
        uleb(memory, 1);         // 1 page now
        uleb(memory, 1);         // 1 page at most
        section(out, 5, memory);
    }

    Bytes exports;
    uleb(exports, 1);
    string(exports, "falcon_on_event");
    exports.push_back(0x00);                            // a function
    uleb(exports, static_cast<std::uint32_t>(imports.size()));  // (the imports come first in the function index space)
    section(out, 7, exports);

    if (withStart) {
        Bytes start;
        uleb(start, 0);  // the first function runs at load
        section(out, 8, start);
    }

    // The body: no locals, the instructions, then end.
    Bytes code;
    uleb(code, 1);  // one body
    Bytes entry{0x00};  // no locals
    entry.insert(entry.end(), body.begin(), body.end());
    uleb(code, static_cast<std::uint32_t>(entry.size()));
    code.insert(code.end(), entry.begin(), entry.end());
    section(out, 10, code);

    // The data segments: three strings the body points at.
    Bytes data;
    uleb(data, 4);
    const auto segment = [&data](std::uint32_t at, const std::string& text) {
        data.push_back(0x00);  // the memory at index 0
        data.push_back(0x41);  // i32.const
        sleb(data, static_cast<std::int32_t>(at));
        data.push_back(0x0B);  // end of the offset expression
        uleb(data, static_cast<std::uint32_t>(text.size()));
        data.insert(data.end(), text.begin(), text.end());
    };
    segment(0, kBlockName);
    segment(16, kHudText);
    segment(40, kKeyName);
    segment(64, kKeyCategory);
    section(out, 11, data);

    if (!manifest.empty()) {
        Bytes custom;
        string(custom, falcon::wasm::kManifestSection);
        custom.insert(custom.end(), manifest.begin(), manifest.end());
        section(out, 0, custom);
    }
    return out;
}

// i32.const / call / drop, the three instructions the test body needs.
void pushI32(Bytes& body, std::int32_t value) {
    body.push_back(0x41);
    sleb(body, value);
}
void pushF32(Bytes& body, float value) {
    body.push_back(0x43);
    f32(body, value);
}
void call(Bytes& body, std::uint32_t index) {
    body.push_back(0x10);
    uleb(body, index);
}
void drop(Bytes& body) { body.push_back(0x1A); }

const char* kManifest = R"({"id":"testmod","name":"Test Mod","version":"1.0.0","author":"Falcon","description":"A mod built from bytes.",
                             "api_version":1,"permissions":["registry","hud","keys"]})";

// The body every event runs: register a block and a key, and draw a line. Straight-line code, so it needs no control flow at all.
Bytes goodBody() {
    Bytes body;
    pushI32(body, 0);   // kBlockName
    pushI32(body, static_cast<std::int32_t>(std::strlen(kBlockName)));
    pushF32(body, 2.0f);  // hardness
    pushF32(body, 3.0f);  // resistance
    pushI32(body, 0);    // light
    pushI32(body, 0);    // flags
    call(body, 0);       // falcon.register_block
    drop(body);
    pushI32(body, 40);  // kKeyName
    pushI32(body, static_cast<std::int32_t>(std::strlen(kKeyName)));
    pushI32(body, 64);  // kKeyCategory
    pushI32(body, static_cast<std::int32_t>(std::strlen(kKeyCategory)));
    pushI32(body, 71);   // GLFW_KEY_G
    pushI32(body, 0);    // not a mouse button
    call(body, 1);       // falcon.register_key
    drop(body);
    pushI32(body, 1);    // centred
    pushI32(body, 10);   // x
    pushI32(body, 10);   // y
    pushI32(body, -1);   // white
    pushI32(body, 1);    // with a shadow
    pushI32(body, 16);  // kHudText
    pushI32(body, static_cast<std::int32_t>(std::strlen(kHudText)));
    call(body, 2);       // falcon.hud_text
    drop(body);
    pushI32(body, 0);    // the event's answer
    body.push_back(0x0B);  // end
    return body;
}

// A body that traps: `unreachable`, which is what a broken mod does (a panic, a bad index, a division by zero).
Bytes trapBody() {
    Bytes body;
    body.push_back(0x00);  // unreachable
    pushI32(body, 0);
    body.push_back(0x0B);
    return body;
}

void writeFile(const fs::path& file, const Bytes& bytes) {
    std::error_code ignored;
    fs::create_directories(file.parent_path(), ignored);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// ---- the manifest -------------------------------------------------------------------------------------------------------------------

void testManifest() {
    using namespace falcon::wasm;
    std::string error;
    const auto manifest = parseManifest(std::string(kManifest), error);
    CHECK(manifest.has_value() && error.empty());
    if (manifest) {
        CHECK(manifest->id == "testmod" && manifest->name == "Test Mod" && manifest->version == "1.0.0" && manifest->author == "Falcon");
        CHECK(manifest->apiVersion == 1 && (manifest->permissionBits & kPermRegistry) != 0 && (manifest->permissionBits & kPermHud) != 0);
        CHECK((manifest->permissionBits & kPermWorld) == 0);  // (it did not ask for the world)
        CHECK(manifest->unknownPermissions.empty());
    }
    // A permission this client does not know is kept aside, not granted.
    const auto newer = parseManifest(R"({"id":"x","api_version":1,"permissions":["world","telepathy"]})", error);
    CHECK(newer.has_value() && newer->unknownPermissions == std::vector<std::string>{"telepathy"});
    CHECK(newer && (newer->permissionBits & kPermWorld) != 0 && (newer->permissionBits & ~kPermWorld) == 0);

    // Refused: no id, a bad id, no api_version, not JSON.
    CHECK(!parseManifest("not json", error).has_value());
    CHECK(!parseManifest(R"({"api_version":1})", error).has_value());
    CHECK(!parseManifest(R"({"id":"Has Spaces","api_version":1})", error).has_value());
    CHECK(!parseManifest(R"({"id":"ok"})", error).has_value());
    CHECK(parseManifest(R"({"id":"ok","api_version":99})", error).has_value());  // (parsed here: a newer version is refused when it is loaded)

    CHECK(isValidModId("examplemod") && isValidModId("a_b.c-d1") && !isValidModId("") && !isValidModId("Upper") && !isValidModId("with space"));
    CHECK(permissionBit("world") == kPermWorld && permissionBit("telepathy") == 0);
    CHECK(permissionNames(kPermHud | kPermKeys) == (std::vector<std::string>{"hud", "keys"}));
}

// ---- the sandbox, from the bytes ----------------------------------------------------------------------------------------------------

void testSandbox() {
    using namespace falcon::wasm;
    const SandboxLimits limits;
    const std::vector<std::string> host = {"register_block", "register_key", "hud_text"};

    // A module that only imports falcon's functions: it may run.
    const Bytes good = buildModule(kManifest, goodBody(), {{"falcon", "register_block", 1}, {"falcon", "register_key", 3}, {"falcon", "hud_text", 2}});
    const ModuleFile info = inspectModule(good);
    CHECK(info.error.empty());
    CHECK(info.imports.size() == 3 && info.imports[0].module == "falcon" && info.imports[0].name == "register_block");
    CHECK(info.hasMemory && info.memoryPagesMin == 1 && info.memoryPagesMax == 1);
    CHECK(!info.hasStart);
    CHECK(info.exports == std::vector<std::string>{"falcon_on_event"});
    CHECK(!info.manifestJson.empty() && info.manifestJson.find("\"testmod\"") != std::string::npos);
    CHECK(checkSandbox(info, limits, host).empty());
    std::string error;
    const auto manifest = parseManifest(info.manifestJson, error);
    CHECK(manifest.has_value() && manifest->id == "testmod");

    // WASI: refused, and the reason names it.
    const Bytes wasi = buildModule(kManifest, goodBody(), {{"wasi_snapshot_preview1", "fd_write", 3}});
    const std::string wasiRefusal = checkSandbox(inspectModule(wasi), limits, host);
    CHECK(!wasiRefusal.empty() && wasiRefusal.find("wasi_snapshot_preview1") != std::string::npos);

    // A host function this client does not have: refused too.
    const Bytes unknown = buildModule(kManifest, goodBody(), {{"falcon", "give_me_the_filesystem", 3}});
    CHECK(!checkSandbox(inspectModule(unknown), limits, host).empty());

    // A start function: refused (it would run before anything could check the budget).
    CHECK(!checkSandbox(inspectModule(buildModule(kManifest, goodBody(), {}, true, /*withStart=*/true)), limits, host).empty());

    // No manifest section at all: the caller's check, and here an empty string.
    const Bytes bare = buildModule("", goodBody(), {});
    CHECK(inspectModule(bare).manifestJson.empty());

    // A file that is not a module, and one cut short.
    const Bytes junk{0x00, 0x01, 0x02};
    CHECK(!inspectModule(junk).error.empty());
    const Bytes cut(good.begin(), good.begin() + 20);
    CHECK(!inspectModule(cut).error.empty());

    // A memory limit over the sandbox's.
    SandboxLimits tiny = limits;
    tiny.maxMemoryPages = 0;
    CHECK(!checkSandbox(inspectModule(good), tiny, host).empty());
}

// ---- a whole mod, through the host --------------------------------------------------------------------------------------------------

void testModHost() {
    using namespace falcon::wasm;
    if (!Runtime::compiledIn()) {
        std::printf("mods wasm: no WebAssembly runtime in this build, the host tests are skipped\n");
        return;
    }
    const fs::path root = fs::temp_directory_path() / "falcon-wasm-tests";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const fs::path mods = root / "mods";
    fs::create_directories(mods, ignored);

    writeFile(mods / "testmod.wasm", buildModule(kManifest, goodBody(), {{"falcon", "register_block", 1}, {"falcon", "register_key", 3}, {"falcon", "hud_text", 2}}));
    // A mod that asked for nothing: it may not register anything, and says so by getting an error back (it does not crash).
    writeFile(mods / "noperm.wasm",
              buildModule(R"({"id":"noperm","name":"No Permission","api_version":1,"permissions":[]})", goodBody(),
                          {{"falcon", "register_block", 1}, {"falcon", "register_key", 3}, {"falcon", "hud_text", 2}}));
    // A mod that traps the first time it runs.
    writeFile(mods / "broken.wasm", buildModule(R"({"id":"broken","name":"Broken","api_version":1,"permissions":["registry"]})", trapBody(), {}));
    // A jar-shaped thing: not a mod at all (refused for its imports), and a .wasm with no manifest.
    writeFile(mods / "wasimod.wasm", buildModule(kManifest, goodBody(), {{"wasi_snapshot_preview1", "fd_write", 3}}));
    writeFile(mods / "nameless.wasm", buildModule("", goodBody(), {}));
    // Something that is not a .wasm at all is left alone.
    writeFile(mods / "notes.txt", Bytes{0x68, 0x69});

    ModHost host({mods}, root / "config");
    host.scan();
    CHECK(host.mods().size() == 5);  // (the .txt is not a mod)
    const ModEntry* test = host.find("testmod");
    CHECK(test != nullptr && test->state == ModState::Loaded && test->enabled);
    if (test != nullptr) {
        CHECK(test->blocks == 1 && test->items == 0 && test->keys == 1);
        CHECK(test->imports.size() == 3);
        CHECK(test->manifest.name == "Test Mod");
    }
    // The registrations are namespaced by the mod's own id, whatever it passed.
    const std::vector<ModBlockDef> blocks = host.blocks();
    CHECK(blocks.size() == 1 && blocks[0].id == "testmod:test_block" && blocks[0].hardness == 2.0f && blocks[0].resistance == 3.0f);
    const std::vector<ModKeyDef> keys = host.keys();
    CHECK(keys.size() == 1 && keys[0].name == "key.test.one" && keys[0].defaultKey == 71);

    // The HUD: what the mod drew during its frame event is collected for the client to draw, and only for that frame.
    host.frame(0.0);
    CHECK(host.hud().size() == 1 && host.hud()[0].kind == HudCommand::Kind::Text && host.hud()[0].text == "Hello from a mod");
    CHECK(host.hud()[0].align == kAlignCentre);

    // Permission gating: it registered nothing (the host functions answered kErrPermission).
    const ModEntry* noperm = host.find("noperm");
    CHECK(noperm != nullptr && noperm->state == ModState::Loaded && noperm->blocks == 0 && noperm->keys == 0);
    CHECK(host.blocks().size() == 1);  // (only the one testmod made)

    // A trap unloads that one mod: it is Trapped, with the reason, and the others are untouched.
    const ModEntry* broken = host.find("broken");
    CHECK(broken != nullptr && broken->state == ModState::Trapped && !broken->reason.empty());
    CHECK(host.find("testmod") != nullptr && host.find("testmod")->state == ModState::Loaded);

    // Refused, with a reason that says why.
    const ModEntry* wasi = host.find("testmod");
    (void)wasi;
    std::size_t refused = 0;
    for (const ModEntry& entry : host.mods()) {
        if (entry.state == ModState::Refused) {
            ++refused;
            CHECK(!entry.reason.empty());
        }
    }
    CHECK(refused == 2);  // (the WASI one and the one with no manifest)

    // Switched off: its block and key are gone from what the game would add, and it is not called any more.
    CHECK(host.setEnabled("testmod", false));
    CHECK(host.find("testmod") != nullptr && host.find("testmod")->state == ModState::Disabled);
    CHECK(host.blocks().empty() && host.keys().empty());
    host.frame(0.0);
    CHECK(host.hud().empty());
    // ... and on again: everything is back (the mod's own run of falcon_init happens again).
    CHECK(host.setEnabled("testmod", true));
    CHECK(host.find("testmod") != nullptr && host.find("testmod")->state == ModState::Loaded);
    CHECK(host.blocks().size() == 1 && host.keys().size() == 1);

    // The flag is remembered in the mod's own config file, so the next start-up keeps it off.
    CHECK(host.setEnabled("testmod", false));
    CHECK(fs::exists(root / "config" / "testmod.json"));
    ModHost again({mods}, root / "config");
    again.scan();
    CHECK(again.find("testmod") != nullptr && again.find("testmod")->state == ModState::Disabled);

    // Reload loads a mod again from its file.
    writeFile(mods / "testmod.wasm", buildModule(kManifest, goodBody(), {{"falcon", "register_block", 1}, {"falcon", "register_key", 3}, {"falcon", "hud_text", 2}}));
    CHECK(again.reloadMod("testmod"));
    CHECK(again.find("testmod") != nullptr && again.find("testmod")->state == ModState::Loaded && again.blocks().size() == 1);

    // A mod with a newer api_version than this client speaks is refused rather than half-run.
    writeFile(mods / "fromthefuture.wasm", buildModule(R"({"id":"fromthefuture","api_version":99})", goodBody(), {}));
    again.scan();
    CHECK(again.find("fromthefuture") != nullptr && again.find("fromthefuture")->state == ModState::Refused);

    fs::remove_all(root, ignored);
}

}  // namespace

int main() {
    testManifest();
    testSandbox();
    testModHost();
    if (g_failures == 0) std::printf("mods (wasm) tests passed\n");
    return g_failures == 0 ? 0 : 1;
}
