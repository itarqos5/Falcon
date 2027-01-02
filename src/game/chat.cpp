#include "falcon/game/chat.hpp"

#include "falcon/text/font.hpp"
#include "falcon/ui/gui_graphics.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>

namespace falcon {
namespace {

// The most lines one message may be wrapped into (a runaway component is cut off here rather than filling the log).
constexpr std::size_t kMaxWrappedLines = 200;

// ChatComponent.getTimeFactor: a message is at full brightness for the first fifth of its life and then fades out, gone by
// kVisibleTicks.
double timeFactor(int ticksLived) {
    double d = static_cast<double>(ticksLived) / static_cast<double>(ChatComponent::kVisibleTicks);
    d = 1.0 - d;
    d *= 10.0;
    d = std::clamp(d, 0.0, 1.0);
    return d * d;
}

std::size_t utf8Length(std::string_view text, std::size_t at) {
    const auto first = static_cast<unsigned char>(text[at]);
    const std::size_t width = (first & 0x80) == 0x00 ? 1 : (first & 0xE0) == 0xC0 ? 2 : (first & 0xF0) == 0xE0 ? 3 : 4;
    return std::min(width, text.size() - at);
}

std::size_t characterCount(std::string_view text) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < text.size();) {
        i += utf8Length(text, i);
        ++n;
    }
    return n;
}

// The byte offset of the `count`th character of `text` (its size when it has fewer).
std::size_t byteOfCharacter(std::string_view text, std::size_t count) {
    std::size_t at = 0;
    for (std::size_t i = 0; i < count && at < text.size(); ++i) at += utf8Length(text, at);
    return at;
}

// ---- the styles the shared model has no room for ----
// text/styled_text parses a component into TextSpans: colour, bold, italic, underline and strikethrough. The chat also needs
// "§k" (obfuscated) and the click and hover events, so they are collected here per character of the text, in the order the
// parser emits it, and put back on its spans afterwards.
struct Extra {
    bool obfuscated = false;
    std::uint32_t click = 0;  // 1 + the index into Extras::clicks; 0 is no event
    std::uint32_t hover = 0;
    bool operator==(const Extra&) const = default;
};
inline constexpr Extra kNoExtra{};

struct Extras {
    std::vector<Extra> chars;  // one per character of the message
    std::vector<ChatClick> clicks;
    std::vector<StyledText> hovers;
};

constexpr const char* kKnownTags[] = {"black",     "dark_blue",  "dark_green", "dark_aqua",  "dark_red",   "dark_purple", "gold",
                                      "gray",      "dark_gray",  "blue",       "green",      "aqua",       "red",         "light_purple",
                                      "yellow",    "white",      "bold",       "b",          "italic",     "i",           "em",
                                      "underlined", "u",         "strikethrough", "st",      "obfuscated", "obf",         "reset",
                                      "r",         "!",          "gradient",   "rainbow"};

// Whether "<...>" is a MiniMessage tag (which text/styled_text strips and so is not a character) rather than text that happens
// to have a '<' in it (which is a character). Only the obfuscated flags are read here, so the few names it knows are enough.
bool isMiniTag(std::string_view inner) {
    if (!inner.empty() && inner.front() == '/') inner.remove_prefix(1);
    const std::size_t colon = inner.find(':');
    const std::string_view name = inner.substr(0, colon);
    for (const char* tag : kKnownTags) {
        if (name == tag) return true;
    }
    if (name.size() == 7 && name[0] == '#') return true;  // <#rrggbb>
    return false;
}

// The "§k" (and §-colour, which ends it) codes of a piece of plain text: one Extra per character it leaves behind.
void scanCodes(Extras& out, std::string_view text, Extra style) {
    for (std::size_t i = 0; i < text.size();) {
        // The section sign is U+00A7: C2 A7 in UTF-8.
        if (static_cast<unsigned char>(text[i]) == 0xC2 && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0xA7) {
            const char code = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i + 2])));
            const char* hex = std::strchr("0123456789abcdef", code);
            if (hex != nullptr) {
                style.obfuscated = false;  // a colour ends obfuscation
                i += 3;
                continue;
            }
            if (std::strchr("klmnor", code) != nullptr) {
                if (code == 'k') style.obfuscated = true;
                else if (code == 'r') style.obfuscated = false;
                i += 3;
                continue;
            }
        }
        if (text[i] == '<') {  // a tag is not a character of the text
            const std::size_t close = text.find('>', i + 1);
            if (close != std::string_view::npos && close - i <= 96 && isMiniTag(text.substr(i + 1, close - i - 1))) {
                i = close + 1;
                continue;
            }
        }
        out.chars.push_back(style);
        i += utf8Length(text, i);
    }
}

