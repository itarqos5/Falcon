// The launcher's screens as nodes: flat, square, red on near-black, with the pictures of launcher/assets.
#include "native_ui.hpp"

#include "art.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace launcher::ui {

using nlohmann::json;

namespace {

// ---- the palette
constexpr Color kBg = rgb(0x120809), kRail = rgb(0x0c0506), kPanel = rgb(0x1c0d10), kPanel2 = rgb(0x2a1417), kPanel3 = rgb(0x371b1f), kInset = rgb(0x0c0506), kOff = rgb(0x4a2a2e);
constexpr Color kLine = rgba(255, 122, 132, 0.10f), kLine2 = rgba(255, 122, 132, 0.18f);
constexpr Color kText = rgb(0xf7eeee), kText2 = rgb(0xded0d2), kMuted = rgb(0xc2abad), kKnob = rgb(0xfff5f5);
constexpr Color kBrand = rgb(0xe8111f), kBrandHover = rgb(0xfa2431), kBrandDark = rgb(0x8f0a13), kPink = rgb(0xff6b73);
constexpr Color kGreen = rgb(0x6fe0a5), kAmber = rgb(0xf3b866), kRed = rgb(0xff8894), kWhite = rgb(0xffffff);

// ---- the icons of icons.tsx
constexpr const char* kNavPlay = "M7 4h3v2h3v2h3v2h3v4h-3v2h-3v2h-3v2H7z";
constexpr const char* kNavMods = "M4 4h7v7H4zM13 4h7v7h-7zM4 13h7v7H4zM13 13h7v7h-7z";
constexpr const char* kNavShaders = "M9 9h6v6H9zM10 2h4v4h-4zM10 18h4v4h-4zM2 10h4v4H2zM18 10h4v4h-4z";
constexpr const char* kNavSettings = "M3 6h9V4h4v2h5v2h-5v2h-4V8H3zM3 16h3v-2h4v2h11v2H10v2H6v-2H3z";
constexpr const char* kNavLogs = "M3 4h18v3H3zM3 10.5h18v3H3zM3 17h12v3H3z";
constexpr const char* kSquare = "M6 6h12v12H6z";
constexpr const char* kCheck = "M5 12.5l4.2 4.2L19 7";
constexpr const char* kCross = "M6 6l12 12M18 6L6 18";
constexpr const char* kMinus = "M5 12h14";
constexpr const char* kAlert = "M2 12a10 10 0 1 0 20 0a10 10 0 1 0 -20 0M12 8v4M12 16h.01";
constexpr const char* kShield = "M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10zM12 8v4M12 16h.01";
constexpr const char* kGear =
    "M9 12a3 3 0 1 0 6 0a3 3 0 1 0 -6 0M19.4 15a1.7 1.7 0 00.3 1.9l.1.1a2 2 0 11-2.8 2.8l-.1-.1a1.7 1.7 0 00-1.9-.3 1.7 1.7 0 00-1 1.5V21a2 2 0 11-4 0v-.1a1.7 1.7 0 00-1.1-1.5 1.7 1.7 0 "
    "00-1.9.3l-.1.1a2 2 0 11-2.8-2.8l.1-.1a1.7 1.7 0 00.3-1.9 1.7 1.7 0 00-1.5-1H3a2 2 0 110-4h.1a1.7 1.7 0 001.5-1.1 1.7 1.7 0 00-.3-1.9l-.1-.1a2 2 0 112.8-2.8l.1.1a1.7 1.7 0 "
    "001.9.3h0a1.7 1.7 0 001-1.5V3a2 2 0 114 0v.1a1.7 1.7 0 001 1.5h0a1.7 1.7 0 001.9-.3l.1-.1a2 2 0 112.8 2.8l-.1.1a1.7 1.7 0 00-.3 1.9v0a1.7 1.7 0 001.5 1H21a2 2 0 110 4h-.1a1.7 "
    "1.7 0 00-1.5 1z";
constexpr const char* kCopy = "M11 9h7a2 2 0 012 2v7a2 2 0 01-2 2h-7a2 2 0 01-2-2v-7a2 2 0 012-2zM5 15V6a2 2 0 012-2h9";
constexpr const char* kExternal = "M14 4h6v6M20 4l-9 9M18 14v4a2 2 0 01-2 2H6a2 2 0 01-2-2V8a2 2 0 012-2h4";
constexpr const char* kPlay = "M7 4.5v15a1 1 0 001.5.9l12-7.5a1 1 0 000-1.8l-12-7.5A1 1 0 007 4.5z";
constexpr const char* kSpinner = "M12 3a9 9 0 109 9";
constexpr const char* kFolder = "M3 7a2 2 0 012-2h4l2 2h8a2 2 0 012 2v8a2 2 0 01-2 2H5a2 2 0 01-2-2z";
constexpr const char* kSignOut = "M9 4H6a2 2 0 00-2 2v12a2 2 0 002 2h3M16 8l4 4-4 4M20 12H9";
constexpr const char* kDownload = "M12 4v11M7 11l5 5 5-5M5 20h14";
constexpr const char* kLock = "M7 11h10a2 2 0 012 2v5a2 2 0 01-2 2H7a2 2 0 01-2-2v-5a2 2 0 012-2zM8 11V8a4 4 0 018 0v3";
constexpr const char* kRefresh = "M20 11a8 8 0 10-2.3 5.7M20 5v6h-6";
constexpr const char* kCpu = "M8 6h8a2 2 0 012 2v8a2 2 0 01-2 2H8a2 2 0 01-2-2V8a2 2 0 012-2zM10.5 9.5h3a1 1 0 011 1v3a1 1 0 01-1 1h-3a1 1 0 01-1-1v-3a1 1 0 011-1zM9 3v3M15 3v3M9 18v3M15 18v3M3 9h3M3 15h3M18 9h3M18 15h3";
constexpr const char* kHome = "M3 11l9-8 9 8M5 10v10h5v-6h4v6h5V10";
constexpr const char* kTerminal = "M5 4h14a2 2 0 012 2v12a2 2 0 01-2 2H5a2 2 0 01-2-2V6a2 2 0 012-2zM7 10l3 2-3 2M12 15h5";
constexpr const char* kSearch = "M4.5 11a6.5 6.5 0 1 0 13 0a6.5 6.5 0 1 0 -13 0M16 16l4.5 4.5";
constexpr const char* kBox = "M21 8l-9-5-9 5v8l9 5 9-5V8zM3 8l9 5 9-5M12 13v8";
constexpr const char* kSparkles =
    "M9.94 15.5A2 2 0 008.5 14.06l-6.14-1.58a.5.5 0 010-.96L8.5 9.94A2 2 0 009.94 8.5l1.58-6.14a.5.5 0 01.96 0l1.58 6.14A2 2 0 0015.5 9.94l6.14 1.58a.5.5 0 010 .96L15.5 14.06a2 2 0 00-1.44 1.44l-1.58 "
    "6.14a.5.5 0 01-.96 0zM20 3v4M22 5h-4M4 17v2M5 18H3";
constexpr const char* kChevron = "M7 10l5 5 5-5";

std::string str(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}
bool flag(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}
double num(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_number() ? it->get<double>() : 0;
}
const json& at(const json& j, const char* key) {
    static const json none = json::object();
    const auto it = j.find(key);
    return it != j.end() && !it->is_null() ? *it : none;
}

std::string fixed(double v, int decimals) {
    char out[32];
    std::snprintf(out, sizeof out, "%.*f", decimals, v);
    return out;
}
std::string formatBytes(double bytes) {
    if (bytes < 1024 * 1024) return std::to_string(std::max(1L, std::lround(bytes / 1024))) + " KB";
    if (bytes < 1024.0 * 1024 * 1024) return fixed(bytes / 1024 / 1024, bytes < 100.0 * 1024 * 1024 ? 1 : 0) + " MB";
    return fixed(bytes / 1024 / 1024 / 1024, 2) + " GB";
}
std::string formatCount(double count) {
    const auto shortened = [](double v, bool whole, char unit) {
        std::string s = fixed(v, whole ? 0 : 1);
        if (s.size() > 2 && s.compare(s.size() - 2, 2, ".0") == 0) s.erase(s.size() - 2);
        return s + unit;
    };
    if (count >= 1e6) return shortened(count / 1e6, count >= 1e7, 'M');
    if (count >= 1e3) return shortened(count / 1e3, count >= 1e4, 'K');
    return std::to_string(std::llround(count));
}
std::string thousands(double count) {
    std::string s = std::to_string(std::llround(count));
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<std::size_t>(i), ",");
    return s;
}
std::string dashedUuid(const std::string& u) {
    return u.size() == 32 ? u.substr(0, 8) + "-" + u.substr(8, 4) + "-" + u.substr(12, 4) + "-" + u.substr(16, 4) + "-" + u.substr(20) : u;
}

struct ErrorMeta {
    std::string title, description, actionLabel, actionUrl;
};
ErrorMeta describeError(const std::string& code, const std::string& raw) {
    const auto say = [&](const std::string& title, const std::string& fallback) { return ErrorMeta{title, raw.empty() ? fallback : raw, "", ""}; };
    if (code == "xbox_no_account")
        return {"This account has no Xbox profile yet", "Minecraft signs in through Xbox. Creating a gamer profile is free and takes a minute on xbox.com. Then come back and try again.", "Open xbox.com", "https://www.xbox.com/"};
    if (code == "xbox_child")
        return {"A parent needs to approve this account", "This is a child account. An adult has to add it to a Microsoft family group before it can use Minecraft online services.", "Microsoft family settings", "https://account.microsoft.com/family/"};
    if (code == "xbox_adult") return {"Adult verification needed", "Xbox requires adult verification on this account before it can be used.", "Verify on xbox.com", "https://account.xbox.com/"};
    if (code == "xbox_region") return {"Xbox is not available in this region", "Xbox services are not available in the country or region this account is registered in.", "", ""};
    if (code == "xbox_denied") return say("Xbox refused this account", "Xbox did not accept this account.");
    if (code == "network") return say("Could not connect", "Microsoft or Mojang could not be reached. Check your internet connection or firewall and try again.");
    if (code == "declined") return {"The sign-in was declined", "The sign-in was turned down in the Microsoft window. Try again whenever you are ready.", "", ""};
    if (code == "window") return say("The sign-in window could not open", "The Microsoft sign-in window could not be shown. Try again, and if it keeps failing see the launcher logs.");
    if (code == "invalid_grant") return {"Your sign-in expired", "For your safety Microsoft asks you to sign in again from time to time.", "", ""};
    if (code == "app_not_approved") return {"Mojang has not approved this sign-in yet", raw.empty() ? "The Microsoft application this launcher uses is not approved by Mojang." : raw, "About approval", "https://aka.ms/AppRegInfo"};
    if (code == "not_configured") return say("Sign-in is switched off", "This build has no Microsoft application id.");
    if (code == "service") return say("Microsoft or Mojang had a problem", "A sign-in service answered with an error. Please try again in a moment.");
    if (code == "bad_response") return say("An answer was not understood", "A sign-in service sent something unexpected. Please try again.");
    if (code == "corrupt") return say("A download did not match its checksum", "A file from Mojang was damaged on the way. Try again.");
    if (code == "disk") return say("Could not write to disk", "Check that the drive has room and that nothing is blocking the folder.");
    if (code == "spawn") return say("Falcon could not start", "The system would not start the game. Security software sometimes blocks new programs.");
    return say("Something went wrong", "An unexpected error occurred.");
}

