#include "game_session_internal.hpp"

#include "falcon/game/item_render.hpp"
#include "falcon/util/log.hpp"

#include <cmath>
#include <cstdlib>
#include <set>

// The mods of the mods folder, running in the VM (jvm/mod_runtime.hpp). The client starts them before anything else (so that their blocks, items and keys are in the game's tables when the
// world opens); here every game tick the handlers they registered for the client tick are run again, every frame their HUDs are run and what they drew is drawn, and a key a mod asked for
// is passed on. What a handler says to the player goes into the chat. What a mod's Java methods would do to the world is not run.

namespace falcon {
namespace {

bool modsDisabled() {
    static const bool disabled = std::getenv("FALCON_NO_MODS") != nullptr;  // (to play without them)
    return disabled;
}

// The client's own display (world/display.hpp) for one a mod asked for: the numbers and strings the bridge carried, and nothing else. False when the
// block or item id it names is not one the game has, which is what the host function answers kErrInvalid for.
bool displayFromModSpec(const wasm::ModDisplay& spec, Display& out) {
    out = Display{};
    out.x = out.xo = spec.x;  // (nowhere to slide from: it is summoned where it is asked for)
    out.y = out.yo = spec.y;
    out.z = out.zo = spec.z;
    out.transform.translation = spec.translation;
    out.transform.leftRotation = Quat{spec.rotation[0], spec.rotation[1], spec.rotation[2], spec.rotation[3]};
    out.transform.scale = spec.scale;
    out.transform.rightRotation = Quat{spec.rightRotation[0], spec.rightRotation[1], spec.rightRotation[2], spec.rightRotation[3]};
    out.interpolationTicks = std::max(0, spec.interpolationTicks);
    out.billboard = static_cast<Billboard>(std::clamp(spec.billboard, 0, 3));
    out.background = spec.background;
    out.opacity = std::clamp(spec.opacity, 0, 255);
    out.lineWidth = std::clamp(spec.lineWidth, 0, 2000);
    out.shadow = spec.shadow;
    out.seeThrough = spec.seeThrough;
    out.brightness = spec.brightness;
    out.modelScale = spec.modelScale;
    out.modelYaw = spec.modelYaw;
    switch (spec.kind) {
        case wasm::kDisplayBlock: {
            const auto block = blockRegistry().find(spec.name);
            if (!block) return false;
            out.kind = DisplayKind::Block;
            out.block = *block;
            break;
        }
        case wasm::kDisplayItem: {
            const auto item = itemRegistry().find(spec.name);
            if (!item) return false;
            out.kind = DisplayKind::Item;
            out.stack = ItemStack(*item, 1);
            break;
        }
        case wasm::kDisplayText:
            out.kind = DisplayKind::Text;
            out.text = spec.name;
            break;
        default:  // wasm::kDisplayMod: Falcon's own generic entity
            out.kind = DisplayKind::Mod;
            out.model = spec.model == wasm::kModelItem ? DisplayModelKind::Item : spec.model == wasm::kModelBlock ? DisplayModelKind::Block : DisplayModelKind::None;
            if (out.model == DisplayModelKind::Item) {
                const auto item = itemRegistry().find(spec.name);
                if (!item) return false;
                out.stack = ItemStack(*item, 1);
            } else if (out.model == DisplayModelKind::Block) {
                const auto block = blockRegistry().find(spec.name);
                if (!block) return false;
                out.block = *block;
            }
            break;
    }
    return true;
}

}  // namespace

void GameSession::tickMods() {
    tickWasmMods();  // (Falcon's own mods run beside the VM's, and whether any of those are there is their own business)
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || remote_ || host == nullptr || host->mods().empty()) return;
    host->setHost(modHostState(modGuiWidth_, modGuiHeight_));
    for (const jvm::ModHost::Said& said : host->tick()) addChatMessage("§7[" + said.mod + "]§r " + said.text);
}