const nlohmann::json* fieldOf(const nlohmann::json& node, const char* key) {
    const auto it = node.find(key);
    return it == node.end() ? nullptr : &*it;
}

// The hover event of a component: show_text, whose value is the text to show (a component, or an object with "value").
StyledText hoverOf(const nlohmann::json& event) {
    const nlohmann::json* action = fieldOf(event, "action");
    // show_text (and its older form, which had no "action"); anything else (show_item, show_entity) is not drawn here.
    if (action != nullptr && (!action->is_string() || action->get_ref<const std::string&>() != "show_text")) return {};
    const nlohmann::json* contents = fieldOf(event, "contents");
    const nlohmann::json* value = fieldOf(event, "value");
    if (contents == nullptr && value == nullptr) return {};
    const nlohmann::json& payload = contents != nullptr ? *contents : *value;
    if (payload.is_object()) {  // the newer form: {"value": "the text"}
        if (const nlohmann::json* inner = fieldOf(payload, "value"); inner != nullptr) return parseChatComponent(*inner);
    }
    return parseChatComponent(payload);
}

// Walks a chat component the way text/styled_text does (text, then translate, then extra; a parent's style reaches its
// children), collecting the obfuscated flag and the events of every character.
void walkComponent(const nlohmann::json& node, Extra style, int depth, Extras& out) {
    if (depth > 16) return;
    if (node.is_string()) {
        scanCodes(out, node.get_ref<const std::string&>(), style);
        return;
    }
    if (node.is_number() || node.is_boolean()) {
        scanCodes(out, node.dump(), style);
        return;
    }
    if (node.is_array()) {
        for (const auto& child : node) walkComponent(child, style, depth + 1, out);
        return;
    }
    if (!node.is_object()) return;
    if (const nlohmann::json* flag = fieldOf(node, "obfuscated"); flag != nullptr && flag->is_boolean()) style.obfuscated = flag->get<bool>();
    // "click_event" with a field named for its action (1.21.5 on), or the older "clickEvent" with "value".
    const nlohmann::json* click = fieldOf(node, "click_event");
    if (click == nullptr) click = fieldOf(node, "clickEvent");
    if (click != nullptr && click->is_object()) {
        const nlohmann::json* action = fieldOf(*click, "action");
        const nlohmann::json* value = fieldOf(*click, "value");
        if (value == nullptr) value = fieldOf(*click, "command");
        if (value == nullptr) value = fieldOf(*click, "url");
        if (action != nullptr && action->is_string() && value != nullptr && value->is_string()) {
            const std::string& name = action->get_ref<const std::string&>();
            ChatClick event;
            if (name == "open_url") event.action = ChatClickAction::OpenUrl;
            else if (name == "run_command") event.action = ChatClickAction::RunCommand;
            else if (name == "suggest_command") event.action = ChatClickAction::SuggestCommand;
            else if (name == "copy_to_clipboard") event.action = ChatClickAction::CopyToClipboard;
            else if (name == "change_page") event.action = ChatClickAction::ChangePage;
            if (event.any()) {
                event.value = value->get_ref<const std::string&>();
                out.clicks.push_back(std::move(event));
                style.click = static_cast<std::uint32_t>(out.clicks.size());
            }
        }
    }
    const nlohmann::json* hover = fieldOf(node, "hover_event");
    if (hover == nullptr) hover = fieldOf(node, "hoverEvent");
    if (hover != nullptr && hover->is_object()) {
        StyledText shown = hoverOf(*hover);
        if (!shown.empty()) {
            out.hovers.push_back(std::move(shown));
            style.hover = static_cast<std::uint32_t>(out.hovers.size());
        }
    }
    // (text, then extra: the order text/styled_text's walk emits them in)
    if (const nlohmann::json* text = fieldOf(node, "text"); text != nullptr) walkComponent(*text, style, depth + 1, out);
    else if (const nlohmann::json* translate = fieldOf(node, "translate"); translate != nullptr && translate->is_string())
        scanCodes(out, translate->get_ref<const std::string&>(), style);
    if (const nlohmann::json* extra = fieldOf(node, "extra"); extra != nullptr && extra->is_array()) {
        for (const auto& child : *extra) walkComponent(child, style, depth + 1, out);
    }
}