// ---- making nodes
NodePtr box(std::string cls) {
    auto n = std::make_unique<Node>();
    n->cls = std::move(cls);
    return n;
}
NodePtr column(std::string cls, float gap = 0) {
    NodePtr n = box(std::move(cls));
    n->gap = gap;
    return n;
}
NodePtr row(std::string cls, float gap = 0, Align align = Align::Center) {
    NodePtr n = box(std::move(cls));
    n->row = true;
    n->gap = gap;
    n->align = align;
    return n;
}
void pad(Node& n, float t, float r, float b, float l) { n.pad[0] = t, n.pad[1] = r, n.pad[2] = b, n.pad[3] = l; }
void pad(Node& n, float all) { pad(n, all, all, all, all); }
void pad(Node& n, float y, float x) { pad(n, y, x, y, x); }
// (no rounded corners, and no hairlines: only a border that says something, in a solid colour, is drawn)
void frame(Node& n, Color background, float, Color border = 0) {
    n.background = background;
    if ((border >> 24) == 255) n.borderColor = border, n.borderWidth = 1;
}
TextStyle font(float size, Color color, int weight = 400, float spacing = 0) {
    TextStyle s;
    s.size = size;
    s.color = color;
    s.weight = weight;
    s.spacing = spacing;
    return s;
}
TextStyle mono(float size, Color color) {
    TextStyle s = font(size, color);
    s.mono = true;
    return s;
}
TextStyle heading(float size, Color color, float spacing = 0) {
    TextStyle s = font(size, color, 800, spacing);
    s.heading = true;
    return s;
}
NodePtr picture(Picture which, float height) {
    NodePtr n = box("img");
    n->height = height;
    n->width = height * aspect(which);
    n->shrink = 0;
    n->draw = [which](Painter& p, const Box& b) { drawPicture(p, which, {std::round(b.x), std::round(b.y), b.w, b.h}); };
    return n;
}
// A row of square blocks: the first `done` of them lit, or (below zero) three that travel along.
NodePtr blocks(int count, float fraction, double now, bool frozen) {
    NodePtr n = box("div.blocks");
    n->height = 12;
    const int lit = static_cast<int>(std::lround(std::max(0.0f, fraction) * static_cast<float>(count)));
    const int head = fraction < 0 && !frozen ? static_cast<int>(now * 1000 / 160) % count : -1;
    n->draw = [count, lit, head, fraction](Painter& p, const Box& b) {
        const float step = (b.w + 4) / static_cast<float>(count);
        for (int i = 0; i < count; ++i) {
            const bool on = fraction < 0 ? head >= 0 && (head - i + count) % count < 3 : i < lit;
            const float x = std::round(b.x + step * static_cast<float>(i)), right = std::round(b.x + step * static_cast<float>(i + 1)) - 4;
            p.rect({x, std::round(b.y), right - x, b.h}, on ? kBrand : kPanel2);
        }
    };
    return n;
}
NodePtr text(std::string cls, const std::string& content, const TextStyle& style, float lineHeight = 0) {
    NodePtr n = box(std::move(cls));
    n->spans.push_back({content, style, "", 0});
    n->lineHeight = lineHeight;
    n->shrink = 1;
    return n;
}
NodePtr paragraph(std::string cls, std::initializer_list<Span> spans, float lineHeight) {
    NodePtr n = box(std::move(cls));
    n->spans.assign(spans.begin(), spans.end());
    n->lineHeight = lineHeight;
    return n;
}
template <class... Children>
NodePtr with(NodePtr parent, Children&&... children) {
    (parent->add(std::forward<Children>(children)), ...);
    return parent;
}

NodePtr icon(const char* path, float size, Color color, bool filled = false, float degrees = 0) {
    NodePtr n = box("svg");
    n->width = n->height = size;
    n->shrink = 0;
    n->draw = [=](Painter& p, const Box& b) { p.icon(path, b.x, b.y, size, color, filled, degrees); };
    return n;
}
NodePtr microsoftMark(float size) {
    NodePtr n = box("svg");
    n->width = n->height = size;
    n->shrink = 0;
    n->draw = [size](Painter& p, const Box& b) {
        const float x = std::round(b.x), y = std::round(b.y), u = size / 23;
        p.rect({x + u, y + u, 10 * u, 10 * u}, rgb(0xf25022));
        p.rect({x + 12 * u, y + u, 10 * u, 10 * u}, rgb(0x7fba00));
        p.rect({x + u, y + 12 * u, 10 * u, 10 * u}, rgb(0x00a4ef));
        p.rect({x + 12 * u, y + 12 * u, 10 * u, 10 * u}, rgb(0xffb900));
    };
    return n;
}
NodePtr dot(Color color, float alpha = 1) {
    NodePtr n = box(color == kGreen ? "span.dot.good" : color == kAmber ? "span.dot.warn" : "span.dot");
    n->width = n->height = 8;
    n->shrink = 0;
    frame(*n, color, 4);
    n->opacity = alpha;
    return n;
}

}  // namespace

struct Views {
    NativeUi& ui;
    const json& state;

    [[nodiscard]] bool over(const std::string& id) const { return ui.hovered_ == id; }
    void clickable(Node& n, const std::string& id, std::function<void()> fn) const {
        n.id = id;
        n.click = std::move(fn);
        n.focusable = true;
    }
    void send(Node& n, const std::string& id, const std::string& method, json params = json::object()) const {
        NativeUi* target = &ui;
        clickable(n, id, [target, method, params] { target->call(method, params); });
    }
    NodePtr spinner(float size, Color color) const {
        ui.animating_ = !ui.frozen;
        return icon(kSpinner, size, color, false, ui.frozen ? 0 : static_cast<float>(std::fmod(ui.now_ * 400.0, 360.0)));
    }
    float pulse() const {
        ui.animating_ = !ui.frozen;
        return ui.frozen ? 1.0f : 0.675f + 0.325f * static_cast<float>(std::cos(ui.now_ * 6.283185307 / 1.6));
    }

    // ---- .btn
    enum Kind { Plain, Brand, Text, Danger, Installed, Play, OnCrimson, Microsoft };
    enum Size { Normal, Small, Large };
    struct Look {
        Kind kind = Plain;
        Size size = Normal;
        bool disabled = false;
    };
    NodePtr button(const std::string& id, Look look, const char* glyph, const std::string& label, std::function<void()> fn, bool spinning = false) const {
        std::string cls = "button.btn";
        Color bg = kPanel2, ink = kText, lip = 0;
        float lipHeight = 0;
        const bool hot = !look.disabled && over(id);
        if (hot) bg = kPanel3;
        switch (look.kind) {
            case Brand: cls += ".brand", bg = hot ? kBrandHover : kBrand, ink = kWhite, lip = kBrandDark, lipHeight = 5; break;
            case Text: cls += ".text", bg = hot ? kPanel2 : 0, ink = hot ? kText : kPink; break;
            case Danger: cls += ".danger", ink = kRed; break;
            case Installed: cls += ".installed", ink = kMuted; break;
            case Play: cls += ".play", bg = hot ? kBrandHover : kBrand, ink = kWhite, lip = kBrandDark, lipHeight = 10; break;
            case OnCrimson: cls += ".on-crimson"; break;
            case Microsoft: cls += ".microsoft", bg = hot ? rgb(0xf0eaea) : kWhite, ink = rgb(0x1a0d0f), lip = rgb(0xab9e9f), lipHeight = 6; break;
            case Plain: break;
        }
        NodePtr n = row(cls, 8);
        n->justify = Justify::Center;
        n->shrink = 0;
        float textSize = 14;
        n->height = 40;
        pad(*n, 0, 18);
        if (look.size == Small) n->height = 36, pad(*n, 0, 14), textSize = 13, cls += ".small", lipHeight = lipHeight > 0 ? 4.0f : 0.0f;
        if (look.size == Large) n->height = 48, pad(*n, 0, 24), textSize = 15, cls += ".large";
        if (look.kind == Microsoft) n->height = 60, textSize = 16;
        n->cls = cls;
        n->pad[2] += lipHeight;
        n->background = ui.fade(id, bg);
        n->lip = look.disabled ? 0 : lipHeight;
        n->lipColor = lip;
        if (look.disabled && look.kind != Installed) n->opacity = 0.55f;
        if (glyph != nullptr) {
            const float size = look.kind == Microsoft || look.size == Large ? 18.0f : look.size == Small ? 14.0f : 15.0f;
            if (spinning) n->add(spinner(size, ink));
            else if (glyph == kMicrosoftGlyph) n->add(microsoftMark(size));
            else n->add(icon(glyph, size, ink, glyph == kPlay));
        }
        if (!label.empty()) {
            NodePtr words = text("", label, font(textSize, ink, 600));
            words->nowrap = true;
            words->shrink = 0;
            n->add(std::move(words));
        }
        if (!look.disabled && fn) clickable(*n, id, std::move(fn));
        else n->id = id;
        return n;
    }
    static constexpr const char* kMicrosoftGlyph = "microsoft";

