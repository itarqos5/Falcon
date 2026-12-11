#include "mod_internal.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <array>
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

// ---- particles ---------------------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_particles_spawn) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermParticles); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    ModParticleBurst burst;
    burst.x = static_cast<double>(args.f32());
    burst.y = static_cast<double>(args.f32());
    burst.z = static_cast<double>(args.f32());
    burst.vx = static_cast<double>(args.f32());
    burst.vy = static_cast<double>(args.f32());
    burst.vz = static_cast<double>(args.f32());
    burst.count = args.i32();
    burst.spread = args.f32();
    burst.speed = args.f32();
    burst.lifetime = args.f32();
    burst.size = args.f32();
    const std::uint32_t colour = static_cast<std::uint32_t>(args.i32());
    const int flags = args.i32();
    if (!stringOf(mod, memory, memSize, ptr, length, burst.name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    // The tint is an ARGB colour as the HUD's are, and the alpha is not used (a particle's own picture says how solid it is).
    burst.colour = {static_cast<float>((colour >> 16) & 0xFFu) / 255.0f, static_cast<float>((colour >> 8) & 0xFFu) / 255.0f,
                    static_cast<float>(colour & 0xFFu) / 255.0f};
    burst.fullBright = (flags & 1) != 0;
    *ret = static_cast<std::uint32_t>(mod->spawnParticles(burst));
    return nullptr;
}

// ---- displays ----------------------------------------------------------------------------------------------------------------------------
// Every one of them reads its payload first (a name, or nothing for a mod entity), then the place it is put in; then the display is the mod's, by id.

// The name and the place a block, item or text display starts with.
bool readDisplayPlace(Mod* mod, void* memory, std::uint32_t memSize, Args& args, ModDisplay& display) {
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    display.x = static_cast<double>(args.f32());
    display.y = static_cast<double>(args.f32());
    display.z = static_cast<double>(args.f32());
    return stringOf(mod, memory, memSize, ptr, length, display.name);
}

FALCON_HOST(host_display_spawn_block) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayBlock;
    if (!readDisplayPlace(mod, memory, memSize, args, display)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_spawn_item) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayItem;
    if (!readDisplayPlace(mod, memory, memSize, args, display)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_spawn_text) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayText;
    if (!readDisplayPlace(mod, memory, memSize, args, display)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_spawn_mod) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayMod;
    display.tag = args.i32();  // the mod's own number, given back to it in kEventModEntityTick
    display.x = static_cast<double>(args.f32());
    display.y = static_cast<double>(args.f32());
    display.z = static_cast<double>(args.f32());
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_set_transform) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::array<float, 3> translation{args.f32(), args.f32(), args.f32()};
    const std::array<float, 4> rotation{args.f32(), args.f32(), args.f32(), args.f32()};  // a quaternion: x, y, z, w
    const std::array<float, 3> scale{args.f32(), args.f32(), args.f32()};
    const int ticks = args.i32();
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [translation, rotation, scale, ticks](ModDisplay& display) {
        display.translation = translation;
        display.rotation = rotation;
        display.scale = scale;
        display.interpolationTicks = std::max(0, ticks);  // (how many ticks the change is eased over)
    }));
    return nullptr;
}

FALCON_HOST(host_display_set_right_rotation) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::array<float, 4> rotation{args.f32(), args.f32(), args.f32(), args.f32()};
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [rotation](ModDisplay& display) { display.rightRotation = rotation; }));
    return nullptr;
}

FALCON_HOST(host_display_set_billboard) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int mode = args.i32();
    if (mode < kBillboardFixed || mode > kBillboardCenter) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [mode](ModDisplay& display) { display.billboard = mode; }));
    return nullptr;
}

FALCON_HOST(host_display_set_text) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [&text](ModDisplay& display) { display.name = text; }));
    return nullptr;
}

FALCON_HOST(host_display_set_text_style) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::uint32_t background = static_cast<std::uint32_t>(args.i32());
    const int opacity = args.i32();
    const int lineWidth = args.i32();
    const int flags = args.i32();
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [background, opacity, lineWidth, flags](ModDisplay& display) {
        display.background = background;
        display.opacity = std::clamp(opacity, 0, 255);
        display.lineWidth = std::clamp(lineWidth, 0, 2000);
        display.shadow = (flags & 1) != 0;
        display.seeThrough = (flags & 2) != 0;
    }));
    return nullptr;
}

FALCON_HOST(host_display_set_brightness) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int brightness = args.i32();
    if (brightness > 255 || brightness < -1) {  // (-1: the light of the world; else (block << 4) | sky, 0..15 each)
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [brightness](ModDisplay& display) { display.brightness = brightness; }));
    return nullptr;
}

FALCON_HOST(host_display_set_model) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int model = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float scale = args.f32();
    const float yaw = args.f32();
    if (model < kModelNone || model > kModelBlock) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [model, &name, scale, yaw](ModDisplay& display) {
        display.model = model;
        display.name = name;
        display.modelScale = std::clamp(scale, 0.01f, 16.0f);
        display.modelYaw = std::clamp(yaw, -36000.0f, 36000.0f);
    }));
    return nullptr;
}

FALCON_HOST(host_display_move) {
    FALCON_BEGIN();
    const int id = args.i32();
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    *ret = static_cast<std::uint32_t>(mod->moveModDisplay(id, x, y, z));
    return nullptr;
}

FALCON_HOST(host_display_remove) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->removeModDisplay(args.i32()));
    return nullptr;
}

FALCON_HOST(host_display_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearModDisplays());
    return nullptr;
}

FALCON_HOST(host_display_number) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int which = args.i32();
    *reinterpret_cast<float*>(ret) = mod->modDisplayNumber(id, which);  // (an f32 return: the same slot)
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