// What the mods may ask the client: where the player and the camera are, how big the window is, which world this is, what block is where, the language and the font.
jvm::HostState GameSession::modHostState(int guiWidth, int guiHeight) const {
    jvm::HostState state;
    state.x = player_.x;
    state.y = player_.y;
    state.z = player_.z;
    state.yaw = player_.yaw;
    state.pitch = player_.pitch;
    state.health = static_cast<int>(std::ceil(vitals_.health));
    state.food = player_.foodLevel;
    const Camera cam = camera();
    state.camX = cam.x;
    state.camY = cam.y;
    state.camZ = cam.z;
    state.camYaw = cam.look.yaw;
    state.camPitch = cam.look.pitch;
    state.camFov = cam.fov;
    state.eyeHeight = cam.y - player_.y;
    state.playerFlags = (player_.sneaking ? 1 : 0) | (player_.onGround ? 2 : 0) | (player_.inWater ? 4 : 0) | (info_.gameType == 1 ? 8 : 0) | (info_.gameType == 3 ? 16 : 0) | (dead_ ? 0 : 32);
    state.guiWidth = guiWidth;
    state.guiHeight = guiHeight;
    state.framebufferWidth = modFramebufferWidth_;
    state.framebufferHeight = modFramebufferHeight_;
    state.guiScale = guiWidth > 0 ? std::max(1, modFramebufferWidth_ / guiWidth) : 2;
    double cx = 0.0, cy = 0.0;
    int ww = 1, wh = 1;
    window_.cursorPosition(cx, cy);
    window_.windowSize(ww, wh);
    state.mouseX = cx * static_cast<double>(guiWidth) / static_cast<double>(std::max(ww, 1));
    state.mouseY = cy * static_cast<double>(guiHeight) / static_cast<double>(std::max(wh, 1));
    state.gameTime = static_cast<double>(playerAgeTicks_);
    state.dimension = dimension_ == 1 ? "minecraft:the_nether" : dimension_ == 2 ? "minecraft:the_end" : "minecraft:overworld";
    state.worldName = info_.name.empty() ? info_.folder : info_.name;
    state.worldKind = remote_ ? 1 : 0;
    state.playerName = services_.playerName;
    state.playerUuid = services_.playerUuid;
    state.keyDown = [this](int k) { return window_.keyDown(k); };
    state.textWidth = [this](const std::string& text) { return services_.font.width(text); };
    state.translate = [this](const std::string& key) { return services_.language.get(key); };
    state.blockAt = [this](int x, int y, int z) {
        const Block b = renderer_.level().block(x, y, z);
        const std::string& name = blockRegistry().type(b).name;
        return name.find(':') == std::string::npos ? "minecraft:" + name : name;
    };
    state.blockFlags = [this](int x, int y, int z) {
        const StateInfo& info = blockRegistry().state(renderer_.level().block(x, y, z));
        return 1 | (info.has(kStateOpaqueCube) ? 2 : 0) | (info.has(kStateFullCollision) ? 4 : 0);
    };
    return state;
}

// What the mods drew in the level, after the entities: their pipelines' vertices, drawn by the world renderer.
void GameSession::renderModLevel(const Camera& camera, int framebufferWidth, int framebufferHeight) {
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return;
    modFramebufferWidth_ = framebufferWidth;
    modFramebufferHeight_ = framebufferHeight;
    host->setHost(modHostState(modGuiWidth_, modGuiHeight_));
    renderer_.drawModGeometry(camera, framebufferWidth, framebufferHeight, host->renderLevel(static_cast<float>(partialTick_)));
}

// Fabric's client commands: a line a mod has a command for is answered by the mod, before the server or the game's own commands hear of it.
bool GameSession::runModCommand(const std::string& line) {
    if (wasm::ModHost* wasmHost = wasmMods(); wasmHost != nullptr && wasmHost->runCommand(line)) return true;
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return false;
    host->setHost(modHostState(modGuiWidth_, modGuiHeight_));
    if (!host->runCommand(line)) return false;
    for (const jvm::ModHost::Said& said : host->takeSaid()) addChatMessage(said.text);
    return true;
}

void GameSession::modKeyEvent(const KeyId& key, bool pressed) {
    wasmModKeyEvent(key, pressed);
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return;
    for (std::size_t i = kKeyMappingCount; i < totalKeyMappingCount(); ++i) {
        if (services_.options.keyBindings.key(i) == key) {
            falcon::log::line("[mod] key event: '%s' pressed=%d\n", keyMappingAt(i).name, pressed ? 1 : 0);
            host->keyEvent(keyMappingAt(i).name, pressed);
        }
    }
}