void appendSpan(ChatLine& line, ChatSpan span) {
    if (span.text.text.empty()) return;
    if (!line.empty()) {  // merge with the run before when nothing at all differs
        ChatSpan& last = line.back();
        if (last.text == span.text && last.obfuscated == span.obfuscated && last.click.action == span.click.action &&
            last.click.value == span.click.value && last.hover == span.hover) {
            last.text.text += span.text.text;
            return;
        }
    }
    line.push_back(std::move(span));
}

// The parser's spans with the extras put back on: split where the obfuscated flag or an event changes.
std::vector<ChatSpan> withExtras(const StyledText& styled, const Extras& extras) {
    std::vector<ChatSpan> out;
    std::size_t index = 0;  // the character of the message being placed
    for (const TextSpan& span : styled) {
        std::string piece;
        Extra current = index < extras.chars.size() ? extras.chars[index] : kNoExtra;
        const auto flush = [&] {
            if (piece.empty()) return;
            ChatSpan made;
            made.text = span;
            made.text.text = piece;
            made.obfuscated = current.obfuscated;
            if (current.click != 0 && current.click <= extras.clicks.size()) made.click = extras.clicks[current.click - 1];
            if (current.hover != 0 && current.hover <= extras.hovers.size()) made.hover = extras.hovers[current.hover - 1];
            appendSpan(out, std::move(made));
            piece.clear();
        };
        for (std::size_t i = 0; i < span.text.size();) {
            const Extra extra = index < extras.chars.size() ? extras.chars[index] : kNoExtra;
            if (!(extra == current)) {
                flush();
                current = extra;
            }
            const std::size_t width = utf8Length(span.text, i);
            piece.append(span.text, i, width);
            i += width;
            ++index;
        }
        flush();
    }
    return out;
}

// Puts the wrapped text back on the spans it came from: the wrapper splits and joins plain TextSpans (it has never heard of
// the extras), so every character is walked in order and given the style and extras of the run it belongs to.
std::vector<ChatLine> applyWrap(const std::vector<StyledText>& wrapped, const std::vector<ChatSpan>& flagged) {
    std::vector<std::size_t> counts(flagged.size());
    for (std::size_t i = 0; i < flagged.size(); ++i) counts[i] = characterCount(flagged[i].text.text);
    std::size_t at = 0, used = 0;  // the run being consumed and how many of its characters are done
    std::vector<ChatLine> out;
    out.reserve(wrapped.size());
    for (const StyledText& line : wrapped) {
        ChatLine placed;
        for (const TextSpan& piece : line) {
            std::string_view rest = piece.text;
            while (!rest.empty()) {
                while (at < counts.size() && used >= counts[at]) {
                    ++at;
                    used = 0;
                }
                if (at >= flagged.size()) {  // more text than styles cannot happen; anything left is drawn plain
                    ChatSpan plain;
                    plain.text = TextSpan{std::string(rest), piece.rgb, piece.hasColor, piece.bold, piece.italic, piece.underlined,
                                          piece.strikethrough};
                    appendSpan(placed, std::move(plain));
                    break;
                }
                const std::size_t take = std::min(counts[at] - used, characterCount(rest));
                const std::size_t bytes = byteOfCharacter(rest, take);
                ChatSpan span = flagged[at];
                span.text.text = std::string(rest.substr(0, bytes));
                appendSpan(placed, std::move(span));
                rest.remove_prefix(bytes);
                used += take;
            }
        }
        out.push_back(std::move(placed));
    }
    return out;
}

// The glyphs "§k" text is drawn with: the game swaps every obfuscated character for a random one of its font, about once a
// second, so the set is seeded from the clock (a capture of one frame is stable, the next second looks different).
std::string obfuscatedGlyphs() {
    static constexpr char kPool[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!?#%&*+-=@";
    constexpr std::size_t kCount = sizeof(kPool) - 1;
    const auto seconds = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                                         std::chrono::steady_clock::now().time_since_epoch())
                                                         .count());
    std::uint64_t state = seconds * 6364136223846793005ull + 1442695040888963407ull;
    std::string out;
    out.reserve(256);
    for (int i = 0; i < 256; ++i) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        out.push_back(kPool[(state >> 33) % kCount]);
    }
    return out;
}

