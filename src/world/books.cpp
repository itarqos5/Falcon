#include "falcon/world/books.hpp"

#include "falcon/text/styled_text.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>

// Books: the written_book_content component, the pages a writable book is signed with, and the lectern's page and redstone rules.
// Everything is data and text, so a test can try it without a world or a window.

namespace falcon {

namespace {

using nlohmann::json;

// The text of one page as the component JSON the game writes it in: an array of runs, so a page with a coloured word keeps the colour.
json pageValue(const StyledText& page) {
    json array = json::array();
    for (const TextSpan& span : page) {
        json run = json::object();
        run["text"] = span.text;
        if (span.hasColor) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "#%06x", static_cast<unsigned>(span.rgb & 0xFFFFFFu));
            run["color"] = buffer;
        }
        if (span.bold) run["bold"] = true;
        if (span.italic) run["italic"] = true;
        if (span.underlined) run["underlined"] = true;
        if (span.strikethrough) run["strikethrough"] = true;
        array.push_back(std::move(run));
    }
    return array;
}

// One page out of the components a server (or a save) wrote: a component of any shape parseChatComponentJson knows, cut to the game's
// page length. A page that is not text at all reads as nothing rather than as an error.
StyledText pageFromJson(const json& value) {
    StyledText page = parseChatComponent(value);
    std::size_t length = 0;
    for (const TextSpan& span : page) length += span.text.size();
    if (length > kMaxBookPageChars) {
        // (the game's WrittenBookContent cuts a page to 1024 characters)
        std::size_t left = kMaxBookPageChars;
        StyledText cut;
        for (const TextSpan& span : page) {
            if (left == 0) break;
            TextSpan part = span;
            if (part.text.size() > left) part.text.resize(left);
            left -= part.text.size();
            cut.push_back(std::move(part));
        }
        return cut;
    }
    return page;
}

// A title out of {"raw": "..."} (the game's Filterable<Component>) or a plain string.
std::string titleFromJson(const json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_object()) {
        if (value.contains("raw") && value["raw"].is_string()) return value["raw"].get<std::string>();
        return plainText(parseChatComponent(value));
    }
    return {};
}

}  // namespace

const char* bookGenerationKey(BookGeneration generation) {
    switch (generation) {
        case BookGeneration::Copy: return "book.generation.1";
        case BookGeneration::CopyOfCopy: return "book.generation.2";
        case BookGeneration::Tattered: return "book.generation.3";
        default: return "book.generation.0";
    }
}

const BookContent& bookOf(const ItemStack& stack) {
    static const BookContent kNone;
    return stack.book.present ? stack.book : kNone;
}