// What the mods' HUDs drew this frame, drawn with the client's own graphics: rectangles, text, pictures and items, in the places the mods gave them.
void GameSession::renderModHud(GuiGraphics& g, int guiWidth, int guiHeight) {
    renderWasmModHud(g, guiWidth, guiHeight);
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return;
    modGuiWidth_ = guiWidth;
    modGuiHeight_ = guiHeight;
    host->setHost(modHostState(guiWidth, guiHeight));

    const auto round = [](float v) { return static_cast<int>(std::lround(v)); };
    static std::set<std::string> missing;  // (a picture a mod names that is not there is looked for once)
    int scissors = 0;
    for (const jvm::DrawCmd& c : host->renderHud()) {
        switch (c.kind) {
            case jvm::DrawCmd::Kind::Fill:
                g.fill(round(c.x0), round(c.y0), round(c.x1), round(c.y1), c.color);
                break;
            case jvm::DrawCmd::Kind::Gradient: {  // top to bottom, a row at a time
                const int y0 = round(c.y0), y1 = round(c.y1);
                for (int y = y0; y < y1 && y - y0 < 600; ++y) {
                    const float t = y1 > y0 ? static_cast<float>(y - y0) / static_cast<float>(y1 - y0) : 0.0f;
                    std::uint32_t argb = 0;
                    for (int shift = 24; shift >= 0; shift -= 8) {
                        const float a = static_cast<float>((c.color >> shift) & 0xFFu), b = static_cast<float>((c.color2 >> shift) & 0xFFu);
                        argb |= static_cast<std::uint32_t>(a + (b - a) * t) << shift;
                    }
                    g.fill(round(c.x0), y, round(c.x1), y + 1, argb);
                }
                break;
            }
            case jvm::DrawCmd::Kind::Text: {
                float x = c.x0;
                if (c.centered) x -= static_cast<float>(g.textWidth(c.text)) / 2.0f;
                g.text(c.text, x, c.y0, c.color, c.shadow);
                break;
            }
            case jvm::DrawCmd::Kind::Blit: {
                if (missing.count(c.text) != 0) break;
                try {
                    if (c.text.rfind("sprite:", 0) == 0) {
                        std::string id = c.text.substr(7);
                        if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
                        g.blitSprite(id, round(c.x0), round(c.y0), round(c.x1 - c.x0), round(c.y1 - c.y0));
                    } else {  // "examplemod:textures/gui/icon.png": the texture manager's key leaves out "textures/"
                        std::string key = c.text;
                        const std::size_t colon = key.find(':');
                        std::string ns = colon == std::string::npos ? "minecraft" : key.substr(0, colon);
                        std::string path = colon == std::string::npos ? key : key.substr(colon + 1);
                        if (path.rfind("textures/", 0) == 0) path.erase(0, 9);
                        key = ns == "minecraft" ? path : ns + ":" + path;
                        const Texture2D& texture = g.textures().get(key);
                        g.blit(texture, round(c.x0), round(c.y0), c.u, c.v, round(c.x1 - c.x0), round(c.y1 - c.y0), static_cast<int>(c.regionW), static_cast<int>(c.regionH), c.texW, c.texH, 0xFFFFFFFFu);
                    }
                } catch (const std::exception&) {
                    missing.insert(c.text);
                }
                break;
            }
            case jvm::DrawCmd::Kind::Item: {
                if (const auto item = itemRegistry().find(c.text)) drawItemStack(g, itemIcons_, ItemStack(*item, 1), round(c.x0), round(c.y0));
                break;
            }
            case jvm::DrawCmd::Kind::ScissorOn:
                g.enableScissor(round(c.x0), round(c.y0), round(c.x1), round(c.y1));
                ++scissors;
                break;
            case jvm::DrawCmd::Kind::ScissorOff:
                if (scissors > 0) {
                    g.disableScissor();
                    --scissors;
                }
                break;
        }
    }
    while (scissors-- > 0) g.disableScissor();
}

