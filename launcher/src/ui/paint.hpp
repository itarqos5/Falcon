#pragma once

// Drawing, in CSS pixels, the way Chromium draws the same thing: backgrounds and borders as rounded rectangles, shadows as blurs, icons as
// stroked SVG paths, text shaped by HarfBuzz and set with DirectWrite's ClearType through Skia.

#include "skia.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace launcher::ui {

using Color = std::uint32_t;  // 0xAARRGGBB
constexpr Color rgb(std::uint32_t v) { return 0xff000000u | v; }
constexpr Color rgba(int r, int g, int b, float a) {
    return (static_cast<Color>(a * 255.0f + 0.5f) << 24) | (static_cast<Color>(r) << 16) | (static_cast<Color>(g) << 8) | static_cast<Color>(b);
}

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    [[nodiscard]] bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct TextStyle {
    float size = 14;
    int weight = 400;
    bool mono = false;
    bool arial = false;  // (only the demo mode's made-up SVG icons: a browser's "sans-serif")
    float spacing = 0;  // letter spacing, in pixels
    Color color = 0xffceb9bd;
};

struct Glyphs {
    std::vector<std::uint16_t> ids;
    std::vector<float> x, y;  // from the start of the run
    float width = 0;
};

// A font at one size and weight: what a line of text needs to be measured and drawn.
struct Face {
    sk::Typeface* typeface = nullptr;
    sk::Font* font = nullptr;
    sk::HbFont* shaper = nullptr;
    float ascent = 0, descent = 0;  // rounded, as Chromium rounds them for its line boxes
};

class Fonts {
public:
    const Face& face(const TextStyle& style);
    const Glyphs& shape(const TextStyle& style, std::string_view text);
    bool subpixelPositions = true;

private:
    sk::FontMgr* manager_ = nullptr;
    void* faces_ = nullptr;
    void* shaped_ = nullptr;
};

// How the window's surfaces are made for ClearType; free it with sk_surfaceprops_delete.
sk::SurfaceProps* textProps(bool grey = false);

struct Baked;

// Ends one piece of a sentence that the web page puts together from several (see Fonts::shape).
inline constexpr char kPiece = '\037';

class Painter {
public:
    Painter(sk::Canvas* canvas, Fonts& fonts);
    ~Painter();
    sk::Canvas* canvas;
    Fonts& fonts;

    void rect(const Box& box, Color color, float radius = 0);
    void border(const Box& box, Color color, float width, float radius, bool dashed = false);
    void shadow(const Box& box, float radius, float offsetY, float blur, Color color);
    void outline(const Box& box, Color color, float width, float radius);
    // An icon of the web UI (24 x 24 units, stroked 2 wide with round ends, or filled).
    void icon(const char* path, float x, float y, float size, Color color, bool filled = false, float degrees = 0, float viewBox = 24);
    void image(const sk::Image* image, const Box& box, float radius, bool pixelated, bool cover, bool grayscale = false, float alpha = 1);
    void text(const TextStyle& style, std::string_view text, float x, float baseline);
    void clip(const Box& box, float radius = 0);
    void save();
    void layer(float alpha);
    void restore();

    // The pixels the canvas draws into (BGRA, one row after the other), for text: it is blended here, not by Skia (see text()).
    void target(void* pixels, int width, int height);
    // The app's logo, \`box\` rounded by \`radius\`: the browser's own downscaling of it where that was recorded.
    void logo(const sk::Image* image, const Box& box, float radius);
    // A small picture the browser drew, recorded over the colour it sits on (false: none for this size and colour).
    bool recorded(const char* what, const Box& box, float radius);

private:
    // The pixels the browser drew for something (baked_data.hpp), or nothing: then Skia draws it, and the key is noted for bake_web.mjs.
    const Baked* baked(const std::string& key) const;
    void composite(const Baked& mask, int x, int y, Color color, bool flipX = false, bool flipY = false);
    bool bakedRound(const Box& box, Color color, float radius, float border);
    bool blendText(const TextStyle& style, const Glyphs& glyphs, float x, float baseline);
    struct Saved {
        Box clip;
        float alpha = 1;
        std::vector<std::uint8_t> under;  // a see-through group: what was there before it
    };
    std::uint8_t* pixels_ = nullptr;
    int width_ = 0, height_ = 0;
    Box clip_;
    std::vector<Saved> saved_;
    sk::Paint* paint_;
    sk::RRect* rrect_;
    sk::RRect* inner_;
};

sk::Image* decodeImage(const std::string& bytes);
// The bytes of a data: address (base64); empty when it is something else.
std::string dataUriBytes(std::string_view uri);

}  // namespace launcher::ui
