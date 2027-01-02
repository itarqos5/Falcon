#include "falcon/game/advancement_toast.hpp"

#include "falcon/game/item_render.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/text/text_layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace falcon {
namespace {

constexpr double kSlideMillis = 600.0;  // ToastInstance.SLIDE_ANIMATION_DURATION_MS
constexpr double kShowMillis = 5000.0;  // AdvancementToast.DISPLAY_TIME (times the notification display time option)
constexpr int kSlotCount = 5;           // ToastManager.SLOT_COUNT
constexpr int kSlotHeight = 32;         // Toast.occcupiedSlotCount: a 32 pixel card takes one slot
constexpr int kTextX = 30;
constexpr int kTextWidth = 125;         // AdvancementToast: Font.split(title, 125)
constexpr int kIconX = 8, kIconY = 8;
// The frame's name: -30465 (pink, for a challenge) and -256 (yellow, for a task or a goal) in the game.
constexpr std::uint32_t kChallengeColour = 0xFFFF88FFu;
constexpr std::uint32_t kTaskColour = 0xFFFFFF00u;
// RecipeToast.extractRenderState: the title is -11534256 (dark purple) and the hint -16777216 (black), both without a shadow.
constexpr std::uint32_t kRecipeTitleColour = 0xFF500050u;
constexpr std::uint32_t kRecipeHintColour = 0xFF000000u;
// TutorialToast: the title is -11534256 (the same purple as the recipe's), the description is -16777216 (black); the bar is white under a dark green
// (caught up) or dark red (still behind) fill: -1, -16755456 and -11206656 in the game.
constexpr std::uint32_t kTutorialTitleColour = 0xFF500050u;
constexpr std::uint32_t kTutorialTextColour = 0xFF000000u;
constexpr std::uint32_t kTutorialTrackColour = 0xFFFFFFFFu;
constexpr std::uint32_t kTutorialDoneColour = 0xFF005500u;
constexpr std::uint32_t kTutorialBehindColour = 0xFF550000u;
constexpr int kTutorialTextWidth = 126;  // TutorialToast.TEXT_WIDTH
constexpr int kTutorialLineSpacing = 11;  // TutorialToast.LINE_SPACING
constexpr double kTutorialSmoothMillis = 100.0;

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

// TutorialToast.Icons: the sprite each picture is drawn from.
const char* tutorialSprite(TutorialIcon icon) {
    switch (icon) {
        case TutorialIcon::MovementKeys: return "toast/movement_keys";
        case TutorialIcon::Mouse: return "toast/mouse";
        case TutorialIcon::Tree: return "toast/tree";
        case TutorialIcon::RecipeBook: return "toast/recipe_book";
        case TutorialIcon::WoodenPlanks: return "toast/wooden_planks";
    }
    return "toast/tree";
}

}  // namespace

void AdvancementToastQueue::add(std::string typeName, std::string title, ItemStack icon, bool challenge) {
    Card card;
    card.typeName = std::move(typeName);
    card.title = std::move(title);
    card.icon = std::move(icon);
    card.challenge = challenge;
    queued_.push_back(std::move(card));
}

// RecipeToast.addOrUpdate: one card takes every recipe unlocked while it is up (or waiting); the first one makes it.
void AdvancementToastQueue::addRecipe(std::string title, std::string hint, ItemStack station, ItemStack result) {
    Card* card = nullptr;
    for (Card& c : visible_) {
        if (c.recipe) {
            card = &c;
            break;
        }
    }
    if (card == nullptr) {
        for (Card& c : queued_) {
            if (c.recipe) {
                card = &c;
                break;
            }
        }
    }
    if (card == nullptr) {
        queued_.emplace_back();
        card = &queued_.back();
        card->recipe = true;
        card->typeName = std::move(title);
        card->title = std::move(hint);
    }
    card->recipes.emplace_back(std::move(station), std::move(result));
    card->changed = true;
}