    std::function<void()> calling(const std::string& method, json params = json::object()) const {
        NativeUi* target = &ui;
        return [target, method, params] { target->call(method, params); };
    }
    std::function<void()> copying(const std::string& value, const std::string& id) const {
        NativeUi* target = &ui;
        return [target, value, id] { target->copy(value, id); };
    }
    NodePtr copyButton(const std::string& id, const std::string& value, const std::string& label) const {
        const bool done = ui.copied_ == id;
        return button(id, {Plain, Small}, done ? kCheck : kCopy, done ? "Copied" : label, copying(value, id));
    }

    static NodePtr buttonRow(float top = 14) {
        NodePtr n = row("div.btn-row", 8);
        n->wrap = true;
        n->rowGap = 8;
        n->margin[0] = top;
        return n;
    }
    static NodePtr card(std::string cls) {
        NodePtr n = column(std::move(cls));
        frame(*n, kPanel, 12, kLine);
        pad(*n, 20);
        return n;
    }
    static NodePtr h2(const std::string& title, float below = 14) {
        NodePtr n = text("h2", title, font(15, kText, 700));
        n->margin[2] = below;
        return n;
    }

    NodePtr avatar(const json& account, float size) const {
        const std::string uri = str(account, "avatar");
        NodePtr n = box(uri.empty() ? "span.avatar-fallback" : "img.avatar-img");
        n->width = n->height = size;
        n->shrink = 0;
        const float radius = std::round(size * 0.18f);
        frame(*n, kPanel2, radius);
        if (!uri.empty()) {
            const sk::Image* picture = ui.picture(uri);
            n->draw = [picture, radius](Painter& p, const Box& b) { p.image(picture, {std::round(b.x), std::round(b.y), b.w, b.h}, radius, true, false); };
        } else {
            std::string initials = str(account, "name").substr(0, 2);
            for (char& c : initials) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            n->align = Align::Center;
            n->justify = Justify::Center;
            n->add(text("", initials, font(std::round(size * 0.38f), kText, 800, 0.5f)));
        }
        return n;
    }

    NodePtr errorCard(const json& error, const std::string& id, const std::string& retryLabel, std::function<void()> retry) const {
        const std::string code = str(error, "code"), message = str(error, "message");
        const ErrorMeta meta = describeError(code, message);
        NodePtr n = row("div.admonition.error", 12, Align::Stretch);
        frame(*n, rgb(0x2a0d12), 0);
        n->borderSide[3] = 4;
        n->sideColor = kBrand;
        pad(*n, 14, 16);
        NodePtr mark = column("span.admonition-icon");
        mark->margin[0] = 1;
        mark->shrink = 0;
        mark->add(icon(kAlert, 20, kRed));
        NodePtr body = column("div.admonition-body");
        body->grow = 1;
        body->minWidth = 0;
        body->add(text("div.admonition-title", meta.title, font(14, kText, 700)));
        NodePtr words = text("p", meta.description, font(13, rgb(0xd9c3c6)), 13 * 1.55f);
        words->margin[0] = 4;
        body->add(std::move(words));
        NodePtr buttons = buttonRow(10);
        if (retry) buttons->add(button(id + ".retry", {Plain, Small}, nullptr, retryLabel, std::move(retry)));
        if (!meta.actionUrl.empty()) buttons->add(button(id + ".action", {Plain, Small}, kExternal, meta.actionLabel, calling("openUrl", {{"url", meta.actionUrl}})));
        const bool done = ui.copied_ == id + ".copy";
        buttons->add(button(id + ".copy", {Text, Small}, kCopy, done ? "Copied" : "Copy details",
                            copying("Falcon Launcher error [" + (code.empty() ? std::string("unknown") : code) + "]: " + (message.empty() ? meta.description : message), id + ".copy")));
        body->add(std::move(buttons));
        return with(std::move(n), std::move(mark), std::move(body));
    }

    // ---- title bar: nothing but the window's buttons (the empty rest of it drags the window)
    NodePtr titleBar(bool maximize) const {
        NodePtr bar = row("header.titlebar", 0, Align::Stretch);
        bar->height = 44;
        bar->shrink = 0;
        bar->justify = Justify::End;
        const auto windowButton = [&](const std::string& id, const char* glyph, const std::string& title, bool close) {
            NodePtr b = column(close ? "button.win-btn.close" : "button.win-btn");
            b->width = 48;
            b->align = Align::Center;
            b->justify = Justify::Center;
            const bool hot = over(id);
            b->background = ui.fade(id, hot ? (close ? kBrand : kPanel2) : 0);
            b->add(icon(glyph, 16, hot ? kWhite : kMuted));
            send(*b, id, id);
            b->focusable = false;
            b->title = title;
            return b;
        };
        bar->add(windowButton("minimize", kMinus, "Minimize", false));
        if (maximize) bar->add(windowButton("maximize", kSquare, "Maximize", false));
        bar->add(windowButton("close", kCross, "Close", true));
        return bar;
    }

    // ---- sidebar
    NodePtr navButton(const std::string& page, const std::string& label, const char* glyph, bool live) const {
        const bool active = ui.page_ == page;
        const std::string id = "nav." + page;
        const bool hot = over(id);
        NodePtr n = row(active ? "button.nav-btn.active" : "button.nav-btn", 14);
        n->height = 48;
        pad(*n, 0, 16, 0, active ? 12.0f : 16.0f);
        if (active) n->borderSide[3] = 4, n->sideColor = kBrand;
        const Color ink = active ? kKnob : hot ? kText : kMuted;
        n->background = ui.fade(id, active ? kPanel : hot ? kPanel : 0);
        n->add(icon(glyph, 20, ink, true));
        NodePtr words = text("span.nav-label", label, font(15, ink, 600));
        words->nowrap = true;
        words->shrink = 0;
        n->add(std::move(words));
        if (live) {
            NodePtr mark = dot(kGreen, pulse());
            mark->cls = "span.nav-live";
            mark->autoLeft = true;
            n->add(std::move(mark));
        }
        NativeUi* target = &ui;
        clickable(*n, id, [target, page] { target->go(page); });
        return n;
    }
    NodePtr sidebar() const {
        const json& account = at(state, "account");
        const bool running = str(at(state, "game"), "status") == "running";
        NodePtr n = column("nav.sidebar", 32);
        n->width = 232;
        n->shrink = 0;
        n->background = kRail;
        pad(*n, 24, 16, 16, 16);
        NodePtr mark = row("div.sidebar-mark", 12);
        pad(*mark, 0, 8);
        mark->add(picture(Picture::Icon, 40));
        mark->add(picture(Picture::Wordmark, 18));
        n->add(std::move(mark));
        n->add(with(column("div.sidebar-group", 8), navButton("home", "Play", kNavPlay, running), navButton("mods", "Mods", kNavMods, false), navButton("shaders", "Shaders", kNavShaders, false),
                    navButton("logs", "Logs", kNavLogs, false), navButton("settings", "Settings", kNavSettings, false)));
        if (account.contains("name")) {
            const bool hot = over("account") || ui.accountOpen_;
            NodePtr b = row(ui.accountOpen_ ? "button.avatar-btn.open" : "button.avatar-btn", 12);
            pad(*b, 12);
            b->background = ui.fade("account", hot ? kPanel2 : kPanel);
            b->add(avatar(account, 40));
            NodePtr lines = column("div", 2);
            lines->minWidth = 0;
            NodePtr name = text("span.avatar-name", str(account, "name"), font(14, kText, 600));
            name->ellipsis = name->nowrap = true;
            lines->add(std::move(name));
            lines->add(text("span", flag(account, "owns") ? "Signed in" : "No Java Edition", font(12, kMuted)));
            b->add(std::move(lines));
            NativeUi* target = &ui;
            clickable(*b, "account", [target] {
                target->accountOpen_ = !target->accountOpen_;
                target->dirty_ = true;
            });
            NodePtr foot = column("div.account-menu");
            foot->autoTop = true;
            foot->add(std::move(b));
            n->add(std::move(foot));
        }
        return n;
    }

    // The account menu, above everything. `anchor` is the box of div.account-menu.
    NodePtr popover() const {
        const json& account = at(state, "account");
        NodePtr n = column("div.popover");
        n->background = kPanel2;
        pad(*n, 6);
        n->id = "popover";
        NodePtr head = row("div.popover-head", 10);
        pad(*head, 9, 10, 11, 10);
        head->margin[2] = 4;
        head->borderSide[2] = 1;
        head->sideColor = kLine;
        NodePtr who = column("div.popover-who");
        who->minWidth = 0;
        NodePtr name = text("strong", str(account, "name"), font(14, kText, 650));
        name->ellipsis = name->nowrap = true;
        who->add(std::move(name));
        NodePtr game = text("span", "Minecraft: Java Edition", font(12, kMuted));
        game->margin[0] = 2, game->margin[2] = 1;  // (its line is as tall as the menu's, not its own)
        who->add(std::move(game));
        head->add(avatar(account, 40));
        head->add(std::move(who));
        n->add(std::move(head));
        const auto item = [&](const std::string& id, const char* glyph, const std::string& label, bool danger, std::function<void()> fn) {
            NodePtr b = row(danger ? "button.popover-item.danger" : "button.popover-item", 10);
            pad(*b, 9, 10);
            const bool hot = over(id);
            frame(*b, ui.fade(id, hot ? kPanel3 : 0), 8);
            const Color ink = danger ? kRed : hot ? kText : kText2;
            b->add(icon(glyph, 15, ink));
            b->add(text("", label, font(13, ink, 600)));
            clickable(*b, id, std::move(fn));
            return b;
        };
        const bool done = ui.copied_ == "popover.copy";
        n->add(item("popover.copy", done ? kCheck : kCopy, done ? "Copied" : "Copy account ID", false, copying(dashedUuid(str(account, "uuid")), "popover.copy")));
        NativeUi* target = &ui;
        n->add(item("popover.signout", kSignOut, "Sign out", true, [target] {
            target->accountOpen_ = false;
            target->call("signOut", json::object());
        }));
        return n;
    }

    // ---- home
    NodePtr notice(const std::string& title, NodePtr words, NodePtr buttons) const {
        NodePtr n = column("section.notice.card", 12);
        frame(*n, kPanel, 12, kLine);
        pad(*n, 34, 30);
        n->maxWidth = 560;
        n->align = Align::Center;
        n->self = Align::Center;
        NodePtr mark = column("span.notice-icon");
        mark->width = mark->height = 52;
        mark->align = Align::Center;
        mark->justify = Justify::Center;
        frame(*mark, rgb(0x3d141b), 14);
        mark->add(icon(kShield, 22, kPink));
        NodePtr heading = text("h2", title, ::launcher::ui::heading(22, kText));
        heading->margin[0] = 2;
        heading->textAlign = TextAlign::Center;
        words->textAlign = TextAlign::Center;
        words->self = Align::Stretch;
        buttons->justify = Justify::Center;
        buttons->margin[0] = 8;
        return with(std::move(n), std::move(mark), std::move(heading), std::move(words), std::move(buttons));
    }