// The text of a span as it is drawn: obfuscated runs have every glyph swapped for one of the random ones.
std::string drawnText(const ChatSpan& span, const std::string& glyphs, std::uint32_t seed) {
    if (!span.obfuscated) return span.text.text;
    std::string out;
    out.reserve(span.text.text.size());
    std::uint32_t index = seed;
    for (std::size_t i = 0; i < span.text.text.size();) {
        const std::size_t width = utf8Length(span.text.text, i);
        out.push_back(glyphs[static_cast<std::size_t>(index * 31u + i) % glyphs.size()]);
        i += width;
        ++index;
    }
    return out;
}

}  // namespace

// ---- adding to the log ------------------------------------------------------------------------------------------------

void ChatComponent::addMessage(const std::string& text, const Font& font, const GameOptions& options) {
    addMessage(text, TextMeasure([&font](std::string_view t, bool bold) { return font.width(t, bold); }), options);
}

void ChatComponent::addMessage(const std::string& text, const TextMeasure& measure, const GameOptions& options) {
    Extras extras;
    scanCodes(extras, text, kNoExtra);
    const StyledText styled = parseLegacyFormatting(text);
    addParsed(styled, withExtras(styled, extras), measure, options);
}

void ChatComponent::addMessage(const StyledText& styled, const Font& font, const GameOptions& options) {
    addMessage(styled, TextMeasure([&font](std::string_view t, bool bold) { return font.width(t, bold); }), options);
}

void ChatComponent::addMessage(const StyledText& styled, const TextMeasure& measure, const GameOptions& options) {
    std::vector<ChatSpan> flagged;
    flagged.reserve(styled.size());
    for (const TextSpan& span : styled) {
        if (!span.text.empty()) flagged.push_back(ChatSpan{span, false, {}, {}});
    }
    addParsed(styled, std::move(flagged), measure, options);
}

void ChatComponent::addMessageJson(std::string_view json, const Font& font, const GameOptions& options) {
    addMessageJson(json, TextMeasure([&font](std::string_view t, bool bold) { return font.width(t, bold); }), options);
}

void ChatComponent::addMessageJson(std::string_view json, const TextMeasure& measure, const GameOptions& options) {
    const nlohmann::json parsed = nlohmann::json::parse(json.begin(), json.end(), nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded()) return;
    Extras extras;
    walkComponent(parsed, kNoExtra, 0, extras);
    const StyledText styled = parseChatComponent(parsed);
    addParsed(styled, withExtras(styled, extras), measure, options);
}

bool ChatComponent::addParsed(const StyledText& styled, std::vector<ChatSpan> flagged, const TextMeasure& measure,
                              const GameOptions& options) {
    if (flagged.empty()) return false;
    std::vector<ChatLine> wrapped = applyWrap(wrapStyledText(measure, styled, wrapWidth(options), kMaxWrappedLines), flagged);

    // Message order and de-duplication: the same text again inside a minute is the message that is already there with a
    // counter, and it starts its fade over (the newest line is what the player is looking at).
    std::string key = plainText(styled);
    const int count = countRepeat(key);
    if (!messages_.empty() && messages_.back().key == key && clock_ - messages_.back().addedClock <= kRepeatTicks) {
        Message& last = messages_.back();
        last.repeats = count;
        last.addedClock = clock_;
        return false;
    }

    Message message;
    message.addedClock = clock_;
    message.repeats = count;
    message.key = std::move(key);
    message.styled = styled;
    message.flagged = flagged;
    message.lines.reserve(wrapped.size());
    for (ChatLine& line : wrapped) message.lines.push_back(Line{std::move(line), clock_});
    const auto added = static_cast<int>(message.lines.size());
    messages_.push_back(std::move(message));
    while (messages_.size() > kMaxMessages) messages_.pop_front();
    // A player who has scrolled up keeps looking at the same lines: the new ones are above the newest, and the count of
    // lines scrolled up grows by as many as arrived.
    if (scrollPos_ > 0) {
        scrollPos_ += added;
        const int page = linesPerPage(options, true);
        scrollPos_ = std::clamp(scrollPos_, 0, std::max(0, static_cast<int>(lineCount()) - page));
    }
    return true;
}

