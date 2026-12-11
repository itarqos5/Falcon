#pragma once

#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/mods/wasm/module_file.hpp"
#include "falcon/mods/wasm/runtime.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// The private side of a loaded mod: what the host functions read and write, and what the collection keeps of a mod between events. Only src/mods/wasm/ includes this.
namespace falcon::wasm {

// One loaded module. Nothing of it is reachable from the game: the client sees only `ModEntry`, and hands the mod numbers and strings through ModBridge.
class Mod {
public:
    Mod(ModEntry entry, std::filesystem::path configPath, SandboxLimits limits);
    ~Mod();
    Mod(const Mod&) = delete;
    Mod& operator=(const Mod&) = delete;

    // Parses, loads, links and calls kEventInit. False and `error` when the module cannot run at all (its manifest was already read by the caller).
    bool load(std::vector<std::uint8_t> bytes, const std::vector<HostFunction>& table, std::string& error);
    void unload();

    [[nodiscard]] const ModEntry& entry() const { return entry_; }
    [[nodiscard]] ModEntry& entry() { return entry_; }
    [[nodiscard]] const std::vector<ModBlockDef>& blocks() const { return blocks_; }
    [[nodiscard]] const std::vector<ModItemDef>& items() const { return items_; }
    [[nodiscard]] const std::vector<ModKeyDef>& keys() const { return keys_; }
    [[nodiscard]] const std::vector<HudCommand>& hud() const { return hud_; }

    void setBridge(const ModBridge* bridge) { bridge_ = bridge; }
    // Delivers one event. The event's details are set with setEventNumber/setEventText first and cleared after (clearEvent).
    // Returns the status the module's handler answered (0 when it has none), or a negative Status when it could not be called.
    std::int32_t fire(int event, std::int32_t a0 = 0, std::int32_t a1 = 0);
    // Whether that event was asked for: an event that observes the game needs the `events` permission, kEventInit/kEventTick/kEventFrame do not.
    [[nodiscard]] bool wants(int event) const;

    // ---- for the host functions (src/mods/wasm/host_functions.cpp) ----------------------------------------------
    [[nodiscard]] bool permission(std::uint32_t bit) const { return (entry_.manifest.permissionBits & bit) != 0; }
    [[nodiscard]] std::int32_t requirePermission(std::uint32_t bit) const { return permission(bit) ? kOk : kErrPermission; }
    // The per-call budget: every host function refuses to work once it is spent, so a runaway mod gets an error instead of the machine.
    [[nodiscard]] bool budgetSpent() const { return std::chrono::steady_clock::now() > deadline_; }
    [[nodiscard]] std::int32_t budgetStatus() const { return budgetSpent() ? kErrBudget : kOk; }

    // A string in the mod's memory (a pointer and a length the mod passed), and a string written back into a buffer of it. Both are bounds-checked against the
    // module's memory: a pointer outside it is kErrRange, never a read of Falcon's own memory.
    [[nodiscard]] bool readMemory(const void* mem, std::uint32_t memSize, std::uint32_t ptr, std::uint32_t len, std::string& out) const;
    [[nodiscard]] std::int32_t writeMemory(void* mem, std::uint32_t memSize, std::uint32_t ptr, std::uint32_t cap, const std::string& text) const;

    std::int32_t registerBlock(const std::string& id, float hardness, float resistance, int light, bool requiresTool, bool noOcclusion);
    std::int32_t registerItem(const std::string& id, int maxStack, int maxDamage, int rarity, const std::string& blockId);
    std::int32_t registerKey(const std::string& name, const std::string& category, int defaultKey, bool mouse);
    std::int32_t registerCommand(const std::string& name, const std::string& usage);
    [[nodiscard]] const std::vector<ModCommandDef>& commands() const { return commands_; }
    // The mod's own namespace: "ruby" -> "examplemod:ruby", "minecraft:stone" -> "examplemod:stone" (a mod cannot write into another namespace).
    [[nodiscard]] std::string namespaced(const std::string& name) const;

    void addHud(HudCommand command);
    void clearHud() { hud_.clear(); }

    // ---- particles (ParticleSystem::spawn), capped per call and per tick ------------------------------------------------
    std::int32_t spawnParticles(const ModParticleBurst& burst);