// ---- Falcon's own mods (WebAssembly, mods/wasm/) ------------------------------------------------------------------------------------
// The same hooks as the VM's mods, beside them: a tick, the HUD, the keys. The difference is where the code runs - inside an interpreter with no way out of its own
// memory (docs/mods/sandbox.md) - and that what a mod may touch of the world is exactly what is set in the bridge below.

wasm::ModHost* GameSession::wasmMods() {
    std::shared_ptr<wasm::ModHost>& host = services_.wasmMods;
    if (!host || !host->runtimeAvailable() || host->busy()) return nullptr;
    return host.get();
}

// What a mod may reach of the game: block read and write, an item dropped, the player's numbers, the world's name, chat and sound. Every call arrives on the game
// thread, inside a host function, and none of them is a pointer into Falcon: a mod passes numbers and strings, and gets numbers and strings back.
wasm::ModBridge GameSession::wasmBridge() {
    wasm::ModBridge bridge;
    bridge.worldOpen = [this] { return ready_; };
    bridge.blockAt = [this](int x, int y, int z, std::string& name) {
        const Block block = renderer_.level().block(x, y, z);
        const std::string& id = blockRegistry().type(block).name;
        name = id.find(':') == std::string::npos ? "minecraft:" + id : id;
        return true;
    };
    bridge.setBlock = [this](int x, int y, int z, const std::string& id) {
        const auto block = blockRegistry().find(id);
        if (!block) return false;
        return setBlock(x, y, z, *block);
    };
    bridge.spawnItem = [this](const std::string& id, int count, double x, double y, double z) {
        const auto item = itemRegistry().find(id);
        if (!item) return false;
        itemEntities_.spawn(ItemStack(*item, std::clamp(count, 1, 64)), x, y, z, 0.0, 0.0, 0.0, 10, 0.0f);
        return true;
    };
    bridge.chat = [this](const std::string& text) { addChatMessage(text); };
    bridge.playSound = [this](const std::string& event, float volume, float pitch) { services_.sounds.play(event, SoundSource::Players, volume, pitch); };
    bridge.keyDown = [this](int key) { return window_.keyDown(key); };
    bridge.playerNumber = [this](int which) -> float {
        switch (which) {
            case wasm::kPlayerX: return static_cast<float>(player_.x);
            case wasm::kPlayerY: return static_cast<float>(player_.y);
            case wasm::kPlayerZ: return static_cast<float>(player_.z);
            case wasm::kPlayerBodyY: return static_cast<float>(player_.y);
            case wasm::kPlayerYaw: return player_.yaw;
            case wasm::kPlayerPitch: return player_.pitch;
            case wasm::kPlayerHealth: return vitals_.health;
            case wasm::kPlayerFood: return static_cast<float>(vitals_.food);
            default: return 0.0f;
        }
    };
    bridge.worldText = [this](int which) -> std::string {
        switch (which) {
            case wasm::kWorldDimension: return dimension_ == 1 ? "minecraft:the_nether" : dimension_ == 2 ? "minecraft:the_end" : "minecraft:overworld";
            case wasm::kWorldName: return info_.name.empty() ? info_.folder : info_.name;
            case wasm::kWorldPlayerName: return services_.playerName;
            case wasm::kWorldPlayerUuid: return services_.playerUuid;
            default: return {};
        }
    };
    bridge.worldTime = [this]() -> std::int64_t { return static_cast<std::int64_t>(gameTime_); };

    // ---- the particles (particle_system.hpp): the game's own ParticleEngine.add, by name ----
    bridge.spawnParticles = [this](const wasm::ModParticleBurst& burst) -> std::size_t {
        return particles_.spawn(burst.name, burst.x, burst.y, burst.z, burst.vx, burst.vy, burst.vz, burst.count, burst.spread, burst.speed, burst.lifetime,
                                burst.size, burst.colour, burst.fullBright);
    };

    // ---- the displays (world/display.hpp): what a mod summons is a Display of this world's own list ----
    bridge.spawnDisplay = [this](const wasm::ModDisplay& spec) -> std::int32_t {
        Display display;
        if (!displayFromModSpec(spec, display)) return wasm::kErrInvalid;
        // A mod entity has no callback of the mod's in it: the display's own tick only says that this one is due, and the host fires kEventModEntityTick
        // for it once the display list has finished being walked (tickWasmMods), so that the mod may move, summon or remove displays from the event.
        if (display.kind == DisplayKind::Mod) display.onTick = [this](Display& self) { pendingModEntityTicks_.push_back(self.id); };
        return spawnDisplay(std::move(display));
    };
    bridge.updateDisplay = [this](int id, const wasm::ModDisplay& spec) -> std::int32_t {
        if (findDisplay(id) == nullptr) return wasm::kErrUnavailable;  // (the world was closed under it: the mod's list forgets it)
        Display display;
        if (!displayFromModSpec(spec, display)) return wasm::kErrInvalid;
        return updateDisplay(id, std::move(display)) ? wasm::kOk : wasm::kErrUnavailable;
    };
    bridge.moveDisplay = [this](int id, double x, double y, double z) { return moveDisplay(id, x, y, z); };
    bridge.removeDisplay = [this](int id) { return removeDisplay(id); };
    bridge.displayNumber = [this](int id, int which) -> float {
        const Display* display = findDisplay(id);
        if (display == nullptr) return 0.0f;
        switch (which) {
            case wasm::kDisplayX: return static_cast<float>(display->x);
            case wasm::kDisplayY: return static_cast<float>(display->y);
            case wasm::kDisplayZ: return static_cast<float>(display->z);
            case wasm::kDisplayYaw: return display->modelYaw;
            case wasm::kDisplayScale: return display->modelScale;
            default: return 0.0f;
        }
    };

    // ---- what is drawn over the HUD (game/overlays.hpp) ----
    // The title and the action bar line are one each, as in the game: the mod that put one up is its owner, and only that mod may retime or clear it.
    bridge.showTitle = [this](const std::string& owner, const std::string& title, const std::string& subtitle, int fadeIn, int stay, int fadeOut) {
        overlays_.showTitle(title, subtitle, fadeIn, stay, fadeOut);
        modTitleOwner_ = owner;
    };
    bridge.setTitleTimes = [this](const std::string& owner, int fadeIn, int stay, int fadeOut) {
        if (!modTitleOwner_.empty() && modTitleOwner_ != owner) return false;
        overlays_.setTitleTimes(fadeIn, stay, fadeOut);
        return true;
    };
    bridge.clearTitles = [this](const std::string& owner, bool reset) {
        if (modTitleOwner_ != owner) return;
        overlays_.clearTitles(reset);
        modTitleOwner_.clear();
    };
    bridge.showActionBar = [this](const std::string& owner, const std::string& text) {
        overlays_.showActionBar(text);
        modActionBarOwner_ = owner;
    };
    bridge.clearActionBar = [this](const std::string& owner) {
        if (modActionBarOwner_ != owner) return;
        overlays_.clearActionBar();
        modActionBarOwner_.clear();
    };
    // The boss bars are keyed by the id the mod asked for, already prefixed with its own namespace: two mods' bars of the same name are two bars.
    bridge.addBossBar = [this](const std::string& id, const std::string& name, float progress, int colour, int style) {
        overlays_.addBossBar(id, name, progress, bossBarColorFromNumber(colour), bossBarStyleFromNumber(style));
    };
    bridge.setBossBarProgress = [this](const std::string& id, float progress) { return overlays_.setBossBarProgress(id, progress); };
    bridge.setBossBarName = [this](const std::string& id, const std::string& name) { return overlays_.setBossBarName(id, name); };
    bridge.setBossBarStyle = [this](const std::string& id, int colour, int style) {
        return overlays_.setBossBarStyle(id, bossBarColorFromNumber(colour), bossBarStyleFromNumber(style));
    };
    bridge.removeBossBar = [this](const std::string& id) { return overlays_.removeBossBar(id); };
    return bridge;
}

