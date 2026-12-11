#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The ABI of Falcon's own mod API: the numbers a WebAssembly mod and the client have to agree on. It is a plain C-shaped interface on purpose, so that a mod can be
// compiled from C or Rust with nothing but a few `extern` declarations (docs/mods/getting-started.md) and so that nothing of C++ crosses the boundary.
//
// A mod imports functions from one module only: "falcon". Everything a mod can do is one of those functions; there is no WASI, no libc, no syscall and no other
// import, and a module that imports anything else is refused before it runs (see module_file.hpp and docs/mods/sandbox.md).
//
// Conventions:
//   * every host function returns an i32: a Status (< 0) or a value (>= 0: a handle, a length, a count, a flag);
//   * a string from the mod is passed as (pointer, length) into the mod's own linear memory, never NUL-terminated;
//   * a string to the mod is written into a buffer the mod passes (pointer, capacity) and the length written is returned;
//   * no host function panics: a bad pointer, a missing permission or a spent budget is a Status.

namespace falcon::wasm {

// The API version this client speaks. A manifest asks for one (api_version); a mod written for a newer one than this is refused with a log line.
inline constexpr int kApiVersion = 1;

// The only import module a mod may name, and the only export the client calls.
inline constexpr const char* kHostModule = "falcon";
inline constexpr const char* kEventExport = "falcon_on_event";

// The longest string a host function accepts from a mod (a block id, a chat line, a setting's key): a mod that passes more is answered kErrRange, not read.
inline constexpr std::uint32_t kMaxHostString = 1024;

// What the manifest may ask for. A permission gates a whole group of host functions: a mod that did not ask for `world` cannot read or write the world, whatever it
// calls, and gets kErrPermission back (see docs/mods/sandbox.md).
inline constexpr std::uint32_t kPermRegistry = 1u << 0;   // register items and blocks
inline constexpr std::uint32_t kPermHud = 1u << 1;        // draw HUD elements
inline constexpr std::uint32_t kPermKeys = 1u << 2;       // key binds and their callbacks
inline constexpr std::uint32_t kPermWorld = 1u << 3;      // read and write blocks, spawn items, read the player and the world
inline constexpr std::uint32_t kPermChat = 1u << 4;       // send chat, read chat events
inline constexpr std::uint32_t kPermEvents = 1u << 5;     // the game events (block broken, player hurt, screen opened, ...)
inline constexpr std::uint32_t kPermStorage = 1u << 6;    // settings kept per mod between runs
inline constexpr std::uint32_t kPermCommands = 1u << 7;   // client commands in the chat
inline constexpr std::uint32_t kPermSound = 1u << 8;      // play a sound event
inline constexpr std::uint32_t kPermParticles = 1u << 9;  // ask for a burst of the game's own particles
inline constexpr std::uint32_t kPermDisplays = 1u << 10;  // summon and move block, item and text displays, and the mod's own entities
inline constexpr std::uint32_t kPermOverlays = 1u << 11;  // titles, the action bar line and the boss bars over the HUD
inline constexpr std::uint32_t kPermAll = (1u << 12) - 1;

enum Status : std::int32_t {
    kOk = 0,
    kErrPermission = -1,   // the manifest did not ask for this group
    kErrRange = -2,        // a pointer or length outside the mod's memory
    kErrInvalid = -3,      // a bad name, id or argument
    kErrFull = -4,         // a cap was hit (too many registrations, the buffer is too small)
    kErrUnavailable = -5,  // no world yet, or the feature is off in this build
    kErrBudget = -6,       // the event's time budget is spent: the call was refused
    kErrInternal = -7,
};

// The events a mod is called for, through its `falcon_on_event(event, a0, a1) -> i32` export. The details of the event being delivered are read with
// falcon_event_number() and falcon_event_string().
enum Event : std::int32_t {
    kEventInit = 0,             // once, when the mod is loaded: a0 is the API version of this client
    kEventTick = 1,             // 20 times a second, with a world open
    kEventFrame = 2,            // once a frame, with a world open (draw the HUD from here)
    kEventWorldLoad = 3,        // a world has been opened
    kEventWorldSave = 4,        // a world has been saved
    kEventChatReceived = 5,     // a chat line arrived (the text is kFieldText, who said it kFieldSender)
    kEventChatSent = 6,         // the player sent a chat line (kFieldText)
    kEventBlockBroken = 7,      // a block was broken (kFieldX/Y/Z, kFieldBlock)
    kEventBlockPlaced = 8,      // a block was placed (kFieldX/Y/Z, kFieldBlock)
    kEventItemUsed = 9,         // an item was used (kFieldItem)
    kEventPlayerHurt = 10,      // the player was hurt (kFieldAmount)
    kEventDimensionChange = 11, // the player changed dimension (kFieldDetail is its name)
    kEventScreenOpened = 12,    // a screen was opened (kFieldDetail is its name)
    kEventKeyPressed = 13,      // one of the mod's own key binds went down (a0 is its index)
    kEventKeyReleased = 14,     // ... and up (a0 is its index)
    kEventKeyHeld = 15,         // ... and is being held (a0 is its index), once a tick while it is down
    kEventCommand = 16,         // one of the mod's commands was run (a0 is its index, kTextText the arguments)
    // One game tick of one of the mod's own entities (a DisplayKind::Mod display it spawned): a0 is that display's id, a1 the tag the mod gave it when it
    // spawned it. The mod moves the entity from here. All of a mod's entity ticks share one budget per tick (SandboxLimits::entityTickBudgetMillis).
    kEventModEntityTick = 17,
    kEventCount = 18,
};

// What the numbers of an event are. Which ones are set depends on the event (see Event above).
enum EventField : std::int32_t {
    kFieldX = 0,      // a block's x
    kFieldY = 1,
    kFieldZ = 2,
    kFieldAmount = 3, // damage, or a count
    kFieldAge = 4,    // ticks
};

// What the strings of an event are, for falcon_event_string(field, ptr, cap).
enum EventText : std::int32_t {
    kTextText = 0,    // a chat line
    kTextSender = 1,  // who said it
    kTextBlock = 2,   // "examplemod:ruby_block"
    kTextItem = 3,    // "examplemod:ruby"
    kTextDetail = 4,  // a dimension's or a screen's name
};

// What a display is (DisplayKind, world/display.hpp), for display_spawn_*: a block shown at a matrix, an item held the way the game holds it, a component
// of text on a billboard, or the generic entity a mod spawns and moves itself.
enum DisplayKindNumber : std::int32_t {
    kDisplayBlock = 0,
    kDisplayItem = 1,
    kDisplayText = 2,
    kDisplayMod = 3,
};

// What a mod entity shows (DisplayModelKind): nothing, an item, or a block.
enum DisplayModelKindNumber : std::int32_t {
    kModelNone = 0,
    kModelItem = 1,
    kModelBlock = 2,
};

// How a text display turns to the viewer (Billboard), for display_set_billboard.
enum BillboardNumber : std::int32_t {
    kBillboardFixed = 0,
    kBillboardVertical = 1,
    kBillboardHorizontal = 2,
    kBillboardCenter = 3,
};

// What display_number returns, by `which`.
enum DisplayNumber : std::int32_t {
    kDisplayX = 0,
    kDisplayY = 1,
    kDisplayZ = 2,
    kDisplayYaw = 3,    // a mod entity's own yaw, in degrees
    kDisplayScale = 4,  // a mod entity's own scale
    kDisplayNumberCount = 5,
};

// The numbers the boss bar colours and styles go by (BossBarColor and BossBarStyle, game/overlays.hpp): the game's own, as its network writes them.
// bossbar_color_from_name and bossbar_style_from_name turn the names ("pink", "notched_10") into these.
enum BossBarColorNumber : std::int32_t {
    kBarPink = 0,
    kBarBlue = 1,
    kBarRed = 2,
    kBarGreen = 3,
    kBarYellow = 4,
    kBarPurple = 5,
    kBarWhite = 6,
};
enum BossBarStyleNumber : std::int32_t {
    kBarProgress = 0,
    kBarNotched6 = 1,
    kBarNotched10 = 2,
    kBarNotched12 = 3,
    kBarNotched20 = 4,
};

// The player's numbers, for falcon_player_number(which) (as the raw bits of a float: the host function returns f32).
enum PlayerNumber : std::int32_t {
    kPlayerX = 0,
    kPlayerY = 1,
    kPlayerZ = 2,
    kPlayerBodyY = 3,  // the feet, when the camera is somewhere else (sneaking, a boat)
    kPlayerYaw = 4,
    kPlayerPitch = 5,
    kPlayerHealth = 6,
    kPlayerFood = 7,   // 0..20
    kPlayerCount = 8,
};

// What falcon_world_string(which) says.
enum WorldText : std::int32_t {
    kWorldDimension = 0,  // "minecraft:overworld"
    kWorldName = 1,       // the world's name
    kWorldPlayerName = 2,
    kWorldPlayerUuid = 3,
};

// How a HUD text is placed: x is its left edge, its middle or its right edge.
enum HudAlign : std::int32_t {
    kAlignLeft = 0,
    kAlignCentre = 1,
    kAlignRight = 2,
};

// What a mod drew while its kEventFrame ran. The host keeps them for the frame, then hands them to the client's own HUD renderer, which is what makes a mod's drawing
// go through exactly the same path as the game's (and lets it be scaled with the GUI scale, clipped by the screen and drawn in the right layer).
struct HudCommand {
    enum class Kind { Text, Rect, Gradient, Sprite };
    Kind kind = Kind::Text;
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    std::uint32_t color = 0xFFFFFFFFu, color2 = 0xFFFFFFFFu;  // ARGB (the game's own format)
    int align = kAlignLeft;
    bool shadow = true;
    std::string text;  // the text, or the resource location of the picture ("minecraft:textures/gui/...", or "modid:textures/gui/...")
};

// A block a mod registered, in the shape the block registry already takes for the mods the VM runs (ExtraBlock, world/block_registry.hpp).
struct ModBlockDef {
    std::string id;  // "examplemod:ruby_block": always namespaced by the mod's own id
    float hardness = 1.0f;
    float resistance = 1.0f;
    int light = 0;
    bool requiresTool = false;
    bool noOcclusion = false;
    std::string sound = "stone";
};

// An item a mod registered (ExtraItem, world/item_registry.hpp): its model comes from the mod's own assets folder, assets/<modid>/items/<name>.json.
struct ModItemDef {
    std::string id;            // "examplemod:ruby"
    std::string blockId;       // the block it places, when it is a block item (empty otherwise)
    int maxStack = 64;
    int maxDamage = 0;
    int rarity = 0;            // 0 common, 1 uncommon, 2 rare, 3 epic
    bool fireResistant = false;
};

// A key bind a mod registered (ModKeyMapping, game/key_mappings.hpp).
struct ModKeyDef {
    std::string name;      // "key.examplemod.scan": the language key of its name, as the game's own keys use
    std::string category;  // "key.categories.misc"
    int defaultKey = 0;    // GLFW key code, 0 for none (the player chooses one)
    bool mouse = false;
};

// A client command a mod registered: "/<modid>:<name> args", answered by the mod's kEventCommand event.
struct ModCommandDef {
    std::string name;   // "scan" (the mod's id is put in front of it)
    std::string usage;  // what the chat suggests, e.g. "<radius>"
    std::string modId;
};

// A setting a mod keeps between runs. The values live in <game dir>/config/<modid>.json, which only the host reads and writes.
struct ModConfigValue {
    enum class Kind { Number, Text, Flag };
    Kind kind = Kind::Number;
    double number = 0.0;
    bool flag = false;
    std::string text;
};

// The limits of the sandbox (docs/mods/sandbox.md). They are here, not in the runtime, so that the tests and the Mods screen can name them.
struct SandboxLimits {
    std::uint32_t maxFileBytes = 4u << 20;         // a .wasm bigger than this is refused (wasm3 parses the whole file)
    std::uint32_t maxMemoryPages = 256;            // linear memory: 16 MiB, the most a mod may declare or grow to
    std::uint32_t maxFunctions = 4096;             // functions the module defines (parsing is not free)
    std::uint32_t maxModules = 32;                 // mods loaded at once
    int initBudgetMillis = 50;                     // per call, for kEventInit and kEventWorldLoad
    int eventBudgetMillis = 2;                     // per call, for every other event
    std::size_t maxHudCommands = 256;              // per frame, per mod
    std::size_t maxBlocks = 64, maxItems = 64, maxKeys = 32;  // per mod
    std::size_t maxConfigValueBytes = 4096;        // one setting's text
    // What the new systems let a mod spend (see docs/mods/sandbox.md): one call may not ask for more particles than maxParticlesPerCall, a mod may not ask
    // for more than maxParticlesPerTick in one tick, and the particle engine's own pool (ParticleSystem::kMaxParticles) stays the last word.
    int maxParticlesPerCall = 512;
    int maxParticlesPerTick = 2048;
    std::size_t maxDisplays = 2048;                // displays and mod entities alive at once, per mod
    std::size_t maxBossBars = 16;                  // boss bars per mod
    // All of one mod's entity ticks in one game tick share this budget, so a mod with thousands of entities cannot spend 2 ms on each of them.
    int entityTickBudgetMillis = 4;
};

}  // namespace falcon::wasm
