#pragma once

#include "falcon/game/game_options.hpp"
#include "falcon/net/last_seen.hpp"
#include "falcon/text/styled_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

class GuiGraphics;
class Font;

// ClickEvent.Action: what a click on a piece of chat text does. A server's /tellraw puts these in the text, together with a
// HoverEvent (show_text) that explains them.
enum class ChatClickAction {
    None,
    OpenUrl,          // open_url: the browser
    RunCommand,       // run_command: the command is typed into the chat and sent
    SuggestCommand,   // suggest_command: the command is put in the chat box and not sent
    CopyToClipboard,  // copy_to_clipboard
    ChangePage,       // change_page: a book's page, which the chat has nothing to do with
};

struct ChatClick {
    ChatClickAction action = ChatClickAction::None;
    std::string value;
    [[nodiscard]] bool any() const { return action != ChatClickAction::None; }
};

// One run of chat text: a TextSpan (the game's colour and decorations) and what only chat text carries. text/styled_text has
// no place for these three, and it is the model everything else draws from, so the chat keeps them beside the span.
struct ChatSpan {
    TextSpan text;
    bool obfuscated = false;  // "§k": the glyphs are swapped for random ones, about once a second
    ChatClick click;
    StyledText hover;         // show_text: the tooltip a hover shows
};
using ChatLine = std::vector<ChatSpan>;

// The chat: the scrolling log of messages at the bottom-left of the screen, and the sent-message history. It follows the
// game's ChatComponent: 100 messages, each word-wrapped to a width that the Chat Width option sets and gone after 200 ticks
// (20 s), of which the newest 20 lines (focused) or 10 (faded) show, and when the chat is open it is at full brightness and
// can be scrolled back through.
class ChatComponent {
public:
    // Chat dimensions follow the game's own formulas (ChatComponent.getWidth / getHeight), from the chat options.
    [[nodiscard]] static int width(const GameOptions& o) { return static_cast<int>(o.chatWidth * 280.0 + 40.0); }
    [[nodiscard]] static int heightFocused(const GameOptions& o) { return static_cast<int>(o.chatHeightFocused * 160.0 + 20.0); }
    [[nodiscard]] static int heightUnfocused(const GameOptions& o) { return static_cast<int>(o.chatHeightUnfocused * 160.0 + 20.0); }
    // ChatComponent.getLineHeight: the pitch of a line, 9 pixels stretched by the Line Spacing option (int(9 * (spacing + 1))).
    [[nodiscard]] static int lineHeightOf(const GameOptions& o) { return static_cast<int>(9.0 * (o.chatLineSpacing + 1.0)); }
    // The text sits this far above the bottom of its line: extractRenderState's bgHeight, Math.round(8 * (spacing + 1) - 4 * spacing).
    [[nodiscard]] static int textInset(const GameOptions& o) {
        return static_cast<int>(std::lround(8.0 * (o.chatLineSpacing + 1.0) - 4.0 * o.chatLineSpacing));
    }
    // ChatComponent.getScale: the pose scale of the whole chat (the Chat Scale option; 0 shrinks it to nothing).
    [[nodiscard]] static double scaleOf(const GameOptions& o) { return o.chatScale; }
    // The word-wrap width in the chat's own, scaled units: ChatComponent.extractRenderState's Mth.ceil(getWidth() / scale).
    [[nodiscard]] static int wrapWidth(const GameOptions& o) {
        const float scale = static_cast<float>(scaleOf(o));
        return scale > 0.0f ? static_cast<int>(std::ceil(static_cast<float>(width(o)) / scale)) : width(o);
    }
    // The y of the lowest line, in the scaled units: Mth.floor((guiHeight - 40) / scale).
    [[nodiscard]] static int chatBottom(const GameOptions& o, int guiHeight) {
        const float scale = static_cast<float>(scaleOf(o));
        return scale > 0.0f ? static_cast<int>(std::floor(static_cast<float>(guiHeight - kBottomMargin) / scale)) : guiHeight - kBottomMargin;
    }