// ---- what is drawn over the HUD -------------------------------------------------------------------------------------------------------

FALCON_HOST(host_title_show) {
    FALCON_BEGIN();
    const std::uint32_t titlePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t titleLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t subtitlePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t subtitleLen = static_cast<std::uint32_t>(args.i32());
    const int fadeIn = args.i32(), stay = args.i32(), fadeOut = args.i32();
    std::string title, subtitle;
    if (!stringOf(mod, memory, memSize, titlePtr, titleLen, title) || !stringOf(mod, memory, memSize, subtitlePtr, subtitleLen, subtitle)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->showTitle(title, subtitle, fadeIn, stay, fadeOut));
    return nullptr;
}

FALCON_HOST(host_title_times) {
    FALCON_BEGIN();
    const int fadeIn = args.i32(), stay = args.i32(), fadeOut = args.i32();
    *ret = static_cast<std::uint32_t>(mod->setTitleTimes(fadeIn, stay, fadeOut));
    return nullptr;
}

FALCON_HOST(host_title_clear) {
    FALCON_BEGIN();
    const int reset = args.i32();
    *ret = static_cast<std::uint32_t>(mod->clearTitles(reset != 0));
    return nullptr;
}

FALCON_HOST(host_action_bar_set) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->showActionBar(text));
    return nullptr;
}

FALCON_HOST(host_action_bar_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearActionBar());
    return nullptr;
}

FALCON_HOST(host_bossbar_add) {
    FALCON_BEGIN();
    const std::uint32_t idPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t idLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameLen = static_cast<std::uint32_t>(args.i32());
    const float progress = args.f32();
    const int colour = args.i32();
    const int style = args.i32();
    std::string id, name;
    if (!stringOf(mod, memory, memSize, idPtr, idLen, id) || !stringOf(mod, memory, memSize, namePtr, nameLen, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->addBossBar(id, name, progress, colour, style));
    return nullptr;
}

FALCON_HOST(host_bossbar_progress) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float progress = args.f32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->setBossBarProgress(id, progress));
    return nullptr;
}

FALCON_HOST(host_bossbar_name) {
    FALCON_BEGIN();
    const std::uint32_t idPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t idLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string id, name;
    if (!stringOf(mod, memory, memSize, idPtr, idLen, id) || !stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->setBossBarName(id, name));
    return nullptr;
}

FALCON_HOST(host_bossbar_style) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int colour = args.i32();
    const int style = args.i32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->setBossBarStyle(id, colour, style));
    return nullptr;
}

FALCON_HOST(host_bossbar_remove) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->removeBossBar(id));
    return nullptr;
}

FALCON_HOST(host_bossbar_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearBossBars());
    return nullptr;
}

// The number a boss bar's colour or style goes by, from its name: the game's own names ("pink", "notched_10", game/overlays.hpp), which falcon_base
// cannot include, so the table is here. kErrInvalid for a name that is not one of them.
FALCON_HOST(host_bossbar_color_from_name) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    static constexpr const char* kNames[7] = {"pink", "blue", "red", "green", "yellow", "purple", "white"};
    for (int i = 0; i < 7; ++i) {
        if (name == kNames[i]) {
            *ret = static_cast<std::uint32_t>(i);
            return nullptr;
        }
    }
    *ret = static_cast<std::uint32_t>(kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_bossbar_style_from_name) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    static constexpr const char* kNames[5] = {"progress", "notched_6", "notched_10", "notched_12", "notched_20"};
    for (int i = 0; i < 5; ++i) {
        if (name == kNames[i]) {
            *ret = static_cast<std::uint32_t>(i);
            return nullptr;
        }
    }
    *ret = static_cast<std::uint32_t>(kErrInvalid);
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
        // particles
        {"particles_spawn", "i(iiffffffiffffii)", host_particles_spawn},
        // displays
        {"display_spawn_block", "i(iifff)", host_display_spawn_block},
        {"display_spawn_item", "i(iifff)", host_display_spawn_item},
        {"display_spawn_text", "i(iifff)", host_display_spawn_text},
        {"display_spawn_mod", "i(ifff)", host_display_spawn_mod},
        {"display_set_transform", "i(iffffffffffi)", host_display_set_transform},
        {"display_set_right_rotation", "i(iffff)", host_display_set_right_rotation},
        {"display_set_billboard", "i(ii)", host_display_set_billboard},
        {"display_set_text", "i(iii)", host_display_set_text},
        {"display_set_text_style", "i(iiiii)", host_display_set_text_style},
        {"display_set_brightness", "i(ii)", host_display_set_brightness},
        {"display_set_model", "i(iiiiff)", host_display_set_model},
        {"display_move", "i(ifff)", host_display_move},
        {"display_remove", "i(i)", host_display_remove},
        {"display_clear", "i()", host_display_clear},
        {"display_number", "f(ii)", host_display_number},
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
        // what is drawn over the HUD
        {"title_show", "i(iiiiiii)", host_title_show},
        {"title_times", "i(iii)", host_title_times},
        {"title_clear", "i(i)", host_title_clear},
        {"action_bar_set", "i(ii)", host_action_bar_set},
        {"action_bar_clear", "i()", host_action_bar_clear},
        {"bossbar_add", "i(iiiifii)", host_bossbar_add},
        {"bossbar_progress", "i(iif)", host_bossbar_progress},
        {"bossbar_name", "i(iiii)", host_bossbar_name},
        {"bossbar_style", "i(iiii)", host_bossbar_style},
        {"bossbar_remove", "i(ii)", host_bossbar_remove},
        {"bossbar_clear", "i()", host_bossbar_clear},
        {"bossbar_color_from_name", "i(ii)", host_bossbar_color_from_name},
        {"bossbar_style_from_name", "i(ii)", host_bossbar_style_from_name},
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