void GameSession::tickWasmMods() {
    wasm::ModHost* host = wasmMods();
    if (host == nullptr) {
        pendingModEntityTicks_.clear();  // (no mods at all, or one is inside an event: the entities' ticks are dropped, not saved for later)
        return;
    }
    host->tick();
    // The mod entities the display list ticked this game tick (tickDisplays runs first): the host delivers kEventModEntityTick to the mod that summoned
    // each, now that the list is no longer being walked - the mod moves its entity from the event, and may summon or remove displays there.
    if (!pendingModEntityTicks_.empty()) {
        host->modEntityTicks(pendingModEntityTicks_);
        pendingModEntityTicks_.clear();
    }
    // A key a mod bound that is being held down: the mod hears of it once a tick while it stays down (kEventKeyHeld).
    for (std::size_t i = kKeyMappingCount; i < totalKeyMappingCount(); ++i) {
        const KeyId key = services_.options.keyBindings.key(i);
        if (key.isUnbound() || key.type != KeyId::Type::Keyboard) continue;
        if (window_.keyDown(key.code)) host->keyHeld(keyMappingAt(i).name);
    }
}

void GameSession::wasmModKeyEvent(const KeyId& key, bool pressed) {
    wasm::ModHost* host = wasmMods();
    if (host == nullptr) return;
    for (std::size_t i = kKeyMappingCount; i < totalKeyMappingCount(); ++i) {
        if (!(services_.options.keyBindings.key(i) == key)) continue;
        host->keyEvent(keyMappingAt(i).name, pressed);
    }
}

