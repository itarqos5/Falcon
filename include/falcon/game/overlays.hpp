#pragma once

// What is drawn over the HUD by something other than the world: the big text in the middle of the screen (Gui's title and subtitle), the one line just
// above the hotbar (Gui's overlay message, what a server's action bar is), and the boss bars at the top (BossBar / BossHealthOverlay).
//
// Nothing here draws: the state, the tick maths and the places are given as numbers so a test can check them without a graphics card (the drawing is
// GameSession::drawTitles / drawActionBar / drawBossBars). A mod sets these through GameSession::overlays(); the client's own dragon fight uses the same
// boss bar drawing, so there is one bar drawing and not two.

#include "falcon/text/styled_text.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace falcon {

// BossBarColor: the seven colours a boss bar comes in (the sprite of each is boss_bar/<colour>_background and _progress).
enum class BossBarColor { Pink, Blue, Red, Green, Yellow, Purple, White };

// BossBarOverlay: the plain bar, or one split into 6, 10, 12 or 20 notches (the sprite of each is boss_bar/notched_<n>_...).
enum class BossBarStyle { Progress, Notched6, Notched10, Notched12, Notched20 };

// The number (0..6, 0..4) the network gives a colour and a style (ClientboundBossEventPacket writes them as varints), and back.
[[nodiscard]] int bossBarColorNumber(BossBarColor color);
[[nodiscard]] BossBarColor bossBarColorFromNumber(int number);  // (an unknown number is pink, as the game's read gives)
[[nodiscard]] int bossBarStyleNumber(BossBarStyle style);
[[nodiscard]] BossBarStyle bossBarStyleFromNumber(int number);
// The name a test aid or a mod writes for them: "pink", "notched_10" (empty: not one of them).
[[nodiscard]] const char* bossBarColorName(BossBarColor color);
[[nodiscard]] bool parseBossBarColor(const std::string& name, BossBarColor& out);
[[nodiscard]] bool parseBossBarStyle(const std::string& name, BossBarStyle& out);

// Gui's big text: a title and a subtitle, its fade in, stay and fade out in ticks. The game's own times are 10, 70 and 20 (half a second, three and a
// half seconds, one second); they are what a new Gui starts with, and setTimes changes them for every title that follows.
struct TitleState {
    static constexpr int kDefaultFadeIn = 10;
    static constexpr int kDefaultStay = 70;
    static constexpr int kDefaultFadeOut = 20;

    StyledText title, subtitle;
    int fadeIn = kDefaultFadeIn;    // ticks of the fade in (Gui.titleFadeInTime)
    int stay = kDefaultStay;        // ticks at full (Gui.titleStayTime)
    int fadeOut = kDefaultFadeOut;  // ticks of the fade out (Gui.titleFadeOutTime)
    int ticksLeft = 0;              // ticks of the animation still to run (Gui.titleTime): nothing is drawn at 0

    // Gui.setTitle: the new text starts the animation over, with the times as they are.
    void show(const StyledText& text);
    // Gui.setSubtitle: the subtitle alone does not restart anything; it goes away with the title.
    void setSubtitle(const StyledText& text) { subtitle = text; }
    // Gui.setTimes: how long the titles fade in, stay and fade out (a negative one keeps the time it had; a title on the screen restarts its animation).
    void setTimes(int fadeInTicks, int stayTicks, int fadeOutTicks);
    // Gui.clearTitles (ClientPacketListener.handleTitlesClear): the text and its clock go at once, whatever the packet says. `reset` (the packet's
    // shouldResetTimes) also puts the fade in, stay and fade out back to their defaults (Gui.resetTitleTimes).
    void clear(bool reset);
    // Gui.tick: one tick of the countdown; at the end the text goes too.
    void tick();
    [[nodiscard]] bool visible() const { return ticksLeft > 0 && !(title.empty() && subtitle.empty()); }
    [[nodiscard]] int totalTicks() const;
    // How solid the text is this frame: the ticks left less the part of the tick that has passed decide it (Gui.renderTitle).
    [[nodiscard]] float alpha(double partialTicks = 0.0) const;
};

// Gui.renderTitle's fade, from the ticks the animation has left: it comes up over the fade in, holds at full for the stay, and goes out over the fade
// out. (The title and the subtitle fade together: the game works out one alpha for both.)
[[nodiscard]] float titleAlpha(double ticksLeft, int fadeIn, int stay, int fadeOut);

