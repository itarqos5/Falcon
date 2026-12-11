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
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace {

namespace wasm = falcon::wasm;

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

// The import type of every host function the test module uses, with the argument types it declares; every host function answers an i32.
Bytes funcType(const Bytes& params) {
    Bytes type;
    type.push_back(0x60);  // func
    uleb(type, static_cast<std::uint32_t>(params.size()));
    for (const std::uint8_t param : params) type.push_back(param);
    uleb(type, 1);         // one result
    type.push_back(0x7F);  // i32
    return type;
}

constexpr std::uint8_t kI32 = 0x7F, kF32 = 0x7D;

struct Import {
    const char* module;
    const char* name;
    Bytes params;  // what it declares, in order
};

// A string the module's data segments hold, at a fixed address (the body points at it with an i32.const).
struct Segment {
    std::uint32_t at;
    std::string text;
};

// The module the tests use. `body` decides what it does; `manifest` (JSON) goes in its falcon.mod custom section when it is not empty.
const char* const kBlockName = "test_block";        // data segment at 0
const char* const kHudText = "Hello from a mod";    // at 16
const char* const kKeyName = "key.test.one";         // at 40
const char* const kKeyCategory = "key.categories.misc";  // at 64

// The four strings the module's data segments hold, named once so that their lengths are never hand-counted.
Bytes buildModule(const std::string& manifest, const Bytes& body, const std::vector<Import>& imports, bool declareMemory = true, bool withStart = false,
                  const std::vector<Segment>& extraData = {}, std::uint32_t i32Locals = 0) {
    Bytes out{0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};  // "\0asm", version 1

    // types: 0 is the export, then one for each distinct signature the imports declare
    std::vector<Bytes> signatures{funcType({kI32, kI32, kI32})};
    std::vector<std::uint32_t> importTypes;
    for (const Import& entry : imports) {
        const Bytes type = funcType(entry.params);
        std::size_t index = 0;
        while (index < signatures.size() && signatures[index] != type) ++index;
        if (index == signatures.size()) signatures.push_back(type);
        importTypes.push_back(static_cast<std::uint32_t>(index));
    }
    Bytes types;
    uleb(types, static_cast<std::uint32_t>(signatures.size()));
    for (const Bytes& signature : signatures) types.insert(types.end(), signature.begin(), signature.end());
    section(out, 1, types);

    Bytes importSection;
    uleb(importSection, static_cast<std::uint32_t>(imports.size()));
    for (std::size_t i = 0; i < imports.size(); ++i) {
        string(importSection, imports[i].module);
        string(importSection, imports[i].name);
        importSection.push_back(0x00);  // a function
        uleb(importSection, importTypes[i]);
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

    // The body: the locals it declares (i32s, after the three parameters), the instructions, then end.
    Bytes code;
    uleb(code, 1);  // one body
    Bytes entry;
    if (i32Locals == 0) {
        entry.push_back(0x00);  // no locals
    } else {
        entry.push_back(0x01);  // one group of them
        uleb(entry, i32Locals);
        entry.push_back(kI32);
    }
    entry.insert(entry.end(), body.begin(), body.end());
    uleb(code, static_cast<std::uint32_t>(entry.size()));
    code.insert(code.end(), entry.begin(), entry.end());
    section(out, 10, code);

    // The data segments: the four strings above, then whatever the module is given.
    Bytes data;
    uleb(data, static_cast<std::uint32_t>(4 + extraData.size()));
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
    for (const Segment& extra : extraData) segment(extra.at, extra.text);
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

// ---- the calls the API grew (particles, displays and the overlays) ------------------------------------------------------------------

void localGet(Bytes& body, std::uint32_t index) {
    body.push_back(0x20);
    uleb(body, index);
}
void localSet(Bytes& body, std::uint32_t index) {
    body.push_back(0x21);
    uleb(body, index);
}
void callDrop(Bytes& body, std::uint32_t index) {
    call(body, index);
    drop(body);
}
// if (i32 on the stack is not zero) ... end
void ifVoid(Bytes& body) {
    body.push_back(0x04);  // if
    body.push_back(0x40);  // no result
}
void endBlock(Bytes& body) { body.push_back(0x0B); }

// Where the strings of a module that calls the new functions are (`extraData` below).
constexpr std::uint32_t kParticleAt = 128;  // "flame"
constexpr std::uint32_t kStoneAt = 144;     // "minecraft:stone"
constexpr std::uint32_t kDiamondAt = 160;   // "minecraft:diamond"
constexpr std::uint32_t kBarAt = 176;       // "drain"
constexpr std::uint32_t kBarNameAt = 192;   // "Blackhole"
constexpr std::uint32_t kTitleAt = 208;     // "The End"
constexpr std::uint32_t kSubtitleAt = 224;  // "of everything"
constexpr std::uint32_t kActionAt = 240;    // "sucked in"
constexpr std::uint32_t kBadKeyAt = 256;    // "p_bad"
constexpr std::uint32_t kFullKeyAt = 272;   // "p_full"
constexpr std::uint32_t kChangedAt = 288;   // "changed"

const std::vector<Segment> kNewData{{kParticleAt, "flame"},      {kStoneAt, "minecraft:stone"}, {kDiamondAt, "minecraft:diamond"},
                                    {kBarAt, "drain"},           {kBarNameAt, "Blackhole"},     {kTitleAt, "The End"},
                                    {kSubtitleAt, "of everything"}, {kActionAt, "sucked in"},   {kBadKeyAt, "p_bad"},
                                    {kFullKeyAt, "p_full"},      {kChangedAt, "changed"}};

// The import index of every call the module makes: the imports come first in the function index space, in this order.
namespace allCalls {
constexpr std::uint32_t kParticles = 0;
constexpr std::uint32_t kSpawnBlock = 1;
constexpr std::uint32_t kTransform = 2;
constexpr std::uint32_t kText = 3;
constexpr std::uint32_t kTextStyle = 4;
constexpr std::uint32_t kBillboard = 5;
constexpr std::uint32_t kBrightness = 6;
constexpr std::uint32_t kModel = 7;
constexpr std::uint32_t kMove = 8;
constexpr std::uint32_t kRemove = 9;
constexpr std::uint32_t kTitle = 10;
constexpr std::uint32_t kActionBar = 11;
constexpr std::uint32_t kBossAdd = 12;
constexpr std::uint32_t kBossProgress = 13;
constexpr std::uint32_t kBossRemove = 14;
constexpr std::uint32_t kTitleClear = 15;
constexpr std::uint32_t kConfig = 16;
constexpr std::uint32_t kSpawnMod = 17;
}  // namespace allCalls

std::vector<Import> allImports() {
    return {
        {"falcon", "particles_spawn", {kI32, kI32, kF32, kF32, kF32, kF32, kF32, kF32, kI32, kF32, kF32, kF32, kF32, kI32, kI32}},
        {"falcon", "display_spawn_block", {kI32, kI32, kF32, kF32, kF32}},
        {"falcon", "display_set_transform", {kI32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kI32}},
        {"falcon", "display_set_text", {kI32, kI32, kI32}},
        {"falcon", "display_set_text_style", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "display_set_billboard", {kI32, kI32}},
        {"falcon", "display_set_brightness", {kI32, kI32}},
        {"falcon", "display_set_model", {kI32, kI32, kI32, kI32, kF32, kF32}},
        {"falcon", "display_move", {kI32, kF32, kF32, kF32}},
        {"falcon", "display_remove", {kI32}},
        {"falcon", "title_show", {kI32, kI32, kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "action_bar_set", {kI32, kI32}},
        {"falcon", "bossbar_add", {kI32, kI32, kI32, kI32, kF32, kI32, kI32}},
        {"falcon", "bossbar_progress", {kI32, kI32, kF32}},
        {"falcon", "bossbar_remove", {kI32, kI32}},
        {"falcon", "title_clear", {kI32}},
        {"falcon", "config_set_number", {kI32, kI32, kF32}},
        {"falcon", "display_spawn_mod", {kI32, kF32, kF32, kF32}},
    };
}

// "config_set_number(<key>, <status>)": the answer the last call gave, where the test can read it back from the mod's own settings file.
void probeStatus(Bytes& body, std::uint32_t keyAt, std::uint32_t keyLength) {
    pushI32(body, static_cast<std::int32_t>(keyAt));
    pushI32(body, static_cast<std::int32_t>(keyLength));
    localGet(body, 3);
    body.push_back(0xB2);  // f32.convert_i32_s
    callDrop(body, allCalls::kConfig);
}

// A particle burst's arguments, in the order the ABI takes them.
void burst(Bytes& body, std::int32_t nameAt, std::int32_t nameLength, float x, float y, float z, std::int32_t count, float spread, float speed,
           float lifetime, float size, std::int32_t colour, std::int32_t flags) {
    pushI32(body, nameAt);
    pushI32(body, nameLength);
    pushF32(body, x);
    pushF32(body, y);
    pushF32(body, z);
    pushF32(body, 0.0f);  // vx
    pushF32(body, 0.1f);  // vy
    pushF32(body, 0.0f);  // vz
    pushI32(body, count);
    pushF32(body, spread);
    pushF32(body, speed);
    pushF32(body, lifetime);
    pushF32(body, size);
    pushI32(body, colour);
    pushI32(body, flags);
}

// The body of the module that calls the new functions: only on kEventWorldLoad (a mod is loaded before there is a world, so that is the one event that has
// one), and only from kEventModEntityTick when the entity id and the tag the mod gave it are both right.
Bytes newSystemsBody() {
    Bytes body;
    localGet(body, 0);      // the event
    pushI32(body, 3);       // kEventWorldLoad
    body.push_back(0x46);   // i32.eq
    ifVoid(body);
    // a valid burst
    burst(body, static_cast<std::int32_t>(kParticleAt), 5, 8.5f, 70.0f, 8.5f, 64, 1.0f, 0.5f, 2.0f, 0.2f, 0x00FF8800, 1);
    callDrop(body, allCalls::kParticles);
    // a burst whose name is not in the module's memory: the answer is kErrRange, and it is written to the mod's settings
    burst(body, 0x7FFFFFF0, 64, 0.0f, 0.0f, 0.0f, 1, 0.0f, 0.0f, 1.0f, 0.2f, 0x00FFFFFF, 0);
    call(body, allCalls::kParticles);
    localSet(body, 3);
    probeStatus(body, kBadKeyAt, 5);
    // a burst over the per-call cap: refused as a whole, kErrFull
    burst(body, static_cast<std::int32_t>(kParticleAt), 5, 0.0f, 0.0f, 0.0f, 100000, 0.0f, 0.0f, 1.0f, 0.2f, 0x00FFFFFF, 0);
    call(body, allCalls::kParticles);
    localSet(body, 3);
    probeStatus(body, kFullKeyAt, 6);
    // a block display, then every part of it changed, then moved, then removed (the id the host hands out is 41)
    pushI32(body, static_cast<std::int32_t>(kStoneAt));
    pushI32(body, 15);  // "minecraft:stone"
    pushF32(body, 10.0f);
    pushF32(body, 64.0f);
    pushF32(body, 10.0f);
    callDrop(body, allCalls::kSpawnBlock);
    pushI32(body, 41);
    pushF32(body, 0.0f);
    pushF32(body, 0.0f);
    pushF32(body, 0.0f);
    pushF32(body, 0.0f);
    pushF32(body, 0.3827f);  // a quarter turn about y, as a quaternion (x, y, z, w)
    pushF32(body, 0.0f);
    pushF32(body, 0.9239f);
    pushF32(body, 2.0f);
    pushF32(body, 2.0f);
    pushF32(body, 2.0f);
    pushI32(body, 5);  // eased over five ticks
    callDrop(body, allCalls::kTransform);
    pushI32(body, 41);
    pushI32(body, static_cast<std::int32_t>(kChangedAt));
    pushI32(body, 7);  // "changed"
    callDrop(body, allCalls::kText);
    pushI32(body, 41);
    pushI32(body, 0x40000000);  // a quarter-opaque black background
    pushI32(body, 200);         // opacity
    pushI32(body, 150);         // line width
    pushI32(body, 3);           // a shadow, and drawn through blocks
    callDrop(body, allCalls::kTextStyle);
    pushI32(body, 41);
    pushI32(body, 3);  // kBillboardCenter
    callDrop(body, allCalls::kBillboard);
    pushI32(body, 41);
    pushI32(body, 240);  // (block << 4) | sky
    callDrop(body, allCalls::kBrightness);
    pushI32(body, 41);
    pushI32(body, 2);  // kModelBlock
    pushI32(body, static_cast<std::int32_t>(kStoneAt));
    pushI32(body, 15);
    pushF32(body, 2.0f);   // scale
    pushF32(body, 45.0f);  // yaw
    callDrop(body, allCalls::kModel);
    pushI32(body, 41);
    pushF32(body, 12.5f);
    pushF32(body, 65.0f);
    pushF32(body, 12.5f);
    callDrop(body, allCalls::kMove);
    pushI32(body, 41);
    callDrop(body, allCalls::kRemove);
    // a mod entity of its own, which the host ticks with kEventModEntityTick (the id it is given is 42)
    pushI32(body, 7);  // its tag
    pushF32(body, 0.0f);
    pushF32(body, 65.0f);
    pushF32(body, 0.0f);
    callDrop(body, allCalls::kSpawnMod);  // display_spawn_mod
    pushI32(body, 42);
    pushI32(body, 1);  // kModelItem
    pushI32(body, static_cast<std::int32_t>(kDiamondAt));
    pushI32(body, 17);
    pushF32(body, 1.5f);
    pushF32(body, 0.0f);
    callDrop(body, allCalls::kModel);
    // the overlays: a title with its subtitle and times, the action bar line, and a boss bar by id
    pushI32(body, static_cast<std::int32_t>(kTitleAt));
    pushI32(body, 7);  // "The End"
    pushI32(body, static_cast<std::int32_t>(kSubtitleAt));
    pushI32(body, 13);  // "of everything"
    pushI32(body, 10);  // fade in
    pushI32(body, 40);  // stay
    pushI32(body, 20);  // fade out
    callDrop(body, allCalls::kTitle);
    pushI32(body, static_cast<std::int32_t>(kActionAt));
    pushI32(body, 9);  // "sucked in"
    callDrop(body, allCalls::kActionBar);
    pushI32(body, static_cast<std::int32_t>(kBarAt));
    pushI32(body, 5);  // "drain"
    pushI32(body, static_cast<std::int32_t>(kBarNameAt));
    pushI32(body, 9);  // "Blackhole"
    pushF32(body, 0.5f);
    pushI32(body, 2);  // red
    pushI32(body, 3);  // notched_12
    callDrop(body, allCalls::kBossAdd);
    pushI32(body, static_cast<std::int32_t>(kBarAt));
    pushI32(body, 5);
    pushF32(body, 0.75f);
    callDrop(body, allCalls::kBossProgress);
    pushI32(body, static_cast<std::int32_t>(kBarAt));
    pushI32(body, 5);
    callDrop(body, allCalls::kBossRemove);
    pushI32(body, 1);  // reset: take it away now
    callDrop(body, allCalls::kTitleClear);
    endBlock(body);
    // kEventModEntityTick: its own entity, by id and tag
    localGet(body, 0);
    pushI32(body, 17);    // kEventModEntityTick
    body.push_back(0x46);  // i32.eq
    ifVoid(body);
    localGet(body, 1);    // a0: the entity's id
    pushI32(body, 42);
    body.push_back(0x46);  // i32.eq
    localGet(body, 2);     // a1: the tag the mod gave it when it summoned it
    pushI32(body, 7);
    body.push_back(0x46);  // i32.eq
    body.push_back(0x71);  // i32.and: both must hold, or the entity is not this mod's own
    ifVoid(body);
    pushI32(body, 42);
    pushF32(body, 30.0f);
    pushF32(body, 65.0f);
    pushF32(body, 30.0f);
    callDrop(body, allCalls::kMove);
    endBlock(body);
    endBlock(body);
    pushI32(body, 0);
    body.push_back(0x0B);  // end of the function
    return body;
}

// The signatures of the first module's three imports (register_block, register_key, hud_text).
const Bytes kBlockParams{kI32, kI32, kF32, kF32, kI32, kI32};
const Bytes kKeyParams(6, kI32);
const Bytes kHudParams(7, kI32);
const Bytes kThreeParams(3, kI32);

std::vector<Import> goodImports() {
    return {{"falcon", "register_block", kBlockParams}, {"falcon", "register_key", kKeyParams}, {"falcon", "hud_text", kHudParams}};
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
    // The three groups the new systems are behind, by the names a manifest asks for.
    const auto wide = parseManifest(R"({"id":"x","api_version":1,"permissions":["particles","displays","overlays"]})", error);
    CHECK(wide.has_value() && wide->unknownPermissions.empty());
    CHECK(wide && (wide->permissionBits & kPermParticles) != 0 && (wide->permissionBits & kPermDisplays) != 0 && (wide->permissionBits & kPermOverlays) != 0);
    CHECK(wide && (wide->permissionBits & ~(kPermParticles | kPermDisplays | kPermOverlays)) == 0);
    CHECK(permissionNames(kPermParticles | kPermDisplays | kPermOverlays) == (std::vector<std::string>{"particles", "displays", "overlays"}));
    CHECK((kPermAll & (kPermParticles | kPermDisplays | kPermOverlays)) == (kPermParticles | kPermDisplays | kPermOverlays));
}

// ---- the sandbox, from the bytes ----------------------------------------------------------------------------------------------------

void testSandbox() {
    using namespace falcon::wasm;
    const SandboxLimits limits;
    const std::vector<std::string> host = {"register_block", "register_key", "hud_text"};

    // A module that only imports falcon's functions: it may run.
    const Bytes good = buildModule(kManifest, goodBody(), goodImports());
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
    const Bytes wasi = buildModule(kManifest, goodBody(), {{"wasi_snapshot_preview1", "fd_write", kThreeParams}});
    const std::string wasiRefusal = checkSandbox(inspectModule(wasi), limits, host);
    CHECK(!wasiRefusal.empty() && wasiRefusal.find("wasi_snapshot_preview1") != std::string::npos);

    // A host function this client does not have: refused too.
    const Bytes unknown = buildModule(kManifest, goodBody(), {{"falcon", "give_me_the_filesystem", kThreeParams}});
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

    writeFile(mods / "testmod.wasm", buildModule(kManifest, goodBody(), goodImports()));
    // A mod that asked for nothing: it may not register anything, and says so by getting an error back (it does not crash).
    writeFile(mods / "noperm.wasm",
              buildModule(R"({"id":"noperm","name":"No Permission","api_version":1,"permissions":[]})", goodBody(),
                          goodImports()));
    // A mod that traps the first time it runs.
    writeFile(mods / "broken.wasm", buildModule(R"({"id":"broken","name":"Broken","api_version":1,"permissions":["registry"]})", trapBody(), {}));
    // A jar-shaped thing: not a mod at all (refused for its imports), and a .wasm with no manifest.
    writeFile(mods / "wasimod.wasm", buildModule(kManifest, goodBody(), {{"wasi_snapshot_preview1", "fd_write", kThreeParams}}));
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
    writeFile(mods / "testmod.wasm", buildModule(kManifest, goodBody(), goodImports()));
    CHECK(again.reloadMod("testmod"));
    CHECK(again.find("testmod") != nullptr && again.find("testmod")->state == ModState::Loaded && again.blocks().size() == 1);

    // A mod with a newer api_version than this client speaks is refused rather than half-run.
    writeFile(mods / "fromthefuture.wasm", buildModule(R"({"id":"fromthefuture","api_version":99})", goodBody(), {}));
    again.scan();
    CHECK(again.find("fromthefuture") != nullptr && again.find("fromthefuture")->state == ModState::Refused);

    fs::remove_all(root, ignored);
}

// ---- the systems the API grew, through a whole mod and a bridge that records what it asked for ------------------------------------------

// What the recording bridge saw: the test's stand-in for a GameSession (the real one is GameSession::wasmBridge, game/game_session_mods.cpp).
struct BridgeLog {
    int particleCalls = 0, spawned = 0, updated = 0, moved = 0, removed = 0, titleClears = 0, actionBarClears = 0;
    wasm::ModParticleBurst lastBurst;
    wasm::ModDisplay lastSpawn, lastUpdate;
    std::string title, subtitle, actionBar;
    std::vector<std::string> bossAdded, bossRemoved;
    float bossProgress = -1.0f;
    int bossColour = -1, bossStyle = -1;
};

wasm::ModBridge recordingBridge(BridgeLog& log) {
    wasm::ModBridge bridge;
    bridge.worldOpen = [] { return true; };
    bridge.spawnParticles = [&log](const wasm::ModParticleBurst& burst) -> std::size_t {
        ++log.particleCalls;
        log.lastBurst = burst;
        return static_cast<std::size_t>(burst.count);
    };
    bridge.spawnDisplay = [&log](const wasm::ModDisplay& display) -> std::int32_t {
        log.lastSpawn = display;
        return 40 + ++log.spawned;  // (41, 42, ...: the ids the test module is written against)
    };
    bridge.updateDisplay = [&log](int, const wasm::ModDisplay& display) -> std::int32_t {
        ++log.updated;
        log.lastUpdate = display;
        return wasm::kOk;
    };
    bridge.moveDisplay = [&log](int id, double, double, double) {
        ++log.moved;
        return id > 0;
    };
    bridge.removeDisplay = [&log](int) {
        ++log.removed;
        return true;
    };
    bridge.displayNumber = [](int, int) { return 0.0f; };
    bridge.showTitle = [&log](const std::string&, const std::string& title, const std::string& subtitle, int, int, int) {
        log.title = title;
        log.subtitle = subtitle;
    };
    bridge.setTitleTimes = [](const std::string&, int, int, int) { return true; };
    bridge.clearTitles = [&log](const std::string&, bool) { ++log.titleClears; };
    bridge.showActionBar = [&log](const std::string&, const std::string& text) { log.actionBar = text; };
    bridge.clearActionBar = [&log](const std::string&) { ++log.actionBarClears; };
    bridge.addBossBar = [&log](const std::string& id, const std::string&, float progress, int colour, int style) {
        log.bossAdded.push_back(id);
        log.bossProgress = progress;
        log.bossColour = colour;
        log.bossStyle = style;
    };
    bridge.setBossBarProgress = [&log](const std::string&, float progress) {
        log.bossProgress = progress;
        return true;
    };
    bridge.setBossBarName = [](const std::string&, const std::string&) { return true; };
    bridge.setBossBarStyle = [](const std::string&, int, int) { return true; };
    bridge.removeBossBar = [&log](const std::string& id) {
        log.bossRemoved.push_back(id);
        return true;
    };
    return bridge;
}

const char* const kAllManifest = R"({"id":"allofit","name":"All Of It","version":"1.0.0","api_version":1,
                                    "permissions":["events","particles","displays","overlays","storage"]})";
// (`events` is what kEventWorldLoad itself needs; the three new groups are the ones this mod did not ask for.)
const char* const kNoNewPermManifest = R"({"id":"nonewperm","name":"No New Permission","version":"1.0.0","api_version":1,"permissions":["events"]})";

void testNewSystems() {
    using namespace falcon::wasm;
    if (!Runtime::compiledIn()) {
        std::printf("mods wasm: no WebAssembly runtime in this build, the new-system tests are skipped\n");
        return;
    }
    const fs::path root = fs::temp_directory_path() / "falcon-wasm-tests-new";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root / "all" / "mods", ignored);
    fs::create_directories(root / "none" / "mods", ignored);
    writeFile(root / "all" / "mods" / "allofit.wasm", buildModule(kAllManifest, newSystemsBody(), allImports(), true, false, kNewData, 1));
    writeFile(root / "none" / "mods" / "nonewperm.wasm", buildModule(kNoNewPermManifest, newSystemsBody(), allImports(), true, false, kNewData, 1));

    // ---- a mod that asked for the three new permissions, and got a world ----
    BridgeLog log;
    ModHost host({root / "all" / "mods"}, root / "all" / "config");
    host.scan();
    CHECK(host.find("allofit") != nullptr && host.find("allofit")->state == ModState::Loaded);
    host.setBridge(recordingBridge(log));
    host.tick();  // the fake bridge says a world is open: kEventWorldLoad runs the module

    // The particles: the good burst reached the world, the one at a pointer outside the module's memory did not (and answered kErrRange), and the one over
    // the per-call cap did not either (kErrFull). The two statuses are in the mod's own settings file, written by the module with config_set_number.
    CHECK(log.particleCalls == 1);
    CHECK(log.lastBurst.name == "flame" && log.lastBurst.count == 64 && log.lastBurst.x == 8.5 && log.lastBurst.fullBright);
    std::ifstream settingsFile(root / "all" / "config" / "allofit.json");
    const nlohmann::json settings = nlohmann::json::parse(settingsFile, nullptr, false);
    CHECK(settings.is_object());
    const auto number = [&settings](const char* key) {
        const auto all = settings.find("settings");
        if (all == settings.end() || !all->is_object()) return 0.0;
        const auto it = all->find(key);
        return it == all->end() || !it->is_object() ? 0.0 : it->value("number", 0.0);
    };
    CHECK(number("p_bad") == static_cast<double>(kErrRange));
    CHECK(number("p_full") == static_cast<double>(kErrFull));

    // The displays: one block display made, five parts of it changed, moved once, taken away again; and a mod entity that is still there.
    CHECK(log.spawned == 2);
    CHECK(log.lastSpawn.kind == kDisplayMod && log.lastSpawn.tag == 7);
    CHECK(log.updated == 7);  // the block display's transform, text, text style, billboard, brightness and model, and the mod entity's model
    CHECK(log.lastUpdate.model == kModelItem && log.lastUpdate.name == "minecraft:diamond" && log.lastUpdate.modelScale == 1.5f);
    CHECK(log.moved == 1);
    CHECK(log.removed == 1);
    CHECK(host.find("allofit") != nullptr && host.find("allofit")->displays == 1);  // (the mod entity: the block display was removed)

    // The overlays: the title with its subtitle, the action bar line, the boss bar under the mod's own namespace, and the title cleared again.
    CHECK(log.title == "The End" && log.subtitle == "of everything");
    CHECK(log.titleClears == 1);
    CHECK(log.actionBar == "sucked in");
    CHECK(log.bossAdded == std::vector<std::string>{"allofit:drain"});
    CHECK(log.bossRemoved == std::vector<std::string>{"allofit:drain"});
    CHECK(log.bossProgress == 0.75f);  // (the progress set after the bar was added, not the 0.5 it was born with)
    CHECK(log.bossColour == 2 && log.bossStyle == 3);

    // kEventModEntityTick: the mod's own entity is ticked once a game tick, by id and with the tag it gave it, and nothing else is.
    const int movedSoFar = log.moved;
    host.modEntityTicks({42});
    CHECK(log.moved == movedSoFar + 1);
    host.modEntityTicks({41, 99});  // (41 was removed, 99 was never the mod's)
    CHECK(log.moved == movedSoFar + 1);

    // ---- a mod that asked for none of the three: every call is refused with kErrPermission, and it is not trapped for trying ----
    BridgeLog none;
    ModHost refused({root / "none" / "mods"}, root / "none" / "config");
    refused.scan();
    CHECK(refused.find("nonewperm") != nullptr && refused.find("nonewperm")->state == ModState::Loaded);
    refused.setBridge(recordingBridge(none));
    refused.tick();
    CHECK(none.particleCalls == 0 && none.spawned == 0 && none.updated == 0 && none.moved == 0 && none.removed == 0);
    CHECK(none.title.empty() && none.actionBar.empty() && none.bossAdded.empty() && none.bossRemoved.empty());
    CHECK(refused.find("nonewperm")->state == ModState::Loaded);  // (a refused call is a status, not a trap)
    CHECK(refused.find("nonewperm")->displays == 0);

    fs::remove_all(root, ignored);
}

// ---- the module the end-to-end capture used (FALCON_WASM_DEMO) --------------------------------------------------------------------------

const char* const kDemoManifest = R"({"id":"blackhole","name":"Blackhole","version":"1.0.0","author":"Falcon",
    "description":"A boss bar, a title, a particle vortex and forty blocks being pulled in.","api_version":1,
    "permissions":["events","displays","particles","overlays"]})";
