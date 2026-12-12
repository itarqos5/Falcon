#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/text/styled_text.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace falcon {

struct ItemStack;  // (item_stack.hpp includes this file: a book's content is a field of the stack, and the rules below take one)

// Books: the written_book_content component a written book carries, the writable book that becomes one when it is signed, and what a
// lectern shows of it (LecternBlockEntity).
//
// A page is styled text, which is what the game's pages are (JSON text components with their colours and styles); Falcon reads the
// colours a page has and keeps them. The pages of a book that came from a server are read out of the item's own components text; a book
// signed here is written into the same shape.

// WrittenBookContent's generation: the original, a copy of it, a copy of a copy, or a tattered one.
enum class BookGeneration : std::uint8_t { Original = 0, Copy = 1, CopyOfCopy = 2, Tattered = 3 };

// The language key that names a generation ("book.generation.0" ... "book.generation.3").
[[nodiscard]] const char* bookGenerationKey(BookGeneration generation);

// What a book holds. A writable book has pages and no title; a written one has a title, an author and which copy it is.
struct BookContent {
    bool present = false;  // (false for a plain book or a book with nothing written in it)
    std::vector<StyledText> pages;  // WrittenBookContent's pages, in order
    std::string title;
    std::string author;
    BookGeneration generation = BookGeneration::Original;
    [[nodiscard]] bool written() const { return present && !title.empty(); }
    [[nodiscard]] int pageCount() const { return static_cast<int>(pages.size()); }
};

// The game's limits: 100 pages of 1024 characters each (WrittenBookContent.MAX_PAGES, MAX_PAGE_LENGTH in the screen; the data allows a
// little more, and so does this), and a title of 32 (the sign screen's 16 characters and the trailing ellipsis are its own).
inline constexpr int kMaxBookPages = 100;
inline constexpr std::size_t kMaxBookPageChars = 1024;
inline constexpr std::size_t kMaxBookTitleChars = 32;

// The pages of any book-like stack: a written book's own content, a writable book's typed pages, and nothing for any other item.
[[nodiscard]] const BookContent& bookOf(const ItemStack& stack);
// True when the stack is a lectern's book (a written or a writable book with at least one page): what a lectern shows and a hopper may
// take (LecternBlockEntity.getBook, isBook).
[[nodiscard]] bool isBookStack(const ItemStack& stack);

// WrittenBookContent out of the item's components text, which is where a server hands a book out: the pages' text and colours come
// through parseChatComponentJson, so a page with a colour or a style reads as the server wrote it. A stack this function recognises has
// its content set and `true` is returned; nothing else is touched.
bool readBookComponents(ItemStack& stack);
// The same content as the components text this client writes for a signed book: {"minecraft:written_book_content":{...}} with the pages
// as JSON text components (the colours and styles the page's spans have).
[[nodiscard]] std::string writtenBookComponents(const BookContent& book);
// The typed pages of a writable book as its components text: {"minecraft:writable_book_content":{"pages":[...]}}.
[[nodiscard]] std::string writableBookComponents(const std::vector<StyledText>& pages);

// The book a writable book becomes when it is signed (WritableBookItem / BookSignScreen's finalise): the same pages under a title, by
// the player, the first generation. The stack keeps its place; `writable` is left with its stack minus one (empty when it held one).
[[nodiscard]] ItemStack signedBook(const ItemStack& writable, const std::string& title, const std::string& author);

// LecternBlockEntity.getRedstoneSignal: 0 for a lectern with no book, otherwise 1 on the first page up to 15 on the last, so a
// comparator reading the lectern tells how far someone has read.
[[nodiscard]] int lecternSignal(int page, int pages);
// The lectern's page count from its book ("getPageCount": at least one page, even for a book the data left empty).
[[nodiscard]] int lecternPageCount(const BookContent& book);
// Turning a page (LecternBlockEntity.pageBack/pageForward): clamped to the book, so the last page cannot be passed.
[[nodiscard]] int lecternPageTurned(int page, int pages, int delta);

// The page's text as one string with its colours dropped (a log line, a test).
[[nodiscard]] std::string plainPage(const BookContent& book, int page);

// A book as the world's save keeps it, and back.
[[nodiscard]] NbtTag bookToNbt(const BookContent& book);
[[nodiscard]] BookContent bookFromNbt(const NbtTag& tag);

}  // namespace falcon