    NodePtr bar(float fraction) const {
        if (fraction < 0) ui.animating_ = !ui.frozen;
        return blocks(20, fraction, ui.now_, ui.frozen);
    }

    static NodePtr definition(const std::string& term, NodePtr value) {
        NodePtr n = column("div");
        NodePtr dt = text("dt", upper(term), font(11, kMuted, 600, 0.77f));
        dt->margin[2] = 4;
        n->add(std::move(dt));
        n->add(std::move(value));
        return n;
    }
    static std::string upper(std::string s) {
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    }
    static NodePtr path(std::string cls, const std::string& value) {
        NodePtr n = text(std::move(cls), value, mono(12, kText2));
        n->breakAll = true;
        return n;
    }

    static NodePtr page(std::string cls, float maxWidth = 1120) {
        NodePtr n = column(std::move(cls), 18);
        pad(*n, 4, 20, 24, 32);
        n->maxWidth = maxWidth;
        n->centerX = true;
        return n;
    }
    NodePtr centered() const {
        NodePtr n = page("div.page.centered");
        pad(*n, 24);
        n->align = Align::Center;
        n->justify = Justify::Center;
        n->minHeight = ui.height_ - 44;
        return n;
    }

    NodePtr home() const {
        const json& account = at(state, "account");
        if (!account.contains("name")) return box("div");
        if (!flag(account, "owns")) {
            const std::string name = str(account, "name");
            NodePtr words = paragraph("p",
                                      {{"Falcon starts only for accounts that own ", font(13.5f, kText2), "", 0}, {"Minecraft: Java Edition", font(13.5f, kText, 650), "strong", 0},
                                       {". You are signed in as ", font(13.5f, kText2), "", 0}, {name.empty() ? "this account" : name, font(13.5f, kText, 650), "strong", 0},
                                       {", which does not.", font(13.5f, kText2), "", 0}},
                                      13.5f * 1.55f);
            NodePtr buttons = buttonRow();
            buttons->add(button("buy", {Brand}, kExternal, "Get Minecraft", calling("openUrl", {{"url", "https://www.minecraft.net/store/minecraft-java-bedrock-edition-pc"}})));
            buttons->add(button("recheck", {Plain}, nullptr, "Check again", calling("recheck")));
            buttons->add(button("otherAccount", {Text}, nullptr, "Use another account", calling("signOut")));
            return with(centered(), notice("Minecraft: Java Edition not found", std::move(words), std::move(buttons)));
        }
        if (!flag(account, "hasProfile")) {
            NodePtr words = text("p", "This account owns the game but has no Minecraft profile yet. Pick a player name on minecraft.net, then check again.", font(13.5f, kText2), 13.5f * 1.55f);
            NodePtr buttons = buttonRow();
            buttons->add(button("choose", {Brand}, kExternal, "Choose a name", calling("openUrl", {{"url", "https://www.minecraft.net/msaprofile/mygames/editprofile"}})));
            buttons->add(button("recheck", {Plain}, nullptr, "Check again", calling("recheck")));
            return with(centered(), notice("Choose your player name", std::move(words), std::move(buttons)));
        }

        // The picture fills the page down to the bar: what is happening on the left of it, the Play button on the right.
        const json& game = at(state, "game");
        const std::string status = str(game, "status"), label = str(game, "label");
        const bool working = status == "working", running = status == "running", missing = status == "missing";
        const double done = num(game, "done"), total = num(game, "total");
        const bool known = working && total > 0;
        const float fraction = running ? 1.0f : !working ? 0.0f : known ? static_cast<float>(std::min(1.0, done / total)) : -1.0f;
        std::string said = running ? "Falcon is running" : working ? (label.empty() ? "Working\xe2\x80\xa6" : label) : missing ? "Not installed yet: about 400 MB, downloaded once" : "Ready to play";
        if (known) said += "  " + (str(game, "phase") == "extract" ? std::to_string(std::llround(done)) + " of " + std::to_string(std::llround(total)) + " files" : formatBytes(done) + " of " + formatBytes(total));

        NodePtr hero = column("header.hero", 16);
        hero->grow = 1;
        hero->basis = 0;
        hero->minHeight = 0;
        hero->clipChildren = true;
        hero->align = Align::Start;
        pad(*hero, 48);
        hero->draw = [](Painter& p, const Box& b) { drawPicture(p, Picture::Landscape, {std::round(b.x), std::round(b.y), std::round(b.w), std::round(b.h)}, 0.5f, 1.0f); };
        hero->add(picture(Picture::Wordmark, 60));
        NodePtr tagline = text("p", "Minecraft, rebuilt in C++.", font(18, kText));
        tagline->margin[0] = 8;
        hero->add(std::move(tagline));

        NodePtr progress = column("div.status", 8);
        progress->grow = 1;
        progress->basis = 0;
        progress->minWidth = 0;
        NodePtr words = row("div.status-line", 12);
        words->height = 20;
        NodePtr line = text("span", said, font(13, kMuted));
        line->nowrap = line->ellipsis = true;
        line->minWidth = 0;
        words->add(std::move(line));
        if (working) {
            NodePtr cancel = button("cancelLaunch", {Text, Small}, nullptr, "Cancel", calling("cancelLaunch"));
            cancel->height = 20;
            cancel->pad[0] = cancel->pad[2] = 0;
            cancel->autoLeft = true;
            words->add(std::move(cancel));
        }
        progress->add(std::move(words));
        progress->add(bar(fraction));

        NodePtr play = column("button.btn.play");
        play->width = 280;
        play->height = 72;
        play->shrink = 0;
        play->align = Align::Center;
        play->justify = Justify::Center;
        const bool busy = working || running;
        const bool hot = !busy && over("launch");
        play->background = ui.fade("launch", hot ? kBrandHover : kBrand);
        play->lip = 10;
        play->lipColor = kBrandDark;
        play->pad[2] = 8;
        NodePtr word = text("", running ? "RUNNING" : working ? "LOADING" : missing ? "INSTALL" : "PLAY", heading(30, kWhite, 1.8f));
        word->nowrap = true;
        play->add(std::move(word));
        if (busy) play->id = "launch";
        else clickable(*play, "launch", calling("launch"));

        NodePtr foot = row("div.bar", 24);
        foot->shrink = 0;
        foot->add(std::move(progress));
        foot->add(std::move(play));

        NodePtr n = column("div.page.home", 20);
        pad(*n, 0, 12, 24, 24);
        n->height = ui.height_ - 44;
        n->add(std::move(hero));
        if (const json& error = at(game, "error"); !error.empty()) n->add(errorCard(error, "gameError", "Try again", calling("launch")));
        n->add(std::move(foot));
        return n;
    }

    // ---- the band that opens the other pages
    static NodePtr pageHead(const std::string& title, const std::string& words, NodePtr action = nullptr) {
        NodePtr n = row("header.page-head", 18);
        n->justify = Justify::Between;
        NodePtr lines = column("div", 8);
        lines->minWidth = 0;
        lines->add(text("h1", upper(title), heading(28, kText, 1.7f)));
        lines->add(text("p", words, font(14, kMuted), 14 * 1.45f));
        n->add(std::move(lines));
        if (action) {
            NodePtr actions = row("div.page-head-actions", 8);
            actions->shrink = 0;
            actions->add(std::move(action));
            n->add(std::move(actions));
        }
        return n;
    }