    static constexpr int kLineHeight = 9;
    static constexpr int kBottomMargin = 40;     // the chat's lowest line sits this far above the bottom
    static constexpr int kIndent = 4;            // where a line's text starts, a little in from its background
    static constexpr std::size_t kMaxMessages = 100;  // ChatComponent.MAX_MESSAGES
    static constexpr int kVisibleTicks = 200;    // ChatComponent.MINIMUM_DISPLAY_TIME: a message is gone after 20 s
    static constexpr int kRepeatTicks = 1200;    // 60 s: a message that repeats inside this shows a counter ("2x")
    static constexpr std::size_t kMaxSentHistory = 100;
    static constexpr std::size_t kMaxMessageLength = 256;

    // Adds a message to the log (word-wrapped). The text may use section-sign colour codes, "§k" included.
    void addMessage(const std::string& text, const Font& font, const GameOptions& options);
    // The same with any measure of text width (a fixed-width one in the tests, which have no game font).
    void addMessage(const std::string& text, const TextMeasure& measure, const GameOptions& options);
    // Adds an already-parsed StyledText (preserving 24-bit RGB colours and literal text without re-parsing formatting codes).
    void addMessage(const StyledText& styled, const Font& font, const GameOptions& options);
    void addMessage(const StyledText& styled, const TextMeasure& measure, const GameOptions& options);
    // A chat component as JSON ("{\"text\":\"hi\",\"clickEvent\":{...}}"), or a plain JSON string. The click and hover events and
    // the obfuscated flag of its runs are kept, which is what makes the log clickable.
    void addMessageJson(std::string_view json, const Font& font, const GameOptions& options);
    void addMessageJson(std::string_view json, const TextMeasure& measure, const GameOptions& options);
    // A player's signed message, kept with the signature it was sent with, so that a delete_chat can find it (GuiMessage.signature).
    void addSignedMessage(const StyledText& styled, const net::MessageSignature& signature, const TextMeasure& measure, const GameOptions& options);
    // ChatComponent.deleteMessage: the message with that signature says it was deleted by the server, in `markerText` (gray and italic).
    // It is replaced at once when it has been shown for three seconds, else when it has (ChatComponent.deleteMessageOrDelay).
    void deleteMessage(const net::MessageSignature& signature, const std::string& markerText, const TextMeasure& measure, const GameOptions& options);

    // One game tick: ages the messages for the fade, and drops the ones that are gone.
    void tick();

    // Draws the log. `focused` (the chat screen is open) shows every line at full brightness with a scrollbar.
    void render(GuiGraphics& g, int guiWidth, int guiHeight, const GameOptions& options, bool focused) const;

    // Scrolling while the chat is open.
    void scroll(int lines, const GameOptions& options);
    void resetScroll() { scrollPos_ = 0; }
    // ChatComponent.getLinesPerPage with the chat open (the focused height over the line pitch): what Page Up and Page Down move by.
    [[nodiscard]] int pageLines(const GameOptions& o) const { return linesPerPage(o, true); }
    [[nodiscard]] int scrollPos() const { return scrollPos_; }
    // The lines newer than the page on screen (the "+N pending line(s)" counter), 0 when the newest line is shown.
    [[nodiscard]] int hiddenLines() const { return scrollPos_; }

    // What a click at this point (GUI units) of the log does, and the tooltip a hover there shows. `measure` measures the lines,
    // which is how the two work out where each piece of text is.
    [[nodiscard]] ChatClick clickAt(int mouseX, int mouseY, int guiHeight, const GameOptions& options, const TextMeasure& measure) const;
    [[nodiscard]] StyledText hoverAt(int mouseX, int mouseY, int guiHeight, const GameOptions& options, const TextMeasure& measure) const;

    // The sent-message history (Up/Down in the chat screen), newest last.
    void remember(const std::string& sent);
    [[nodiscard]] const std::vector<std::string>& history() const { return sentHistory_; }
    // CommandHistory: the commands of earlier sessions, kept in command_history.txt (the newest fifty).
    void useHistoryFile(const std::filesystem::path& file);
    static constexpr std::size_t kMaxSavedCommands = 50;

    void clear();

    // The line that was typed and not sent, kept when the chat screen closes (ChatScreen.saveAsDraft) so that the next opening of
    // it has it back. `command` says it was typed with the Command key: the Command key restores only such a draft, the Chat key
    // restores any (ChatComponent$ChatMethod.isDraftRestorable). Blank text and a sent message leave no draft.
    void saveAsDraft(const std::string& text, bool command);
    void discardDraft();
    [[nodiscard]] const std::string& draft() const { return draftText_; }
    [[nodiscard]] bool draftIsCommand() const { return draftCommand_; }

