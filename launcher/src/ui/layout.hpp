#pragma once

// The part of CSS layout the launcher's pages use: flex rows and columns (gap, grow, shrink, wrap, auto margins), one kind of grid, and
// paragraphs of mixed text. Positions stay fractional, as in Chromium; only what is painted is snapped to pixels.

#include "paint.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace launcher::ui {

enum class Align { Auto, Stretch, Start, Center, End };
enum class Justify { Start, Center, End, Between };
enum class TextAlign { Left, Center, Right };

struct Span {
    std::string text;
    TextStyle style;
    std::string cls;  // for the layout dump: the element this run stands for
    float lineHeight = 0;  // 0: the block's
};

struct Node;
using NodePtr = std::unique_ptr<Node>;

struct Node {
    std::string cls;  // "tag.class.class", the web page's element
    std::string id;   // what can be hovered, focused and clicked
    bool row = false;
    float gap = 0, rowGap = 0;
    float pad[4]{};     // top, right, bottom, left
    float margin[4]{};  // the same order
    float width = -1, height = -1, minWidth = -1, maxWidth = -1, minHeight = -1;
    float grow = 0, shrink = 1, basis = -1;
    Align align = Align::Stretch, self = Align::Auto;
    Justify justify = Justify::Start;
    bool wrap = false, autoLeft = false, autoTop = false, centerX = false;
    std::vector<float> columns;  // a grid: widths in pixels, or minus a share of what is left
    bool spanAll = false;

    Color background = 0, borderColor = 0;
    float borderWidth = 0;
    float borderSide[4]{};  // single edges (dividers), drawn in sideColor
    Color sideColor = 0;
    float radius = 0;
    bool dashed = false;
    float shadowY = 0, shadowBlur = 0;
    Color shadowColor = 0;
    float opacity = 1;
    bool clipChildren = false;
    float scrollY = 0;

    std::vector<Span> spans;
    float lineHeight = 0;  // 0: the font's own
    TextAlign textAlign = TextAlign::Left;
    bool nowrap = false, ellipsis = false, breakAll = false, keepNewlines = false;
    int clamp = 0;  // lines at most, the last one ellipsed

    std::function<void(Painter&, const Box&)> draw;  // icons, pictures: after the background, before the children
    std::function<void()> click;
    bool disabled = false;
    bool focusable = false;
    std::string title;  // shown in a tooltip after the pointer rests

    std::vector<NodePtr> children;

    // what layout found
    Box box;
    struct Piece {
        std::size_t span;
        std::string text;
        float x, width, baseline, top, height;
    };
    std::vector<Piece> pieces;

    Node* add(NodePtr child) {
        children.push_back(std::move(child));
        return children.back().get();
    }
};

class Layout {
public:
    explicit Layout(Fonts& fontSet) : fonts(fontSet) {}
    Fonts& fonts;
    // Lays `node` out with its border box at (x, y), `width` wide and `height` high (below zero: as high as it needs).
    void run(Node& node, float x, float y, float width, float height = -1);
    float maxContent(Node& node);
    float minContent(Node& node);

private:
    float text(Node& node, float innerX, float innerY, float innerWidth);
    float flexRow(Node& node, float innerX, float innerY, float innerWidth, float innerHeight);
    float flexColumn(Node& node, float innerX, float innerY, float innerWidth, float innerHeight);
    float grid(Node& node, float innerX, float innerY, float innerWidth);
};

void paintTree(Painter& painter, const Node& node);
// The deepest node with an id under the point (scrolled and clipped as painted), or null.
Node* hitTest(Node& node, float x, float y);
void shift(Node& node, float dx, float dy);

}  // namespace launcher::ui