bool isBookStack(const ItemStack& stack) {
    if (stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    if (name != "written_book" && name != "writable_book") return false;
    return stack.book.present && !stack.book.pages.empty();
}

bool readBookComponents(ItemStack& stack) {
    if (stack.isEmpty() || stack.components.empty()) return false;
    if (stack.book.present) return true;
    json root;
    try {
        root = json::parse(stack.components);
    } catch (const std::exception&) {
        return false;  // (the SNBT shape of the other components is not JSON: no book content there)
    }
    if (!root.is_object()) return false;
    const auto find = [&root](const char* key) -> const json* {
        const auto it = root.find(key);
        return it == root.end() ? nullptr : &*it;
    };
    const json* written = find("minecraft:written_book_content");
    if (written != nullptr && written->is_object()) {
        BookContent book;
        book.present = true;
        book.title = titleFromJson(written->value("title", json::object()));
        if (written->contains("author") && (*written)["author"].is_string()) book.author = (*written)["author"].get<std::string>();
        if (written->contains("generation") && (*written)["generation"].is_number_integer()) {
            book.generation = static_cast<BookGeneration>(std::clamp((*written)["generation"].get<int>(), 0, 3));
        }
        if (written->contains("pages") && (*written)["pages"].is_array()) {
            for (const json& page : (*written)["pages"]) {
                if (book.pageCount() >= kMaxBookPages) break;
                book.pages.push_back(pageFromJson(page));
            }
        }
        stack.book = std::move(book);
        return true;
    }
    const json* writable = find("minecraft:writable_book_content");
    if (writable != nullptr && writable->is_object()) {
        BookContent book;
        book.present = true;
        if (writable->contains("pages") && (*writable)["pages"].is_array()) {
            for (const json& page : (*writable)["pages"]) {
                if (book.pageCount() >= kMaxBookPages) break;
                book.pages.push_back(pageFromJson(page));
            }
        }
        stack.book = std::move(book);
        return true;
    }
    return false;
}

std::string writtenBookComponents(const BookContent& book) {
    json content = json::object();
    json pages = json::array();
    for (const StyledText& page : book.pages) pages.push_back(pageValue(page));
    content["pages"] = std::move(pages);
    json title = json::object();
    title["raw"] = book.title;
    content["title"] = std::move(title);
    content["author"] = book.author;
    content["generation"] = static_cast<int>(book.generation);
    content["resolved"] = true;
    json root = json::object();
    root["minecraft:written_book_content"] = std::move(content);
    return root.dump();
}

std::string writableBookComponents(const std::vector<StyledText>& pages) {
    json content = json::object();
    json list = json::array();
    for (const StyledText& page : pages) list.push_back(pageValue(page));
    content["pages"] = std::move(list);
    json root = json::object();
    root["minecraft:writable_book_content"] = std::move(content);
    return root.dump();
}

// WritableBookItem is signed: the pages stay, a title and the author's name go on, and it is the original generation. The stack becomes a
// written book and keeps its count (the game's item is a stack of one, and this keeps whatever the stack had).
ItemStack signedBook(const ItemStack& writable, const std::string& title, const std::string& author) {
    BookContent book;
    book.present = true;
    book.pages = writable.book.pages;
    book.title = title.substr(0, kMaxBookTitleChars);
    book.author = author;
    book.generation = BookGeneration::Original;
    ItemStack out;
    if (const auto written = itemRegistry().find("written_book")) {
        if (*written != Item::Air) out = ItemStack(*written, 1);
    }
    if (out.isEmpty()) return out;  // (no "written_book" in the game's items: nothing to sign it into)
    out.count = std::max(1, writable.count);
    out.book = std::move(book);
    out.components = writtenBookComponents(out.book);
    return out;
}

int lecternSignal(int page, int pages) {
    if (pages <= 0) return 0;
    // LecternBlockEntity.getRedstoneSignal: the page as a signal of 1 (the first) to 15 (the last), so a comparator behind the lectern
    // can tell how far it has been read.
    if (pages == 1) return 15;
    const int clamped = std::clamp(page, 0, pages - 1);
    return std::clamp(1 + clamped * 14 / (pages - 1), 1, 15);
}

int lecternPageCount(const BookContent& book) {
    // LecternBlockEntity.getPageCount: a book's pages, and at least one page for a book whose data left none (so the window can open).
    if (!book.present) return 0;
    return std::max(1, book.pageCount());
}

int lecternPageTurned(int page, int pages, int delta) {
    if (pages <= 0) return 0;
    return std::clamp(page + delta, 0, pages - 1);
}

std::string plainPage(const BookContent& book, int page) {
    if (page < 0 || page >= book.pageCount()) return {};
    return plainText(book.pages[static_cast<std::size_t>(page)]);
}

NbtTag bookToNbt(const BookContent& book) {
    NbtTag t = NbtTag::compound();
    t.put("present", NbtTag::ofBool(book.present));
    t.put("title", NbtTag::ofString(book.title));
    t.put("author", NbtTag::ofString(book.author));
    t.put("generation", NbtTag::ofInteger(NbtTag::Type::Int, static_cast<std::int64_t>(book.generation)));
    std::vector<NbtTag> pages;
    pages.reserve(book.pages.size());
    for (const StyledText& page : book.pages) pages.push_back(NbtTag::ofString(pageValue(page).dump()));
    t.put("pages", NbtTag::ofList(std::move(pages)));
    return t;
}

BookContent bookFromNbt(const NbtTag& tag) {
    BookContent book;
    if (tag.type != NbtTag::Type::Compound) return book;
    book.present = tag.getBool("present", false);
    book.title = tag.getString("title");
    book.author = tag.getString("author");
    book.generation = static_cast<BookGeneration>(std::clamp(static_cast<int>(tag.getInt("generation", 0)), 0, 3));
    if (const NbtTag* pages = tag.get("pages"); pages != nullptr && pages->type == NbtTag::Type::List) {
        for (const NbtTag& page : pages->items) {
            if (book.pageCount() >= kMaxBookPages) break;
            if (page.type != NbtTag::Type::String) continue;
            book.pages.push_back(parseChatComponentJson(page.text));
        }
    }
    if (!book.present && !book.pages.empty()) book.present = true;  // (a save whose flag was lost still has the pages)
    return book;
}

}  // namespace falcon