void ChatComponent::addSignedMessage(const StyledText& styled, const net::MessageSignature& signature, const TextMeasure& measure,
                                     const GameOptions& options) {
    std::vector<ChatSpan> flagged;
    flagged.reserve(styled.size());
    for (const TextSpan& span : styled) {
        if (!span.text.empty()) flagged.push_back(ChatSpan{span, false, {}, {}});
    }
    // (a repeat of the newest message is counted on it, and keeps the signature it has)
    if (addParsed(styled, std::move(flagged), measure, options)) messages_.back().signature = signature;
}

// The lines a text takes in the log at this width (what addParsed does before it adds them).
std::vector<ChatComponent::Line> ChatComponent::wrapLines(const StyledText& styled, const TextMeasure& measure, const GameOptions& options) const {
    std::vector<ChatSpan> flagged;
    flagged.reserve(styled.size());
    for (const TextSpan& span : styled) {
        if (!span.text.empty()) flagged.push_back(ChatSpan{span, false, {}, {}});
    }
    std::vector<ChatLine> wrapped = applyWrap(wrapStyledText(measure, styled, wrapWidth(options), kMaxWrappedLines), flagged);
    std::vector<Line> lines;
    lines.reserve(wrapped.size());
    for (ChatLine& line : wrapped) lines.push_back(Line{std::move(line), 0});
    return lines;
}

// ChatComponent.deleteMessageOrDelay: the first message with that signature (oldest first) is replaced by the marker at once when it
// has been shown for three seconds (60 ticks), else when it has been.
void ChatComponent::deleteMessage(const net::MessageSignature& signature, const std::string& markerText, const TextMeasure& measure,
                                  const GameOptions& options) {
    for (Message& message : messages_) {
        if (!message.signature || *message.signature != signature) continue;
        StyledText marker;
        TextSpan text;
        text.text = markerText;
        text.rgb = 0xAAAAAA;  // ChatFormatting.GRAY
        text.hasColor = true;
        text.italic = true;  // ChatFormatting.ITALIC
        marker.push_back(std::move(text));
        std::vector<Line> lines = wrapLines(marker, measure, options);
        std::vector<ChatSpan> flagged;
        for (const TextSpan& span : marker) flagged.push_back(ChatSpan{span, false, {}, {}});
        const int due = message.addedClock + 60;
        if (clock_ >= due) {
            replaceWithMarker(message, lines, markerText, marker, flagged);
        } else {
            pendingDeletions_.push_back(PendingDeletion{signature, due, std::move(lines), markerText, marker, flagged});
        }
        return;
    }
}

// ChatComponent.createDeletedMarker: the message keeps its place and its time, and says it was deleted; it is no longer a signed one.
void ChatComponent::replaceWithMarker(Message& message, const std::vector<Line>& lines, const std::string& key, const StyledText& styled,
                                      const std::vector<ChatSpan>& flagged) {
    message.signature.reset();
    message.repeats = 1;
    message.key = key;
    message.styled = styled;
    message.flagged = flagged;
    message.lines.clear();
    for (const Line& line : lines) message.lines.push_back(Line{line.spans, message.addedClock});
}

// ChatComponent.refreshTrimmedMessages: the log is wrapped again at the width the chat has now, from the text each message was
// added with. The messages keep their times; a scrolled-up player keeps the scroll, clamped to the lines there now are.
void ChatComponent::rewrapForWidth(const TextMeasure& measure, const GameOptions& options) const {
    const int wrap = wrapWidth(options);
    if (wrap == wrappedWidth_) return;
    wrappedWidth_ = wrap;
    for (Message& message : messages_) {
        if (message.styled.empty()) continue;
        std::vector<ChatLine> wrapped = applyWrap(wrapStyledText(measure, message.styled, wrap, kMaxWrappedLines), message.flagged);
        // Each line keeps the time it was added (a repeat moves the message's time, not its lines').
        const int clock = message.lines.empty() ? message.addedClock : message.lines.front().addedClock;
        std::vector<Line> lines;
        lines.reserve(wrapped.size());
        for (ChatLine& line : wrapped) lines.push_back(Line{std::move(line), clock});
        message.lines = std::move(lines);
    }
    const int page = linesPerPage(options, true);
    scrollPos_ = std::clamp(scrollPos_, 0, std::max(0, static_cast<int>(lineCount()) - page));
}

void ChatComponent::applyDueDeletions() {
    for (auto it = pendingDeletions_.begin(); it != pendingDeletions_.end();) {
        if (clock_ < it->due) {
            ++it;
            continue;
        }
        for (Message& message : messages_) {
            if (message.signature && *message.signature == it->signature) {
                replaceWithMarker(message, it->lines, it->key, it->styled, it->flagged);
                break;
            }
        }
        it = pendingDeletions_.erase(it);
    }
}