// TutorialToast's constructor and ToastManager.addToast: the card waits in the queue for a slot, like the others.
std::uint32_t AdvancementToastQueue::addTutorial(TutorialIcon icon, std::string title, std::string description, bool progressable) {
    Card card;
    card.tutorial = true;
    card.id = nextTutorialId_++;
    card.tutorialIcon = icon;
    card.typeName = std::move(title);
    card.title = std::move(description);
    card.progressable = progressable;
    queued_.push_back(std::move(card));
    return queued_.back().id;
}

// TutorialToast.hide: a card that is not up yet is simply dropped; one that is up slides out.
void AdvancementToastQueue::hideTutorial(std::uint32_t id) {
    for (auto it = queued_.begin(); it != queued_.end(); ++it) {
        if (it->tutorial && it->id == id) {
            queued_.erase(it);
            return;
        }
    }
    for (Card& card : visible_) {
        if (card.tutorial && card.id == id) card.hideRequested = true;
    }
}

// TutorialToast.updateProgress: the bar's target; the card eases its bar towards it in update().
void AdvancementToastQueue::setTutorialProgress(std::uint32_t id, float progress) {
    for (Card& card : visible_) {
        if (card.tutorial && card.id == id) card.progress = progress;
    }
    for (Card& card : queued_) {
        if (card.tutorial && card.id == id) card.progress = progress;
    }
}

void AdvancementToastQueue::clear() {
    visible_.clear();
    queued_.clear();
    occupied_.fill(false);
}

// ToastManager.findFreeSlotsIndex: the first run of `count` free slots, or -1 when there is no such run.
int AdvancementToastQueue::findFreeSlots(int count) const {
    int freeCount = 0;
    for (const bool taken : occupied_) freeCount += taken ? 0 : 1;
    if (freeCount < count) return -1;
    for (int start = 0; start + count <= kSlotCount; ++start) {
        bool allFree = true;
        for (int s = start; s < start + count; ++s) {
            if (occupied_[static_cast<std::size_t>(s)]) {
                allFree = false;
                break;
            }
        }
        if (allFree) return start;
    }
    return -1;
}

// ToastInstance.update: the card slides in (the first tick starts it), stays while it has been fully visible for less than five seconds, then slides
// out. Returns true when it has slid out and can be dropped.
bool AdvancementToastQueue::tick(Card& card, double now, double displayTime) {
    if (!card.started) {  // (resetToast leaves it hidden; the first update shows it)
        card.started = true;
        card.animationStart = now;
        card.shown = true;
    }
    if (card.shown && now - card.animationStart <= kSlideMillis) card.becameFullyVisibleAt = now;
    card.fullyVisibleFor = now - card.becameFullyVisibleAt;

    // calculateVisiblePortion: the slide eases in (squared), and runs the other way while the card goes out.
    const double p = clamp01((now - card.animationStart) / kSlideMillis);
    card.visiblePortion = card.shown ? p * p : 1.0 - p * p;

    bool wantShown = card.fullyVisibleFor < kShowMillis * displayTime;  // AdvancementToast.update: shown while fullyVisibleFor is under 5000 ms times the multiplier
    if (card.tutorial) {
        // TutorialToast.update: no timer of its own (its time to display is 0), so it is shown until hide() is called.
        wantShown = !card.hideRequested;
    } else if (card.recipe && !card.recipes.empty()) {
        // RecipeToast.update: shown for five seconds from the last change, and the recipe shown moves on with time (the list's share of the five seconds).
        if (card.changed) {
            card.lastChanged = now;
            card.changed = false;
        }
        wantShown = now - card.lastChanged < kShowMillis * displayTime;
        const double share = std::max(1.0, kShowMillis * displayTime / static_cast<double>(card.recipes.size()));
        card.displayedIndex = static_cast<int>(std::fmod(now / share, static_cast<double>(card.recipes.size())));
    } else if (card.recipe) {
        wantShown = false;  // (an empty recipe card has nothing to say)
    }
    if (wantShown != card.shown) {
        // The slide picks up from where the card is now (the game keeps the int of the part still to go).
        card.animationStart = now - std::floor((1.0 - card.visiblePortion) * kSlideMillis);
        card.shown = wantShown;
    }
    if (card.tutorial && card.progressable) {
        // TutorialToast.update: the bar moves Mth.clampedLerp(time since the last frame / 100 ms, shown, progress), so it eases towards the progress.
        const float t = static_cast<float>(clamp01((now - card.lastSmoothing) / kTutorialSmoothMillis));
        card.smoothedProgress += (card.progress - card.smoothedProgress) * t;
        card.lastSmoothing = now;
    }
    return !card.shown && now - card.animationStart > kSlideMillis;
}