    // ---- settings
    NodePtr toggle(const std::string& id, bool on, const std::string& key) const {
        const bool sent = key == "keepOpen" ? on : !on;  // (that switch shows the opposite of what it sets)
        NodePtr n = box("label.switch-wrap");
        n->width = 64;
        n->height = 32;
        const Color track = ui.fade(id, on ? kBrand : kOff);
        n->draw = [track, on](Painter& p, const Box& b) {
            const float x = std::round(b.x), y = std::round(b.y);
            p.rect({x, y, 64, 32}, track);
            p.rect({x + (on ? 36.0f : 4.0f), y + 4, 24, 24}, kKnob);
        };
        send(*n, id, "setSetting", {{"key", key}, {"value", sent}});
        NodePtr control = column("div.setting-control");
        control->height = 32;
        control->add(std::move(n));
        return control;
    }
    static NodePtr settingRow(NodePtr words, NodePtr control) {
        NodePtr n = row("div.setting", 20);
        n->justify = Justify::Between;
        pad(*n, 14, 0);
        n->borderSide[0] = 1;
        n->sideColor = kLine;
        control->shrink = 0;
        return with(std::move(n), std::move(words), std::move(control));
    }
    static NodePtr settingText(const std::string& title, const std::string& description) {
        NodePtr n = column("div.setting-text");
        n->minWidth = 0;
        n->add(text("div.setting-title", title, font(14, kText, 600)));
        if (!description.empty()) {
            NodePtr d = text("div.setting-desc", description, font(12.5f, kMuted));
            d->margin[0] = 2;
            n->add(std::move(d));
        }
        return n;
    }
    static NodePtr settingCard(const std::string& title, std::vector<NodePtr> rows) {
        NodePtr n = card("section.card");
        n->add(h2(title));
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (i == 0) rows[i]->borderSide[0] = 0, rows[i]->pad[0] = 2;
            if (i + 1 == rows.size()) rows[i]->pad[2] = 0;
            n->add(std::move(rows[i]));
        }
        return n;
    }
    static std::vector<NodePtr> rows(NodePtr a, NodePtr b = nullptr) {
        std::vector<NodePtr> out;
        out.push_back(std::move(a));
        if (b) out.push_back(std::move(b));
        return out;
    }

    NodePtr settings() const {
        const json& app = at(state, "app");
        const json& account = at(state, "account");
        const json& values = at(state, "settings");
        NodePtr n = page("div.page.narrow", 780);
        n->add(pageHead("Settings", "How the game starts, where the files are, and the account."));
        n->add(settingCard("Game", rows(settingRow(settingText("Fullscreen", "Start the game in fullscreen."), toggle("fullscreen", flag(values, "fullscreen"), "fullscreen")),
                                        settingRow(settingText("VSync", "Match the frame rate to your screen."), toggle("vsync", flag(values, "vsync"), "vsync")))));
        n->add(settingCard("Launcher", rows(settingRow(settingText("Update Falcon automatically", "Check GitHub at startup and install verified updates for the launcher and bundled client."),
                                                      toggle("autoUpdate", flag(values, "autoUpdate"), "autoUpdate")),
                                           settingRow(settingText("Minimise the launcher", "Get this window out of the way once the game starts. It comes back when you close the game."),
                                                      toggle("closeLauncher", !flag(values, "keepOpen"), "keepOpen")))));
        const auto open = [&](const std::string& id, const std::string& which) { return with(column("div.setting-control"), button(id, {Plain, Small}, kFolder, "Open", calling("openFolder", {{"which", which}}))); };
        const std::string gameStatus = str(at(state, "game"), "status") == "missing" ? "Not downloaded yet. " : "";
        n->add(settingCard("Files", rows(settingRow(settingText("Game files", gameStatus + str(app, "gameDir")), open("openFiles", "game")),
                                         settingRow(settingText("Client logs", "What the game did: latest.log while it runs, then a file named by the time it started."), open("openLogs", "logs")))));
        if (account.contains("name") && flag(account, "hasProfile")) {
            NodePtr who = row("div.setting-who", 12);
            who->minWidth = 0;
            who->add(avatar(account, 40));
            who->add(settingText(str(account, "name"), "Signed in with Microsoft"));
            n->add(settingCard("Account", rows(settingRow(std::move(who), with(row("div.setting-control"), button("signOut", {Danger, Small}, kSignOut, "Sign out", calling("signOut")))))));
        }
        NodePtr version = text("span.muted", "Minecraft \037" + str(app, "gameVersion"), font(14, kMuted));
        n->add(settingCard("About", rows(settingRow(settingText("Falcon Launcher", "Version " + str(app, "version") + (flag(app, "mock") ? " \xc2\xb7 demo mode" : "")), std::move(version)))));
        return n;
    }

    // ---- logs
    NodePtr logs() const {
        NodePtr n = page("div.page");
        n->add(pageHead("Logs", "What Falcon did: the newest lines are at the bottom. This page follows the log while the game runs."));
        NodePtr c = card("section.card.logs");
        c->gap = 14;
        NodePtr head = row("div.logs-bar", 12);
        head->justify = Justify::Between;
        head->add(h2("Client log", 0));
        NodePtr buttons = buttonRow(0);
        NativeUi* target = &ui;
        buttons->add(button("logRefresh", {Plain, Small}, kRefresh, "Refresh", [target] { target->logNext_ = 0; }));
        const bool done = ui.copied_ == "logCopy";
        buttons->add(button("logCopy", {Plain, Small}, done ? kCheck : kCopy, done ? "Copied" : "Copy", copying(ui.log_, "logCopy")));
        buttons->add(button("logFolder", {Plain, Small}, kFolder, "Open folder", calling("openFolder", {{"which", "logs"}})));
        head->add(std::move(buttons));
        NodePtr view = column("pre.log-view");
        view->height = std::max(200.0f, ui.height_ - 268);
        view->clipChildren = true;
        view->id = "log";
        frame(*view, kInset, 10, kLine);
        pad(*view, 14, 16);
        std::string shown = ui.log_.empty() ? (ui.logLoaded_ ? "The log is empty." : "Loading\xe2\x80\xa6") : ui.log_;
        while (!shown.empty() && shown.back() == '\n') shown.pop_back();
        NodePtr words = text("", shown, mono(12, rgb(0xd8c4c7)), 12 * 1.65f);
        words->keepNewlines = true;
        words->shrink = 0;
        view->add(std::move(words));
        c->add(std::move(head));
        c->add(std::move(view));
        n->add(std::move(c));
        return n;
    }

    // ---- mods and shaders
    NodePtr admonition(const std::string& title, NodePtr body) const {
        NodePtr n = row("div.admonition.warn", 12, Align::Stretch);
        frame(*n, rgb(0x241811), 12, rgb(0x6e4a20));
        pad(*n, 14, 16);
        NodePtr mark = column("span.admonition-icon");
        mark->margin[0] = 1;
        mark->shrink = 0;
        mark->add(icon(kShield, 20, kAmber));
        NodePtr words = column("div.admonition-body");
        words->grow = 1;
        words->minWidth = 0;
        words->add(text("div.admonition-title", title, font(14, kText, 700)));
        body->margin[0] = 4;
        words->add(std::move(body));
        return with(std::move(n), std::move(mark), std::move(words));
    }

    NodePtr search(const std::string& id, const NativeUi::SearchField& field, const std::string& placeholder) const {
        const bool focused = ui.focused_ == id;
        NodePtr n = row("label.search", 9);
        n->grow = 1;
        n->basis = 240;
        n->minWidth = 180;
        n->height = 38;
        pad(*n, 0, 12);
        frame(*n, kInset, 9, focused ? kBrand : kLine2);
        n->id = id;
        n->focusable = true;
        n->add(icon(kSearch, 15, focused ? kText2 : kMuted));
        NodePtr input = box("input");
        input->grow = 1;
        input->margin[3] = 2;  // (a text field's own padding)
        input->basis = 0;
        input->height = 36;
        const bool caretShown = focused && (ui.frozen || std::fmod(ui.now_, 1.06) < 0.53);
        if (focused) ui.animating_ = !ui.frozen;
        const std::string value = field.text;
        const std::size_t caret = field.caret, anchor = field.anchor;
        Fonts* fonts = &ui.fonts_;
        input->draw = [=](Painter& p, const Box& b) {
            const TextStyle style = value.empty() ? font(13.5f, kMuted) : font(13.5f, kText);
            const Face& face = fonts->face(style);
            const float baseline = b.y + std::floor((b.h - face.ascent - face.descent) / 2) + face.ascent;
            const auto at_ = [&](std::size_t i) { return fonts->shape(style, std::string_view(value).substr(0, i)).width; };
            const float scroll = std::max(0.0f, at_(caret) - b.w + 1);
            p.save();
            p.clip(b);
            if (focused && caret != anchor) p.rect({b.x + at_(std::min(caret, anchor)) - scroll, b.y + 8, at_(std::max(caret, anchor)) - at_(std::min(caret, anchor)), b.h - 16}, kBrand);
            p.text(style, value.empty() ? std::string_view(placeholder) : std::string_view(value), b.x - scroll, baseline);
            if (caretShown) p.rect({std::floor(b.x + at_(caret) - scroll), baseline - face.ascent, 1, face.ascent + face.descent}, kText);
            p.restore();
        };
        n->add(std::move(input));
        return n;
    }

    static NodePtr status(const std::string& words, NodePtr mark = nullptr) {
        NodePtr n = row("div.list-status", 9);
        n->justify = Justify::Center;
        n->radius = 12;
        n->borderWidth = 1;
        n->borderColor = kLine2;
        n->dashed = true;
        pad(*n, 26);
        if (mark) n->add(std::move(mark));
        NodePtr t = text("", words, font(13, kMuted));
        t->textAlign = TextAlign::Center;
        n->add(std::move(t));
        return n;
    }

    // The icon of a listing: a picture, the demo mode's made-up SVG, or a placeholder.
    NodePtr listingIcon(const std::string& cls, const std::string& uri, const char* placeholder, bool blocked) const {
        NodePtr n = box(cls);
        n->width = n->height = 64;
        n->shrink = 0;
        if (!blocked) frame(*n, kPanel2, 0);
        else n->pad[0] = n->pad[1] = n->pad[2] = n->pad[3] = 1;  // (the border, which is faded and greyed with the picture)
        if (uri.rfind("data:image/svg+xml", 0) == 0) {
            const std::string svg = dataUriBytes(uri);
            const std::size_t fill = svg.find("fill=\"#"), letter = svg.find("</text>");
            const Color color = fill == std::string::npos ? kPanel2 : rgb(static_cast<std::uint32_t>(std::strtoul(svg.c_str() + fill + 7, nullptr, 16)));
            const std::string glyph = letter == std::string::npos || letter == 0 ? "" : svg.substr(letter - 1, 1);
            Fonts* fonts = &ui.fonts_;
            n->draw = [color, glyph, blocked, fonts](Painter& p, const Box& b) {
                const float x = std::round(b.x), y = std::round(b.y);
                const auto gray = [](Color c) {
                    const auto v = static_cast<Color>(0.2126f * static_cast<float>((c >> 16) & 255) + 0.7152f * static_cast<float>((c >> 8) & 255) + 0.0722f * static_cast<float>(c & 255) + 0.5f);
                    return 0xff000000u | (v << 16) | (v << 8) | v;
                };
                if (blocked) {
                    p.layer(0.5f);
                    p.rect({x, y, 64, 64}, gray(kPanel2), 12);
                    p.border({x, y, 64, 64}, (gray(kLine) & 0xffffffu) | (kLine & 0xff000000u), 1, 12);
                }
                p.save();
                p.clip({x + 1, y + 1, 62, 62}, 11);
                p.rect({x + 1, y + 1, 62, 62}, blocked ? gray(color) : color, 14 * 62.0f / 64);
                TextStyle style = font(34 * 62.0f / 64, kWhite, 700);
                style.arial = true;
                p.text(style, glyph, x + 32 - fonts->shape(style, glyph).width / 2, y + 1 + 44 * 62.0f / 64);
                p.restore();
                if (blocked) p.restore();
            };
        } else if (!uri.empty()) {
            const sk::Image* image = ui.picture(uri);
            n->draw = [image, blocked](Painter& p, const Box& b) { p.image(image, {std::round(b.x) + 1, std::round(b.y) + 1, 62, 62}, 11, false, true, blocked, blocked ? 0.5f : 1.0f); };
        } else {
            n->cls += ".placeholder";
            n->align = Align::Center;
            n->justify = Justify::Center;
            n->add(icon(placeholder, 26, rgb(0xb0757d)));
        }
        return n;
    }

    static NodePtr listing(const std::string& cls, bool blocked, Color border) {
        NodePtr n = row(cls, 14);
        frame(*n, blocked ? rgb(0x211014) : kPanel, 0, border);
        pad(*n, 14);
        return n;
    }
    static NodePtr head(const std::string& prefix, const std::string& title, const std::string& author, Color titleColor) {
        NodePtr n = row("div." + prefix + "-head", 10, Align::Start);
        n->wrap = true;
        n->rowGap = 4;
        n->add(text("span." + prefix + "-title", title, font(15, titleColor, 700)));
        if (!author.empty()) {
            NodePtr by = text("span." + prefix + "-author", "by \037" + author, font(12.5f, kMuted));
            by->margin[0] = 3;  // (on the title's baseline)
            n->add(std::move(by));
        }
        return n;
    }
    static NodePtr description(const std::string& cls, const std::string& words) {
        NodePtr n = text(cls, words, font(13, kText2), 13 * 1.55f);
        n->clamp = 2;
        n->margin[0] = 3;
        n->margin[2] = 7;
        return n;
    }
    static NodePtr meta(const std::string& cls) {
        NodePtr n = row(cls, 10);
        n->wrap = true;
        n->rowGap = 6;
        return n;
    }
    NodePtr downloads(const std::string& count) const { return with(row("span", 5), icon(kDownload, 13, kMuted), text("", count + "\037 downloads", font(12, kMuted))); }
    static NodePtr chip(const std::string& words, bool iris = false) {
        NodePtr n = row(iris ? "span.chip.iris" : "span.chip", 0);
        pad(*n, 2, 9);
        frame(*n, iris ? rgb(0x1f2a3a) : rgb(0x2b151b), 11, iris ? rgb(0x354b6b) : kLine);
        n->add(text("", words, font(11.5f, iris ? rgb(0xb8d0f0) : rgb(0xe3c8cc), 600)));
        return n;
    }
    static NodePtr listingAction(const std::string& cls) {
        NodePtr n = column(cls, 6);
        n->align = Align::End;
        n->minWidth = 112;
        n->shrink = 0;
        return n;
    }

    NodePtr modCard(const json& hit) const {
        const json& mods = at(state, "mods");
        const std::string id = str(hit, "projectId");
        const json& installed = at(at(mods, "installed"), id.c_str());
        const std::string busy = str(at(mods, "busy"), id.c_str());
        const bool blocked = flag(hit, "blocked");
        NodePtr n = listing(blocked ? "li.mod.blocked" : "li.mod", blocked, blocked ? rgb(0x6e2029) : kLine);
        n->add(listingIcon("img.mod-icon", str(hit, "icon"), kBox, blocked));
        NodePtr words = column("div.mod-text");
        words->grow = 1;
        words->basis = 0;
        words->minWidth = 0;
        words->add(head("mod", str(hit, "title"), str(hit, "author"), blocked ? kText2 : kText));
        words->add(description("p.mod-desc", str(hit, "description")));
        NodePtr facts = meta("div.mod-meta");
        facts->add(downloads(formatCount(num(hit, "downloads"))));
        const json& categories = at(hit, "categories");
        for (std::size_t i = 0; categories.is_array() && i < categories.size() && i < 4; ++i) {
            std::string name = categories[i].get<std::string>();
            if (!name.empty()) name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
            facts->add(chip(name));
        }
        words->add(std::move(facts));
        const auto problem = [](const std::string& message) {
            NodePtr e = text("div.mod-error", message, font(12.5f, kRed), 12.5f * 1.45f);
            e->margin[0] = 7;
            return e;
        };
        const std::string reason = str(hit, "blockedReason");
        if (blocked) words->add(problem(reason.empty() ? "Optimization mods are not compatible with Falcon and never will be." : reason));
        if (const auto failure = ui.modFailures_.find(id); failure != ui.modFailures_.end()) words->add(problem(failure->second));
        n->add(std::move(words));
        NodePtr action = listingAction("div.mod-action");
        if (blocked) {
            NodePtr b = button("mod." + id, {Plain, Small, true}, kShield, "Not compatible", {});
            b->title = reason;
            action->add(std::move(b));
        } else if (!busy.empty()) {
            NodePtr b = button("mod." + id, {Plain, Small, true}, kSpinner, "Installing", {}, true);
            b->title = busy;
            action->add(std::move(b));
        } else if (!installed.empty()) {
            NodePtr b = button("mod." + id, {Installed, Small, true}, kCheck, "Installed", {});
            b->title = str(installed, "file");
            action->add(std::move(b));
        } else {
            NativeUi* target = &ui;
            const std::string title = str(hit, "title");
            action->add(button("mod." + id, {Brand, Small}, kDownload, "Install", [target, id, title] {
                target->modFailures_.erase(id);
                target->call("installMod", {{"projectId", id}, {"title", title}, {"loader", target->loader_}}, [target, id](bool ok, const json& result) {
                    if (!ok) target->modFailures_[id] = result.value("message", "The launcher could not do that.");
                });
            }));
        }
        if (!installed.empty() && busy.empty()) {
            NodePtr version = text("span.mod-version", str(installed, "version"), font(11.5f, kMuted));
            version->maxWidth = 150;
            version->ellipsis = version->nowrap = true;
            action->add(std::move(version));
        }
        n->add(std::move(action));
        return n;
    }

    static NodePtr pageNote(std::initializer_list<Span> spans) {
        NodePtr n = paragraph("p.muted.page-note", spans, 12.5f * 1.55f);
        pad(*n, 0, 2);
        return n;
    }
    static Span said(const std::string& words) { return {words, font(12.5f, kMuted), "", 0}; }
    static Span loud(const std::string& words) { return {words, font(12.5f, kText, 650), "strong", 0}; }
    static Span code(const std::string& words) { return {words, mono(12, kText2), "span.path", 12 * 1.55f}; }

    NodePtr mods() const {
        const json& m = at(state, "mods");
        NodePtr n = page("div.page");
        NodePtr open = button("openMods", {Plain}, kFolder, "Open mods folder", calling("openFolder", {{"which", "mods"}}));
        n->add(pageHead("Mods", "Browse Modrinth for mods of Minecraft \037" + str(m, "gameVersion") + "\037 and install them into Falcon\xe2\x80\x99s mods folder.", std::move(open)));
        NodePtr stack = column("div.stack", 18);

        // The player's own mods (WebAssembly ones for Falcon): picked here, or dropped on the window.
        NativeUi* picker = &ui;
        NodePtr own = column("div.own-mod", 8);
        own->align = Align::Start;
        own->add(button("addMod", {Brand}, kFolder, "Add mod file", [picker] {
            if (picker->pickMods) picker->pickMods();
        }));
        own->add(pageNote({said("Choose a .wasm or .jar file, or drop it on this window.")}));
        if (!ui.modNotice_.empty()) own->add(paragraph("p.mod-notice", {{ui.modNotice_, font(12.5f, ui.modNoticeBad_ ? kRed : kText2), "", 0}}, 12.5f * 1.55f));
        stack->add(std::move(own));

        const auto plain = [](const std::string& w) { return Span{w, font(13, rgb(0xd9c3c6)), "", 0}; };
        const auto bold = [](const std::string& w) { return Span{w, font(13, kText, 650), "strong", 0}; };
        stack->add(admonition("Optimization mods are not compatible with Falcon, and never will be",
                              paragraph("p", {plain("Mods like "), bold("Sodium"), plain(", "), bold("Lithium"), plain(", "), bold("Iris"), plain(" and "), bold("FerriteCore"),
                                              plain(" replace parts of the game that Falcon has written itself: the renderer, the lighting and the chunk loading. They cannot work with it, so Falcon does not support them and the "
                                                    "launcher does not install them. Mods that need one are left out too.")},
                                        13 * 1.55f)));
        if (const json& blocked = at(m, "blocked"); blocked.is_array() && !blocked.empty()) {
            const bool one = blocked.size() == 1;
            NodePtr body = column("div");
            NodePtr list = column("ul.mods-blocked", 4);
            list->margin[0] = 2;
            list->margin[2] = 10;
            for (const json& mod : blocked) {
                NodePtr item = paragraph("li", {{str(mod, "name") + " ", font(13, kText, 650), "strong", 0}, {str(mod, "file"), mono(11.5f, kText2), "span.path", 0}}, 0);
                item->id = "blocked." + str(mod, "file");
                item->title = str(mod, "reason");
                list->add(std::move(item));
            }
            body->add(std::move(list));
            body->add(text("p", std::string("Falcon will not use \037") + (one ? "it" : "them") + "\037. You can delete \037" + (one ? "the file" : "the files") + "\037 from the mods folder.", font(13, rgb(0xd9c3c6)), 13 * 1.55f));
            stack->add(admonition(one ? "An optimization mod is in your mods folder" : std::to_string(blocked.size()) + " optimization mods are in your mods folder", std::move(body)));
        }

        NodePtr tools = row("section.card.toolbar", 10);
        frame(*tools, kPanel, 12, kLine);
        pad(*tools, 14, 16);
        tools->add(search("modSearch", ui.modsField_, "Search mods for Minecraft " + str(m, "gameVersion")));
        NodePtr select = row("select.select", 0);
        select->width = 106;
        select->height = 38;
        select->shrink = 0;
        pad(*select, 0, 0, 0, 14);
        select->justify = Justify::Between;
        frame(*select, over("loader") ? kPanel3 : kPanel2, 9, kLine2);
        select->add(text("", loaderName(ui.loader_), font(13, kText, 600)));
        NodePtr arrow = icon(kChevron, 20, kText);  // (a browser's own arrow for a select)
        arrow->margin[1] = -2;
        select->add(std::move(arrow));
        NativeUi* target = &ui;
        clickable(*select, "loader", [target] {
            target->loaderOpen_ = !target->loaderOpen_;
            target->dirty_ = true;
        });
        tools->add(std::move(select));
        stack->add(std::move(tools));

        stack->add(pageNote({said("Mods come from "), loud("Modrinth"), said(" and are saved as .jar files in "), code(str(m, "dir")),
                             said(". Falcon is not built on Java, so it does not run .jar mods itself yet; installing one only puts the file there.")}));

        if (!ui.modsError_.empty()) stack->add(errorCard({{"code", "network"}, {"message", ui.modsError_}}, "modsError", "Try again", [target] { target->searchMods(0); }));
        const std::size_t count = ui.modHits_.size();
        if (count > 0) {
            NodePtr list = column("ul.content-list", 10);
            for (const json& hit : ui.modHits_) list->add(modCard(hit));
            stack->add(std::move(list));
        }
        if (ui.modsLoading_) stack->add(status(count == 0 ? "Looking on Modrinth\xe2\x80\xa6" : "Loading\xe2\x80\xa6", spinner(16, kMuted)));
        if (!ui.modsLoading_ && ui.modsError_.empty() && count == 0)
            stack->add(status("No mods found\037" + (ui.modsField_.text.empty() ? std::string() : " for \xe2\x80\x9c" + ui.modsField_.text + "\xe2\x80\x9d") + "\037."));
        if (!ui.modsLoading_ && static_cast<int>(count) < ui.modTotal_) {
            NodePtr more = buttonRow(14);
            more->justify = Justify::Center;
            const int offset = static_cast<int>(count);
            more->add(button("moreMods", {Plain}, nullptr, "Show more", [target, offset] { target->searchMods(offset); }));
            stack->add(std::move(more));
        }
        n->add(std::move(stack));
        return n;
    }

    static std::string loaderName(const std::string& value) {
        if (value == "fabric") return "Fabric";
        if (value == "neoforge") return "NeoForge";
        if (value == "forge") return "Forge";
        if (value == "quilt") return "Quilt";
        return "Any loader";
    }
    // The loader list, under its select. (A browser draws this one as a window of its own.)
    NodePtr loaderList() const {
        NodePtr n = column("select.options");
        frame(*n, kPanel, 6, kLine2);
        pad(*n, 4, 0);
        n->id = "loaderList";
        for (const char* value : {"", "fabric", "neoforge", "forge", "quilt"}) {
            const std::string id = std::string("loader.") + value;
            NodePtr item = row("option", 0);
            pad(*item, 4, 12);
            item->background = over(id) ? kBrand : 0;
            item->add(text("", loaderName(value), font(13, kText, 600)));
            NativeUi* target = &ui;
            const std::string chosen = value;
            clickable(*item, id, [target, chosen] {
                target->loader_ = chosen;
                target->loaderOpen_ = false;
                target->searchMods(0);
            });
            n->add(std::move(item));
        }
        return n;
    }

    NodePtr shaderAction(const std::string& id, const std::string& method, Look look, const char* glyph, const std::string& label, json params) const {
        NativeUi* target = &ui;
        return button(id, look, glyph, label, [target, method, params] {
            target->shaderNotice_.clear();
            target->call(method, params, [target](bool ok, const json& result) {
                if (!ok) target->shaderNotice_ = result.value("message", "Something went wrong.");
            });
        });
    }

    NodePtr shaders() const {
        const json& s = at(state, "shaders");
        const json& installed = at(s, "installed");
        NodePtr n = page("div.page");
        n->add(pageHead("Shaders", "Full-screen effects for Falcon: its own native packs and Iris/OptiFine packs from Modrinth.",
                        button("openShaders", {Plain}, kFolder, "Open shader packs folder", calling("openFolder", {{"which", "shaderpacks"}}))));
        NodePtr stack = column("div.stack", 18);
        NativeUi* target = &ui;

        NodePtr tools = row("section.card.toolbar", 10);
        frame(*tools, kPanel, 12, kLine);
        pad(*tools, 14, 16);
        NodePtr segmented = row("div.segmented", 3);
        segmented->shrink = 0;
        pad(*segmented, 3);
        frame(*segmented, kInset, 10, kLine2);
        const auto segment = [&](const std::string& tab, const char* glyph, const std::string& label) {
            const std::string id = "tab." + tab;
            const bool active = ui.shaderTab_ == tab, hot = over(id);
            NodePtr b = row(active ? "button.seg-btn.active" : "button.seg-btn", 7);
            b->height = 32;
            pad(*b, 0, 14);
            frame(*b, ui.fade(id, active ? kBrand : hot ? kPanel2 : 0), 7);
            const Color ink = active ? kWhite : hot ? kText : kMuted;
            b->add(icon(glyph, 15, ink));
            b->add(text("", label, font(13, ink, 600)));
            clickable(*b, id, [target, tab] {
                target->shaderTab_ = tab;
                target->dirty_ = true;
            });
            return b;
        };
        segmented->add(segment("installed", kSparkles, "Installed (\037" + std::to_string(installed.size()) + "\037)"));
        segmented->add(segment("modrinth", kSearch, "Modrinth (\037" + std::to_string(ui.shaderTotal_) + "\037)"));
        tools->add(std::move(segmented));
        const bool online = ui.shaderTab_ == "modrinth";
        if (online) tools->add(search("shaderSearch", ui.shaderField_, "Search shader packs on Modrinth\xe2\x80\xa6"));
        stack->add(std::move(tools));
        stack->add(pageNote({said("Packs come from "), loud("Modrinth"), said(" and are saved as .zip files in "), code(str(s, "dir")), said(".")}));

        if (!ui.shaderNotice_.empty()) {
            NodePtr alert = row("div.shaders-status", 9);
            alert->justify = Justify::Center;
            pad(*alert, 14);
            frame(*alert, rgb(0x271116), 10, rgb(0x6e2029));
            alert->add(text("", ui.shaderNotice_, font(13, rgb(0xffd9dc))));
            stack->add(std::move(alert));
        }
        if (!ui.shadersError_.empty()) stack->add(errorCard({{"code", "network"}, {"message", ui.shadersError_}}, "shadersError", "Try again", [target] { target->searchShaders(); }));

        const auto words = [](const std::string& title, const std::string& author, const std::string& about, NodePtr facts) {
            NodePtr t = column("div.shader-text");
            t->grow = 1;
            t->basis = 0;
            t->minWidth = 0;
            t->add(head("shader", title, author, kText));
            t->add(description("p.shader-desc", about.empty() ? "No description" : about));
            t->add(std::move(facts));
            return t;
        };
        if (!online && !installed.empty()) {
            NodePtr list = column("ul.content-list", 10);
            for (const auto& [key, pack] : installed.items()) {
                const std::string id = str(pack, "id");
                const bool iris = flag(pack, "iris"), enabled = str(s, "enabled") == id;
                NodePtr card_ = listing(iris ? "li.shader-pack.iris" : "li.shader-pack", false, iris ? rgba(255, 122, 132, 0.28f) : kLine);
                card_->add(listingIcon("img.shader-icon", str(pack, "icon"), kSparkles, false));
                NodePtr facts = meta("div.shader-meta");
                if (!str(pack, "version").empty()) facts->add(text("span", "v\037" + str(pack, "version"), font(12, kMuted)));
                if (iris) facts->add(chip("Iris/OptiFine", true));
                card_->add(words(str(pack, "name"), str(pack, "author"), str(pack, "description"), std::move(facts)));
                NodePtr action = listingAction("div.shader-action");
                if (enabled) {
                    NodePtr b = button("enabled." + id, {Installed, Small, true}, kCheck, "Enabled", {});
                    b->title = "Currently enabled";
                    action->add(std::move(b));
                } else {
                    action->add(shaderAction("enable." + id, "enableShader", {Brand, Small}, kCheck, "Enable", {{"id", id}}));
                }
                action->add(shaderAction("remove." + id, "removeShader", {Danger, Small}, kCross, "Remove", {{"id", id}}));
                card_->add(std::move(action));
                list->add(std::move(card_));
            }
            stack->add(std::move(list));
        }
        if (online && !ui.shaderHits_.empty()) {
            NodePtr list = column("ul.content-list", 10);
            for (const json& hit : ui.shaderHits_) {
                const std::string id = str(hit, "projectId"), title = str(hit, "title");
                NodePtr card_ = listing("li.shader-pack", false, kLine);
                card_->add(listingIcon("img.shader-icon", str(hit, "icon"), kSparkles, false));
                NodePtr facts = meta("div.shader-meta");
                // (on the web page this line is plain inline text: the arrow stands on the baseline, a real space after it)
                NodePtr count = row("span", 0, Align::Start);
                count->add(icon(kDownload, 13, kMuted));
                NodePtr words_ = text("", thousands(num(hit, "downloads")) + "\037 downloads", font(12, kMuted));
                words_->margin[3] = 3.29f;
                count->add(std::move(words_));
                facts->add(std::move(count));
                card_->add(words(title, "", str(hit, "description"), std::move(facts)));
                NodePtr action = listingAction("div.shader-action");
                if (!str(at(s, "busy"), id.c_str()).empty()) action->add(button("shader." + id, {Plain, Small, true}, kSpinner, "Installing", {}, true));
                else action->add(shaderAction("shader." + id, "installShader", {Brand, Small}, kDownload, "Install", {{"projectId", id}, {"title", title}}));
                card_->add(std::move(action));
                list->add(std::move(card_));
            }
            stack->add(std::move(list));
        }
        const bool empty = online ? ui.shaderHits_.empty() : installed.empty();
        if (!online && empty && !ui.shadersLoading_ && ui.shadersError_.empty()) {
            NodePtr none = column("div.empty", 16);
            none->align = Align::Center;
            none->justify = Justify::Center;
            none->background = kPanel;
            none->height = std::max(240.0f, ui.height_ - 360);
            none->add(icon(kNavShaders, 48, kBrandDark, true));
            none->add(text("span", "No shaders installed yet", font(14, kText, 600)));
            none->add(button("emptyShaders", {Brand}, nullptr, "Open shaders folder", calling("openFolder", {{"which", "shaderpacks"}})));
            stack->add(std::move(none));
        }
        if (ui.shadersLoading_) stack->add(status(ui.shaderHits_.empty() ? "Looking on Modrinth\xe2\x80\xa6" : "Loading\xe2\x80\xa6", spinner(16, kMuted)));
        if (!ui.shadersLoading_ && ui.shadersError_.empty() && empty && online) {
            stack->add(status("No shader packs found\037" + (ui.shaderField_.text.empty() ? std::string() : " for \xe2\x80\x9c" + ui.shaderField_.text + "\xe2\x80\x9d") + "\037."));
        }
        if (!ui.shadersLoading_ && online && static_cast<int>(ui.shaderHits_.size()) < ui.shaderTotal_) {
            NodePtr more = buttonRow(14);
            more->justify = Justify::Center;
            more->add(button("moreShaders", {Plain}, nullptr, "Show more", [target] { target->searchShaders(); }));
            stack->add(std::move(more));
        }
        n->add(std::move(stack));
        return n;
    }

    // ---- setup and sign-in
    // The sign-in and setup screens: the picture with the name on the left, the thing to do on the right.
    NodePtr entrance(NodePtr card) const {
        NodePtr n = row("main.entrance", 0, Align::Stretch);
        n->height = ui.height_;
        NodePtr side = column("div.side");
        side->width = std::round(ui.width_ * 0.44f);
        side->shrink = 0;
        side->align = Align::Start;
        side->draw = [](Painter& p, const Box& b) { drawPicture(p, Picture::LandscapeSide, b); };
        NodePtr mark = row("div.brand", 16);
        pad(*mark, 48);
        mark->add(picture(Picture::Icon, 56));
        mark->add(picture(Picture::Wordmark, 30));
        side->add(std::move(mark));
        NodePtr right = column("div.main");
        right->grow = 1;
        right->basis = 0;
        right->add(titleBar(false));
        NodePtr middle = column("div.center");
        middle->grow = 1;
        middle->align = Align::Center;
        middle->justify = Justify::Center;
        pad(*middle, 0, 0, 44, 0);
        middle->add(std::move(card));
        right->add(std::move(middle));
        n->add(std::move(side));
        n->add(std::move(right));
        return n;
    }
    static NodePtr centeredText(const std::string& cls, const std::string& words, const TextStyle& style, float lineHeight = 0) {
        NodePtr t = text(cls, words, style, lineHeight);
        t->textAlign = TextAlign::Center;
        t->self = Align::Stretch;
        return t;
    }

    NodePtr setup() const {
        const json& setupState = at(state, "setup");
        const json& steps = at(setupState, "steps");
        const json& error = at(setupState, "error");
        int finished = 0, total = 0;
        for (const json& step : steps) {
            ++total;
            if (str(step, "status") == "done" || str(step, "status") == "skipped") ++finished;
        }
        NodePtr body = column("div.setup", 16);
        body->width = 440;
        body->add(centeredText("h1", "Setting up", heading(30, kText)));
        body->add(centeredText("p", !error.empty() ? "Fix what is below and try again." : "This only happens once and takes a few seconds.", font(14, kMuted)));
        body->add(bar(total > 0 ? static_cast<float>(finished) / static_cast<float>(total) : 0));
        NodePtr list = column("ul.steps", 2);
        for (const json& step : steps) {
            const std::string status_ = str(step, "status"), detail = str(step, "detail");
            NodePtr item = row("li.step." + status_, 12, Align::Start);
            pad(*item, 9, 10);
            item->radius = 10;
            if (status_ == "active") item->background = kPanel2;
            NodePtr mark = column("span.step-icon." + status_);
            mark->width = mark->height = 22;
            mark->shrink = 0;
            mark->align = Align::Center;
            mark->justify = Justify::Center;
            mark->radius = 11;
            if (status_ == "done") mark->background = rgb(0x1b3327), mark->add(icon(kCheck, 12, rgb(0x7fe3ac)));
            else if (status_ == "error") mark->background = rgb(0x3d141b), mark->add(icon(kCross, 12, kRed));
            else if (status_ == "active") mark->add(spinner(16, kPink));
            else if (status_ == "skipped") mark->add(icon(kMinus, 14, kMuted));
            else {
                mark->width = mark->height = 18;
                mark->margin[0] = mark->margin[1] = mark->margin[2] = mark->margin[3] = 2;
                mark->borderWidth = 2;
                mark->borderColor = rgb(0x3a1d24);
                mark->radius = 9;
            }
            NodePtr label = column("div.step-text");
            label->minWidth = 0;
            label->add(text("div.step-label", str(step, "label"), font(14, status_ == "pending" ? kMuted : kText)));
            if (!detail.empty()) {
                NodePtr d = text("div.step-detail", detail, font(12, status_ == "error" ? kRed : kMuted));
                d->margin[0] = 2;
                label->add(std::move(d));
            }
            item->add(std::move(mark));
            item->add(std::move(label));
            list->add(std::move(item));
        }
        body->add(std::move(list));
        if (!error.empty()) body->add(errorCard(error, "setupError", "Retry setup", calling("retrySetup")));
        return entrance(std::move(body));
    }

    NodePtr signin() const {
        const json& auth = at(state, "auth");
        const std::string status_ = str(auth, "status"), message = str(auth, "message");
        const bool waiting = status_ == "waiting", busy = status_ == "working", configured = flag(auth, "configured");
        NodePtr body = column("div.card", 20);
        body->width = 360;
        body->align = Align::Center;
        body->add(picture(Picture::Icon, 96));
        const bool inBrowser = waiting && flag(auth, "browser");
        if (waiting) {
            body->add(centeredText("h1", inBrowser ? "Check your browser" : "Check the window", heading(30, kText)));
            body->add(centeredText("p", inBrowser ? "Sign in on Microsoft\xe2\x80\x99s page. When it ends on a blank page, copy that page\xe2\x80\x99s address (Ctrl+L, then Ctrl+C) and Falcon carries on by itself."
                                                  : "Finish signing in on the Microsoft page that opened, then come back here.", font(14, kMuted), 14 * 1.6f));
            ui.animating_ = !ui.frozen;
            NodePtr spin = blocks(12, -1, ui.now_, ui.frozen);
            spin->self = Align::Stretch;
            body->add(std::move(spin));
            if (inBrowser) {
                NodePtr again = button("signInPage", {Brand, Large}, nullptr, "Open the page again", calling("openUrl", {{"url", str(auth, "url")}}));
                again->self = Align::Stretch;
                body->add(std::move(again));
            }
            NodePtr cancel = button("cancelSignIn", {Plain, Large}, nullptr, "Cancel", calling("cancelSignIn"));
            cancel->self = Align::Stretch;
            body->add(std::move(cancel));
        } else {
            body->add(centeredText("h1", "Sign in", heading(30, kText)));
            body->add(centeredText("p", "Use the Microsoft account that owns Minecraft.", font(14, kMuted)));
            NodePtr ms = button("signIn", {Microsoft, Normal, busy || !configured}, busy ? kSpinner : nullptr, busy ? (message.empty() ? "Signing you in\xe2\x80\xa6" : message) : "Sign in with Microsoft", calling("signIn"), busy);
            ms->self = Align::Stretch;
            body->add(std::move(ms));
            if (!busy && !message.empty()) body->add(centeredText("div.auth-note", message, font(12.5f, kAmber)));
            body->add(centeredText("p", "You type your password on Microsoft\xe2\x80\x99s own page. Falcon never sees it.", font(14, kMuted), 14 * 1.6f));
        }
        if (const json& error = at(auth, "error"); !error.empty()) {
            NodePtr card = errorCard(error, "authError", "Try again", configured ? calling("signIn") : std::function<void()>());
            card->self = Align::Stretch;
            body->add(std::move(card));
        }
        return entrance(std::move(body));
    }

    NodePtr boot() const {
        NodePtr n = column("div.boot", 22);
        n->align = Align::Center;
        n->justify = Justify::Center;
        n->height = ui.height_;
        n->add(picture(Picture::Icon, 96));
        ui.animating_ = !ui.frozen;
        NodePtr track = blocks(8, -1, ui.now_, ui.frozen);
        track->width = 96;
        n->add(std::move(track));
        return n;
    }
};

