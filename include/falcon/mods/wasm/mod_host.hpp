#pragma once

#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/manifest.hpp"

#include <array>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Falcon's own mods: WebAssembly modules from <game dir>/mods/*.wasm (and Falcon's own folder, %LOCALAPPDATA%\Falcon\mods), sandboxed - no filesystem, no network, no
// process, no system call of any kind, no WASI; the only imports a module may have are the host functions this client provides (docs/mods/). They can be enabled,
// disabled, unloaded and loaded again at any time, and what they add is namespaced "<modid>:<name>" and recorded per mod, so unloading takes it all away again.
namespace falcon::wasm {

class Mod;

enum class ModState {
    Disabled,  // the player turned it off (or it has not been loaded yet)
    Loaded,    // running
    Trapped,   // it broke: a trap, or it overran its budget. It is unloaded and not called again until it is reloaded.
    Refused,   // it was never run: no manifest, an import the sandbox refuses, a newer api_version, a file that is not a module ...
};

// One .wasm file as the Mods screen shows it. Everything about it is known before it runs (the manifest and the section table are read from the bytes).
struct ModEntry {
    Manifest manifest;
    std::filesystem::path file;
    std::vector<std::string> imports;  // the host functions it imports, by name
    std::vector<std::string> exports;
    ModState state = ModState::Disabled;
    std::string reason;  // why it was refused or trapped (empty when it is fine)
    bool enabled = false;
    std::uint32_t memoryPages = 0;  // linear memory it declares
    std::size_t blocks = 0, items = 0, keys = 0;  // what it registered
    std::size_t displays = 0;                     // the displays and mod entities it has in the world now
    double initMillis = 0.0;
    double tickMillis = 0.0;  // a running average of the last second, so a slow mod can be seen
};

// A display a mod asked for, in numbers and strings: the fields of world/display.hpp's Display that a mod may set. Nothing of Falcon's own crosses the
// bridge - the client turns this into a Display itself (GameSession::wasmBridge) and a mod only ever sees the id it was given back.
struct ModDisplay {
    std::int32_t kind = kDisplayBlock;  // DisplayKindNumber
    std::int32_t model = kModelNone;    // DisplayModelKindNumber (what a mod entity shows)
    std::string name;                   // a block id (block display, block model), an item id (item display, item model) or the text (text display)
    double x = 0.0, y = 0.0, z = 0.0;
    // Display.Transformation: translate * leftRotation * scale * rightRotation. A rotation is a quaternion (x, y, z, w); the right one is rarely
    // anything but none, which is why the ABI has a call of its own for it.
    std::array<float, 3> translation{0.0f, 0.0f, 0.0f};
    std::array<float, 4> rotation{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    std::array<float, 4> rightRotation{0.0f, 0.0f, 0.0f, 1.0f};
    std::int32_t interpolationTicks = 0;  // ticks the change is eased over (0: at once)
    std::int32_t billboard = kBillboardFixed;
    std::uint32_t background = 0x40000000u;  // text display: ARGB
    std::int32_t opacity = 255;
    std::int32_t lineWidth = 200;
    bool shadow = false;
    bool seeThrough = false;
    std::int32_t brightness = -1;  // -1 the light where it stands, else (block << 4) | sky
    float modelScale = 1.0f;       // a mod entity's own scale and yaw
    float modelYaw = 0.0f;
    std::int32_t tag = 0;          // the mod's own number: it comes back in kEventModEntityTick
};

// A burst of particles a mod asked for (ParticleSystem::spawn), in the game's own terms: a named particle, a place, a velocity, a count, a spread, a
// lifetime, a size, a tint and whether it is lit by the world. The client does the rest.
struct ModParticleBurst {
    std::string name;  // a name from the game's assets: "flame", "smoke", "end_rod", ...
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;  // blocks a tick
    int count = 1;
    float spread = 0.0f;    // +/- blocks round (x, y, z)
    float speed = 0.0f;     // +/- blocks a tick on top of the velocity
    float lifetime = 1.0f;  // seconds
    float size = 0.2f;      // blocks across
    std::array<float, 3> colour{1.0f, 1.0f, 1.0f};
    bool fullBright = false;
};

// What a mod may reach of the game. The client fills this in while a world is open and clears it when the world closes; an entry that is not set answers
// kErrUnavailable. A mod only ever passes numbers and strings across: it never sees a Falcon object, and every call of these lands on the game thread.
struct ModBridge {
    std::function<bool(int x, int y, int z, std::string& block)> blockAt;
    std::function<bool(int x, int y, int z, const std::string& block)> setBlock;
    std::function<bool(const std::string& item, int count, double x, double y, double z)> spawnItem;
    std::function<void(const std::string& text)> chat;
    std::function<void(const std::string& event, float volume, float pitch)> playSound;
    std::function<bool(int key)> keyDown;  // (only for a mod that asked for its key's own state; the keys it bound go through keyEvent)
    std::function<float(int which)> playerNumber;  // PlayerNumber (api.hpp)
    std::function<std::string(int which)> worldText;  // WorldText (api.hpp)
    std::function<std::int64_t()> worldTime;       // the day's tick count
    std::function<bool()> worldOpen;

    // ---- particles (ParticleSystem::spawn): how many were given a place, 0 when the game's assets have no sprites for that name ----
    std::function<std::size_t(const ModParticleBurst& burst)> spawnParticles;