// ChatComponent's repeat counter: an identical text inside a minute is that same message again, so the log says how many
// times it arrived rather than adding another line for it.
int ChatComponent::countRepeat(const std::string& key) {
    int count = 1;
    for (Recent& seen : recent_) {
        if (seen.key == key && clock_ - seen.clock <= kRepeatTicks) {
            count = ++seen.count;
            seen.clock = clock_;
            break;
        }
    }
    if (count == 1) recent_.push_back(Recent{key, clock_, 1});
    while (!recent_.empty() && clock_ - recent_.front().clock > kRepeatTicks) recent_.pop_front();
    while (recent_.size() > kMaxMessages) recent_.pop_front();
    return count;
}

void ChatComponent::tick() {
    ++clock_;
    applyDueDeletions();
    bool dropped = false;
    // A message older than MINIMUM_DISPLAY_TIME has faded to nothing, and the game drops it, so the scrollback reaches back
    // 20 seconds and no further.
    while (!messages_.empty() && clock_ - messages_.front().addedClock > kVisibleTicks) {
        messages_.pop_front();
        dropped = true;
    }
    // (the lines that were scrolled up are still the ones on screen: dropping the oldest only shortens the reach back)
    if (dropped) scrollPos_ = std::min(scrollPos_, static_cast<int>(lineCount()) - 1);
    scrollPos_ = std::max(0, scrollPos_);
}

void ChatComponent::clear() {
    messages_.clear();
    pendingDeletions_.clear();
    recent_.clear();
    scrollPos_ = 0;
}

// ---- the line that was typed and not sent ------------------------------------------------------------------------------

// ChatComponent.saveAsDraft: what is in the chat box when its screen closes without sending it. Blank text is no draft at all,
// which is what discarding it leaves behind.
void ChatComponent::saveAsDraft(const std::string& text, bool command) {
    bool blank = true;
    for (const char c : text) {
        if (c != ' ' && c != '\t') {
            blank = false;
            break;
        }
    }
    if (blank) {
        discardDraft();
        return;
    }
    draftText_ = text;
    draftCommand_ = command;
}

void ChatComponent::discardDraft() {
    draftText_.clear();
    draftCommand_ = false;
}

// ---- reading it back ---------------------------------------------------------------------------------------------------

std::size_t ChatComponent::lineCount() const {
    std::size_t total = 0;
    for (const Message& message : messages_) total += message.lines.size();
    return total;
}

std::vector<ChatLine> ChatComponent::lines() const {
    std::vector<ChatLine> out;
    for (const Message& message : messages_) {
        for (const Line& line : message.lines) out.push_back(line.spans);
    }
    return out;
}

int ChatComponent::repeatCount(std::size_t fromNewest) const {
    if (fromNewest >= messages_.size()) return 0;
    return messages_[messages_.size() - 1 - fromNewest].repeats;
}

// ---- scrolling ----------------------------------------------------------------------------------------------------------

void ChatComponent::scroll(int lines, const GameOptions& options) {
    const int page = linesPerPage(options, true);
    const int maxScroll = std::max(0, static_cast<int>(lineCount()) - page);
    scrollPos_ = std::clamp(scrollPos_ + lines, 0, maxScroll);
}

// ---- drawing and hit testing --------------------------------------------------------------------------------------------

std::vector<ChatComponent::Visible> ChatComponent::visibleLines(const GameOptions& options, bool focused) const {
    const int page = linesPerPage(options, focused);
    std::vector<Visible> out;
    int skip = scrollPos_;  // the newest lines the player has scrolled past
    for (auto message = messages_.rbegin(); message != messages_.rend() && static_cast<int>(out.size()) < page; ++message) {
        for (auto line = message->lines.rbegin(); line != message->lines.rend(); ++line) {
            if (skip > 0) {
                --skip;
                continue;
            }
            out.push_back(Visible{&*message, &*line});
            if (static_cast<int>(out.size()) >= page) break;
        }
    }
    return out;
}