// Gui.setOverlayMessage: one line just above the hotbar, shown for sixty ticks (three seconds), the last twenty of them fading out. A new line
// replaces the last one, text and clock.
struct ActionBar {
    static constexpr int kTicks = 60;
    static constexpr int kFadeTicks = 20;  // how long the end of it fades

    StyledText text;
    int ticksLeft = 0;
    // Gui.setOverlayMessage's animate: the colour runs round the hues as the line fades (a record's "Now Playing" line does).
    bool animated = false;

    void show(const StyledText& line, bool animate = false);
    void clear();
    void tick();
    [[nodiscard]] bool visible() const { return ticksLeft > 0 && !text.empty(); }
    [[nodiscard]] float alpha(double partialTicks = 0.0) const;
};

// Gui.renderOverlayMessage's alpha: full until the last twenty ticks, then out.
[[nodiscard]] float actionBarAlpha(double ticksLeft);

// One bar of BossHealthOverlay: a name, how far it is along, its colour and its notches. `id` is what a mod calls it by (a name, not the game's Uuid,
// because a mod has no need of one); adding a bar of an id that is there replaces it where it stands, as the game's map does.
struct BossBar {
    std::string id;
    StyledText name;
    float progress = 0.0f;  // 0..1, drawn as that much of the 182 pixels
    BossBarColor color = BossBarColor::Pink;
    BossBarStyle style = BossBarStyle::Progress;
    // BossEvent's flags (ClientboundBossEventPacket's properties): the sky darkens (nothing in 26.3 reads it), the boss music plays (Musics.END_BOSS),
    // and the world fog comes in close (AtmosphericFogEnvironment clamps it to 10 and 96 blocks).
    bool darkenScreen = false;
    bool playMusic = false;
    bool createFog = false;
};

// The boss bars on screen, in the order they were added (the first is the top one).
class BossBarList {
public:
    // ClientboundBossEventPacket's add: a new id goes to the end, one that is there is replaced where it is (its place does not change).
    void add(BossBar bar);
    [[nodiscard]] BossBar* find(const std::string& id);
    [[nodiscard]] const BossBar* find(const std::string& id) const;
    bool setProgress(const std::string& id, float progress);  // (clamped to 0..1)
    bool setName(const std::string& id, const StyledText& name);
    bool setStyle(const std::string& id, BossBarColor color, BossBarStyle style);
    bool setFlags(const std::string& id, bool darkenScreen, bool playMusic, bool createFog) {
        BossBar* bar = find(id);
        if (bar == nullptr) return false;
        bar->darkenScreen = darkenScreen;
        bar->playMusic = playMusic;
        bar->createFog = createFog;
        return true;
    }
    // BossHealthOverlay.shouldPlayMusic / shouldCreateWorldFog: one bar with the flag is enough.
    [[nodiscard]] bool anyPlayMusic() const {
        return std::any_of(bars_.begin(), bars_.end(), [](const BossBar& bar) { return bar.playMusic; });
    }
    [[nodiscard]] bool anyCreateFog() const {
        return std::any_of(bars_.begin(), bars_.end(), [](const BossBar& bar) { return bar.createFog; });
    }
    bool remove(const std::string& id);
    void clear() { bars_.clear(); }
    [[nodiscard]] const std::vector<BossBar>& bars() const { return bars_; }
    [[nodiscard]] bool empty() const { return bars_.empty(); }
    [[nodiscard]] std::size_t size() const { return bars_.size(); }

private:
    std::vector<BossBar> bars_;
};

// The size of a bar and how far down the first one is (BossHealthOverlay.render: 182 x 5, twelve units from the top, nineteen apart).
inline constexpr int kBossBarWidth = 182;
inline constexpr int kBossBarHeight = 5;
inline constexpr int kBossBarTop = 12;

// Where one bar is drawn: the 182 x 5 strip, and its name a line above it.
struct BossBarSlot {
    int x = 0;
    int y = 0;
    int width = kBossBarWidth;
    int height = kBossBarHeight;
    int nameY = 0;
};

// The place of each of `count` bars: centred, twelve from the top and nineteen apart (the font's line height plus ten), and no more of them than fit in
// the top third of the screen (BossHealthOverlay.render stops there), so a server that sends a hundred bars cannot cover the world.
[[nodiscard]] std::vector<BossBarSlot> bossBarSlots(int guiWidth, int guiHeight, std::size_t count);