    // ---- what the tests read back ----
    [[nodiscard]] std::size_t messageCount() const { return messages_.size(); }
    [[nodiscard]] std::size_t lineCount() const;                    // every wrapped line of every message kept
    [[nodiscard]] std::vector<ChatLine> lines() const;              // every wrapped line, oldest first
    [[nodiscard]] int repeatCount(std::size_t fromNewest = 0) const;  // how often that message was repeated (1: not at all)

private:
    [[nodiscard]] int linesPerPage(const GameOptions& o, bool focused) const {
        return std::max(1, (focused ? heightFocused(o) : heightUnfocused(o)) / lineHeightOf(o));
    }

    struct Line {
        ChatLine spans;  // one wrapped line, its colour runs kept
        int addedClock = 0;
    };
    struct Message {
        std::vector<Line> lines;
        int addedClock = 0;
        int repeats = 1;   // how many times the same text arrived inside kRepeatTicks
        std::string key;   // the plain text, which is what a repeat is judged by
        std::optional<net::MessageSignature> signature;  // a player's signed message (what a delete_chat names); empty for the rest
        StyledText styled;              // the text as it was added, what a re-wrap at another width starts from
        std::vector<ChatSpan> flagged;  // its spans with the chat's extras (click, hover, obfuscation)
    };
    // A delete_chat that waits: the message is replaced by `lines` (the deleted marker) once the clock reaches `due`.
    struct PendingDeletion {
        net::MessageSignature signature;
        int due = 0;
        std::vector<Line> lines;
        std::string key;
        StyledText styled;             // the marker's text and spans, kept for a re-wrap
        std::vector<ChatSpan> flagged;
    };
    void replaceWithMarker(Message& message, const std::vector<Line>& lines, const std::string& key, const StyledText& styled,
                           const std::vector<ChatSpan>& flagged);
    // ChatComponent.refreshTrimmedMessages: when the chat's width or scale has changed, every message is wrapped again from its text
    // (the log is drawn with the width it was wrapped to, so a new Chat Width takes effect on the messages already there).
    void rewrapForWidth(const TextMeasure& measure, const GameOptions& options) const;
    void applyDueDeletions();
    [[nodiscard]] std::vector<Line> wrapLines(const StyledText& styled, const TextMeasure& measure, const GameOptions& options) const;

    struct Visible {
        const Message* message;
        const Line* line;
    };
    // The lines on screen, newest first (`scrollPos_` lines up from the newest is the first one).
    [[nodiscard]] std::vector<Visible> visibleLines(const GameOptions& options, bool focused) const;
    // Where a line sits: the top of its box, `fromBottom` 0 being the newest line of the page (ChatComponent: bottom - index * lineHeight).
    [[nodiscard]] static int lineTop(int fromBottom, int bottom, int lineHeight) { return bottom - lineHeight * (fromBottom + 1); }

    // Adds the message (or counts it as a repeat of the newest one: false then). True when a new message was put in the log.
    bool addParsed(const StyledText& styled, std::vector<ChatSpan> flagged, const TextMeasure& measure, const GameOptions& options);
    // How many times this text has arrived inside kRepeatTicks, counting the one being added now.
    [[nodiscard]] int countRepeat(const std::string& key);

    struct Recent {
        std::string key;
        int clock = 0;
        int count = 1;
    };
    // mutable: render() (const) re-wraps the log when the width changes, and clamps the scroll to the new line count.
    mutable std::deque<Message> messages_;  // oldest first, the newest at the back
    mutable int wrappedWidth_ = -1;         // the word-wrap width the lines are wrapped to (-1: not yet wrapped at any)
    std::vector<PendingDeletion> pendingDeletions_;  // delete_chat requests that wait for the three seconds
    std::deque<Recent> recent_;          // the texts of the last minute, for the repeat counter
    std::vector<std::string> sentHistory_;
    std::filesystem::path historyFile_;   // empty: the history is not kept
    std::vector<std::string> commands_;   // what is in it
    std::string draftText_;              // what was typed and not sent (empty: no draft)
    bool draftCommand_ = false;
    int clock_ = 0;
    mutable int scrollPos_ = 0;          // lines scrolled up from the newest
};

}  // namespace falcon
