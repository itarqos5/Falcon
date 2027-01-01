// A Falcon mod's screen on the session's side: what is on it, its inventory slots (the player's own, clicked as the inventory's are), and the
// events its owner hears. wasm_mod_screen.cpp is the widget side.
#include "game_session_internal.hpp"

#include "falcon/game/item_render.hpp"

#include <algorithm>

namespace falcon {

bool GameSession::takeWasmScreen() {
    if (wasmScreen_.owner.empty() || wasmScreenShown_) return false;
    wasmScreenShown_ = true;
    return true;
}

void GameSession::wasmScreenPressed(int id) {
    if (wasm::ModHost* host = wasmMods()) host->screenEvent(wasmScreen_.owner, wasm::kEventScreenButton, id, 0, 0);
}

void GameSession::wasmScreenClicked(double x, double y, int button) {
    const int px = static_cast<int>(x), py = static_cast<int>(y);
    for (const wasm::ModScreenSlot& slot : wasmScreen_.slots) {
        if (px < slot.x || px >= slot.x + 18 || py < slot.y || py >= slot.y + 18 || (button != 0 && button != 1)) continue;
        ModPlayer player = modPlayer();
        ItemStack there = player.itemInSlot(slot.slot);
        const bool same = !there.isEmpty() && !wasmCarried_.isEmpty() && there.item == wasmCarried_.item && there.damage == wasmCarried_.damage &&
                          there.components == wasmCarried_.components && there.maxStackSize() > 1;
        if (wasmCarried_.isEmpty()) {  // pick up: all of it, or the larger half on a right click
            if (there.isEmpty()) return;
            wasmCarried_ = there;
            const int taken = button == 0 ? there.count : (there.count + 1) / 2;
            wasmCarried_.count = taken;
            there.count -= taken;
        } else if (there.isEmpty() || same) {  // put down: all, or one
            const int room = wasmCarried_.maxStackSize() - (there.isEmpty() ? 0 : there.count);
            const int moved = std::max(0, std::min(room, button == 0 ? wasmCarried_.count : 1));
            if (there.isEmpty()) {
                there = wasmCarried_;
                there.count = 0;
            }
            there.count += moved;
            wasmCarried_.count -= moved;
        } else {  // the two change places
            std::swap(there, wasmCarried_);
        }
        if (wasmCarried_.isEmpty()) wasmCarried_ = ItemStack();
        (void)player.replaceSlot(slot.slot, there.isEmpty() ? ItemStack() : there);
        return;
    }
    if (wasm::ModHost* host = wasmMods()) host->screenEvent(wasmScreen_.owner, wasm::kEventScreenClick, button, px, py);
}

void GameSession::closeWasmScreen() {
    // What is on the cursor goes back into the inventory, and what does not fit is dropped at the player's feet.
    if (!wasmCarried_.isEmpty()) {
        const ItemStack left = modPlayer().addItem(wasmCarried_);
        if (!left.isEmpty()) itemEntities_.spawn(left, player_.x, player_.y + 1.0, player_.z, 0.0, 0.0, 0.0, 10, 0.0f);
        wasmCarried_ = ItemStack();
    }
    const std::string owner = wasmScreen_.owner;
    wasmScreen_ = wasm::ModScreenSpec{};
    wasmScreenShown_ = false;
    if (wasm::ModHost* host = wasmMods(); host != nullptr && !owner.empty()) host->screenEvent(owner, wasm::kEventScreenClosed, 0, 0, 0);
}

void GameSession::renderWasmScreen(GuiGraphics& g, int width, int height, int mouseX, int mouseY) {
    g.fill(0, 0, width, height, 0xC0101010u);
    g.text(wasmScreen_.title, static_cast<float>((width - g.textWidth(wasmScreen_.title)) / 2), 12.0f, 0xFFFFFFFFu, true);
    const std::string whose = "Mod: " + wasmScreen_.owner;
    g.text(whose, 4.0f, static_cast<float>(height - 12), 0xFF808080u, true);
    if (wasm::ModHost* host = wasmMods()) {
        host->setGuiSize(width, height);
        drawWasmCommands(g, host->screenDraw(wasmScreen_.owner, mouseX, mouseY));
    }
    for (const wasm::ModScreenSlot& slot : wasmScreen_.slots) {
        g.fill(slot.x, slot.y, slot.x + 18, slot.y + 18, 0xFF373737u);
        g.fill(slot.x + 1, slot.y + 1, slot.x + 18, slot.y + 18, 0xFFFFFFFFu);
        g.fill(slot.x + 1, slot.y + 1, slot.x + 17, slot.y + 17, 0xFF8B8B8Bu);
        const ItemStack stack = modPlayer().itemInSlot(slot.slot);
        if (!stack.isEmpty()) drawItemStack(g, itemIcons_, stack, slot.x + 1, slot.y + 1);
        if (mouseX >= slot.x && mouseX < slot.x + 18 && mouseY >= slot.y && mouseY < slot.y + 18) g.fill(slot.x + 1, slot.y + 1, slot.x + 17, slot.y + 17, 0x80FFFFFFu);
    }
}

void GameSession::renderWasmCarried(GuiGraphics& g, int mouseX, int mouseY) {
    if (!wasmCarried_.isEmpty()) drawItemStack(g, itemIcons_, wasmCarried_, mouseX - 8, mouseY - 8);
}

}  // namespace falcon