// ToastManager.update: the visible cards move on (and drop out when done), then the queued cards take the free slots.
std::vector<std::string> AdvancementToastQueue::update(double now, double displayTime) {
    std::vector<std::string> sounds;
    bool visibilitySounded = false;  // (only the first card that changes its visibility in a tick makes its sound)
    for (auto it = visible_.begin(); it != visible_.end();) {
        const bool before = it->shown;
        const bool done = tick(*it, now, displayTime);
        if (it->shown != before && !visibilitySounded) {
            visibilitySounded = true;
            sounds.emplace_back(it->shown ? "ui.toast.in" : "ui.toast.out");  // Toast.Visibility SHOW and HIDE
        }
        if (done) {
            for (int s = it->firstSlot; s < it->firstSlot + it->slots; ++s) occupied_[static_cast<std::size_t>(s)] = false;
            it = visible_.erase(it);
        } else {
            ++it;
        }
    }

    // A sound plays once a tick however many cards ask for it (ToastManager.playedToastSounds).
    std::vector<std::string> played;
    for (auto it = queued_.begin(); it != queued_.end();) {
        const int first = findFreeSlots(it->slots);
        if (first < 0) {
            ++it;
            continue;
        }
        Card card = std::move(*it);
        it = queued_.erase(it);
        card.firstSlot = first;
        for (int s = first; s < first + card.slots; ++s) occupied_[static_cast<std::size_t>(s)] = true;
        // AdvancementToast.getSoundEvent: a challenge has its own sound; a task or a goal has none of its own.
        if (card.challenge && std::find(played.begin(), played.end(), "ui.toast.challenge_complete") == played.end()) {
            played.emplace_back("ui.toast.challenge_complete");
            sounds.emplace_back("ui.toast.challenge_complete");
        }
        visible_.push_back(std::move(card));
    }
    return sounds;
}

