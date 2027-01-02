// The overlays' ticks and places, and the boss bars' list. No drawing and no world: everything here is numbers, so the fade windows and the order of
// the bars are checked by falcon_logic_tests without a graphics card.
//
// The game's own names are given beside each piece: Gui.setTitle/setSubtitle/setTimes/clearTitles/tick and Gui.renderTitle for the big text,
// Gui.setOverlayMessage and Gui.renderOverlayMessage for the line above the hotbar, and BossHealthOverlay.render for the bars.
#include "falcon/game/overlays.hpp"

#include "falcon/assets/resource_location.hpp"
#include "falcon/game/subtitles.hpp"
#include "falcon/text/font.hpp"
#include "falcon/text/language.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>
#include <vector>

namespace falcon {
namespace {

int nonNegative(int value) { return value > 0 ? value : 0; }

float clampAlpha(double alpha) {
    if (!(alpha > 0.0)) return 0.0f;  // (NaN counts as nothing to draw)
    return alpha >= 1.0 ? 1.0f : static_cast<float>(alpha);
}

}  // namespace

// ---- the colours and the notches ---------------------------------------------------------------------------------------------------

int bossBarColorNumber(BossBarColor color) {
    switch (color) {
        case BossBarColor::Pink: return 0;
        case BossBarColor::Blue: return 1;
        case BossBarColor::Red: return 2;
        case BossBarColor::Green: return 3;
        case BossBarColor::Yellow: return 4;
        case BossBarColor::Purple: return 5;
        case BossBarColor::White: return 6;
    }
    return 0;
}

BossBarColor bossBarColorFromNumber(int number) {
    static constexpr BossBarColor kOrder[7] = {BossBarColor::Pink, BossBarColor::Blue, BossBarColor::Red, BossBarColor::Green,
                                               BossBarColor::Yellow, BossBarColor::Purple, BossBarColor::White};
    return number >= 0 && number < 7 ? kOrder[number] : BossBarColor::Pink;
}

int bossBarStyleNumber(BossBarStyle style) {
    switch (style) {
        case BossBarStyle::Progress: return 0;
        case BossBarStyle::Notched6: return 1;
        case BossBarStyle::Notched10: return 2;
        case BossBarStyle::Notched12: return 3;
        case BossBarStyle::Notched20: return 4;
    }
    return 0;
}

BossBarStyle bossBarStyleFromNumber(int number) {
    static constexpr BossBarStyle kOrder[5] = {BossBarStyle::Progress, BossBarStyle::Notched6, BossBarStyle::Notched10, BossBarStyle::Notched12,
                                               BossBarStyle::Notched20};
    return number >= 0 && number < 5 ? kOrder[number] : BossBarStyle::Progress;
}

const char* bossBarColorName(BossBarColor color) {
    switch (color) {
        case BossBarColor::Pink: return "pink";
        case BossBarColor::Blue: return "blue";
        case BossBarColor::Red: return "red";
        case BossBarColor::Green: return "green";
        case BossBarColor::Yellow: return "yellow";
        case BossBarColor::Purple: return "purple";
        case BossBarColor::White: return "white";
    }
    return "pink";
}

bool parseBossBarColor(const std::string& name, BossBarColor& out) {
    static constexpr BossBarColor kOrder[7] = {BossBarColor::Pink, BossBarColor::Blue, BossBarColor::Red, BossBarColor::Green,
                                               BossBarColor::Yellow, BossBarColor::Purple, BossBarColor::White};
    for (BossBarColor color : kOrder) {
        if (name == bossBarColorName(color)) {
            out = color;
            return true;
        }
    }
    return false;
}

bool parseBossBarStyle(const std::string& name, BossBarStyle& out) {
    static constexpr BossBarStyle kOrder[5] = {BossBarStyle::Progress, BossBarStyle::Notched6, BossBarStyle::Notched10, BossBarStyle::Notched12,
                                               BossBarStyle::Notched20};
    static constexpr const char* kNames[5] = {"progress", "notched_6", "notched_10", "notched_12", "notched_20"};
    for (int i = 0; i < 5; ++i) {
        if (name == kNames[i]) {
            out = kOrder[i];
            return true;
        }
    }
    return false;
}

// ---- the big text -------------------------------------------------------------------------------------------------------------------

int TitleState::totalTicks() const { return nonNegative(fadeIn) + nonNegative(stay) + nonNegative(fadeOut); }

// Gui.setTitle: the new text starts the animation from the beginning. The times are not touched: they stay what they were set to (10, 70 and 20 unless
// a server's set_titles_animation or a mod changed them), so one animation setting lasts for every title that follows it.
void TitleState::show(const StyledText& text) {
    title = text;
    ticksLeft = totalTicks();
}

// Gui.setTimes: a negative time (a title animation packet sends -1 for "keep") leaves that time as it was, and a title on the screen is given the new
// whole animation from where it is now (titleTime = fadeIn + stay + fadeOut when it is above 0).
void TitleState::setTimes(int fadeInTicks, int stayTicks, int fadeOutTicks) {
    if (fadeInTicks >= 0) fadeIn = fadeInTicks;
    if (stayTicks >= 0) stay = stayTicks;
    if (fadeOutTicks >= 0) fadeOut = fadeOutTicks;
    if (ticksLeft > 0) ticksLeft = totalTicks();
}

void TitleState::clear(bool reset) {
    // Hud.clearTitles: the text and the clock go at once, whatever the packet asks (ClientPacketListener.handleTitlesClear calls it first). Only the
    // packet's reset puts the times back to the defaults, in Hud.resetTitleTimes.
    title.clear();
    subtitle.clear();
    ticksLeft = 0;
    if (reset) {
        fadeIn = kDefaultFadeIn;
        stay = kDefaultStay;
        fadeOut = kDefaultFadeOut;
    }
}

void TitleState::tick() {
    if (ticksLeft <= 0) return;
    if (--ticksLeft <= 0) {  // Gui.tick: when the animation is over the game has no title and no subtitle
        ticksLeft = 0;
        title.clear();
        subtitle.clear();
    }
}

float TitleState::alpha(double partialTicks) const { return titleAlpha(static_cast<double>(ticksLeft) - partialTicks, fadeIn, stay, fadeOut); }

// Gui.renderTitle: `g` is the ticks of the animation that are left. While more than the stay and the fade out are left the title is coming up; then it
// is at full; and the last `fadeOut` ticks take it to nothing. The three times add up to the countdown, so the first frame is at 0 and the last at 0.
float titleAlpha(double ticksLeft, int fadeIn, int stay, int fadeOut) {
    if (ticksLeft <= 0.0) return 0.0f;
    const double out = nonNegative(fadeOut);
    const double holdEnd = out + nonNegative(stay);  // the ticks left when the fade out has still to begin
    if (ticksLeft > holdEnd) {
        const double fade = nonNegative(fadeIn);
        return fade > 0.0 ? clampAlpha(1.0 - (ticksLeft - holdEnd) / fade) : 1.0f;
    }
    if (ticksLeft > out) return 1.0f;  // the stay
    return out > 0.0 ? clampAlpha(ticksLeft / out) : 0.0f;  // the fade out
}

// ---- the action bar line --------------------------------------------------------------------------------------------------------------

void ActionBar::show(const StyledText& line, bool animate) {
    text = line;
    ticksLeft = kTicks;
    animated = animate;
}

void ActionBar::clear() {
    text.clear();
    ticksLeft = 0;
}

void ActionBar::tick() {
    if (ticksLeft > 0) --ticksLeft;  // (the game keeps the text; it just stops drawing it, and the next line replaces it)
}

float ActionBar::alpha(double partialTicks) const { return actionBarAlpha(static_cast<double>(ticksLeft) - partialTicks); }

// Gui.renderOverlayMessage: the alpha is the ticks left times 255 over twenty, cut at 255, so the line is solid until its last second.
float actionBarAlpha(double ticksLeft) {
    if (ticksLeft <= 0.0) return 0.0f;
    return clampAlpha(ticksLeft / static_cast<double>(ActionBar::kFadeTicks));
}

// ---- the boss bars --------------------------------------------------------------------------------------------------------------------

void BossBarList::add(BossBar bar) {
    if (BossBar* there = find(bar.id)) {
        *there = std::move(bar);  // (a bar of that id again keeps the place it had, as the game's map does)
        return;
    }
    bars_.push_back(std::move(bar));
}

BossBar* BossBarList::find(const std::string& id) {
    for (BossBar& bar : bars_) {
        if (bar.id == id) return &bar;
    }
    return nullptr;
}

const BossBar* BossBarList::find(const std::string& id) const {
    for (const BossBar& bar : bars_) {
        if (bar.id == id) return &bar;
    }
    return nullptr;
}

bool BossBarList::setProgress(const std::string& id, float progress) {
    BossBar* bar = find(id);
    if (bar == nullptr) return false;
    // (a progress that is not a number would draw nothing at all: it counts as empty)
    bar->progress = progress > 0.0f ? std::min(progress, 1.0f) : 0.0f;
    return true;
}

bool BossBarList::setName(const std::string& id, const StyledText& name) {
    BossBar* bar = find(id);
    if (bar == nullptr) return false;
    bar->name = name;
    return true;
}

bool BossBarList::setStyle(const std::string& id, BossBarColor color, BossBarStyle style) {
    BossBar* bar = find(id);
    if (bar == nullptr) return false;
    bar->color = color;
    bar->style = style;
    return true;
}

bool BossBarList::remove(const std::string& id) {
    for (auto it = bars_.begin(); it != bars_.end(); ++it) {
        if (it->id == id) {
            bars_.erase(it);
            return true;
        }
    }
    return false;
}

std::vector<BossBarSlot> bossBarSlots(int guiWidth, int guiHeight, std::size_t count) {
    std::vector<BossBarSlot> slots;
    slots.reserve(count);
    int y = kBossBarTop;
    for (std::size_t i = 0; i < count; ++i) {
        if (y >= guiHeight / 3) break;  // (BossHealthOverlay.render: no bar below a third of the screen)
        BossBarSlot slot;
        slot.x = guiWidth / 2 - kBossBarWidth / 2;
        slot.y = y;
        slot.nameY = y - Font::kLineHeight;  // the name is drawn nine above the bar
        slots.push_back(slot);
        y += Font::kLineHeight + 10;
    }
    return slots;
}

const char* bossBarBackgroundSprite(BossBarColor color, BossBarStyle style) {
    switch (style) {
        case BossBarStyle::Progress: break;
        case BossBarStyle::Notched6: return "boss_bar/notched_6_background";
        case BossBarStyle::Notched10: return "boss_bar/notched_10_background";
        case BossBarStyle::Notched12: return "boss_bar/notched_12_background";
        case BossBarStyle::Notched20: return "boss_bar/notched_20_background";
    }
    switch (color) {
        case BossBarColor::Pink: return "boss_bar/pink_background";
        case BossBarColor::Blue: return "boss_bar/blue_background";
        case BossBarColor::Red: return "boss_bar/red_background";
        case BossBarColor::Green: return "boss_bar/green_background";
        case BossBarColor::Yellow: return "boss_bar/yellow_background";
        case BossBarColor::Purple: return "boss_bar/purple_background";
        case BossBarColor::White: return "boss_bar/white_background";
    }
    return "boss_bar/pink_background";
}

// The fill is always the colour's own picture, even under a notched style: in this build's assets boss_bar/notched_<n>_progress is the very same file as
// boss_bar/notched_<n>_background (a dark strip with the notches cut out of it), so drawing it as the fill would hide the progress it is meant to show.
// The notched strip is the bar and the colour's picture is what fills it.
const char* bossBarProgressSprite(BossBarColor color) {
    switch (color) {
        case BossBarColor::Pink: return "boss_bar/pink_progress";
        case BossBarColor::Blue: return "boss_bar/blue_progress";
        case BossBarColor::Red: return "boss_bar/red_progress";
        case BossBarColor::Green: return "boss_bar/green_progress";
        case BossBarColor::Yellow: return "boss_bar/yellow_progress";
        case BossBarColor::Purple: return "boss_bar/purple_progress";
        case BossBarColor::White: return "boss_bar/white_progress";
    }
    return "boss_bar/pink_progress";
}

int bossBarFill(float progress) {
    if (!(progress > 0.0f)) return 0;  // (an unset or broken value fills nothing)
    return std::min(static_cast<int>(static_cast<float>(kBossBarWidth) * progress), kBossBarWidth);
}

// ---- everything at once ---------------------------------------------------------------------------------------------------------------

void Overlays::showTitle(const StyledText& headline, const StyledText& subline, int fadeIn, int stay, int fadeOut) {
    title_.setTimes(fadeIn, stay, fadeOut);
    title_.show(headline);
    title_.setSubtitle(subline);
}

void Overlays::showTitle(const std::string& headline, const std::string& subline, int fadeIn, int stay, int fadeOut) {
    showTitle(plainStyledText(headline), plainStyledText(subline), fadeIn, stay, fadeOut);
}

void Overlays::showActionBar(const std::string& text) { actionBar_.show(plainStyledText(text)); }

void Overlays::addBossBar(const std::string& id, const StyledText& name, float progress, BossBarColor color, BossBarStyle style) {
    BossBar bar;
    bar.id = id;
    bar.name = name;
    bar.color = color;
    bar.style = style;
    bossBars_.add(std::move(bar));
    bossBars_.setProgress(id, progress);  // (clamped the one way, whether it was a new bar or one of that id already there)
}

void Overlays::addBossBar(const std::string& id, const std::string& name, float progress, BossBarColor color, BossBarStyle style) {
    addBossBar(id, plainStyledText(name), progress, color, style);
}

bool Overlays::setBossBarName(const std::string& id, const std::string& name) { return bossBars_.setName(id, plainStyledText(name)); }

void Overlays::tick() {
    title_.tick();
    actionBar_.tick();
}

StyledText plainStyledText(const std::string& text) {
    if (text.empty()) return {};
    TextSpan span;
    span.text = text;
    return StyledText{std::move(span)};
}

// ---- the session's clock for all of it ---------------------------------------------------------------------------------------------------

// One frame of the client's 20 ticks a second for the overlays. They are ticked here rather than in tickHud because they do not stop for a menu: the game's
// Gui.tick runs in the client tick, which goes on while the pause menu is up (only the world stops).
void GameSession::tickOverlays(double seconds) {
    static const bool testTitle = std::getenv("FALCON_TEST_TITLE") != nullptr;  // (a made-up title, for a look at the layout with no server and no mod)
    if (testTitle && !overlays_.title().visible()) overlays_.showTitle({TextSpan{"Falcon"}}, {TextSpan{"C++ EDITION", 0xFFAA00, true}}, 1, 1200, 20);
    overlayTickAccumulator_ += std::max(seconds, 0.0);
    const int due = static_cast<int>(overlayTickAccumulator_ / kTickSeconds);
    overlayTickAccumulator_ -= due * kTickSeconds;
    for (int i = 0; i < std::min(due, kMaxTicksPerFrame); ++i) {
        overlays_.tick();
        // Hud.tickAutosaveIndicator: the indicator moves a fifth of the way to on or off each tick (Mth.lerp(0.2, ...)).
        savingIndicatorO_ = savingIndicator_;
        savingIndicator_ = savingIndicator_ + ((savingNow_.load() ? 1.0f : 0.0f) - savingIndicator_) * 0.2f;
        // Hud.updateVignetteBrightness: the light at the eyes (the brightest of the block and the sky, the sky less the day's darkness) through
        // Lightmap.getBrightness, lifted by the dimension's ambient light; the vignette follows it a hundredth of the way each tick.
        if (ready_) {
            const auto eye = player_.eye();
            int sky = 0, block = 0;
            renderer_.lightAt(static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2])), sky, block);
            const int raw = std::max(block, std::max(0, sky - skyDarken()));
            const float v = static_cast<float>(raw) / 15.0f;
            const float curved = v / (4.0f - 3.0f * v);
            const float ambient = dimension_ == 1 ? 0.1f : dimension_ == 2 ? 0.25f : 0.0f;  // (the dimension types' ambient_light)
            const float levelBrightness = curved + (1.0f - curved) * ambient;
            const float target = std::clamp(1.0f - levelBrightness, 0.0f, 1.0f);
            vignetteBrightness_ += (target - vignetteBrightness_) * 0.01f;
        }
    }
}