// The sprite of the bar's own background and of its fill.
[[nodiscard]] const char* bossBarBackgroundSprite(BossBarColor color, BossBarStyle style);
[[nodiscard]] const char* bossBarProgressSprite(BossBarColor color);
// How many of the 182 pixels the fill covers (BossHealthOverlay: lerp(progress, 0, 182)).
[[nodiscard]] int bossBarFill(float progress);

// Where the big text and the action bar line sit. Hud.extractTitle: the title is drawn at y -10 and the subtitle at y 5 under the middle of the screen, the
// title at four times and the subtitle at two, so the title's line centre is 22 above the middle and the subtitle's is 19 below it (41 under the title's
// centre). The action bar line is the game's Gui.renderOverlayMessage, just over the hotbar.
inline constexpr float kTitleScale = 4.0f;
inline constexpr float kSubtitleScale = 2.0f;
inline constexpr int kTitleCentreAbove = 22;
inline constexpr int kSubtitleBelowTitle = 41;
inline constexpr int kActionBarAboveBottom = 72;  // Hud.extractOverlayMessage: translated 68 up, then its text drawn at y -4

// Everything a mod (or the client's own fight, or a server) may put over the HUD at once.
class Overlays {
public:
    // ---- the big text (Gui.setTitle / setSubtitle / setTimes / clearTitles) ----
    // A title and its subtitle with the times they are shown for, in ticks; the game's are 10, 70 and 20.
    void showTitle(const StyledText& headline, const StyledText& subline, int fadeIn, int stay, int fadeOut);
    void showTitle(const std::string& headline, const std::string& subline = "", int fadeIn = TitleState::kDefaultFadeIn, int stay = TitleState::kDefaultStay,
                   int fadeOut = TitleState::kDefaultFadeOut);
    void setTitleTimes(int fadeIn, int stay, int fadeOut) { title_.setTimes(fadeIn, stay, fadeOut); }
    void clearTitles(bool reset = true) { title_.clear(reset); }

    // ---- the action bar line (Gui.setOverlayMessage) ----
    void showActionBar(const StyledText& text, bool animate = false) { actionBar_.show(text, animate); }
    void showActionBar(const std::string& text);
    void clearActionBar() { actionBar_.clear(); }

    // ---- the boss bars (ClientboundBossEventPacket / BossHealthOverlay) ----
    void addBossBar(const std::string& id, const StyledText& name, float progress, BossBarColor color = BossBarColor::Pink,
                    BossBarStyle style = BossBarStyle::Progress);
    void addBossBar(const std::string& id, const std::string& name, float progress, BossBarColor color = BossBarColor::Pink,
                    BossBarStyle style = BossBarStyle::Progress);
    bool setBossBarProgress(const std::string& id, float progress) { return bossBars_.setProgress(id, progress); }
    bool setBossBarName(const std::string& id, const StyledText& name) { return bossBars_.setName(id, name); }
    bool setBossBarName(const std::string& id, const std::string& name);
    bool setBossBarStyle(const std::string& id, BossBarColor color, BossBarStyle style) { return bossBars_.setStyle(id, color, style); }
    bool setBossBarFlags(const std::string& id, bool darkenScreen, bool playMusic, bool createFog) {
        return bossBars_.setFlags(id, darkenScreen, playMusic, createFog);
    }
    bool removeBossBar(const std::string& id) { return bossBars_.remove(id); }
    void clearBossBars() { bossBars_.clear(); }

    // One game tick (Gui.tick): the countdown of the title and of the action bar line. The boss bars have no clock of their own.
    void tick();
    // Nothing to draw at all: the HUD can skip all of it.
    [[nodiscard]] bool empty() const { return !title_.visible() && !actionBar_.visible() && bossBars_.empty(); }

    [[nodiscard]] TitleState& title() { return title_; }
    [[nodiscard]] const TitleState& title() const { return title_; }
    [[nodiscard]] ActionBar& actionBar() { return actionBar_; }
    [[nodiscard]] const ActionBar& actionBar() const { return actionBar_; }
    [[nodiscard]] BossBarList& bossBars() { return bossBars_; }
    [[nodiscard]] const BossBarList& bossBars() const { return bossBars_; }

private:
    TitleState title_;
    ActionBar actionBar_;
    BossBarList bossBars_;
};

// A line of text as one plain span, for the callers that have a bare std::string (a mod): white, with the default shadow, no style.
[[nodiscard]] StyledText plainStyledText(const std::string& text);

}  // namespace falcon
