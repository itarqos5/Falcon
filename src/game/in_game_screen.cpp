#include "falcon/game/in_game_screen.hpp"

#include "falcon/game/chat_screen.hpp"
#include "falcon/game/social_screen.hpp"
#include "falcon/game/command_edit_screen.hpp"
#include "falcon/game/structure_block_edit_screen.hpp"
#include "falcon/game/dialog_screen.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/gamemode_switcher_screen.hpp"
#include "falcon/game/debug_screens.hpp"
#include "falcon/game/inventory_screen.hpp"
#include "falcon/game/mod_screen.hpp"
#include "falcon/game/options_screen.hpp"
#include "falcon/game/progress_screens.hpp"
#include "falcon/game/sign_edit_screen.hpp"
#include "falcon/game/wasm_mod_screen.hpp"
#include "falcon/jvm/mod_runtime.hpp"

namespace falcon {

void InGameScreen::render(GuiGraphics& graphics, int, int, const FrameTime& time) {
    if (services_.mods && services_.mods->hasActiveScreen()) {
        navigator_.push(std::make_unique<ModScreen>(navigator_, services_));
        return;
    }
    if (services_.session == nullptr) return;
    if (services_.session->sleeping()) {  // (Minecraft.tick: a sleeper with no screen open gets the bed's)
        navigator_.push(std::make_unique<ChatScreen>(navigator_, services_, std::string(), true));
        return;
    }
    if (!services_.session->ready()) {
        services_.session->renderLoading(graphics, width_, height_, time.deltaTicks);  // "Loading terrain..." until the world is ready
        return;
    }
    if (services_.session->consumeSignEditRequest()) navigator_.push(std::make_unique<SignEditScreen>(navigator_, services_));
    if (services_.session->consumeCommandEditRequest()) navigator_.push(std::make_unique<CommandEditScreen>(navigator_, services_));
    if (services_.session->consumeStructureEditRequest()) {
        GameSession* session = services_.session;
        const std::array<int, 3> pos = session->structureEditPos();
        navigator_.push(std::make_unique<StructureBlockEditScreen>(navigator_, session->structureEditData(),
                                                                   [session, pos](const StructureBlockData& data, StructureBlockAction action) {
                                                                       session->finishStructureBlockEdit(pos, data, action);
                                                                   }));
    }
    services_.session->renderHud(graphics, width_, height_);
    if (services_.session->takeWasmScreen()) navigator_.push(std::make_unique<WasmModScreen>(navigator_, services_));
    if (auto dialog = services_.session->takeDialog()) {
        const std::uint32_t generation = services_.session->dialogGeneration();
        navigator_.push(std::make_unique<DialogScreen>(navigator_, services_, std::move(dialog), generation));
    }
}

bool InGameScreen::keyPressed(int key, int mods) {
    constexpr int kEscape = 256;
    // F3 is down: every key is a chord (F3 + L is not the advancements, F3 + T not the chat).
    if (services_.session != nullptr && services_.session->debugHeld()) {
        if (key == kEscape) {  // F3 + Esc: paused, with no menu
            services_.session->debugChordUsed();
            navigator_.push(std::make_unique<DebugPauseScreen>(navigator_));
            return true;
        }
        services_.session->onKey(key, mods);
        if (services_.session->consumeGameModeSwitcherRequest()) navigator_.push(std::make_unique<GameModeSwitcherScreen>(navigator_, services_));
        if (services_.session->consumeDebugOptionsRequest()) {
            navigator_.push(std::make_unique<DebugOptionsScreen>(navigator_, services_, services_.session->debugEntries()));
        }
        return true;
    }
    if (key == kEscape) {
        navigator_.push(std::make_unique<PauseScreen>(navigator_, services_));
        return true;
    }
    if (services_.session != nullptr) {
        // The inventory key opens the "E" screen of the game mode (not for a spectator, who has none).
        if (services_.session->ready() && services_.session->info().gameType != 3 && services_.session->keyIs("key.inventory", key)) {
            if (services_.session->openRiddenInventory()) return true;
            services_.session->onInventoryOpened();  // (Minecraft.handleKeybinds: Tutorial.onOpenInventory, before the screen opens)
            if (services_.session->creative()) {
                navigator_.push(std::make_unique<CreativeScreen>(navigator_, services_));
            } else {
                navigator_.push(std::make_unique<InventoryScreen>(navigator_, services_));
            }
            return true;
        }
        // The chat opens on its key (with the line that was typed last time, if it was not sent) or the command key (starting with
        // "/", or with a command that was typed and not sent: ChatComponent.createScreen and ChatMethod.isDraftRestorable).
        if (services_.session->ready() && services_.session->keyIs("key.chat", key)) {
            navigator_.push(std::make_unique<ChatScreen>(navigator_, services_, services_.session->chat().draft()));
            return true;
        }
        if (services_.session->ready() && services_.session->keyIs("key.command", key)) {
            const ChatComponent& chat = services_.session->chat();
            navigator_.push(std::make_unique<ChatScreen>(navigator_, services_, chat.draftIsCommand() ? chat.draft() : std::string("/")));
            return true;
        }
        // The advancements open on their own key too (L in the game's defaults), not only from the pause menu.
        if (services_.session->ready() && services_.session->keyIs("key.advancements", key)) {
            navigator_.push(std::make_unique<AdvancementsScreen>(navigator_, services_));
            return true;
        }
        if (services_.session->ready() && services_.session->keyIs("key.quickActions", key)) {
            services_.session->openQuickActions();
            return true;
        }
        if (services_.session->ready() && services_.session->keyIs("key.socialInteractions", key)) {
            if (services_.session->isRemote()) {
                navigator_.push(std::make_unique<SocialScreen>(navigator_, services_));
            } else {  // (the game's words for a world of one's own, over the hotbar)
                services_.session->overlays().showActionBar({TextSpan{text("multiplayer.socialInteractions.not_available")}});
            }
            return true;
        }
        services_.session->onKey(key, mods);
        services_.session->tickMods();
        if (services_.mods && services_.mods->hasActiveScreen()) {
            navigator_.push(std::make_unique<ModScreen>(navigator_, services_));
            return true;
        }
        if (services_.session->consumeGameModeSwitcherRequest()) navigator_.push(std::make_unique<GameModeSwitcherScreen>(navigator_, services_));  // F3 + F4
    }
    return Screen::keyPressed(key, mods);
}

bool InGameScreen::mouseClicked(double, double, int button) {
    if (services_.session != nullptr) services_.session->onMouseButton(button);
    return true;
}

bool InGameScreen::mouseScrolled(double, double, double dy) {
    if (services_.session != nullptr) services_.session->onScroll(dy);
    return true;
}

PauseLayout computePauseLayout(int width, int height) {
    // A GridLayout of two columns (106 wide: a 98 button and 4 of padding each side), rows 24 tall, the first one
    // 70 (50 more padding above Back to Game). Buttons sit 4 in from the cell's left and 4 down from its top.
    constexpr int kGridWidth = 212;
    constexpr int kGridHeight = 70 + 24 + 24 + 24;
    PauseLayout l;
    const int x0 = static_cast<int>(0.5f * static_cast<float>(width - kGridWidth));
    const int y0 = static_cast<int>(0.25f * static_cast<float>(height - kGridHeight));
    l.back = {x0 + 4, y0 + 50, 204, 20};
    l.advancements = {x0 + 4, y0 + 74, 98, 20};
    l.statistics = {x0 + 110, y0 + 74, 98, 20};
    l.options = {x0 + 4, y0 + 98, 98, 20};
    l.worldOptions = {x0 + 110, y0 + 98, 98, 20};
    l.quit = {x0 + 4, y0 + 122, 204, 20};
    return l;
}

void PauseScreen::init() {
    const PauseLayout l = computePauseLayout(width_, height_);
    addButton(text("menu.returnToGame"), l.back, [this] { onClose(); });
    addButton(text("gui.advancements"), l.advancements, openScreen<AdvancementsScreen>(navigator_, services_));
    addButton(text("gui.stats"), l.statistics, openScreen<StatisticsScreen>(navigator_, services_));
    addButton(text("menu.options"), l.options, openScreen<OptionsScreen>(navigator_, services_));
    addButton(text("options.worldOptions.button"), l.worldOptions, openScreen<WorldOptionsScreen>(navigator_, services_));
    addButton(text("menu.returnToMenu"), l.quit, [this] {
        if (services_.quitWorld) services_.quitWorld();
    });
}

void PauseScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    const std::string title = text("menu.game");
    graphics.text(title, static_cast<float>(width_ / 2 - graphics.textWidth(title) / 2), 40.0f, kWhite);
    Screen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
