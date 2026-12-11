#pragma once

#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/manifest.hpp"

#include <cstdint>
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
    double initMillis = 0.0;
    double tickMillis = 0.0;  // a running average of the last second, so a slow mod can be seen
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
