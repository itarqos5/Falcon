#pragma once

#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/mods/wasm/module_file.hpp"
#include "falcon/mods/wasm/runtime.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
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

    // ---- content, version 2: the whole of a definition, not just the handful of numbers register_block takes ----------------------------------
    // A definition is made by one call (defineBlock/defineItem, which answers its handle) and then filled in by the calls that follow it, each of which names
    // the handle it belongs to. A handle that belongs to another mod, or to nothing, is kErrInvalid: they are indices into this mod's own lists.
    std::int32_t defineBlock(ModBlockDef def);          // the handle (>= 0) or a status
    std::int32_t defineItem(ModItemDef def);            // (def.blockId is already resolved by the caller)
    std::int32_t blockText(int handle, int which, const std::string& text);
    std::int32_t blockAddProperty(int handle, const std::string& name, const std::string& values);
    std::int32_t blockAddBox(int handle, const std::array<int, 6>& box);
    std::int32_t blockAddDrop(int handle, ModBlockDrop drop);
    std::int32_t itemText(int handle, int which, const std::string& text);
    std::int32_t itemAddToolRule(int handle, ModToolRule rule);
    std::int32_t itemAddEffect(int handle, ModEffect effect);

    // ---- recipes (ExtraShapedRecipe and the rest, world/recipes.hpp): built one piece at a time, capped by SandboxLimits::maxRecipes ------------
    std::int32_t beginShapedRecipe(const std::string& result, int count, const std::string& group);
    std::int32_t addShapedRow(int handle, const std::string& row);
    std::int32_t addShapedKey(int handle, int symbol, const std::string& item);
    std::int32_t beginShapelessRecipe(const std::string& result, int count, const std::string& group);
    std::int32_t addShapelessIngredient(int handle, const std::string& item);
    std::int32_t addCookingRecipe(ModCookingRecipeDef def);  // (the ingredient and the result are already filled in)
    std::int32_t addBrewingRecipe(ModBrewingRecipeDef def);
    [[nodiscard]] const ModRecipes& recipes() const { return recipes_; }

    // ---- the player (the `player` permission): every write is counted here first (SandboxLimits::maxPlayerWritesPerTick) --------------------
    [[nodiscard]] std::int32_t countPlayerWrite();  // kOk, or kErrFull when this tick's allowance is spent

    // ---- the world's writes: what a call changed is counted against this tick's allowance (maxWorldWritesPerTick) ----------------------------
    [[nodiscard]] std::int32_t countWorldWrites(int blocksChanged);
    [[nodiscard]] int worldWritesLeft() const { return std::max(0, limits_.maxWorldWritesPerTick - worldWritesThisTick_); }

    // ---- what the mod keeps in the world that is open (the `storage` permission) --------------------------------------------------------------
    // The calls go through the bridge; what is counted here is the mod's own share of it (maxDataKeys, maxDataWritesPerTick), so a runaway mod is refused
    // rather than obeyed, whatever the store underneath would allow.
    std::int32_t dataSet(const std::string& key, const std::string& value);
    std::int32_t dataGet(const std::string& key, std::string& value) const;
    std::int32_t dataRemove(const std::string& key);
    [[nodiscard]] std::vector<std::string> dataKeys() const;
    void noteStoredKey(const std::string& key);  // (a key read back off the store counts too: it is the same allowance)

    // ---- real mod entities (the `entities` permission) --------------------------------------------------------------------------------------
    std::int32_t spawnEntity(ModEntitySpec spec);  // the entity's id (> 0) or a status
    // `edit` changes this mod's own copy of what it asked for, and the whole of it is sent to the client again (the display's own update).
    std::int32_t editEntity(int id, const std::function<void(ModEntitySpec&)>& edit);
    std::int32_t moveEntity(int id, double x, double y, double z);
    std::int32_t removeEntity(int id);
    std::int32_t clearEntities();  // how many were removed
    [[nodiscard]] float entityNumber(int id, int which) const;
    std::int32_t setEntityNumber(int id, int which, float value);
    std::int32_t setEntityFlag(int id, int flag, bool on);
    std::int32_t hurtEntity(int id, float amount, int source);
    [[nodiscard]] bool ownsEntity(int id) const { return entitySpecs_.find(id) != entitySpecs_.end(); }
    [[nodiscard]] std::size_t entities() const { return entitySpecs_.size(); }
    // Whether an id is one of this mod's, and what it called it (for kEventEntityTick and the rest: an id belongs to the mod that spawned it).
    [[nodiscard]] bool entityTagOf(int id, std::int32_t& tag) const;
    [[nodiscard]] bool entityTypeOf(int id, std::string& type) const;

    // ---- emitters (render/particle_emitters.hpp, the `particles` permission) ----------------------------------------------------------------
    std::int32_t addEmitter(ModEmitterSpec spec);  // its id (> 0) or a status
    std::int32_t updateEmitter(int id, ModEmitterSpec spec);
    std::int32_t moveEmitter(int id, double x, double y, double z);
    std::int32_t removeEmitter(int id);
    std::int32_t clearEmitters();  // how many were removed
    [[nodiscard]] std::size_t emitters() const { return emitters_.size(); }

    // ---- the damage of the event being delivered -------------------------------------------------------------------------------------------
    // A mod that wants a blow on its entity to land differently calls entity_incoming_damage from the event: it is kept here, and the client reads it back
    // once the handler has answered (kEventEntityHurt and kEventEntityAttacked only).
    // mod_call: set by the host, which knows the other mods. The length of the answer, or a status.
    std::function<std::int32_t(Mod& from, const std::string& to, const std::string& message, std::string& reply)> caller;
    bool running = false;  // an event of this mod's is on the stack: it is not entered a second time
    void setAsk(ModAsk* asked) { ask_ = asked; }  // (the question the event being delivered may answer)
    [[nodiscard]] ModAsk* asked() const { return ask_; }
    void setIncomingDamage(float amount);
    [[nodiscard]] float incomingDamage() const { return incomingDamage_; }  // (negative: it never said)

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
    void flushConfig();  // writes the settings file if config_set_* changed anything during the event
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
    bool configDirty_ = false;  // (the file is written once when the event returns, not on every config_set call)
    std::chrono::steady_clock::time_point deadline_;
    std::chrono::steady_clock::time_point entityTickDeadline_;  // all of one tick's entity ticks share it (SandboxLimits::entityTickBudgetMillis)

    std::map<int, ModDisplay> displays_;  // the displays this mod summoned, by the id it was given: nobody else may touch them
    std::vector<std::string> bossBars_;   // the ids of its boss bars, already namespaced ("<modid>:<name>")
    int particlesThisTick_ = 0;           // what it has asked for since this tick began (maxParticlesPerTick)

    // version 2: what the new groups cost in one tick, and what the mod keeps where
    ModRecipes recipes_;
    std::map<int, ModEntitySpec> entitySpecs_;  // its real entities, by id (only for the ids it was given)
    std::map<int, ModEmitterSpec> emitters_;    // its emitters, by id
    std::set<std::string> dataKeys_;             // the keys it has put in the world's store (maxDataKeys)
    int worldWritesThisTick_ = 0, dataWritesThisTick_ = 0, playerWritesThisTick_ = 0, entitySpawnsThisTick_ = 0;
    ModAsk* ask_ = nullptr;
    float incomingDamage_ = -1.0f;  // (negative: the handler has not said what gets through, so the blow lands as it was)

    int event_ = -1;
    std::int32_t numbers_[kFieldCount] = {};
    std::string texts_[kTextCount];
};

// The host functions a mod may import (api.hpp's ABI), with the signature each one is linked with.
[[nodiscard]] const std::vector<HostFunction>& hostFunctions();
[[nodiscard]] std::vector<std::string> hostFunctionNames();

// The permission each event needs (0 when it needs none).
[[nodiscard]] std::uint32_t permissionForEvent(int event);

}  // namespace falcon::wasm