    // ---- displays (world/display.hpp) ----
    // A new display's id (always positive), or a status when it cannot be made (an unknown block or item id).
    std::function<std::int32_t(const ModDisplay& display)> spawnDisplay;
    // Replaces the display's payload and transformation, eased over the ticks the spec asks for (Display.update by id).
    std::function<std::int32_t(int id, const ModDisplay& display)> updateDisplay;  // kOk, kErrInvalid (a bad payload) or kErrUnavailable (an id that is gone)
    std::function<bool(int id, double x, double y, double z)> moveDisplay;
    std::function<bool(int id)> removeDisplay;
    std::function<float(int id, int which)> displayNumber;  // DisplayNumber (api.hpp), 0 for an id that is gone

    // ---- what is drawn over the HUD (game/overlays.hpp) ----
    // The title and the action bar are one line each, as in the game: `owner` is the mod's own id, so that a mod cannot clear another mod's title.
    std::function<void(const std::string& owner, const std::string& title, const std::string& subtitle, int fadeIn, int stay, int fadeOut)> showTitle;
    std::function<bool(const std::string& owner, int fadeIn, int stay, int fadeOut)> setTitleTimes;  // false: the title on screen is another mod's
    std::function<void(const std::string& owner, bool reset)> clearTitles;
    std::function<void(const std::string& owner, const std::string& text)> showActionBar;
    std::function<void(const std::string& owner)> clearActionBar;
    // A boss bar's id is already namespaced by the mod that asks for it (the host puts "<modid>:" in front), so two mods never touch one bar.
    std::function<void(const std::string& id, const std::string& name, float progress, int colour, int style)> addBossBar;
    std::function<bool(const std::string& id, float progress)> setBossBarProgress;
    std::function<bool(const std::string& id, const std::string& name)> setBossBarName;
    std::function<bool(const std::string& id, int colour, int style)> setBossBarStyle;
    std::function<bool(const std::string& id)> removeBossBar;

    [[nodiscard]] bool hasWorld() const { return worldOpen && worldOpen(); }
};

class ModHost {
public:
    // `folders`: where the .wasm files are, in the order they are taken (the game's own <game dir>/mods, then Falcon's %LOCALAPPDATA%\Falcon\mods; a mod id found in
    // both is taken from the first). `configDir`: where a mod's settings and its on/off flag are kept (<configDir>/<modid>.json).
    ModHost(std::vector<std::filesystem::path> folders, std::filesystem::path configDir);
    ~ModHost();
    ModHost(const ModHost&) = delete;
    ModHost& operator=(const ModHost&) = delete;

    // Reads the folder and loads every enabled mod, in dependency order. Called once at start-up (before the game's key binds are made, so that the mods' keys are in
    // them) and again by the Mods screen's Reload. Safe to call twice: it unloads what it had first.
    void scan();
    void reload();  // scan() again, keeping each mod's on/off state
    [[nodiscard]] bool setEnabled(const std::string& id, bool on);  // load or unload that one mod now
    [[nodiscard]] bool reloadMod(const std::string& id);            // unload and load that one mod again (a new build of it)

    [[nodiscard]] const std::vector<ModEntry>& mods() const;
    [[nodiscard]] const ModEntry* find(const std::string& id) const;
    [[nodiscard]] const SandboxLimits& limits() const;
    [[nodiscard]] bool runtimeAvailable() const;  // false in a build with -DFALCON_WASM_MODS=OFF
    [[nodiscard]] const std::string& scanError() const;  // why the folder could not be read (empty when it could)
    // True while a mod is running: the game must not deliver a new event into a mod that is already inside one (its own host call can come back to the world).
    [[nodiscard]] bool busy() const;

    // ---- the game's side --------------------------------------------------------------------------------------------------
    void setBridge(ModBridge bridge);
    void tick();                    // kEventTick on every loaded mod, then kEventKeyHeld for the keys held down
    void frame(double partialTick);  // kEventFrame; what they drew is then in hud()
    // A game tick of the displays ran, and these of them were mod entities: each one's own mod hears kEventModEntityTick(a0 = id, a1 = its tag). The
    // host dispatches it, the entity's display carries no callback of the mod's: the mod moves its entity from the event, as it moves everything else.
    void modEntityTicks(const std::vector<int>& ids);
    void worldLoaded();
    void worldSaved();
    void chatReceived(const std::string& text, const std::string& sender);
    void chatSent(const std::string& text);
    void blockBroken(int x, int y, int z, const std::string& block);
    void blockPlaced(int x, int y, int z, const std::string& block);
    void itemUsed(const std::string& item);
    void playerHurt(float amount);
    void dimensionChanged(const std::string& dimension);
    void screenOpened(const std::string& screen);
    void keyEvent(const std::string& name, bool pressed);  // a key one of the mods bound was pressed or let go
    void keyHeld(const std::string& name);                 // ... and is being held down (once a tick)
    [[nodiscard]] bool runCommand(const std::string& line);  // true when a mod answered a client command

    // What the mods added to the game's tables (game/mod_content_apply.cpp applies it where the VM mods' content goes).
    [[nodiscard]] std::vector<ModBlockDef> blocks() const;
    [[nodiscard]] std::vector<ModItemDef> items() const;
    [[nodiscard]] std::vector<ModKeyDef> keys() const;
    // What the mods drew this frame, in the order they ran (cleared at the start of every frame()).
    [[nodiscard]] const std::vector<HudCommand>& hud() const;
    // The folders the mods came from: a mod may bring its own resource pack in <folder>/<modid>/ (pack.mcmeta + assets/), which the client lists as a pack folder.
    [[nodiscard]] const std::vector<std::filesystem::path>& folders() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon::wasm
