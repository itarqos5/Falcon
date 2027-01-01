#include "falcon/game/wasm_mod_screen.hpp"

#include "falcon/game/game_session.hpp"

#include <string>

namespace falcon {

void WasmModScreen::init() {
    if (services_.session == nullptr) return;
    const wasm::ModScreenSpec& spec = services_.session->wasmScreen();
    built_ = spec.revision;
    for (const wasm::ModScreenButton& button : spec.buttons) {
        const int id = button.id;
        addButton(button.label, {button.x, button.y, button.width, button.height}, [this, id] { services_.session->wasmScreenPressed(id); });
    }
}

void WasmModScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    if (services_.session == nullptr || services_.session->wasmScreen().owner.empty()) {  // (the mod closed it, or was switched off)
        navigator_.pop();
        return;
    }
    if (services_.session->wasmScreen().revision != built_) resize(width_, height_);
    services_.session->renderWasmScreen(graphics, width_, height_, mouseX, mouseY);
    Screen::render(graphics, mouseX, mouseY, time);
    services_.session->renderWasmCarried(graphics, mouseX, mouseY);
}

bool WasmModScreen::mouseClicked(double x, double y, int button) {
    if (Screen::mouseClicked(x, y, button)) return true;
    if (services_.session != nullptr) services_.session->wasmScreenClicked(x, y, button);
    return true;
}

void WasmModScreen::onClose() {
    if (services_.session != nullptr) services_.session->closeWasmScreen();
    navigator_.pop();
}

}  // namespace falcon