namespace {

int spanWidth(const TextMeasure& measure, const ChatSpan& span) { return measure(span.text.text, span.text.bold); }

int lineWidth(const TextMeasure& measure, const ChatLine& line) {
    int width = 0;
    for (const ChatSpan& span : line) width += spanWidth(measure, span);
    return width;
}

// The piece of text at this point of the log: the drawing and the hit tests place the pieces the same way, so a click lands
// on the piece the player sees.
ChatSpan atPoint(const TextMeasure& measure, const ChatLine& line, int left, int top, float mouseX, float mouseY) {
    if (mouseY < static_cast<float>(top) || mouseY >= static_cast<float>(top + ChatComponent::kLineHeight)) return {};
    int x = left;
    for (const ChatSpan& span : line) {
        const int width = spanWidth(measure, span);
        if (mouseX >= x && mouseX < x + width) return span;
        x += width;
    }
    return {};
}

}  // namespace

ChatClick ChatComponent::clickAt(int mouseX, int mouseY, int guiHeight, const GameOptions& options, const TextMeasure& measure) const {
    // Only the chat screen (the focused log) has a mouse over it. The mouse is in GUI units; the lines are in the chat's scaled units.
    const double scale = scaleOf(options);
    if (!(scale > 0.0)) return {};
    const float x = static_cast<float>(mouseX / scale), y = static_cast<float>(mouseY / scale);
    const std::vector<Visible> shown = visibleLines(options, true);
    const int bottom = chatBottom(options, guiHeight);
    const int lh = lineHeightOf(options), inset = textInset(options);
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const ChatSpan span = atPoint(measure, shown[i].line->spans, kIndent, lineTop(static_cast<int>(i), bottom, lh) + lh - inset, x, y);
        if (span.click.any()) return span.click;
    }
    return {};
}

StyledText ChatComponent::hoverAt(int mouseX, int mouseY, int guiHeight, const GameOptions& options, const TextMeasure& measure) const {
    const double scale = scaleOf(options);
    if (!(scale > 0.0)) return {};
    const float x = static_cast<float>(mouseX / scale), y = static_cast<float>(mouseY / scale);
    const std::vector<Visible> shown = visibleLines(options, true);
    const int bottom = chatBottom(options, guiHeight);
    const int lh = lineHeightOf(options), inset = textInset(options);
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const ChatSpan span = atPoint(measure, shown[i].line->spans, kIndent, lineTop(static_cast<int>(i), bottom, lh) + lh - inset, x, y);
        if (!span.hover.empty()) return span.hover;
    }
    return {};
}

