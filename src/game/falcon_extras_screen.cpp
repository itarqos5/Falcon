#include "falcon/game/falcon_extras_screen.hpp"

#include "falcon/game/options_video_screens.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>

namespace falcon {
namespace {

constexpr int kTitleY = 10;
constexpr int kFooterHeight = 26;
constexpr int kDoneWidth = 150;
constexpr int kDoneHeight = 20;

// The two panels: the controls on the left, what this client adds on the right, both as tall as the taller one.
constexpr int kCardHeight = 26;
constexpr int kCardGap = 3;
constexpr int kRowHeight = 20;
constexpr int kRowGap = 4;
constexpr int kIconSize = 12;
constexpr int kPanelGap = 8;
constexpr int kPanelPad = 8;

// The colours: a translucent black panel with a one-pixel edge, a lighter card, and the client's red for a hovered card.
constexpr std::uint32_t kPanelFill = 0x98000000u;
constexpr std::uint32_t kPanelEdge = 0x28FFFFFFu;
constexpr std::uint32_t kHeaderFill = 0x18FFFFFFu;
constexpr std::uint32_t kCardFill = 0x1CFFFFFFu;
constexpr std::uint32_t kCardHoverFill = 0x30E03A3Au;
constexpr std::uint32_t kMuted = 0xFFA8A8A8u;
constexpr std::uint32_t kAccent = 0xFFFF5555u;

// The zoom's reach: how many chunks round the player the zoom key makes into real chunks (GameOptions::zoomReach).
constexpr int kZoomReachMin = 10, kZoomReachMax = 60;

// The key ("key.zoom") this screen binds. It is one of the game's mappings (with Falcon as its own heading in Key
// Binds), so it is saved in falcon_options.txt with the others, as key_key.zoom:...
constexpr const char* kZoomMapping = "key.zoom";

std::string fitText(const Font& font, const std::string& text, int width) {
    if (font.width(text) <= width) return text;
    std::string out = text;
    while (!out.empty() && font.width(out + "...") > width) out.pop_back();
    return out + "...";
}

}  // namespace

FalconExtrasScreen::FalconExtrasScreen(ScreenNavigator& navigator, ScreenServices& services) : Screen(navigator), services_(services) {}

void FalconExtrasScreen::init() {
    addCenteredLabel("Falcon Extras", width_ / 2, kTitleY);
    // The panels are drawn by the screen itself (not widgets), so their sizes are kept here. GUI units: an 854x480 window is 427x240, and both panels fit inside it.
    constexpr int kPad = 7, kGap = 8;
    const int available = std::max(300, width_ - 16);
    const int cardSpace = std::clamp(available * 44 / 100, 118, 185);  // an icon and a name with a line under it need about this much
    panelWidth_ = std::max(150, available - cardSpace - kGap);
    rightWidth_ = cardSpace;
    leftX_ = (width_ - (panelWidth_ + kGap + rightWidth_)) / 2;
    rightX_ = leftX_ + panelWidth_ + kGap;
    top_ = kTitleY + 30;  // (the strip with the two headings sits between the title and the panels)
    const int controlWidth = std::min(panelWidth_ - 2 * kPad, 110);
    controlX_ = leftX_ + (panelWidth_ - controlWidth) / 2;

    // The cards of the right-hand panel: a picture, a name, a line, and the rest in the tooltip.
    cards_ = {
        {"icon/info", "Levels of Detail", "The world past the chunks",
         "Distant columns drawn from the seed with the game's own block pictures, biome colours and light: no chunk is made for them.\nVideo Settings > LODs sets how far they reach and "
         "how fine they are (Low, Medium, Full Detail)."},
        {"icon/search", "Falcon Extras Zoom", "A key you choose, 2x-10x",
         "Hold the zoom key and the view narrows; the wheel moves it between 2x and 10x.\nThe chunks the zoom looks at are generated as real chunks, so what was a flat LOD a moment ago is "
         "the world itself."},
        {"icon/ping_5", "C++ Edition", "The game, rewritten",
         "Every menu of the game, pixel for pixel, and a world of its own: the terrain, the chunks, the mobs and the survival rules are reimplementations, not the game's code. It reads "
         "the files of a copy of the game you own, and nothing else."},
        {"icon/checkmark", "Mods", "Falcon's own mod loader",
         "Mods go in Falcon's mods folder and are listed in Mods. A small bytecode interpreter runs them far enough to register their blocks, items and commands; optimization mods that "
         "replace the renderer are turned away, since the renderer is this client's own."},
        {"icon/link", "Worlds and Logs", "Saved as the game saves",
         "A world made here is written to its own folder as the game's region files, with the player, the items and every block you changed.\nThe log, and a crash report when something "
         "goes wrong, sit in Falcon's folder."},
    };
    const int cardTop = top_ + 11;
    for (std::size_t i = 0; i < cards_.size(); ++i) {
        Card& c = cards_[i];
        c.x = rightX_ + kPad;
        c.y = cardTop + static_cast<int>(i) * (kCardHeight + kCardGap);
        c.w = rightWidth_ - 2 * kPad;
        c.h = kCardHeight;
    }
    const int cardsBottom = cardTop + static_cast<int>(cards_.size()) * (kCardHeight + kCardGap) - kCardGap;

    // The zoom key, then its reach, then the debug overlay's LOD line: each a name over its control, so a narrow panel still reads.
    addLabel("Zoom Keybind", leftX_ + kPad, top_ + 2);
    keyButton_ = &addWidget<KeyButton>();
    keyButton_->x = controlX_;
    keyButton_->y = top_ + 12;
    keyButton_->width = controlWidth;
    keyButton_->height = 20;
    keyButton_->tooltip =
        "The key the view zooms with, held.\nUnbound until you pick one: click it, then press a key (or click a mouse button).\nWhile it is held the wheel zooms further or back, "
        "2x to 10x, and the far LODs the view looks at are made into real chunks, the way a spyglass does.";
    keyButton_->onPress = [this] { waiting_ = true; };

    const int reachTop = top_ + 36;
    addLabel("Zoom Reach", leftX_ + kPad, reachTop + 1);
    SliderWidget& reach = addSlider({controlX_, reachTop + 11, controlWidth, 20}, reachToSlider(services_.options.zoomReach),
                                    [](double v) { return std::to_string(zoomReachFromSlider(v)) + " chunks"; },
                                    [this](double v) { services_.options.zoomReach = zoomReachFromSlider(v); });
    reach.tooltip = "How far the zoom key reaches, in chunks: the chunks within this many chunks of the player, inside the zoomed view, are made and drawn as real chunks.\nA longer reach "
                    "fills the zoomed view with the world itself; a shorter one leaves the LODs in the distance, and is much cheaper.";

    const int switchTop = reachTop + 36;
    CheckboxWidget& overlay = addCheckbox("LODs on the debug overlay", leftX_ + kPad, switchTop + 2, services_.options.lodOverlay,
                                          [this](bool on) { services_.options.lodOverlay = on; });
    overlay.tooltip = "Shows a line about the distant terrain (tiles drawn, loaded and building, levels, video memory) in the right column of the F3 overlay.";

    CheckboxWidget& discord = addCheckbox("Discord Rich Presence", leftX_ + kPad, switchTop + 22, services_.options.discordPresence,
                                          [this](bool on) { services_.options.discordPresence = on; });
    discord.tooltip = "Shows that you are playing Falcon on your Discord profile: whether you are in the menus, in singleplayer or in multiplayer, and the dimension. No world name, "
                      "server address or player name is sent.";

    CheckboxWidget& intro = addCheckbox("Startup animation", leftX_ + kPad, switchTop + 42, services_.options.introAnimation,
                                        [this](bool on) { services_.options.introAnimation = on; });
    intro.tooltip = "Plays Falcon's animation when the client starts. Any key or click skips it.";

    const int buttonTop = switchTop + 64;
    addButton("LOD Settings", {controlX_, buttonTop, controlWidth, 20}, [this] { navigator_.push(std::make_unique<VideoSettingsScreen>(navigator_, services_)); });
    panelBottom_ = std::min(std::max(cardsBottom, buttonTop + 24) + kPad, height_ - kFooterHeight - 4);
    addButton(text("gui.done"), {(width_ - kDoneWidth) / 2, height_ - kFooterHeight + 3, kDoneWidth, kDoneHeight}, [this] { onClose(); });
}

int FalconExtrasScreen::rightWidth() const { return rightWidth_; }

double FalconExtrasScreen::reachToSlider(int chunks) {
    return static_cast<double>(std::clamp(chunks, kZoomReachMin, kZoomReachMax) - kZoomReachMin) / static_cast<double>(kZoomReachMax - kZoomReachMin);
}

int FalconExtrasScreen::zoomReachFromSlider(double v) {
    return kZoomReachMin + static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * static_cast<double>(kZoomReachMax - kZoomReachMin)));
}

void FalconExtrasScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    if (keyButton_ != nullptr) {
        keyButton_->pieces = keyButtonLabel(keyDisplayName(bindings().key(keyMappingIndex(kZoomMapping)), services_.language), false, waiting_);
    }
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);

    // The panels, behind the widgets (the widgets are drawn on top by Screen::render).
    const int panelTop = top_ - 6, panelBottom = std::min(panelBottom_ + 4, height_ - kFooterHeight + 4);
    graphics.fill(leftX_, panelTop, leftX_ + panelWidth_, panelBottom, kPanelFill);
    graphics.fill(rightX_, panelTop, rightX_ + rightWidth(), panelBottom, kPanelFill);
    for (const auto& [x, w] : {std::pair<int, int>{leftX_, panelWidth_}, std::pair<int, int>{rightX_, rightWidth()}}) {  // the edge, a pixel all round
        graphics.fill(x, panelTop, x + w, panelTop + 1, kPanelEdge);
        graphics.fill(x, panelBottom - 1, x + w, panelBottom, kPanelEdge);
        graphics.fill(x, panelTop, x + 1, panelBottom, kPanelEdge);
        graphics.fill(x + w - 1, panelTop, x + w, panelBottom, kPanelEdge);
    }
    // The heads of both panels, on their own strip.
    graphics.fill(leftX_ + 1, panelTop + 1, leftX_ + panelWidth_ - 1, top_ - 2, kHeaderFill);
    graphics.fill(rightX_ + 1, panelTop + 1, rightX_ + rightWidth() - 1, top_ - 2, kHeaderFill);
    graphics.text("Controls", static_cast<float>(leftX_ + kPanelPad), static_cast<float>(top_ - 9), kAccent, true, false, true);
    graphics.text("This Client's Additions", static_cast<float>(rightX_ + kPanelPad), static_cast<float>(top_ - 9), kAccent, true, false, true);

    // The cards. The one under the mouse lights up, and the tooltip it asks for is drawn by the screen on top of everything.
    int hovered = -1;
    const bool overPanel = mouseX >= rightX_ && mouseX < rightX_ + rightWidth();
    for (std::size_t i = 0; i < cards_.size(); ++i) {
        const Card& c = cards_[i];
        const bool over = overPanel && mouseX >= c.x && mouseX < c.x + c.w && mouseY >= c.y && mouseY < c.y + c.h;
        if (over) hovered = static_cast<int>(i);
        graphics.fill(c.x, c.y, c.x + c.w, c.y + c.h, over ? kCardHoverFill : kCardFill);
        if (over) graphics.fill(c.x, c.y, c.x + 2, c.y + c.h, kAccent);  // (a red edge on the hovered side)
        graphics.blitSprite(c.icon, c.x + 3, c.y + (c.h - kIconSize) / 2, kIconSize, kIconSize);
        const int textX = c.x + 3 + kIconSize + 4, textWidth = c.x + c.w - 3 - textX;
        graphics.text(fitText(font(), c.title, textWidth), static_cast<float>(textX), static_cast<float>(c.y + 4), 0xFFFFFFFFu, true, false, true);
        graphics.text(fitText(font(), c.line, textWidth), static_cast<float>(textX), static_cast<float>(c.y + 15), kMuted, true);
    }
    if (hovered >= 0) {
        const Card& c = cards_[static_cast<std::size_t>(hovered)];
        graphics.setTooltip(c.tooltip, mouseX, mouseY, c.x, c.y, c.w, c.h);
    }

    Screen::render(graphics, mouseX, mouseY, time);
    graphics.renderTooltip();
}

bool FalconExtrasScreen::mouseClicked(double x, double y, int button) {
    if (waiting_) {  // any mouse press, anywhere, becomes the new binding (as on the Key Binds screen)
        bindings().set(keyMappingIndex(kZoomMapping), KeyId::mouse(button));
        waiting_ = false;
        return true;
    }
    return Screen::mouseClicked(x, y, button);
}

bool FalconExtrasScreen::keyPressed(int key, int mods) {
    constexpr int kEscape = 256;
    if (waiting_) {
        if (key == kEscape) {
            bindings().set(keyMappingIndex(kZoomMapping), KeyId::unbound());  // unbinds; the screen stays open
        } else if (KeyId::isBindableKey(key)) {
            bindings().set(keyMappingIndex(kZoomMapping), KeyId::keyboard(key));
        } else {
            return true;  // a key GLFW cannot name: keep waiting
        }
        waiting_ = false;
        return true;
    }
    return Screen::keyPressed(key, mods);
}

}  // namespace falcon
