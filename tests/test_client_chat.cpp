// Client tests: the chat log (colours, styles, wrapping, retention, the repeat counter, clicks and hovers).
#include "test_support.hpp"

#include "falcon/game/chat.hpp"

namespace {

// The game's font is not loaded in these tests: every character is 6 pixels wide, 7 when bold (as in test_styled_text).
falcon::TextMeasure fixedMeasure() {
    return [](std::string_view text, bool bold) { return static_cast<int>(text.size()) * (bold ? 7 : 6); };
}

std::string section(const char* code) { return std::string("\xC2\xA7") + code; }

}  // namespace

void test_chat() {
    using falcon::ChatClickAction;
    using falcon::ChatComponent;
    using falcon::GameOptions;
    GameOptions options;  // the defaults: 320 px wide, 20 lines open and 10 on the HUD
    const falcon::TextMeasure measure = fixedMeasure();
    ChatComponent chat;

    // The log keeps 20 lines open and 10 on the HUD, from the game's own formulas.
    CHECK(ChatComponent::width(options) == 320 && ChatComponent::heightFocused(options) == 180 && ChatComponent::heightUnfocused(options) == 90);

    // Section-sign colours and styles reach the spans, so everything that draws a span gets them.
    chat.addMessage(section("c") + "Red " + section("l") + "Bold" + section("r") + " plain", measure, options);
    CHECK(chat.messageCount() == 1 && chat.lineCount() == 1);
    std::vector<falcon::ChatLine> lines = chat.lines();
    CHECK(lines.size() == 1 && lines[0].size() == 3);
    if (lines.size() == 1 && lines[0].size() == 3) {
        CHECK(lines[0][0].text.rgb == 0xFF5555 && !lines[0][0].text.bold && lines[0][0].text.text == "Red ");
        CHECK(lines[0][1].text.bold && lines[0][1].text.rgb == 0xFF5555);  // a colour is kept by a later style code
        CHECK(!lines[0][2].text.hasColor && lines[0][2].text.text == " plain");
    }

    // "§k" is obfuscated: the flag stays with the run (the drawing swaps the glyphs about once a second), and a colour ends it.
    chat.clear();
    chat.addMessage(section("k") + "abc" + section("r") + "def", measure, options);
    lines = chat.lines();
    CHECK(lines.size() == 1 && lines[0].size() == 2);
    if (lines.size() == 1 && lines[0].size() == 2) {
        CHECK(lines[0][0].obfuscated && lines[0][0].text.text == "abc");
        CHECK(!lines[0][1].obfuscated && lines[0][1].text.text == "def");
    }
    chat.clear();
    chat.addMessage(section("k") + "abc" + section("e") + "def", measure, options);
    lines = chat.lines();
    CHECK(lines.size() == 1 && lines[0].size() == 2);
    if (lines.size() == 1 && lines[0].size() == 2) {
        CHECK(lines[0][0].obfuscated && !lines[0][0].text.hasColor && lines[0][0].text.text == "abc");  // the colour comes after it
        CHECK(!lines[0][1].obfuscated && lines[0][1].text.rgb == 0xFFFF55 && lines[0][1].text.text == "def");
    }

    // Wrapping at the chat's width: 320 px of 6 px characters is 53 a line, and the styles survive the split.
    chat.clear();
    chat.addMessage(section("a") + std::string(60, 'a'), measure, options);
    lines = chat.lines();
    CHECK(chat.lineCount() == 2);
    if (lines.size() == 2) {
        CHECK(lines[0][0].text.text.size() == 53 && lines[0][0].text.rgb == 0x55FF55);
        CHECK(lines[1][0].text.text.size() == 7 && lines[1][0].text.rgb == 0x55FF55);
    }
    // A newline starts a new line, and a wrapped message is still one message.
    chat.addMessage("one\ntwo\nthree", measure, options);
    CHECK(chat.messageCount() == 2 && chat.lineCount() == 5);

    // Retention: a message is gone after 20 s (and nothing older is kept), and 100 messages are the most.
    chat.clear();
    chat.addMessage("fades", measure, options);
    for (int i = 0; i < ChatComponent::kVisibleTicks; ++i) chat.tick();
    CHECK(chat.messageCount() == 1);
    chat.tick();
    CHECK(chat.messageCount() == 0 && chat.lineCount() == 0);
    chat.clear();
    for (int i = 0; i < 120; ++i) chat.addMessage("m" + std::to_string(i), measure, options);
    CHECK(chat.messageCount() == ChatComponent::kMaxMessages);
    lines = chat.lines();
    CHECK(!lines.empty() && lines.back()[0].text.text == "m119");

    // A repeat inside a minute is the same message with a counter; later it is a new one.
    chat.clear();
    chat.addMessage("gg", measure, options);
    chat.addMessage("gg", measure, options);
    CHECK(chat.messageCount() == 1 && chat.repeatCount() == 2);
    for (int i = 0; i <= ChatComponent::kRepeatTicks; ++i) chat.tick();
    chat.addMessage("gg", measure, options);
    CHECK(chat.messageCount() == 1 && chat.repeatCount() == 1);

    // The message order: the newest last, which is the line at the bottom of the log.
    chat.clear();
    chat.addMessage("first", measure, options);
    chat.addMessage("second", measure, options);
    lines = chat.lines();
    CHECK(lines.size() == 2 && lines[0][0].text.text == "first" && lines[1][0].text.text == "second");

    // The scrollback counts lines from the newest, and says how many are newer than what is on screen.
    chat.clear();
    for (int i = 0; i < 5; ++i) chat.addMessage("line" + std::to_string(i), measure, options);
    GameOptions narrow = options;
    narrow.chatHeightFocused = 0.0;  // 20 px: two lines on screen
    chat.scroll(1, narrow);
    CHECK(chat.scrollPos() == 1 && chat.hiddenLines() == 1);
    chat.scroll(50, narrow);  // no further than the last page
    CHECK(chat.scrollPos() == 3);
    chat.resetScroll();
    CHECK(chat.scrollPos() == 0 && chat.hiddenLines() == 0);

    // A component's click and hover events are kept with its text, and a click lands on the piece that is drawn there.
    chat.clear();
    chat.addMessageJson(
        R"({"text":"run me","color":"aqua","clickEvent":{"action":"run_command","value":"/help"},"hoverEvent":{"action":"show_text","contents":{"text":"a tooltip","color":"gold"}}})",
        measure, options);
    lines = chat.lines();
    CHECK(lines.size() == 1 && !lines[0].empty() && lines[0][0].text.rgb == 0x55FFFF);
    const int guiHeight = 100;                                    // the only line sits at 100 - 40 - 9 = 51
    const falcon::ChatClick hit = chat.clickAt(6, 55, guiHeight, options, measure);
    CHECK(hit.action == ChatClickAction::RunCommand && hit.value == "/help");
    const falcon::StyledText hovered = chat.hoverAt(6, 55, guiHeight, options, measure);
    CHECK(falcon::plainText(hovered) == "a tooltip" && !hovered.empty() && hovered[0].rgb == 0xFFAA00);
    CHECK(!chat.clickAt(300, 55, guiHeight, options, measure).any());   // past the end of the text
    CHECK(!chat.clickAt(6, 20, guiHeight, options, measure).any());     // above the line
    CHECK(chat.hoverAt(300, 55, guiHeight, options, measure).empty());

    // The other actions of a component, and children inheriting an event.
    chat.clear();
    chat.addMessageJson(R"({"text":"site","clickEvent":{"action":"open_url","value":"https://example.com"}})", measure, options);
    CHECK(chat.clickAt(6, 55, guiHeight, options, measure).action == ChatClickAction::OpenUrl);
    chat.clear();
    chat.addMessageJson(R"({"text":"a","clickEvent":{"action":"suggest_command","value":"/msg Steve "},)"
                        R"("extra":[{"text":"b"}]})",
                        measure, options);
    lines = chat.lines();
    CHECK(lines.size() == 1 && lines[0].size() == 1);  // the child inherits the event: one run
    CHECK(chat.clickAt(6, 55, guiHeight, options, measure).action == ChatClickAction::SuggestCommand);
    // A section sign inside a component is a code there too, and its obfuscation is kept.
    chat.clear();
    chat.addMessageJson(R"({"text":"§6Gold §ksecret"})", measure, options);
    lines = chat.lines();
    CHECK(lines.size() == 1 && lines[0].size() == 2);
    if (lines.size() == 1 && lines[0].size() == 2) {
        CHECK(lines[0][0].text.rgb == 0xFFAA00 && !lines[0][0].obfuscated && lines[0][0].text.text == "Gold ");
        CHECK(lines[0][1].obfuscated && lines[0][1].text.text == "secret");
    }

    // The sent history: newest last, no repeat of the line just sent, and 100 entries at most.
    chat.clear();
    CHECK(chat.history().empty());
    chat.remember("hello");
    chat.remember("hello");
    chat.remember("/help");
    CHECK(chat.history().size() == 2 && chat.history().back() == "/help");
    for (int i = 0; i < 120; ++i) chat.remember("line " + std::to_string(i));
    CHECK(chat.history().size() == ChatComponent::kMaxSentHistory);

    // The line that was typed and not sent (ChatComponent.saveAsDraft, and the two ChatMethods' isDraftRestorable): a draft of a
    // message or of a command is kept with the kind it was typed as, and blank text or a discarded draft leaves none.
    chat.discardDraft();
    CHECK(chat.draft().empty() && !chat.draftIsCommand());
    chat.saveAsDraft("hello there", false);
    CHECK(chat.draft() == "hello there" && !chat.draftIsCommand());
    chat.saveAsDraft("/tp 0 64 0", true);
    CHECK(chat.draft() == "/tp 0 64 0" && chat.draftIsCommand());
    chat.saveAsDraft("   ", false);  // nothing but spaces: no draft, as the game's StringUtils.isBlank check
    CHECK(chat.draft().empty() && !chat.draftIsCommand());
    chat.saveAsDraft("/help", true);
    chat.discardDraft();  // (the line was sent)
    CHECK(chat.draft().empty() && !chat.draftIsCommand());
}