void ChatComponent::render(GuiGraphics& g, int guiWidth, int guiHeight, const GameOptions& options, bool focused) const {
    (void)guiWidth;
    const double scale = scaleOf(options);
    if (!(scale > 0.0)) return;  // a scale of 0 shrinks the chat to nothing
    const Font& measureFont = g.font();
    rewrapForWidth(TextMeasure([&measureFont](std::string_view t, bool bold) { return measureFont.width(t, bold); }), options);
    const std::vector<Visible> shown = visibleLines(options, focused);
    if (shown.empty()) return;
    // The whole log is drawn in the chat's scaled units (ChatComponent.extractRenderState pushes the scale on the pose).
    g.pushPose();
    g.pose().scale(static_cast<float>(scale));
    const int bottom = chatBottom(options, guiHeight);
    const int wrap = wrapWidth(options);
    const int lh = lineHeightOf(options), inset = textInset(options);
    const Font& font = g.font();
    const TextMeasure measure = [&font](std::string_view text, bool bold) { return font.width(text, bold); };
    const double textOpacity = options.chatOpacity * 0.9 + 0.1;
    const double bgOpacity = options.textBackgroundOpacity;
    const auto alphaBits = [](double a) { return static_cast<std::uint32_t>(std::lround(std::clamp(a, 0.0, 1.0) * 255.0)) << 24; };
    const std::string glyphs = obfuscatedGlyphs();

    for (std::size_t i = 0; i < shown.size(); ++i) {
        const Line& line = *shown[i].line;
        // The fade: every line of a message is drawn with the age of that message, so an older message is dimmer than the one
        // under it (the gradient the log fades out with).
        const double fade = focused ? 1.0 : timeFactor(clock_ - line.addedClock);
        if (fade <= 0.01) continue;
        const int top = lineTop(static_cast<int>(i), bottom, lh);
        const int textY = top + lh - inset;  // the text sits in the lower part of its line (ChatComponent: bottom - bgHeight)
        // The bar behind a line runs the whole width of the chat, however short the text: from 4 left of the text's start to 8 past the
        // wrap width (ChatComponent.extractRenderState's lambda: fill(-4, top, wrapWidth + 8, bottom, black(alpha * textBackgroundOpacity))).
        g.fill(-kIndent, top, wrap + 2 * kIndent, top + lh, alphaBits(fade * bgOpacity));

        float x = static_cast<float>(kIndent);
        std::uint32_t seed = 0;
        for (const ChatSpan& span : line.spans) {
            const std::uint32_t rgb = options.chatColors && span.text.hasColor ? span.text.rgb : 0xFFFFFFu;
            const std::uint32_t argb = alphaBits(fade * textOpacity) | rgb;
            const std::string drawn = drawnText(span, glyphs, seed++);
            const float pen = span.text.italic ? 1.8f : 0.0f;  // the shear leans the bottom left: put the piece back
            if (span.text.italic) {
                // The GUI text renderer draws upright glyphs only, so an italic piece is sheared to lean like the game's.
                g.pushPose();
                g.pose().translate(x + pen, static_cast<float>(textY));
                g.pose().c = -0.22f;
                g.text(drawn, 0.0f, 0.0f, argb, true, span.text.underlined, span.text.bold);
                g.popPose();
            } else {
                g.text(drawn, x, static_cast<float>(textY), argb, true, span.text.underlined, span.text.bold);
            }
            const int width = font.width(drawn, span.text.bold);
            if (span.text.strikethrough) {  // a line through the middle of the piece, as the game draws it
                g.fill(static_cast<int>(x + pen), textY + 4, static_cast<int>(x + pen) + width, textY + 5, argb);
            }
            x += static_cast<float>(width);
        }
        // A repeated message says how many times it arrived, in grey after its last line ("2x").
        if (shown[i].message->repeats > 1 && &line == &shown[i].message->lines.back()) {
            const std::string count = " (" + std::to_string(shown[i].message->repeats) + "x)";
            g.text(count, x, static_cast<float>(textY), alphaBits(fade * textOpacity) | 0xAAAAAAu, true);
        }
    }

    // The scrollbar, when the chat is open and there is more above the page.
    const int page = linesPerPage(options, focused);
    if (focused && static_cast<int>(lineCount()) > page) {
        const int total = static_cast<int>(lineCount());
        const int totalPx = total * lh;
        const int pagePx = page * lh;
        const int top = bottom - pagePx;
        const int barHeight = std::max(4, pagePx * pagePx / totalPx);
        const int range = pagePx - barHeight;
        const int maxScroll = std::max(1, total - page);
        const int barTop = top + range - range * scrollPos_ / maxScroll;
        g.fill(wrap + kIndent, barTop, wrap + kIndent + 2, barTop + barHeight, 0x80CCCCCCu);
    }

    // Scrolled up: how many lines are newer than the ones on screen ("+N pending line(s)", the game's chat.queue), just
    // under the page, where the newest line would be.
    if (focused && scrollPos_ > 0) {
        const std::string pending = "[+" + std::to_string(scrollPos_) + " pending line(s)]";
        g.text(pending, static_cast<float>(kIndent), static_cast<float>(bottom + 1), 0xFFAAAAAAu, true);
    }
    g.popPose();
}

// ---- the sent-message history -------------------------------------------------------------------------------------------

void ChatComponent::remember(const std::string& sent) {
    if (sent.empty()) return;
    if (!sentHistory_.empty() && sentHistory_.back() == sent) return;
    sentHistory_.push_back(sent);
    if (sentHistory_.size() > kMaxSentHistory) sentHistory_.erase(sentHistory_.begin());
    if (historyFile_.empty() || sent[0] != '/' || sent.find('\n') != std::string::npos) return;
    commands_.push_back(sent);
    if (commands_.size() > kMaxSavedCommands) commands_.erase(commands_.begin());
    std::ofstream out(historyFile_, std::ios::binary | std::ios::trunc);
    for (const std::string& command : commands_) out << command << '\n';
}

void ChatComponent::useHistoryFile(const std::filesystem::path& file) {
    historyFile_ = file;
    commands_.clear();
    std::ifstream in(file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] != '/') continue;
        commands_.push_back(line);
        if (commands_.size() > kMaxSavedCommands) commands_.erase(commands_.begin());
    }
    sentHistory_.insert(sentHistory_.begin(), commands_.begin(), commands_.end());
}

}  // namespace falcon
