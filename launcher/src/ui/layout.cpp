#include "layout.hpp"

#include <algorithm>
#include <cmath>

namespace launcher::ui {

namespace {

constexpr float kWide = 100000.0f;

float frameX(const Node& n) { return n.pad[1] + n.pad[3] + 2 * n.borderWidth + n.borderSide[1] + n.borderSide[3]; }
float frameY(const Node& n) { return n.pad[0] + n.pad[2] + 2 * n.borderWidth + n.borderSide[0] + n.borderSide[2]; }

float limit(const Node& n, float width) {
    if (n.maxWidth >= 0) width = std::min(width, n.maxWidth);
    if (n.minWidth >= 0) width = std::max(width, n.minWidth);
    return width;
}

struct Word {
    std::size_t span;
    std::string text;   // without the space after it
    std::string space;  // the space after it
    float width = 0, spaceWidth = 0;
    bool newline = false;  // the line ends after it
};

std::size_t utf8Length(const std::string& s, std::size_t at) {
    const auto c = static_cast<unsigned char>(s[at]);
    return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
}

std::vector<Word> words(const Node& node, Fonts& fonts) {
    std::vector<Word> out;
    for (std::size_t s = 0; s < node.spans.size(); ++s) {
        const std::string& text = node.spans[s].text;
        const TextStyle& style = node.spans[s].style;
        Word word{s, {}, {}};
        const auto flush = [&] {
            if (word.text.empty() && word.space.empty() && !word.newline) return;
            word.width = fonts.shape(style, word.text).width;
            word.spaceWidth = word.space.empty() ? 0 : fonts.shape(style, word.space).width;
            out.push_back(word);
            word = Word{s, {}, {}};
        };
        for (std::size_t i = 0; i < text.size();) {
            const std::size_t n = utf8Length(text, i);
            const std::string c = text.substr(i, n);
            i += n;
            if (c == "\n" && node.keepNewlines) {
                word.newline = true;
                flush();
            } else if (c == " ") {
                word.space += c;
                if (!node.keepNewlines) flush();
            } else {
                if (!word.space.empty()) flush();
                word.text += c;
                // Where a line may also break: after a hyphen or a backslash of a path, and anywhere at all with `word-break: break-all`.
                if (node.breakAll || (c == "-" && i < text.size() && word.text.size() > 1)) flush();
            }
        }
        flush();
    }
    return out;
}

}  // namespace

float Layout::maxContent(Node& node) {
    if (node.width >= 0) return limit(node, node.width);
    float content = 0;
    if (!node.spans.empty()) {
        float line = 0;
        for (const Word& word : words(node, fonts)) {
            line += word.width;
            content = std::max(content, line);
            line = word.newline ? 0 : line + word.spaceWidth;
        }
    } else if (!node.columns.empty()) {
        for (const float c : node.columns) content += std::max(c, 0.0f);
    } else if (node.row) {
        int n = 0;
        for (auto& child : node.children) content += maxContent(*child) + child->margin[1] + child->margin[3], ++n;
        if (n > 1) content += node.gap * static_cast<float>(n - 1);
    } else {
        for (auto& child : node.children) content = std::max(content, maxContent(*child) + child->margin[1] + child->margin[3]);
    }
    return limit(node, std::ceil((content + frameX(node)) * 64.0f) / 64.0f);  // (widths are whole 64ths)
}

float Layout::minContent(Node& node) {
    if (node.minWidth >= 0) return node.minWidth;
    if (node.width >= 0) return node.width;
    float content = 0;
    if (!node.spans.empty()) {
        if (node.ellipsis) return frameX(node);
        if (node.nowrap) return maxContent(node);
        for (const Word& word : words(node, fonts)) content = std::max(content, word.width);
    } else if (node.row && !node.wrap) {
        int n = 0;
        for (auto& child : node.children) content += minContent(*child) + child->margin[1] + child->margin[3], ++n;
        if (n > 1) content += node.gap * static_cast<float>(n - 1);
    } else {
        for (auto& child : node.children) content = std::max(content, minContent(*child) + child->margin[1] + child->margin[3]);
    }
    return content + frameX(node);
}

void Layout::run(Node& node, float x, float y, float width, float height) {
    x = std::floor(x * 64.0f) / 64.0f, y = std::floor(y * 64.0f) / 64.0f;  // (a browser places boxes on 64ths of a pixel)
    node.box = {x, y, width, 0};
    const float innerX = x + node.pad[3] + node.borderWidth + node.borderSide[3];
    const float innerY = y + node.pad[0] + node.borderWidth + node.borderSide[0];
    const float innerWidth = std::max(0.0f, width - frameX(node));
    if (height < 0) height = node.height;
    const float innerHeight = height >= 0 ? height - frameY(node) : -1;
    float content = 0;
    if (!node.spans.empty()) content = text(node, innerX, innerY, innerWidth);
    else if (!node.columns.empty()) content = grid(node, innerX, innerY, innerWidth);
    else if (node.row) content = flexRow(node, innerX, innerY, innerWidth, innerHeight);
    else content = flexColumn(node, innerX, innerY, innerWidth, innerHeight);
    node.box.h = height >= 0 ? height : std::max(content + frameY(node), node.minHeight);
    // A box with a least height and nothing but its own content places that content as if the height were given.
    if (height < 0 && node.minHeight > content + frameY(node) && node.spans.empty() && node.columns.empty()) {
        if (node.row) flexRow(node, innerX, innerY, innerWidth, node.minHeight - frameY(node));
        else flexColumn(node, innerX, innerY, innerWidth, node.minHeight - frameY(node));
    }
}

float Layout::text(Node& node, float innerX, float innerY, float innerWidth) {
    node.pieces.clear();
    const std::vector<Word> all = words(node, fonts);
    struct Line {
        std::vector<const Word*> words;
        float width = 0;  // without the last space
    };
    std::vector<Line> lines(1);
    float pen = 0;
    for (const Word& word : all) {
        // (a hair of room: the widths Chromium compares are in 64ths of a pixel)
        if (!node.nowrap && !lines.back().words.empty() && pen + word.width > innerWidth + 0.02f && !word.text.empty()) {
            lines.emplace_back();
            pen = 0;
        }
        lines.back().words.push_back(&word);
        if (!word.text.empty()) lines.back().width = pen + word.width;
        pen += word.width + word.spaceWidth;
        if (word.newline) {
            lines.emplace_back();
            pen = 0;
        }
    }
    if (lines.size() > 1 && lines.back().words.empty()) lines.pop_back();
    const bool clamped = node.clamp > 0 && lines.size() > static_cast<std::size_t>(node.clamp);
    if (clamped) lines.resize(static_cast<std::size_t>(node.clamp));

    float top = innerY;
    for (std::size_t l = 0; l < lines.size(); ++l) {
        const Line& line = lines[l];
        // The line box: every font on it sits on one baseline, each with half of its own leading above and below.
        float above = 0, below = 0;
        const auto take = [&](const Span& span) {
            const Face& face = fonts.face(span.style);
            const float wanted = span.lineHeight > 0 ? span.lineHeight : node.lineHeight;
            const float height = wanted > 0 ? std::floor(wanted * 64) / 64 : face.ascent + face.descent;  // (a browser lays out in 64ths)
            const float leading = std::floor((height - face.ascent - face.descent) / 2);
            above = std::max(above, face.ascent + leading);
            below = std::max(below, height - face.ascent - leading);
        };
        take(node.spans.front());
        for (const Word* word : line.words) take(node.spans[word->span]);
        float x = innerX;
        const float start = x;
        const std::size_t first = node.pieces.size();

        // Words of one span run together: one piece, as one shaped run.
        std::vector<Node::Piece> row;
        for (const Word* word : line.words) {
            const Face& face = fonts.face(node.spans[word->span].style);
            if (row.empty() || row.back().span != word->span) row.push_back({word->span, {}, 0, 0, top + above, top + above - face.ascent, face.ascent + face.descent});
            row.back().text += word->text + word->space;
        }
        if (!row.empty()) {  // the space at the end of a line hangs outside it
            std::string& last = row.back().text;
            while (!last.empty() && last.back() == ' ') last.pop_back();
        }
        for (Node::Piece& piece : row) {
            const TextStyle& style = node.spans[piece.span].style;
            piece.x = x;
            piece.width = fonts.shape(style, piece.text).width;
            const bool cut = node.ellipsis && piece.width > innerWidth + 0.02f;
            const bool more = clamped && l + 1 == lines.size() && &piece == &row.back();
            if (cut || more) {
                const float room = innerX + innerWidth - x;
                while (!piece.text.empty() && fonts.shape(style, piece.text + "\xe2\x80\xa6").width > room) {
                    std::size_t back = piece.text.size() - 1;
                    while (back > 0 && (static_cast<unsigned char>(piece.text[back]) & 0xc0) == 0x80) --back;
                    piece.text.erase(back);
                }
                piece.text += "\xe2\x80\xa6";
                piece.width = fonts.shape(style, piece.text).width;
            }
            x += std::ceil(piece.width * 64.0f) / 64.0f;
            node.pieces.push_back(piece);
        }
        // Aligned from the pieces' own widths, each a whole number of 64ths as the browser has them.
        if (node.textAlign != TextAlign::Left) {
            const float spare = innerWidth - (x - start);
            const float dx = node.textAlign == TextAlign::Center ? std::floor(spare * 32.0f) / 64.0f : spare;
            for (std::size_t i = first; i < node.pieces.size(); ++i) node.pieces[i].x += dx;
        }
        top += above + below;
    }
    return top - innerY;
}

float Layout::flexRow(Node& node, float innerX, float innerY, float innerWidth, float innerHeight) {
    struct Item {
        Node* node;
        float base, width, least;
        bool frozen = false;
    };
    std::vector<std::vector<Item>> lines(1);
    float used = 0;
    for (auto& child : node.children) {
        const float base = limit(*child, child->basis >= 0 ? child->basis : child->width >= 0 ? child->width : maxContent(*child));
        const float outer = base + child->margin[1] + child->margin[3];
        if (node.wrap && !lines.back().empty() && used + node.gap + outer > innerWidth + 0.02f) {
            lines.emplace_back();
            used = 0;
        }
        used += (lines.back().empty() ? 0 : node.gap) + outer;
        lines.back().push_back({child.get(), base, base, child->shrink > 0 ? std::min(base, minContent(*child)) : base});
    }
    float y = innerY;
    for (auto& line : lines) {
        float free = innerWidth - node.gap * static_cast<float>(line.empty() ? 0 : line.size() - 1);
        for (const Item& item : line) free -= item.base + item.node->margin[1] + item.node->margin[3];
        float grow = 0, shrink = 0;
        for (const Item& item : line) grow += item.node->grow, shrink += item.node->shrink * item.base;
        if (free > 0 && grow > 0) {
            for (Item& item : line) item.width = limit(*item.node, item.base + free * item.node->grow / grow);
            free = 0;
        } else if (free < 0 && shrink > 0) {
            float missing = -free;
            while (missing > 0.01f) {
                float weight = 0;
                for (const Item& item : line) weight += item.frozen ? 0 : item.node->shrink * item.base;
                if (weight <= 0) break;
                bool froze = false;
                const float ask = missing;
                for (Item& item : line) {
                    if (item.frozen) continue;
                    const float wanted = item.width - ask * item.node->shrink * item.base / weight;
                    const float got = std::max(wanted, item.least);
                    missing -= item.width - got;
                    item.width = got;
                    if (got > wanted) item.frozen = froze = true;
                }
                if (!froze) break;
            }
            free = 0;
        }
        float high = 0;
        for (Item& item : line) {
            run(*item.node, 0, 0, item.width);
            high = std::max(high, item.node->box.h + item.node->margin[0] + item.node->margin[2]);
        }
        if (!node.wrap && innerHeight >= 0) high = innerHeight;
        float x = innerX, between = node.gap;
        int autos = 0;
        for (const Item& item : line) autos += item.node->autoLeft ? 1 : 0;
        free = innerWidth - node.gap * static_cast<float>(line.empty() ? 0 : line.size() - 1);
        for (const Item& item : line) free -= item.width + item.node->margin[1] + item.node->margin[3];
        if (autos == 0) {
            if (node.justify == Justify::Center) x += free / 2;
            else if (node.justify == Justify::End) x += free;
            else if (node.justify == Justify::Between && line.size() > 1) between += free / static_cast<float>(line.size() - 1);
        }
        for (Item& item : line) {
            Node& child = *item.node;
            if (child.autoLeft && autos > 0) x += std::max(0.0f, free) / static_cast<float>(autos);
            const Align align = child.self != Align::Auto ? child.self : node.align;
            const float outer = child.box.h + child.margin[0] + child.margin[2];
            float offset = child.margin[0];
            if (align == Align::Center) offset += (high - outer) / 2;
            else if (align == Align::End) offset += high - outer;
            x += child.margin[3];
            const float stretched = align == Align::Stretch && child.height < 0 ? high - child.margin[0] - child.margin[2] : -1;
            run(child, x, y + offset, item.width, stretched);
            x += item.width + child.margin[1] + between;
        }
        y += high + node.rowGap;
    }
    return std::max(0.0f, y - innerY - node.rowGap);
}

float Layout::flexColumn(Node& node, float innerX, float innerY, float innerWidth, float innerHeight) {
    float y = innerY, grow = 0;
    int autos = 0, n = 0;
    std::vector<float> widths, offsets;
    for (auto& child : node.children) {
        const Align align = child->self != Align::Auto ? child->self : node.align;
        const float room = innerWidth - child->margin[1] - child->margin[3];
        float width = child->width >= 0 ? child->width : align == Align::Stretch ? room : std::min(maxContent(*child), room);
        width = limit(*child, width);
        float x = innerX + child->margin[3];
        if (child->centerX || align == Align::Center) x += (room - width) / 2;
        else if (align == Align::End) x += room - width;
        if (n++ > 0) y += node.gap;
        y += child->margin[0];
        run(*child, x, y, width);
        y += child->box.h + child->margin[2];
        grow += child->grow;
        autos += child->autoTop ? 1 : 0;
    }
    const float content = y - innerY;
    if (innerHeight < 0) return content;
    const float free = innerHeight - content;
    float moved = 0;
    if (grow <= 0 && autos == 0) {
        if (node.justify == Justify::Center) moved = free / 2;
        else if (node.justify == Justify::End) moved = free;
    }
    for (auto& child : node.children) {
        if (child->autoTop && autos > 0) moved += std::max(0.0f, free) / static_cast<float>(autos);
        if (moved != 0) shift(*child, 0, moved);
        if (child->grow > 0 && free > 0) {
            const float extra = free * child->grow / grow;
            run(*child, child->box.x, child->box.y, child->box.w, child->box.h + extra);
            moved += extra;
        }
    }
    return content;
}

float Layout::grid(Node& node, float innerX, float innerY, float innerWidth) {
    float fixed = node.gap * static_cast<float>(node.columns.size() - 1), shares = 0;
    for (const float c : node.columns) c >= 0 ? fixed += c : shares -= c;
    std::vector<float> widths;
    for (const float c : node.columns) widths.push_back(c >= 0 ? c : std::max(0.0f, innerWidth - fixed) * -c / shares);
    float y = innerY, high = 0;
    std::size_t column = 0;
    float x = innerX;
    const auto newRow = [&] {
        y += high + node.rowGap;
        high = 0;
        column = 0;
        x = innerX;
    };
    for (auto& child : node.children) {
        if (child->spanAll) {
            if (column != 0) newRow();
            run(*child, innerX, y, innerWidth);
            high = child->box.h;
            newRow();
            continue;
        }
        if (column == widths.size()) newRow();
        run(*child, x, y, widths[column]);
        high = std::max(high, child->box.h);
        x += widths[column] + node.gap;
        ++column;
    }
    return high > 0 ? y + high - innerY : std::max(0.0f, y - innerY - node.rowGap);
}

void shift(Node& node, float dx, float dy) {
    node.box.x += dx;
    node.box.y += dy;
    for (Node::Piece& piece : node.pieces) {
        piece.x += dx;
        piece.baseline += dy;
        piece.top += dy;
    }
    for (auto& child : node.children) shift(*child, dx, dy);
}

namespace {

// A box on whole pixels, as Chromium snaps what it paints: the corner rounded, and the far edge rounded from the exact position.
Box snap(const Box& b) {
    const float x = std::floor(b.x + 0.5f), y = std::floor(b.y + 0.5f);
    return {x, y, std::floor(b.x + b.w + 0.5f) - x, std::floor(b.y + b.h + 0.5f) - y};
}

}  // namespace

void paintTree(Painter& painter, const Node& node) {
    const bool faded = node.opacity < 1;
    if (faded) painter.layer(node.opacity);
    const Box box = snap(node.box);
    if (node.shadowBlur > 0) painter.shadow(box, node.radius, node.shadowY, node.shadowBlur, node.shadowColor);
    painter.rect(box, node.background, node.radius);
    if (node.borderWidth > 0) painter.border(box, node.borderColor, node.borderWidth, node.radius, node.dashed);
    if (node.borderSide[0] > 0) painter.rect({box.x, box.y, box.w, node.borderSide[0]}, node.sideColor);
    if (node.borderSide[1] > 0) painter.rect({box.x + box.w - node.borderSide[1], box.y, node.borderSide[1], box.h}, node.sideColor);
    if (node.borderSide[2] > 0) painter.rect({box.x, box.y + box.h - node.borderSide[2], box.w, node.borderSide[2]}, node.sideColor);
    if (node.draw) node.draw(painter, node.box);
    if (node.clipChildren) {
        painter.save();
        painter.clip({box.x + node.borderWidth, box.y + node.borderWidth, box.w - 2 * node.borderWidth, box.h - 2 * node.borderWidth}, std::max(0.0f, node.radius - node.borderWidth));
    }
    for (const Node::Piece& piece : node.pieces) painter.text(node.spans[piece.span].style, piece.text, piece.x, piece.baseline);
    for (const auto& child : node.children) paintTree(painter, *child);
    if (node.clipChildren) painter.restore();
    if (faded) painter.restore();
}

Node* hitTest(Node& node, float x, float y) {
    if (node.clipChildren && !node.box.contains(x, y)) return nullptr;
    for (auto it = node.children.rbegin(); it != node.children.rend(); ++it) {
        if (Node* found = hitTest(**it, x, y)) return found;
    }
    return !node.id.empty() && node.box.contains(x, y) ? &node : nullptr;
}

}  // namespace launcher::ui