// Builds the whole window. `.content` is left to NativeUi, which scrolls it.
void NativeUi::rebuild() {
    animating_ = false;
    const Views views{*this, state_};
    const std::string phase = state_.is_object() ? str(state_, "phase") : "";
    NodePtr app = column("div.app");
    app->background = kBg;
    app->height = height_;
    if (phase == "home") {
        // The sidebar the whole height of the window; beside it the title bar and the page.
        NodePtr body = row("div.body", 0, Align::Stretch);
        body->height = height_;
        body->add(views.sidebar());
        NodePtr right = column("div.main");
        right->grow = 1;
        right->basis = 0;
        right->add(views.titleBar(true));
        NodePtr content = box("div.content");
        content->height = height_ - 44;
        content->clipChildren = true;
        // (the scrollbar's 12 pixels are kept free whether or not there is one)
        pad(*content, 0, 12, 0, 0);
        content->add(page_ == "mods" ? views.mods() : page_ == "shaders" ? views.shaders() : page_ == "logs" ? views.logs() : page_ == "settings" ? views.settings() : views.home());
        content->id = "content";
        right->add(std::move(content));
        body->add(std::move(right));
        app->add(std::move(body));
    } else if (phase == "setup") {
        app->add(views.setup());
    } else if (phase == "signin") {
        app->add(views.signin());
    } else {
        app->add(views.boot());
    }
    root_ = std::move(app);

    Layout layout(fonts_);
    layout.run(*root_, 0, 0, width_, height_);
    // the page's scroll
    scrollMax_ = 0;
    if (phase == "home") {
        Node& content = *root_->children[0]->children[1]->children[1];
        Node& shown = *content.children[0];
        contentHeight_ = shown.box.h;
        scrollMax_ = std::max(0.0f, contentHeight_ - content.box.h);
        scroll_ = std::clamp(scroll_, 0.0f, scrollMax_);
        if (scroll_ > 0) shift(shown, 0, -std::round(scroll_));
        // the log stays at its newest line
        for (auto& child : shown.children) {
            if (child->cls != "section.card.logs") continue;
            Node& view = *child->children[1];
            Node& words = *view.children[0];
            const float most = std::max(0.0f, words.box.h + 28 - (view.box.h - 2));
            if (logToEnd_) logScroll_ = most, logToEnd_ = false;
            logScroll_ = std::clamp(logScroll_, 0.0f, most);
            shift(words, 0, -std::round(logScroll_));
        }
    } else {
        scroll_ = 0;
    }

    overlay_.reset();
    if (phase == "home" && accountOpen_) {
        overlay_ = views.popover();
        layout.run(*overlay_, 16, 0, 200);
        shift(*overlay_, 0, height_ - 16 - 64 - 6 - overlay_->box.h);
    } else if (phase == "home" && page_ == "mods" && loaderOpen_) {
        const std::function<const Node*(const Node&)> find = [&](const Node& n) -> const Node* {
            if (n.cls == "select.select") return &n;
            for (const auto& c : n.children) {
                if (const Node* found = find(*c)) return found;
            }
            return nullptr;
        };
        if (const Node* select = find(*root_)) {
            overlay_ = views.loaderList();
            layout.run(*overlay_, select->box.x, select->box.y + select->box.h + 2, select->box.w);
        }
    }
}

}  // namespace launcher::ui
