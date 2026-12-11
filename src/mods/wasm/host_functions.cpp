#include "mod_internal.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <cstdint>
#include <string>

// The functions a mod may call: the whole of Falcon's mod API as seen from the module side. They are ordinary C-shaped functions, linked into a module as the
// "falcon" import module; there is nothing else for a mod to reach (no WASI, no libc, no other module: see module_file.cpp).
//
// Rules every one of them keeps, so that nothing a mod does can take the client down:
//   * a pointer and a length are checked against the module's own memory before a byte is read or written (kErrRange otherwise);
//   * a permission the manifest did not ask for is kErrPermission, before anything else happens;
//   * once the event's budget is spent they stop working and answer kErrBudget, so a mod spinning through the API cannot hold the frame;
//   * nothing here throws: no allocation failure, no bad id and no missing world becomes a C++ exception across the module boundary.

#if defined(FALCON_HAS_WASM3)
#include "wasm3.h"

namespace falcon::wasm {
namespace {

// The mod whose event is running (wasm3 keeps it as the runtime's userdata). Never null: a host function cannot run outside a call into a module.
Mod* modOf(void* runtime) { return static_cast<Mod*>(m3_GetUserData(static_cast<IM3Runtime>(runtime))); }

std::uint32_t memorySizeOf(void* runtime) { return m3_GetMemorySize(static_cast<IM3Runtime>(runtime)); }

// The arguments of a raw call, in order: the return slot first, then one 64-bit slot per argument (an i32 lives in the low half of its slot).
struct Args {
    std::uint64_t* sp;
    std::int32_t i32() { return static_cast<std::int32_t>(*reinterpret_cast<std::uint32_t*>(sp++)); }
    float f32() { return *reinterpret_cast<float*>(sp++); }
};

#define FALCON_HOST(NAME) static const void* NAME([[maybe_unused]] void* rt, [[maybe_unused]] void* ctx, std::uint64_t* sp, [[maybe_unused]] void* memory)
#define FALCON_BEGIN()                                                                                     \
    auto* const ret = reinterpret_cast<std::uint32_t*>(sp);                                                 \
    Mod* const mod = modOf(rt);                                                                            \
    if (mod == nullptr) {                                                                                  \
        *ret = static_cast<std::uint32_t>(kErrInternal);                                                    \
        return nullptr;                                                                                    \
    }                                                                                                      \
    const std::uint32_t memSize = memorySizeOf(rt);                                                         \
    Args args(sp + 1);                                                                                      \
    (void)memSize;                                                                                         \
    (void)args;                                                                                            \
    if (mod->budgetSpent()) {                                                                               \
        *ret = static_cast<std::uint32_t>(kErrBudget);                                                      \
        return nullptr;                                                                                     \
    }

// A pointer into the module's memory, as a string. False when it is outside the module or the string is absurdly long.
bool stringOf(Mod* mod, void* memory, std::uint32_t memSize, std::uint32_t ptr, std::uint32_t length, std::string& out) {
    if (length > kMaxHostString) return false;
    return mod->readMemory(memory, memSize, ptr, length, out);
}

// What a mod writes to the log is its own line, prefixed with its id, and one line: a newline or a control character in it would let it forge Falcon's own lines.
std::string logSafe(const std::string& text) {
    std::string out = text.substr(0, 512);
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
    }
    return out;
}

// ---- the API itself ----------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_api_version) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(kApiVersion);
    return nullptr;
}

FALCON_HOST(host_has_permission) {
    FALCON_BEGIN();
    const std::uint32_t bit = static_cast<std::uint32_t>(args.i32());
    *ret = static_cast<std::uint32_t>((bit != 0 && (bit & ~kPermAll) == 0 && mod->permission(bit)) ? 1 : 0);
    return nullptr;
}

FALCON_HOST(host_log) {
    FALCON_BEGIN();
    const int level = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const char* tag = level >= 2 ? "error" : level == 1 ? "warn" : "info";
    falcon::log::line("[mod:%s] %s: %s\n", mod->entry().manifest.id.c_str(), tag, logSafe(text).c_str());
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// ---- what the mod registered ------------------------------------------------------------------------------------------------------

FALCON_HOST(host_register_block) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float hardness = args.f32();
    const float resistance = args.f32();
    const int light = args.i32();
    const int flags = args.i32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->registerBlock(id, hardness, resistance, light, (flags & 1) != 0, (flags & 2) != 0));
    return nullptr;
}