// The same scene without the blocks (and its own id: two mods cannot share one).
const char* const kDemoParticlesManifest = R"({"id":"blackhole-particles","name":"Blackhole, particles only","version":"1.0.0","author":"Falcon",
    "description":"The vortex and the overlays of the blackhole, without the blocks.","api_version":1,
    "permissions":["events","displays","particles","overlays"]})";

constexpr std::uint32_t kDemoRingAt = 128;      // "minecraft:glowstone"
constexpr std::uint32_t kDemoFlameAt = 160;     // "flame"
constexpr std::uint32_t kDemoBarAt = 176;       // "drain"
constexpr std::uint32_t kDemoBarNameAt = 192;   // "Blackhole"
constexpr std::uint32_t kDemoTitleAt = 208;     // "BLACKHOLE"
constexpr std::uint32_t kDemoSubtitleAt = 224;  // "the end of everything"
const std::vector<Segment> kDemoData{{kDemoRingAt, "minecraft:glowstone"}, {kDemoFlameAt, "flame"},  {kDemoBarAt, "drain"},
                                     {kDemoBarNameAt, "Blackhole"},        {kDemoTitleAt, "BLACKHOLE"}, {kDemoSubtitleAt, "the end of everything"}};

std::vector<Import> demoImports() {
    return {
        {"falcon", "display_spawn_block", {kI32, kI32, kF32, kF32, kF32}},
        {"falcon", "particles_spawn", {kI32, kI32, kF32, kF32, kF32, kF32, kF32, kF32, kI32, kF32, kF32, kF32, kF32, kI32, kI32}},
        {"falcon", "bossbar_add", {kI32, kI32, kI32, kI32, kF32, kI32, kI32}},
        {"falcon", "title_show", {kI32, kI32, kI32, kI32, kI32, kI32, kI32}},
    };
}