    // ---- displays (world/display.hpp): the mod's own, kept here so that it can only touch what it made, a cap can be kept, and unloading takes
    // them away again. The bridge does the summoning: this only checks, remembers and asks. -------------------------------------
    std::int32_t spawnModDisplay(ModDisplay display);  // the display's id (> 0) or a status
    // `edit` changes one part of the display's own copy of what it asked for, and the whole of it is sent again (Display.update).
    std::int32_t editModDisplay(int id, const std::function<void(ModDisplay&)>& edit);
    std::int32_t moveModDisplay(int id, double x, double y, double z);
    std::int32_t removeModDisplay(int id);
    std::int32_t clearModDisplays();  // how many were removed
    [[nodiscard]] float modDisplayNumber(int id, int which) const;
    [[nodiscard]] bool modEntityTag(int id, std::int32_t& tag) const;  // (for kEventModEntityTick: is it this mod's, and what did it call it)
    void beginEntityTicks() { entityTickDeadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(limits_.entityTickBudgetMillis); }
    // Whether this tick's shared entity budget is spent (the host stops delivering a mod's entity ticks past it, rather than each of them getting the
    // full event budget and a thousand entities costing two seconds).
    [[nodiscard]] bool entityTicksSpent() const { return std::chrono::steady_clock::now() > entityTickDeadline_; }
    [[nodiscard]] std::size_t displays() const { return displays_.size(); }

    // ---- what is drawn over the HUD (game/overlays.hpp) ---------------------------------------------------------------
    std::int32_t showTitle(const std::string& title, const std::string& subtitle, int fadeIn, int stay, int fadeOut);
    std::int32_t setTitleTimes(int fadeIn, int stay, int fadeOut);
    std::int32_t clearTitles(bool reset);
    std::int32_t showActionBar(const std::string& text);
    std::int32_t clearActionBar();
    std::int32_t addBossBar(const std::string& id, const std::string& name, float progress, int colour, int style);
    std::int32_t setBossBarProgress(const std::string& id, float progress);
    std::int32_t setBossBarName(const std::string& id, const std::string& text);
    std::int32_t setBossBarStyle(const std::string& id, int colour, int style);
    std::int32_t removeBossBar(const std::string& id);
    std::int32_t clearBossBars();

    void setEventNumber(int field, std::int32_t value);
    void setEventText(int field, std::string value);
    void clearEvent();
    [[nodiscard]] std::int32_t eventNumber(int field) const;
    [[nodiscard]] const std::string& eventText(int field) const;

    // ---- settings (api.hpp ModConfigValue), kept in <config dir>/<modid>.json -----------------------------------------
    void configSet(const std::string& key, ModConfigValue value);
    [[nodiscard]] const ModConfigValue* configGet(const std::string& key) const;
    void saveConfig() const;
    void loadConfig();

    [[nodiscard]] const ModBridge* bridge() const { return bridge_; }
    [[nodiscard]] const SandboxLimits& limits() const { return limits_; }

private:
    void setDeadline(int millis);
    [[nodiscard]] std::string bossBarId(const std::string& name) const;  // "<modid>:<name>"

    ModEntry entry_;
    std::filesystem::path configPath_;
    SandboxLimits limits_;
    std::vector<std::uint8_t> bytes_;  // the module itself: the runtime keeps pointers into it
    Runtime runtime_;
    bool hasHandler_ = false;  // the module exports falcon_on_event
    const ModBridge* bridge_ = nullptr;

    std::vector<ModBlockDef> blocks_;
    std::vector<ModItemDef> items_;
    std::vector<ModKeyDef> keys_;
    std::vector<ModCommandDef> commands_;
    std::vector<HudCommand> hud_;
    std::map<std::string, ModConfigValue> config_;
    std::chrono::steady_clock::time_point deadline_;
    std::chrono::steady_clock::time_point entityTickDeadline_;  // all of one tick's entity ticks share it (SandboxLimits::entityTickBudgetMillis)

    std::map<int, ModDisplay> displays_;  // the displays this mod summoned, by the id it was given: nobody else may touch them
    std::vector<std::string> bossBars_;   // the ids of its boss bars, already namespaced ("<modid>:<name>")
    int particlesThisTick_ = 0;           // what it has asked for since this tick began (maxParticlesPerTick)

    int event_ = -1;
    std::int32_t numbers_[5] = {0, 0, 0, 0, 0};
    std::string texts_[5];
};

// The host functions a mod may import (api.hpp's ABI), with the signature each one is linked with.
[[nodiscard]] const std::vector<HostFunction>& hostFunctions();
[[nodiscard]] std::vector<std::string> hostFunctionNames();

// The permission each event needs (0 when it needs none).
[[nodiscard]] std::uint32_t permissionForEvent(int event);

}  // namespace falcon::wasm