FALCON_HOST(host_register_item) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int maxStack = args.i32();
    const int maxDamage = args.i32();
    const int rarity = args.i32();
    const int blockHandle = args.i32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    std::string blockId;
    if (blockHandle >= 0 && static_cast<std::size_t>(blockHandle) < mod->blocks().size()) blockId = mod->blocks()[static_cast<std::size_t>(blockHandle)].id;
    *ret = static_cast<std::uint32_t>(mod->registerItem(id, maxStack, maxDamage, rarity, blockId));
    return nullptr;
}

FALCON_HOST(host_register_key) {
    FALCON_BEGIN();
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t categoryPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t categoryLen = static_cast<std::uint32_t>(args.i32());
    const int defaultKey = args.i32();
    const int mouse = args.i32();
    std::string name, category;
    if (!stringOf(mod, memory, memSize, namePtr, nameLen, name) || !stringOf(mod, memory, memSize, categoryPtr, categoryLen, category)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->registerKey(name, category, defaultKey, mouse != 0));
    return nullptr;
}

// ---- the HUD -----------------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_hud_clear) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    mod->clearHud();
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Text;
    command.align = args.i32();
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.color = static_cast<std::uint32_t>(args.i32());
    command.shadow = args.i32() != 0;
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    if (!stringOf(mod, memory, memSize, ptr, length, command.text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_rect) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Rect;
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.x1 = static_cast<float>(args.i32());
    command.y1 = static_cast<float>(args.i32());
    command.color = static_cast<std::uint32_t>(args.i32());
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_gradient) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Gradient;
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.x1 = static_cast<float>(args.i32());
    command.y1 = static_cast<float>(args.i32());
    command.color = static_cast<std::uint32_t>(args.i32());
    command.color2 = static_cast<std::uint32_t>(args.i32());
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_sprite) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Sprite;
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.x1 = static_cast<float>(args.i32());
    command.y1 = static_cast<float>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    if (!stringOf(mod, memory, memSize, ptr, length, command.text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// ---- the world and the player ------------------------------------------------------------------------------------------------------

FALCON_HOST(host_world_open) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    *ret = static_cast<std::uint32_t>((bridge && bridge->hasWorld()) ? 1 : 0);
    return nullptr;
}

FALCON_HOST(host_world_block) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), y = args.i32(), z = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    std::string name;
    if (bridge == nullptr || !bridge->blockAt || !bridge->hasWorld() || !bridge->blockAt(x, y, z, name)) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, name));
    return nullptr;
}

FALCON_HOST(host_world_set_block) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), y = args.i32(), z = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->setBlock || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->setBlock(x, y, z, name) ? kOk : kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_world_spawn_item) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, length, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->spawnItem || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->spawnItem(item, std::clamp(count, 1, 64), x, y, z) ? kOk : kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_world_time) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    // The world's own clock (the day's tick count), through the bridge: there is no world at all without a session.
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->worldTime || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(static_cast<std::int32_t>(bridge->worldTime()));
    return nullptr;
}

FALCON_HOST(host_world_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int which = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->worldText || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, bridge->worldText(which)));
    return nullptr;
}

FALCON_HOST(host_player_number) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int which = args.i32();
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->playerNumber) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    const float value = bridge->playerNumber(which);
    *reinterpret_cast<float*>(ret) = value;  // (an f32 return: the same slot, read as a float by the module)
    return nullptr;
}

// ---- the chat, commands and sounds ------------------------------------------------------------------------------------------------

FALCON_HOST(host_chat_send) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermChat); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->chat) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    bridge->chat(text.substr(0, 256));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_command_register) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermCommands); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t usagePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t usageLen = static_cast<std::uint32_t>(args.i32());
    std::string name, usage;
    if (!stringOf(mod, memory, memSize, namePtr, nameLen, name) || !stringOf(mod, memory, memSize, usagePtr, usageLen, usage)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->registerCommand(name, usage));
    return nullptr;
}