// On kEventWorldLoad: a title and a boss bar over the HUD, a vortex of flame at a fixed point in the sky, and forty blocks of glowstone on two rings round it -
// so that a frame captured with this mod in the folder differs from the same frame without it. `withBlocks` false leaves the blocks out: the same module, one
// part of the scene at a time, so a capture can say which of them a region of the frame is.
Bytes demoBody(bool withBlocks) {
    Bytes body;
    localGet(body, 0);
    pushI32(body, 3);  // kEventWorldLoad
    body.push_back(0x46);
    ifVoid(body);
    pushI32(body, static_cast<std::int32_t>(kDemoTitleAt));
    pushI32(body, 9);  // "BLACKHOLE"
    pushI32(body, static_cast<std::int32_t>(kDemoSubtitleAt));
    pushI32(body, 20);  // "the end of everything"
    pushI32(body, 10);
    pushI32(body, 200);
    pushI32(body, 20);
    callDrop(body, 3);
    pushI32(body, static_cast<std::int32_t>(kDemoBarAt));
    pushI32(body, 5);  // "drain"
    pushI32(body, static_cast<std::int32_t>(kDemoBarNameAt));
    pushI32(body, 9);  // "Blackhole"
    pushF32(body, 0.65f);
    pushI32(body, 2);  // red
    pushI32(body, 0);  // the plain bar
    callDrop(body, 2);
    // The vortex: four hundred particles that stay where they were spawned (speed 0), a minute of them (a capture is taken twenty seconds in).
    burst(body, static_cast<std::int32_t>(kDemoFlameAt), 5, 8.5f, 100.0f, 18.5f, 400, 1.8f, 0.0f, 60.0f, 0.35f, 0x00FFB050, 1);
    callDrop(body, 1);
    for (int ring = 0; withBlocks && ring < 2; ++ring) {
        const float radius = ring == 0 ? 1.6f : 3.2f;
        for (int i = 0; i < 20; ++i) {
            const double angle = 6.283185307179586 * static_cast<double>(i) / 20.0;
            const float x = 8.5f + radius * static_cast<float>(std::cos(angle));
            const float y = 100.0f + radius * static_cast<float>(std::sin(angle));
            const float z = 18.5f - static_cast<float>(ring) * 1.2f;
            pushI32(body, static_cast<std::int32_t>(kDemoRingAt));
            pushI32(body, 19);  // "minecraft:glowstone"
            pushF32(body, x);
            pushF32(body, y);
            pushF32(body, z);
            callDrop(body, 0);
        }
    }
    endBlock(body);
    // ... and a small burst every other tick, the way a vortex is kept up: every particle has the engine's own gravity, so a cloud spawned once falls out of
    // the sky. (The counter lives in the module's own memory, at 512: nothing Falcon keeps between events.)
    localGet(body, 0);
    pushI32(body, 1);  // kEventTick
    body.push_back(0x46);
    ifVoid(body);
    pushI32(body, 512);    // i32.const 512
    body.push_back(0x2D);  // i32.load8_u
    body.push_back(0x00);  // (alignment)
    body.push_back(0x00);  // (offset)
    localSet(body, 3);
    pushI32(body, 512);
    localGet(body, 3);
    pushI32(body, 1);
    body.push_back(0x6A);  // i32.add
    body.push_back(0x3A);  // i32.store8
    body.push_back(0x00);
    body.push_back(0x00);
    localGet(body, 3);
    pushI32(body, 1);
    body.push_back(0x71);  // i32.and
    pushI32(body, 0);
    body.push_back(0x46);  // i32.eq
    ifVoid(body);
    burst(body, static_cast<std::int32_t>(kDemoFlameAt), 5, 8.5f, 100.0f, 18.5f, 24, 1.4f, 0.05f, 1.5f, 0.3f, 0x00FFB050, 1);
    callDrop(body, 1);
    endBlock(body);
    endBlock(body);
    pushI32(body, 0);
    body.push_back(0x0B);
    return body;
}

// FALCON_WASM_DEMO=<dir> writes those modules into <dir>: blackhole.wasm (the whole scene) and blackhole-particles.wasm (the same without the blocks, so a
// capture can tell the vortex from the blocks). The end-to-end run a screenshot came from can be made again, and nothing is written without it. They are built
// from the same bytes as everything else here, so no C or Rust toolchain is needed to try the new API.
void writeDemoMod() {
    const char* into = std::getenv("FALCON_WASM_DEMO");
    if (into == nullptr || into[0] == '\0') return;
    const fs::path folder = fs::path(into);
    writeFile(folder / "blackhole.wasm", buildModule(kDemoManifest, demoBody(true), demoImports(), true, false, kDemoData, 1));
    writeFile(folder / "blackhole-particles.wasm", buildModule(kDemoParticlesManifest, demoBody(false), demoImports(), true, false, kDemoData, 1));
    std::printf("mods wasm: wrote %s\n", folder.string().c_str());
}

}  // namespace

int main() {
    testManifest();
    testSandbox();
    testModHost();
    testNewSystems();
    writeDemoMod();
    if (g_failures == 0) std::printf("mods (wasm) tests passed\n");
    return g_failures == 0 ? 0 : 1;
}
