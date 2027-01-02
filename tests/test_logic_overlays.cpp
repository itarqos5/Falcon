// What is drawn over the HUD (game/overlays.hpp): the title's fade windows and its countdown, the action bar's sixty ticks and its last-second fade, the
// boss bars' order and their stacking down the screen. No world and no graphics card: every number is given here.
#include "falcon/game/overlays.hpp"
#include "test_logic.hpp"

#include <cmath>

namespace {

bool near(double a, double b, double tolerance = 1.0e-5) { return std::fabs(a - b) <= tolerance; }

falcon::StyledText text(const char* value) { return falcon::plainStyledText(value); }

}  // namespace

void testOverlays() {
    using namespace falcon;

    // ---- the big text: Gui.setTitle / setTimes / tick ----
    {
        TitleState title;
        LCHECK(title.fadeIn == 10 && title.stay == 70 && title.fadeOut == 20);  // the game's own times
        LCHECK(!title.visible());                                              // nothing set: nothing drawn
        title.show(text("Falcon"));
        LCHECK(title.ticksLeft == 100);  // ten, seventy and twenty ticks
        LCHECK(title.visible());
        // The alpha on the way up: nothing at the first tick, then rising over the ten of the fade in, full through the stay, and away over the last twenty.
        LCHECK(near(titleAlpha(100.0, 10, 70, 20), 0.0));   // the frame it is set
        LCHECK(near(titleAlpha(95.0, 10, 70, 20), 0.5));    // half way in
        LCHECK(near(titleAlpha(85.0, 10, 70, 20), 1.0));    // the start of the stay
        LCHECK(near(titleAlpha(45.0, 10, 70, 20), 1.0));    // the middle of the stay
        LCHECK(near(titleAlpha(20.0, 10, 70, 20), 1.0));    // the end of the stay
        LCHECK(near(titleAlpha(10.0, 10, 70, 20), 0.5));    // half way out
        LCHECK(near(titleAlpha(1.0, 10, 70, 20), 0.05));    // the last tick
        LCHECK(near(titleAlpha(0.0, 10, 70, 20), 0.0));     // gone
        LCHECK(near(titleAlpha(-5.0, 10, 70, 20), 0.0));    // (and it stays gone)
        // No fade in and no fade out: the title is at full for as long as it stays, then it is gone with the tick that ends it.
        LCHECK(near(titleAlpha(200.0, 0, 200, 0), 1.0));
        LCHECK(near(titleAlpha(1.0, 0, 200, 0), 1.0));
        LCHECK(near(titleAlpha(0.0, 0, 200, 0), 0.0));
        // The frame's own part of the tick makes the last frames of a fade smooth (the game takes the partial tick off the count).
        LCHECK(near(title.alpha(0.5), 0.05));  // 100 ticks left less half a tick: a twentieth of a tick into the fade in
        // A countdown of 100 runs out, and the text goes with it (Gui.tick).
        for (int i = 0; i < 99; ++i) title.tick();
        LCHECK(title.ticksLeft == 1 && title.visible());
        title.tick();
        LCHECK(title.ticksLeft == 0 && !title.visible());
        LCHECK(title.title.empty() && title.subtitle.empty());
        title.tick();  // (a tick with nothing running does nothing)
        LCHECK(title.ticksLeft == 0);
    }

    // A subtitle rides on the title's clock: it does not restart the animation, and one with no title is not drawn.
    {
        TitleState title;
        title.show(text("Falcon"));
        title.tick();
        title.tick();
        LCHECK(title.ticksLeft == 98);
        title.setSubtitle(text("C++ EDITION"));
        LCHECK(title.ticksLeft == 98);
        LCHECK(title.subtitle.size() == 1 && title.subtitle[0].text == "C++ EDITION");
        TitleState subtitleOnly;
        subtitleOnly.setSubtitle(text("C++ EDITION"));
        LCHECK(!subtitleOnly.visible());
    }

    // setTimes is what the titles after it use (Gui.setTimes), and a title already up is given the new whole animation.
    {
        TitleState title;
        title.show(text("Falcon"));
        title.setTimes(5, 10, 5);
        LCHECK(title.ticksLeft == 20);  // (the one that is up starts the new clock)
        title.show(text("Again"));
        LCHECK(title.ticksLeft == 20);
        LCHECK(title.totalTicks() == 20);
        title.setTimes(-3, -1, 0);  // (a negative time keeps the one it had)
        LCHECK(title.fadeIn == 5 && title.stay == 10 && title.fadeOut == 0 && title.totalTicks() == 15);
        title.setTimes(0, 0, 0);
        title.show(text("Gone at once"));
        LCHECK(title.ticksLeft == 0 && !title.visible());
    }

    // Hud.clearTitles: the text goes at once with or without the packet's reset; the reset only puts the times back to their defaults.
    {
        TitleState title;
        title.setTimes(3, 4, 5);
        title.show(text("Falcon"));
        title.clear(false);
        LCHECK(title.ticksLeft == 0 && !title.visible() && title.title.empty());
        LCHECK(title.fadeIn == 3 && title.stay == 4 && title.fadeOut == 5);  // (the times are kept)
        TitleState reset;
        reset.setTimes(3, 4, 5);
        reset.show(text("Falcon"));
        reset.clear(true);
        LCHECK(reset.ticksLeft == 0 && !reset.visible() && reset.title.empty());
        LCHECK(reset.fadeIn == TitleState::kDefaultFadeIn && reset.stay == TitleState::kDefaultStay && reset.fadeOut == TitleState::kDefaultFadeOut);
        // A title already into its fade out goes at once too.
        TitleState late;
        late.show(text("Falcon"));
        for (int i = 0; i < 95; ++i) late.tick();
        late.clear(false);
        LCHECK(late.ticksLeft == 0 && !late.visible());
    }

    // ---- the action bar: Gui.setOverlayMessage ----
    {
        ActionBar bar;
        LCHECK(!bar.visible());
        LCHECK(bar.ticksLeft == 0);
        bar.show(text("You cannot sleep now"));
        LCHECK(bar.ticksLeft == 60 && bar.visible());  // three seconds
        LCHECK(near(bar.alpha(), 1.0));                // full for the first forty ticks
        LCHECK(near(actionBarAlpha(60.0), 1.0));
        LCHECK(near(actionBarAlpha(41.0), 1.0));
        LCHECK(near(actionBarAlpha(40.0), 1.0));
        LCHECK(near(actionBarAlpha(20.0), 1.0));  // one second in it is still full
        LCHECK(near(actionBarAlpha(10.0), 0.5));  // the fade out over the last twenty
        LCHECK(near(actionBarAlpha(1.0), 0.05));
        LCHECK(near(actionBarAlpha(0.0), 0.0));
        for (int i = 0; i < 59; ++i) bar.tick();
        LCHECK(bar.ticksLeft == 1 && bar.visible());
        bar.tick();
        LCHECK(bar.ticksLeft == 0 && !bar.visible());
        // A second line replaces the first, clock and all.
        bar.show(text("one"));
        bar.tick();
        bar.show(text("two"));
        LCHECK(bar.ticksLeft == 60 && bar.text.size() == 1 && bar.text[0].text == "two");
        bar.clear();
        LCHECK(!bar.visible() && bar.ticksLeft == 0);
    }

    // ---- the boss bars: the list ----
    {
        BossBarList bars;
        bars.add(BossBar{"first", text("First"), 0.5f, BossBarColor::Blue, BossBarStyle::Progress});
        bars.add(BossBar{"second", text("Second"), 0.25f, BossBarColor::Red, BossBarStyle::Notched10});
        LCHECK(bars.size() == 2);
        LCHECK(bars.bars()[0].id == "first" && bars.bars()[1].id == "second");  // the order they were added in
        // A bar of an id that is there is replaced where it stands, not moved to the end.
        bars.add(BossBar{"first", text("First again"), 0.75f, BossBarColor::White, BossBarStyle::Notched20});
        LCHECK(bars.size() == 2);
        LCHECK(bars.bars()[0].id == "first" && bars.bars()[0].name[0].text == "First again");
        LCHECK(near(bars.bars()[0].progress, 0.75) && bars.bars()[0].color == BossBarColor::White && bars.bars()[0].style == BossBarStyle::Notched20);
        LCHECK(bars.bars()[1].id == "second");
        // The parts of a bar the game updates one at a time.
        LCHECK(bars.setProgress("second", 0.4f));
        LCHECK(near(bars.find("second")->progress, 0.4));
        LCHECK(bars.setProgress("second", 4.0f));  // (a progress past the end is the end)
        LCHECK(near(bars.find("second")->progress, 1.0));
        LCHECK(bars.setProgress("second", -2.0f));
        LCHECK(near(bars.find("second")->progress, 0.0));
        LCHECK(!bars.setProgress("nope", 0.5f));  // (a bar that was never added: nothing happens)
        LCHECK(bars.setName("second", text("Second again")));
        LCHECK(bars.find("second")->name[0].text == "Second again");
        LCHECK(bars.setStyle("second", BossBarColor::Green, BossBarStyle::Notched6));
        LCHECK(bars.find("second")->color == BossBarColor::Green && bars.find("second")->style == BossBarStyle::Notched6);
        LCHECK(!bars.remove("nope"));
        LCHECK(bars.remove("first"));
        LCHECK(bars.size() == 1 && bars.find("first") == nullptr && bars.bars()[0].id == "second");
        bars.clear();
        LCHECK(bars.empty());
    }

    // The network's (and a mod's) numbers for the colours and the notches name the same ones back.
    {
        LCHECK(bossBarColorNumber(BossBarColor::Pink) == 0 && bossBarColorNumber(BossBarColor::White) == 6);
        for (int i = 0; i < 7; ++i) LCHECK(bossBarColorNumber(bossBarColorFromNumber(i)) == i);
        LCHECK(bossBarColorFromNumber(9) == BossBarColor::Pink);  // (a number that is no colour is the first, as a read that fails gives)
        LCHECK(bossBarStyleNumber(BossBarStyle::Progress) == 0 && bossBarStyleNumber(BossBarStyle::Notched20) == 4);
        for (int i = 0; i < 5; ++i) LCHECK(bossBarStyleNumber(bossBarStyleFromNumber(i)) == i);
        BossBarColor color = BossBarColor::Red;
        LCHECK(parseBossBarColor("purple", color) && color == BossBarColor::Purple);
        LCHECK(!parseBossBarColor("orange", color) && color == BossBarColor::Purple);  // (left as it was)
        BossBarStyle style = BossBarStyle::Progress;
        LCHECK(parseBossBarStyle("notched_12", style) && style == BossBarStyle::Notched12);
        LCHECK(!parseBossBarStyle("notched_7", style));
        LCHECK(std::string(bossBarColorName(BossBarColor::Yellow)) == "yellow");
    }

    // ---- where the bars are drawn: BossHealthOverlay.render's stack ----
    {
        // One bar: centred, twelve from the top, 182 x 5, its name nine above it.
        const std::vector<BossBarSlot> one = bossBarSlots(854, 480, 1);
        LCHECK(one.size() == 1);
        LCHECK(one[0].x == 854 / 2 - 91 && one[0].y == 12);
        LCHECK(one[0].width == 182 && one[0].height == 5);
        LCHECK(one[0].nameY == 3);
        // Two: the second nineteen lower (the line height and ten), and no other change.
        const std::vector<BossBarSlot> two = bossBarSlots(854, 480, 2);
        LCHECK(two.size() == 2);
        LCHECK(two[0].y == 12 && two[1].y == 31);
        LCHECK(two[1].x == two[0].x);
        // As many as there are bars, until a third of the screen is reached: on a 480-high screen the twentieth bar is still above 160, and the
        // twenty-first is not (12 + 20 * 19 = 392; the count that fits is (160 - 12) / 19 + 1 = 8).
        LCHECK(bossBarSlots(854, 480, 20).size() == 8);
        LCHECK(bossBarSlots(854, 480, 100).size() == 8);
        LCHECK(bossBarSlots(854, 60, 100).size() == 1);  // (a third of 60 is 20: the second bar at 31 does not fit)
        LCHECK(bossBarSlots(854, 30, 3).empty());        // (a third of 30 is 10, and the first bar is at 12)
        LCHECK(bossBarSlots(854, 480, 0).empty());
    }

    // The fill is the progress of the 182 pixels, and what is left of it is cut, not squashed.
    {
        LCHECK(bossBarFill(0.0f) == 0);
        LCHECK(bossBarFill(0.5f) == 91);
        LCHECK(bossBarFill(1.0f) == 182);
        LCHECK(bossBarFill(2.0f) == 182);
        LCHECK(bossBarFill(-1.0f) == 0);
        LCHECK(bossBarFill(0.004f) == 0);  // (182 * 0.004 = 0.7: less than a pixel is none)
        LCHECK(bossBarFill(0.006f) == 1);
    }

    // The pictures: the colour's own bar, or the notched one for a notched style.
    {
        LCHECK(std::string(bossBarBackgroundSprite(BossBarColor::Pink, BossBarStyle::Progress)) == "boss_bar/pink_background");
        LCHECK(std::string(bossBarBackgroundSprite(BossBarColor::White, BossBarStyle::Progress)) == "boss_bar/white_background");
        LCHECK(std::string(bossBarBackgroundSprite(BossBarColor::Pink, BossBarStyle::Notched6)) == "boss_bar/notched_6_background");
        LCHECK(std::string(bossBarBackgroundSprite(BossBarColor::Pink, BossBarStyle::Notched20)) == "boss_bar/notched_20_background");
        LCHECK(std::string(bossBarProgressSprite(BossBarColor::Green)) == "boss_bar/green_progress");
        LCHECK(std::string(bossBarProgressSprite(BossBarColor::Purple)) == "boss_bar/purple_progress");
    }

    // ---- the three together ----
    {
        Overlays overlays;
        LCHECK(overlays.empty());
        overlays.showTitle("Falcon", "C++ EDITION");
        LCHECK(!overlays.empty());
        LCHECK(overlays.title().ticksLeft == 100);
        LCHECK(overlays.title().title.size() == 1 && overlays.title().title[0].text == "Falcon");
        LCHECK(overlays.title().subtitle.size() == 1 && overlays.title().subtitle[0].text == "C++ EDITION");
        overlays.showTitle("Fast", "", 0, 5, 0);
        LCHECK(overlays.title().ticksLeft == 5);
        LCHECK(overlays.title().subtitle.empty());
        overlays.showActionBar("hello");
        LCHECK(overlays.actionBar().ticksLeft == 60);
        overlays.addBossBar("bar", "A bar", 0.5f, BossBarColor::Blue, BossBarStyle::Notched6);
        LCHECK(overlays.bossBars().size() == 1 && near(overlays.bossBars().bars()[0].progress, 0.5));
        LCHECK(overlays.setBossBarProgress("bar", 0.25f) && near(overlays.bossBars().bars()[0].progress, 0.25));
        LCHECK(overlays.setBossBarName("bar", "Another name") && overlays.bossBars().bars()[0].name[0].text == "Another name");
        overlays.tick();  // one game tick takes one off both countdowns
        LCHECK(overlays.title().ticksLeft == 4);
        LCHECK(overlays.actionBar().ticksLeft == 59);
        LCHECK(overlays.removeBossBar("bar"));
        overlays.clearTitles();
        overlays.clearActionBar();
        LCHECK(overlays.empty());
    }
}