FALCON_HOST(host_sound_play) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermSound); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float volume = args.f32();
    const float pitch = args.f32();
    std::string event;
    if (!stringOf(mod, memory, memSize, ptr, length, event)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->playSound) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    bridge->playSound(event, std::clamp(volume, 0.0f, 4.0f), std::clamp(pitch, 0.5f, 2.0f));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// ---- settings ------------------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_config_set_number) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float value = args.f32();
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    ModConfigValue setting;
    setting.kind = ModConfigValue::Kind::Number;
    setting.number = value;
    mod->configSet(key, std::move(setting));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_config_set_flag) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int value = args.i32();
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    ModConfigValue setting;
    setting.kind = ModConfigValue::Kind::Flag;
    setting.flag = value != 0;
    mod->configSet(key, std::move(setting));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_config_set_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t keyPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t keyLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string key, text;
    if (!stringOf(mod, memory, memSize, keyPtr, keyLen, key) || !stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    if (text.size() > mod->limits().maxConfigValueBytes) {
        *ret = static_cast<std::uint32_t>(kErrFull);
        return nullptr;
    }
    ModConfigValue setting;
    setting.kind = ModConfigValue::Kind::Text;
    setting.text = std::move(text);
    mod->configSet(key, std::move(setting));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_config_get_number) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModConfigValue* setting = mod->configGet(key);
    *reinterpret_cast<float*>(ret) = setting != nullptr && setting->kind == ModConfigValue::Kind::Number ? static_cast<float>(setting->number) : 0.0f;
    return nullptr;
}

FALCON_HOST(host_config_get_flag) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModConfigValue* setting = mod->configGet(key);
    *ret = static_cast<std::uint32_t>((setting != nullptr && setting->kind == ModConfigValue::Kind::Flag && setting->flag) ? 1 : 0);
    return nullptr;
}

FALCON_HOST(host_config_get_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t keyPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t keyLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    std::string key;
    if (!stringOf(mod, memory, memSize, keyPtr, keyLen, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModConfigValue* setting = mod->configGet(key);
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, setting != nullptr && setting->kind == ModConfigValue::Kind::Text ? setting->text : std::string()));
    return nullptr;
}

// ---- the details of the event being delivered ----------------------------------------------------------------------------------------

FALCON_HOST(host_event_number) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->eventNumber(args.i32()));
    return nullptr;
}

FALCON_HOST(host_event_string) {
    FALCON_BEGIN();
    const int field = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, mod->eventText(field)));
    return nullptr;
}

}  // namespace

// The table: every import a mod may name, with the signature it must declare. The signature is wasm3's spelling of the function's type - its return type, then the
// arguments in brackets - and a module that declares one of these with a different type is refused rather than called with the wrong stack (runtime.hpp's link()).
const std::vector<HostFunction>& hostFunctions() {
    static const std::vector<HostFunction> table{
        // the module itself
        {"api_version", "i()", host_api_version},
        {"has_permission", "i(i)", host_has_permission},
        {"log", "i(iii)", host_log},
        // what it registers
        {"register_block", "i(iiffii)", host_register_block},
        {"register_item", "i(iiiiii)", host_register_item},
        {"register_key", "i(iiiiii)", host_register_key},
        // the HUD
        {"hud_clear", "i()", host_hud_clear},
        {"hud_text", "i(iiiiiii)", host_hud_text},
        {"hud_rect", "i(iiiii)", host_hud_rect},
        {"hud_gradient", "i(iiiiii)", host_hud_gradient},
        {"hud_sprite", "i(iiiiii)", host_hud_sprite},
        // the world and the player
        {"world_open", "i()", host_world_open},
        {"world_block", "i(iiiii)", host_world_block},
        {"world_set_block", "i(iiiii)", host_world_set_block},
        {"world_spawn_item", "i(iiifff)", host_world_spawn_item},
        {"world_time", "i()", host_world_time},
        {"world_text", "i(iii)", host_world_text},
        {"player_number", "f(i)", host_player_number},
        // the chat, commands and sounds
        {"chat_send", "i(ii)", host_chat_send},
        {"command_register", "i(iiii)", host_command_register},
        {"sound_play", "i(iiff)", host_sound_play},
        // settings
        {"config_set_number", "i(iif)", host_config_set_number},
        {"config_set_flag", "i(iii)", host_config_set_flag},
        {"config_set_text", "i(iiii)", host_config_set_text},
        {"config_get_number", "f(ii)", host_config_get_number},
        {"config_get_flag", "i(ii)", host_config_get_flag},
        {"config_get_text", "i(iiii)", host_config_get_text},
        // what the event being delivered carries
        {"event_number", "i(i)", host_event_number},
        {"event_string", "i(iii)", host_event_string},
    };
    return table;
}

std::vector<std::string> hostFunctionNames() {
    std::vector<std::string> names;
    for (const HostFunction& entry : hostFunctions()) names.emplace_back(entry.name);
    return names;
}

}  // namespace falcon::wasm

#else  // a build with no WebAssembly runtime: the table is empty, and every module is refused for the imports it would need

namespace falcon::wasm {

const std::vector<HostFunction>& hostFunctions() {
    static const std::vector<HostFunction> empty;
    return empty;
}

std::vector<std::string> hostFunctionNames() { return {}; }

}  // namespace falcon::wasm

#endif