// ---- the closed captions ------------------------------------------------------------------------------------------------------------

namespace {

double nowMilliseconds() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace

// SubtitleOverlay.onPlaySound: a sound that has a caption in sounds.json is written down where it was heard, while the option is on (the game listens
// only then). A sound with no place of its own (an interface click) is heard from the player's head, and from everywhere.
void GameSession::noteSubtitle(const std::string& event, float volume, const std::array<double, 3>* at) {
    if (!services_.options.showSubtitles) return;
    if (!subtitleKeysLoaded_) {  // (read once: the event names and their keys are in the game's sounds.json)
        subtitleKeysLoaded_ = true;
        if (const auto bytes = resources_.readBytes(ResourceLocation("minecraft", "sounds.json")); bytes) {
            subtitleKeys_ = parseSubtitleKeys(std::string(bytes->begin(), bytes->end()));
        }
    }
    const auto key = subtitleKeys_.find(event);
    if (key == subtitleKeys_.end()) return;
    // The range is 16 blocks, more for a louder sound (as playWorldSound fades it).
    const float range = at != nullptr ? 16.0f * std::max(1.0f, volume) : std::numeric_limits<float>::infinity();
    const std::array<double, 3> where = at != nullptr ? *at : player_.eye();
    subtitles_.played(services_.language.get(key->second), range, where, nowMilliseconds());
}

// SubtitleOverlay.extractRenderState: the captions audible from the player's head, in the order they were first heard, one row each from the bottom up
// (nine high, one apart, 35 above the bottom). Each has a black box of the text background's opacity (0.8 while the option is "chat only"), and a "<" or ">"
// at its edge when the sound is to the side or behind. The words and the box fade with the time since the sound was heard.
void GameSession::drawSubtitles(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (!services_.options.showSubtitles) return;
    const double now = nowMilliseconds();
    const double multiplier = services_.options.notificationDisplayTime;
    subtitles_.purge(now, 3000.0 * multiplier);
    const std::array<double, 3> listener = player_.eye();
    const auto forward = Look{player_.yaw, player_.pitch}.forward();
    // The listener's right: the horizontal side of the view (the forward direction turned a quarter round).
    std::array<double, 3> right{-forward[2], 0.0, forward[0]};
    if (const double length = std::sqrt(right[0] * right[0] + right[2] * right[2]); length > 0.0) {
        right[0] /= length;
        right[2] /= length;
    }

    std::vector<const Subtitle*> audible;
    int width = 0;
    for (const Subtitle& subtitle : subtitles_.all()) {
        if (!subtitles_.audibleFrom(subtitle, listener)) continue;
        audible.push_back(&subtitle);
        width = std::max(width, g.textWidth(subtitle.text));
    }
    if (audible.empty()) return;
    width += g.textWidth("<") + g.textWidth(" ") + g.textWidth(">") + g.textWidth(" ");

    const int halfWidth = width / 2;
    const int halfHeight = 9 / 2;
    const double opacity = services_.options.backgroundForChatOnly ? 0.8 : services_.options.textBackgroundOpacity;  // (getBackgroundColor(0.8))
    const auto background = static_cast<std::uint32_t>(std::clamp(static_cast<int>(opacity * 255.0), 0, 255)) << 24;
    int row = 0;
    for (const Subtitle* subtitle : audible) {
        const SoundPlayedAt* at = subtitles_.bestCandidate(*subtitle, listener);
        if (at == nullptr) continue;  // (the game draws nothing for it and does not count its row)
        // The direction to the sound, normalised (a zero vector when it is right on the head: Vec3.normalize's ZERO, which is neither side).
        std::array<double, 3> delta{at->location[0] - listener[0], at->location[1] - listener[1], at->location[2] - listener[2]};
        if (const double length = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]); length >= 1e-4) {
            for (double& d : delta) d /= length;
        } else {
            delta = {0.0, 0.0, 0.0};
        }
        const double rightness = right[0] * delta[0] + right[2] * delta[2];
        const double forwardness = forward[0] * delta[0] + forward[1] * delta[1] + forward[2] * delta[2];
        const bool inView = forwardness > 0.5;
        const int shade = SubtitleList::brightness(*at, now, multiplier);
        const int x = guiWidth - halfWidth - 2;
        const int y = guiHeight - 35 - row * (9 + 1);
        g.fill(x - halfWidth - 1, y - halfHeight - 1, x + halfWidth + 1, y + halfHeight + 1, background);
        const std::uint32_t color = 0xFF000000u | static_cast<std::uint32_t>(shade) << 16 | static_cast<std::uint32_t>(shade) << 8 | static_cast<std::uint32_t>(shade);
        if (!inView) {
            if (rightness > 0.0) {
                g.text(">", static_cast<float>(x + halfWidth - g.textWidth(">")), static_cast<float>(y - halfHeight), color);
            } else if (rightness < 0.0) {
                g.text("<", static_cast<float>(x - halfWidth), static_cast<float>(y - halfHeight), color);
            }
        }
        g.text(subtitle->text, static_cast<float>(x - g.textWidth(subtitle->text) / 2), static_cast<float>(y - halfHeight), color);
        ++row;
    }
}

}  // namespace falcon