// ToastInstance.extractRenderState (slide and slot) and AdvancementToast.extractRenderState (the picture and the words).
void AdvancementToastQueue::draw(GuiGraphics& g, ItemIcons& icons, int guiWidth) const {
    for (const Card& card : visible_) {
        // Toast.xPos: the card's left edge is the screen's width less its own width times the portion; Toast.yPos: its slot, 32 pixels each.
        const float x = static_cast<float>(guiWidth) - static_cast<float>(kWidth) * static_cast<float>(card.visiblePortion);
        g.pushPose();
        g.pose().translate(x, static_cast<float>(card.firstSlot * kSlotHeight));
        if (card.tutorial) {
            drawTutorial(g, card);
            g.popPose();
            continue;
        }
        if (card.recipe) {
            // RecipeToast.extractRenderState: the title in purple and the hint in black, the station picture at 0.6 times in the corner, and the
            // recipe's result beside it (the picture of the recipe shown now).
            g.blitSprite("toast/recipe", 0, 0, kWidth, kHeight);
            g.text(card.typeName, static_cast<float>(kTextX), 7.0f, kRecipeTitleColour, false);
            g.text(card.title, static_cast<float>(kTextX), 18.0f, kRecipeHintColour, false);
            if (!card.recipes.empty()) {
                const auto& shown = card.recipes[static_cast<std::size_t>(card.displayedIndex)];
                g.pushPose();
                g.pose().scale(0.6f);
                drawItem(g, icons, shown.first, 3, 3);
                g.popPose();
                drawItem(g, icons, shown.second, 8, 8);
            }
            g.popPose();
            continue;
        }
        g.blitSprite("toast/advancement", 0, 0, kWidth, kHeight);

        const std::vector<std::string> lines = wrapText(g.font(), card.title, kTextWidth);
        const double t = card.fullyVisibleFor;
        const std::uint32_t typeColour = card.challenge ? kChallengeColour : kTaskColour;
        if (lines.size() == 1) {
            // One line: the frame's name above the title.
            g.text(card.typeName, static_cast<float>(kTextX), 7.0f, typeColour, false);
            g.text(lines[0], static_cast<float>(kTextX), 18.0f, 0xFFFFFFFFu, false);
        } else if (t < 1500.0) {
            // More lines: the frame's name alone at first, fading out over the last 300 ms before 1500 ms.
            const auto alpha = static_cast<std::uint32_t>(std::floor(clamp01((1500.0 - t) / 300.0) * 255.0));
            g.text(card.typeName, static_cast<float>(kTextX), 11.0f, (alpha << 24) | (typeColour & 0xFFFFFFu), false);
        } else {
            // Then the title's lines, centred on the card and fading in over 300 ms (252 at most).
            const auto alpha = static_cast<std::uint32_t>(std::floor(clamp01((t - 1500.0) / 300.0) * 252.0));
            int y = kHeight / 2 - static_cast<int>(lines.size()) * 9 / 2;
            for (const std::string& line : lines) {
                g.text(line, static_cast<float>(kTextX), static_cast<float>(y), (alpha << 24) | 0xFFFFFFu, false);
                y += 9;
            }
        }
        drawItem(g, icons, card.icon, kIconX, kIconY);
        g.popPose();
    }
}

// TutorialToast.extractRenderState: the background is 7 pixels of padding, the lines (at least two, 11 pixels each) and 3 more; the picture sits at
// (6, 6). The lines are centred on the content. The progress bar is 1 pixel tall, 4 pixels above the foot, and starts 3 pixels in.
void AdvancementToastQueue::drawTutorial(GuiGraphics& g, const Card& card) const {
    std::vector<std::pair<std::string, std::uint32_t>> lines;
    for (const std::string& line : wrapText(g.font(), card.typeName, kTutorialTextWidth)) lines.emplace_back(line, kTutorialTitleColour);
    for (const std::string& line : wrapText(g.font(), card.title, kTutorialTextWidth)) lines.emplace_back(line, kTutorialTextColour);

    const int lineCount = static_cast<int>(lines.size());
    const int contentHeight = std::max(lineCount, 2) * kTutorialLineSpacing;
    const int height = 7 + contentHeight + 3;
    g.blitSprite("toast/tutorial", 0, 0, kWidth, height);
    g.blitSprite(tutorialSprite(card.tutorialIcon), 6, 6, 20, 20);

    int y = 7 + (contentHeight - lineCount * kTutorialLineSpacing) / 2;
    for (const auto& [text, colour] : lines) {
        g.text(text, static_cast<float>(kTextX), static_cast<float>(y), colour, false);
        y += kTutorialLineSpacing;
    }

    if (card.progressable) {
        const int barY = height - 4;
        g.fill(3, barY, 157, barY + 1, kTutorialTrackColour);
        const std::uint32_t colour = card.progress >= card.smoothedProgress ? kTutorialDoneColour : kTutorialBehindColour;
        g.fill(3, barY, static_cast<int>(3.0f + 154.0f * card.smoothedProgress), barY + 1, colour);
    }
}

}  // namespace falcon