// What the mods drew this frame, with the client's own graphics: the same shapes the VM mods draw (game/mod_content_apply.cpp), so a mod's HUD is drawn in the same
// layer, at the same GUI scale, and clipped by the same screen.
void GameSession::renderWasmModHud(GuiGraphics& g, int guiWidth, int guiHeight) {
    (void)guiWidth;   // (a mod's HUD commands are already in GUI units: the client draws them as they come)
    (void)guiHeight;
    wasm::ModHost* host = wasmMods();
    if (host == nullptr) return;
    host->frame(partialTick_);
    const auto round = [](float v) { return static_cast<int>(std::lround(v)); };
    static std::set<std::string> missing;  // (a picture a mod names that is not there is looked for once)
    for (const wasm::HudCommand& command : host->hud()) {
        switch (command.kind) {
            case wasm::HudCommand::Kind::Rect:
                g.fill(round(command.x0), round(command.y0), round(command.x1), round(command.y1), command.color);
                break;
            case wasm::HudCommand::Kind::Gradient: {  // top to bottom, a row at a time
                const int y0 = round(command.y0), y1 = round(command.y1);
                for (int y = y0; y < y1 && y - y0 < 600; ++y) {
                    const float t = y1 > y0 ? static_cast<float>(y - y0) / static_cast<float>(y1 - y0) : 0.0f;
                    std::uint32_t argb = 0;
                    for (int shift = 24; shift >= 0; shift -= 8) {
                        const float a = static_cast<float>((command.color >> shift) & 0xFFu), b = static_cast<float>((command.color2 >> shift) & 0xFFu);
                        argb |= static_cast<std::uint32_t>(a + (b - a) * t) << shift;
                    }
                    g.fill(round(command.x0), y, round(command.x1), y + 1, argb);
                }
                break;
            }
            case wasm::HudCommand::Kind::Text: {
                float x = command.x0;
                if (command.align == wasm::kAlignCentre) x -= static_cast<float>(g.textWidth(command.text)) / 2.0f;
                else if (command.align == wasm::kAlignRight) x -= static_cast<float>(g.textWidth(command.text));
                g.text(command.text, x, command.y0, command.color, command.shadow);
                break;
            }
            case wasm::HudCommand::Kind::Sprite: {
                if (missing.count(command.text) != 0) break;
                try {  // "examplemod:textures/gui/icon.png": the texture manager's key leaves out "textures/"
                    std::string key = command.text;
                    const std::size_t colon = key.find(':');
                    std::string ns = colon == std::string::npos ? "minecraft" : key.substr(0, colon);
                    std::string path = colon == std::string::npos ? key : key.substr(colon + 1);
                    if (path.rfind("textures/", 0) == 0) path.erase(0, 9);
                    key = ns == "minecraft" ? path : ns + ":" + path;
                    const Texture2D& texture = g.textures().get(key);
                    g.blit(texture, round(command.x0), round(command.y0), 0.0f, 0.0f, round(command.x1 - command.x0), round(command.y1 - command.y0),
                           texture.width(), texture.height(), 0xFFFFFFFFu);
                } catch (const std::exception&) {
                    missing.insert(command.text);
                }
                break;
            }
        }
    }
}

}  // namespace falcon
