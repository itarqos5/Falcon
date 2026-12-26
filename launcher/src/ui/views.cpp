// The React page's components (launcher/ui/src) and stylesheet (styles.css), as nodes. Class names are the web page's, so that the two
// layouts can be compared element by element.
#include "native_ui.hpp"

#include "logo_data.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace launcher::ui {

using nlohmann::json;

namespace {

// ---- the palette of styles.css
constexpr Color kBg = rgb(0x0c0708), kRail = rgb(0x130a0c), kPanel = rgb(0x1b0f12), kPanel2 = rgb(0x251318), kPanel3 = rgb(0x2f1920), kInset = rgb(0x0f0709);
constexpr Color kLine = rgba(255, 122, 132, 0.14f), kLine2 = rgba(255, 122, 132, 0.26f), kLine3 = rgba(255, 122, 132, 0.4f);
constexpr Color kText = rgb(0xf8eef0), kText2 = rgb(0xceb9bd), kMuted = rgb(0xa48a8f), kCrimson = rgb(0x8f1a26), kCrimsonDeep = rgb(0x74121c);
constexpr Color kBrand = rgb(0xf04452), kBrandBtn = rgb(0xd92b39), kBrandBtnHover = rgb(0xe83846);
constexpr Color kGreen = rgb(0x6fe0a5), kAmber = rgb(0xf3b866), kRed = rgb(0xff8894), kWhite = rgb(0xffffff), kPink = rgb(0xff8d97), kBand = rgb(0xf6cdd1);

// ---- the icons of icons.tsx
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
void frame(Node& n, Color background, float radius, Color border = 0) {
    n.background = background;
    n.radius = radius;
    if (border != 0) n.borderColor = border, n.borderWidth = 1;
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
        if (p.recorded("mark", {x, y, size, size}, 0)) return;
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

const sk::Image* logoImage() {
    static sk::Image* logo = decodeImage(dataUriBytes(kFalconLogo));
    return logo;
}
NodePtr logo(std::string cls, float size, float padding, float radius, Color background, Color border) {
    NodePtr n = box(std::move(cls));
    n->width = n->height = size;
    n->shrink = 0;
    frame(*n, background, padding > 0 ? radius : 0, border);
    const float round = padding > 0 ? 0 : radius;
    const float inset = padding + (border != 0 ? 1 : 0);
    n->draw = [inset, padding, round](Painter& p, const Box& b) {
        const float in = padding > 0 ? inset : 0;
        p.logo(logoImage(), {std::round(b.x) + in, std::round(b.y) + in, b.w - 2 * in, b.h - 2 * in}, round);
    };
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
        Color bg = kPanel2, border = kLine2, ink = kText;
        const bool hot = !look.disabled && over(id);
        if (hot) bg = kPanel3, border = kLine3;
        switch (look.kind) {
            case Brand: cls += ".brand", bg = hot ? kBrandBtnHover : kBrandBtn, border = 0, ink = kWhite; break;
            case Text: cls += ".text", bg = hot ? kPanel2 : 0, border = 0, ink = hot ? kText : kText2; break;
            case Danger: cls += ".danger", bg = rgba(217, 43, 57, hot ? 0.28f : 0.16f), border = rgba(255, 122, 132, hot ? 0.5f : 0.3f), ink = kRed; break;
            case Installed: cls += ".installed", bg = rgb(0x1b2b22), border = rgb(0x2d5a43), ink = rgb(0x8fdfb3); break;
            case Play: cls += ".play", bg = hot ? rgb(0xffe6e8) : rgb(0xfdf3f4), border = 0, ink = rgb(0x2a070a); break;
            case OnCrimson: cls += ".on-crimson", bg = rgba(255, 255, 255, hot ? 0.2f : 0.1f), border = rgba(255, 255, 255, hot ? 0.65f : 0.38f), ink = kWhite; break;
            case Microsoft: cls += ".microsoft", bg = hot ? rgb(0xf0f0f0) : kWhite, border = 0, ink = rgb(0x1b1b1b); break;
            case Plain: break;
        }
        NodePtr n = row(cls, look.size == Small ? 7.0f : 8.0f);
        n->justify = Justify::Center;
        n->shrink = 0;
        float textSize = 13;
        int weight = look.kind == Text ? 500 : 600;
        float radius = 9;
        n->height = 36;
        pad(*n, 0, 14);
        if (look.size == Small) n->height = 32, pad(*n, 0, 12), radius = 8, textSize = 12.5f, cls += ".small";
        if (look.size == Large) n->height = 46, pad(*n, 0, 22), radius = 10, textSize = 15, weight = 700, cls += ".large";
        if (look.kind == Microsoft) n->height = 46, radius = 10, textSize = 15, weight = 650;
        n->cls = cls + (look.size == Small && look.kind != Plain ? "" : "");
        // (a transparent border still takes its pixel)
        n->background = ui.fade(id, bg);
        n->radius = radius;
        n->borderWidth = 1;
        n->borderColor = border;
        if (look.kind == Play) n->minWidth = 136;
        if (look.kind == Text) weight = 600;
        if (look.disabled && look.kind != Installed) n->opacity = 0.55f;
        if (glyph != nullptr) {
            const float size = look.kind == Microsoft || look.size == Large ? 18.0f : look.size == Small ? 14.0f : 15.0f;
            if (spinning) n->add(spinner(size, ink));
            else if (glyph == kMicrosoftGlyph) n->add(microsoftMark(size));
            else n->add(icon(glyph, size, ink, glyph == kPlay));
        }
        if (!label.empty()) {
            NodePtr words = text("", label, font(textSize, ink, weight));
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
        NodePtr n = text("h2", title, font(15, kText, 700, -0.075f));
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
        frame(*n, rgb(0x271116), 12, rgb(0x6e2029));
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

    // ---- title bar
    NodePtr titleBar() const {
        NodePtr bar = row("header.titlebar", 0, Align::Stretch);
        bar->height = 44;
        bar->justify = Justify::End;
        bar->background = kRail;
        bar->borderSide[2] = 1;
        bar->sideColor = kLine;
        pad(*bar, 0, 0, 0, 16);
        const auto windowButton = [&](const std::string& id, const char* glyph, const std::string& title, bool close) {
            NodePtr b = column(close ? "button.win-btn.close" : "button.win-btn");
            b->width = 46;
            b->align = Align::Center;
            b->justify = Justify::Center;
            const bool hot = over(id);
            b->background = ui.fade(id, hot ? (close ? kBrandBtn : kPanel2) : 0);
            b->add(icon(glyph, 14, hot ? (close ? kWhite : kText) : kText2));
            send(*b, id, close ? "close" : "minimize");
            b->focusable = false;
            b->title = title;
            return b;
        };
        bar->add(with(row("div.win-controls.no-drag", 0, Align::Stretch), windowButton("minimize", kMinus, "Minimize", false), windowButton("close", kCross, "Close", true)));
        return bar;
    }

    // ---- sidebar
    NodePtr navButton(const std::string& page, const std::string& label, const char* glyph, bool live) const {
        const bool active = ui.page_ == page;
        const std::string id = "nav." + page;
        const bool hot = over(id);
        NodePtr n = row(active ? "button.nav-btn.active" : "button.nav-btn", 11);
        n->height = 40;
        pad(*n, 0, 12);
        n->radius = 9;
        const Color ink = active ? kPink : hot ? kText : rgb(0xc9b4b8);
        n->background = ui.fade(id, active ? rgb(0x3d141b) : hot ? kPanel2 : 0);
        n->add(icon(glyph, 18, ink));
        if (live) {
            NodePtr mark = dot(kGreen, pulse());
            mark->cls = "span.nav-live";
            mark->autoLeft = true;
            n->add(std::move(mark));
        }
        NodePtr words = text("span.nav-label", label, font(13.5f, ink, 600));
        words->nowrap = true;
        words->shrink = 0;
        n->add(std::move(words));
        NativeUi* target = &ui;
        clickable(*n, id, [target, page] { target->go(page); });
        return n;
    }
    NodePtr sidebar() const {
        const json& account = at(state, "account");
        const bool running = str(at(state, "game"), "status") == "running";
        NodePtr n = column("nav.sidebar");
        n->width = 232;
        n->shrink = 0;
        n->background = kRail;
        n->borderSide[1] = 1;
        n->sideColor = kLine;
        pad(*n, 14, 12, 12, 12);
        NodePtr mark = row("div.sidebar-mark", 10);
        pad(*mark, 2, 6, 18, 6);
        NodePtr name = text("span", "Falcon", font(17, kText, 760, -0.255f));
        mark->add(logo("img", 30, 0, 8, 0, 0));
        mark->add(std::move(name));
        n->add(std::move(mark));
        n->add(with(column("div.sidebar-group", 3), navButton("home", running ? "Playing" : "Home", kHome, running), navButton("mods", "Mods", kBox, false), navButton("shaders", "Shaders", kSparkles, false),
                    navButton("logs", "Logs", kTerminal, false)));
        NodePtr foot = column("div.sidebar-group.sidebar-foot", 3);
        foot->autoTop = true;
        foot->borderSide[0] = 1;
        foot->sideColor = kLine;
        pad(*foot, 12, 0, 0, 0);
        foot->add(navButton("settings", "Settings", kGear, false));
        if (account.contains("name") && flag(account, "hasProfile")) {
            const bool hot = over("account") || ui.accountOpen_;
            NodePtr b = row(ui.accountOpen_ ? "button.avatar-btn.open" : "button.avatar-btn", 10);
            pad(*b, 8);
            frame(*b, ui.fade("account", hot ? kPanel2 : kPanel), 10);
            b->borderWidth = 1;
            b->borderColor = hot ? kLine2 : 0;
            b->add(avatar(account, 32));
            NodePtr words = text("span.avatar-name", str(account, "name"), font(13, kText, 650));
            words->ellipsis = words->nowrap = true;
            words->minWidth = 0;
            b->add(std::move(words));
            NativeUi* target = &ui;
            clickable(*b, "account", [target] {
                target->accountOpen_ = !target->accountOpen_;
                target->dirty_ = true;
            });
            foot->add(with(column("div.account-menu"), std::move(b)));
        }
        n->add(std::move(foot));
        return n;
    }

    // The account menu, above everything. `anchor` is the box of div.account-menu.
    NodePtr popover() const {
        const json& account = at(state, "account");
        NodePtr n = column("div.popover");
        frame(*n, rgb(0x241217), 12, kLine2);
        pad(*n, 6);
        n->shadowY = 14, n->shadowBlur = 32, n->shadowColor = rgba(0, 0, 0, 0.55f);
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
        NodePtr heading = text("h2", title, font(19, kText, 700, -0.095f));
        heading->margin[0] = 2;
        heading->textAlign = TextAlign::Center;
        words->textAlign = TextAlign::Center;
        words->self = Align::Stretch;
        buttons->justify = Justify::Center;
        buttons->margin[0] = 8;
        return with(std::move(n), std::move(mark), std::move(heading), std::move(words), std::move(buttons));
    }

    NodePtr installCard() const {
        const json& game = at(state, "game");
        const double done = num(game, "done"), total = num(game, "total");
        const bool known = total > 0;
        const long percent = known ? std::min(100L, std::lround(done / total * 100)) : 0;
        const std::string detail = !known ? "" : str(game, "phase") == "extract" ? std::to_string(std::llround(done)) + " of " + std::to_string(std::llround(total)) + " files" : formatBytes(done) + " of " + formatBytes(total);
        NodePtr n = card("section.card.install");
        NodePtr head = row("div.install-head");
        head->justify = Justify::Between;
        head->margin[2] = 10;
        const std::string label = str(game, "label");
        head->add(with(row("span.install-label", 9), spinner(15, kText), text("", label.empty() ? "Working\xe2\x80\xa6" : label, font(14, kText, 650))));
        head->add(text("span.install-pct", known ? std::to_string(percent) + "%" : " ", font(14, kPink, 700)));
        NodePtr foot = row("div.install-foot");
        foot->justify = Justify::Between;
        foot->margin[0] = 10;
        foot->add(text("span", detail.empty() ? " " : detail, font(12.5f, kMuted)));
        foot->add(button("cancelLaunch", {Plain, Small}, nullptr, "Cancel", calling("cancelLaunch")));
        return with(std::move(n), std::move(head), bar(known ? static_cast<float>(percent) / 100 : -1), std::move(foot));
    }
    NodePtr bar(float fraction) const {
        NodePtr n = box("div.bar");
        n->height = 8;
        frame(*n, kInset, 4, kLine);
        const float phase = ui.frozen ? 0.0f : static_cast<float>(std::fmod(ui.now_, 1.2) / 1.2);
        if (fraction < 0) ui.animating_ = !ui.frozen;
        n->draw = [fraction, phase](Painter& p, const Box& b) {
            const float inner = b.w - 2;
            const float eased = phase * phase * (3 - 2 * phase);
            const float left = fraction < 0 ? (-0.4f + 1.4f * eased) * inner : 0;
            const float width = (fraction < 0 ? 0.35f : fraction) * inner;
            p.save();
            p.clip({std::round(b.x) + 1, std::round(b.y) + 1, std::round(inner), b.h - 2}, 3);
            p.rect({std::round(b.x) + 1 + left, std::round(b.y) + 1, width, b.h - 2}, kBrand, 3);
            p.restore();
        };
        return n;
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

    NodePtr overview() const {
        const json& game = at(state, "game");
        const json& account = at(state, "account");
        const std::string status = str(game, "status");
        const bool working = status == "working", missing = status == "missing";
        const std::string dir = str(at(state, "app"), "gameDir");

        NodePtr left = column("div.stack", 18);
        if (working) left->add(installCard());
        if (const json& error = at(game, "error"); !error.empty()) left->add(errorCard(error, "gameError", "Try again", calling("launch")));

        NodePtr files = card("section.card");
        files->add(h2("Game files"));
        NodePtr props = box("dl.props");
        props->columns = {-1, -1};
        props->gap = 22;
        props->rowGap = 14;
        NodePtr statusLine = row("dd", 8);
        statusLine->add(dot(missing ? kAmber : kGreen));
        statusLine->add(text("", missing ? "Not downloaded yet" : working ? "Being prepared" : "Installed", font(14, kText, 500)));
        props->add(definition("Status", std::move(statusLine)));
        props->add(definition("Minecraft version", text("dd", str(game, "version"), font(14, kText, 500))));
        NodePtr location = definition("Location", path("dd.path", dir));
        location->cls = "div.wide";
        location->spanAll = true;
        location->minWidth = 0;
        props->add(std::move(location));
        files->add(std::move(props));
        if (missing) {
            NodePtr words = text("p.muted", "The first launch downloads the game\xe2\x80\x99s files from Mojang (about 400 MB, once) and checks every file against its published hash.", font(13.5f, kMuted), 13.5f * 1.55f);
            words->margin[0] = 14;
            files->add(std::move(words));
        }
        NodePtr buttons = buttonRow();
        buttons->add(button("openGame", {Plain, Small}, kFolder, "Open folder", calling("openFolder", {{"which", "game"}})));
        buttons->add(copyButton("copyPath", dir, "Copy path"));
        files->add(std::move(buttons));
        left->add(std::move(files));

        NodePtr about = card("section.card");
        about->add(h2("About Falcon"));
        about->add(text("p.muted",
                        "Falcon is a Minecraft: Java Edition client written from scratch in C++ and OpenGL. It reads the game\xe2\x80\x99s own assets, which this launcher downloads from Mojang for your account. "
                        "Nothing from Minecraft is bundled with Falcon.",
                        font(13.5f, kMuted), 13.5f * 1.55f));
        left->add(std::move(about));

        NodePtr right = column("div.stack", 18);
        if (account.contains("name")) {
            NodePtr n = card("section.card");
            n->add(h2("Account"));
            NodePtr who = row("div.account-row", 14);
            who->margin[2] = 16;
            who->add(avatar(account, 56));
            NodePtr lines = column("div");
            lines->minWidth = 0;
            NodePtr name = text("div.account-name", str(account, "name"), font(16, kText, 700));
            name->breakAll = false;
            lines->add(std::move(name));
            NodePtr owns = row("div.owns", 5);
            owns->margin[0] = 3;
            owns->margin[2] = 2.5f;  // (an inline box in a line of its own: the line's descent hangs below it)
            owns->add(icon(kCheck, 13, kGreen));
            owns->add(text("", "Owns Java Edition", font(12.5f, kGreen, 600)));
            lines->add(std::move(owns));
            who->add(std::move(lines));
            n->add(std::move(who));
            const std::string uuid = dashedUuid(str(account, "uuid"));
            NodePtr id = definition("Account ID", path("dd.path", uuid));
            id->cls = "div.wide";
            n->add(with(column("dl.props.single"), std::move(id)));
            n->add(with(buttonRow(), copyButton("copyId", uuid, "Copy ID")));
            right->add(std::move(n));
        }

        NodePtr grid = box("div.columns");
        grid->columns = {-1, 292};
        grid->gap = 18;
        return with(std::move(grid), std::move(left), std::move(right));
    }

    static NodePtr page(std::string cls, float maxWidth = 1120) {
        NodePtr n = column(std::move(cls), 18);
        pad(*n, 24, 28);
        n->maxWidth = maxWidth;
        n->centerX = true;
        return n;
    }
    NodePtr centered() const {
        NodePtr n = page("div.page.centered");
        pad(*n, 24);
        n->align = Align::Center;
        n->justify = Justify::Center;
        n->minHeight = 656;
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

        const json& game = at(state, "game");
        const std::string status = str(game, "status"), label = str(game, "label");
        const bool working = status == "working", running = status == "running", missing = status == "missing";
        const std::string statusText = running ? "Running" : working ? (label.empty() ? "Working\xe2\x80\xa6" : label) : missing ? "Not installed" : "Ready to play";

        NodePtr hero = row("header.hero", 22);
        frame(*hero, kCrimson, 14, rgba(255, 255, 255, 0.1f));
        pad(*hero, 24, 26);
        NodePtr mark = column("div.hero-icon");
        mark->width = mark->height = 96;
        mark->shrink = 0;
        mark->align = Align::Center;
        mark->justify = Justify::Center;
        frame(*mark, rgb(0x1c0a0e), 18, rgba(255, 255, 255, 0.16f));
        mark->add(logo("img", 68, 0, 12, 0, 0));

        NodePtr meta = column("div.hero-meta");
        meta->minWidth = 0;
        NodePtr title = row("div.hero-title", 10);
        NodePtr heading = text("h1", "Falcon", font(32, kWhite, 800, -0.96f), 32 * 1.15f);
        heading->shrink = 0;
        NodePtr chip = row("span.hero-chip", 0);
        chip->shrink = 0;
        pad(*chip, 3, 10);
        frame(*chip, kCrimsonDeep, 12, rgba(255, 255, 255, 0.18f));
        chip->add(text("", "v\037" + str(at(state, "app"), "version"), font(12, rgb(0xffe3e5), 700, 0.24f)));
        title->add(std::move(heading));
        title->add(std::move(chip));
        NodePtr sub = row("div.hero-sub", 12);
        sub->wrap = true;
        sub->rowGap = 8;
        sub->margin[0] = 8;
        sub->add(with(row("span", 7), icon(kCpu, 14, kBand), text("", "Minecraft Java Edition \037" + str(game, "version"), font(13.5f, kBand))));
        NodePtr sep = box("span.hero-sep");
        sep->width = sep->height = 4;
        frame(*sep, rgb(0xe79aa2), 2);
        sub->add(std::move(sep));
        NodePtr pill = row("span.status-pill", 7);
        pill->shrink = 0;
        pad(*pill, 3, 10);
        frame(*pill, rgb(0x78131f), 11);
        pill->add(running ? dot(kGreen, pulse()) : dot(working ? kAmber : missing ? kMuted : kGreen));
        NodePtr pillText = text("", statusText, font(12.5f, kWhite, 600));
        pillText->nowrap = true;
        pill->add(std::move(pillText));
        sub->add(std::move(pill));
        meta->add(std::move(title));
        meta->add(std::move(sub));

        NodePtr actions = row("div.hero-actions", 10);
        actions->autoLeft = true;
        actions->shrink = 0;
        actions->add(button("launch", {Play, Large, running || working}, working ? kSpinner : missing ? kDownload : kPlay, running ? "Running" : working ? "Working" : missing ? "Install & play" : "Play", calling("launch"), working));
        NodePtr folder = button("openGameIcon", {OnCrimson, Large}, kFolder, "", calling("openFolder", {{"which", "game"}}));
        folder->cls = "button.btn.icon.large";
        folder->width = 46;
        pad(*folder, 0);
        folder->title = "Open the game files folder";
        actions->add(std::move(folder));
        hero->add(std::move(mark));
        hero->add(std::move(meta));
        hero->add(std::move(actions));

        NodePtr n = page("div.page");
        return with(std::move(n), std::move(hero), overview());
    }

    // ---- the band that opens the other pages
    static NodePtr pageHead(const std::string& title, const std::string& words, NodePtr action = nullptr) {
        NodePtr n = row("header.page-head", 18);
        n->justify = Justify::Between;
        frame(*n, kCrimson, 12, rgba(255, 255, 255, 0.08f));
        pad(*n, 20, 24);
        NodePtr lines = column("div");
        lines->add(text("h1", title, font(24, kWhite, 760, -0.48f), 24 * 1.15f));
        NodePtr p = text("p", words, font(13, kBand), 13 * 1.45f);
        p->margin[0] = 4;
        lines->add(std::move(p));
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
        NodePtr n = box("label.switch-wrap");
        n->width = 42;
        n->height = 24;
        const Color track = ui.fade(id, on ? kBrandBtn : rgb(0x3a1d24));
        n->draw = [track, on](Painter& p, const Box& b) {
            const float x = std::round(b.x), y = std::round(b.y);
            p.rect({x, y, 42, 24}, track, 12);
            p.rect({x + (on ? 21.0f : 3.0f), y + 3, 18, 18}, on ? kWhite : rgb(0xf3e9eb), 9);
        };
        send(*n, id, "setSetting", {{"key", key}, {"value", !on}});
        NodePtr control = column("div.setting-control");
        control->height = 28;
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
        n->add(pageHead("Settings", "How the launcher updates, where its files live, and the account it uses."));
        n->add(settingCard("General", rows(settingRow(settingText("Update Falcon automatically", "Check GitHub at startup and install verified updates for the launcher and bundled client."),
                                                      toggle("autoUpdate", flag(values, "autoUpdate"), "autoUpdate")),
                                           settingRow(settingText("Keep the launcher open while Falcon runs", "Otherwise the launcher minimises when the game starts and comes back when you close it."),
                                                      toggle("keepOpen", flag(values, "keepOpen"), "keepOpen")))));
        const auto open = [&](const std::string& id, const std::string& which) { return with(column("div.setting-control"), button(id, {Plain, Small}, kFolder, "Open", calling("openFolder", {{"which", which}}))); };
        n->add(settingCard("Files", rows(settingRow(settingText("Game files", str(app, "gameDir")), open("openFiles", "game")),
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
        view->height = 320;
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
            if (focused && caret != anchor) p.rect({b.x + at_(std::min(caret, anchor)) - scroll, b.y + 8, at_(std::max(caret, anchor)) - at_(std::min(caret, anchor)), b.h - 16}, kBrandBtn);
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
        if (!blocked) frame(*n, kPanel2, 12, kLine);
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
        frame(*n, blocked ? rgb(0x211014) : kPanel, 12, border);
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
        NodePtr open = button("openMods", {OnCrimson}, kFolder, "Open mods folder", calling("openFolder", {{"which", "mods"}}));
        n->add(pageHead("Mods", "Browse Modrinth for mods of Minecraft \037" + str(m, "gameVersion") + "\037 and install them into Falcon\xe2\x80\x99s mods folder.", std::move(open)));
        NodePtr stack = column("div.stack", 18);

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
            item->background = over(id) ? kBrandBtn : 0;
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
                        button("openShaders", {OnCrimson}, kFolder, "Open shader packs folder", calling("openFolder", {{"which", "shaderpacks"}}))));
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
            frame(*b, ui.fade(id, active ? kBrandBtn : hot ? kPanel2 : 0), 7);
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
        if (ui.shadersLoading_) stack->add(status(ui.shaderHits_.empty() ? "Looking on Modrinth\xe2\x80\xa6" : "Loading\xe2\x80\xa6", spinner(16, kMuted)));
        if (!ui.shadersLoading_ && ui.shadersError_.empty() && empty) {
            stack->add(status(!online ? "No shader packs installed. Download one from Modrinth or drop a .zip here."
                                      : "No shader packs found\037" + (ui.shaderField_.text.empty() ? std::string() : " for \xe2\x80\x9c" + ui.shaderField_.text + "\xe2\x80\x9d") + "\037."));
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
    static NodePtr banner(std::string cls) {
        NodePtr n = column(std::move(cls));
        n->background = kCrimson;
        return n;
    }
    static NodePtr authCard(const std::string& cls) {
        NodePtr n = column(cls);
        frame(*n, kPanel, 14, kLine);
        n->clipChildren = true;
        n->shadowY = 18, n->shadowBlur = 44, n->shadowColor = rgba(0, 0, 0, 0.42f);
        pad(*n, 0);
        return n;
    }
    NodePtr entrance(NodePtr stack) const {
        NodePtr n = page("main.page.centered");
        pad(*n, 24);
        n->centerX = false;
        n->self = Align::Center;
        n->align = Align::Stretch;
        n->justify = Justify::Center;
        n->height = 656;
        return with(std::move(n), std::move(stack));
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
        NodePtr stack = column("div.auth-stack.wide", 14);
        stack->maxWidth = 560;
        NodePtr c = authCard("section.setup-card");
        NodePtr top = row("header.setup-banner", 14);
        top->background = kCrimson;
        pad(*top, 20, 22);
        NodePtr lines = column("div");
        lines->minWidth = 0;
        lines->add(text("h1", "Setting up Falcon", font(20, kWhite, 760, -0.4f), 20 * 1.15f));
        NodePtr words = text("p", !error.empty() ? "Fix what is below and try again." : "This only happens once and takes a few seconds.", font(13, kBand), 13 * 1.55f);
        words->margin[0] = 2;
        lines->add(std::move(words));
        top->add(logo("img", 46, 7, 12, rgb(0x1c0a0e), rgba(255, 255, 255, 0.16f)));
        top->add(std::move(lines));
        NodePtr body = column("div.setup-body", 16);
        pad(*body, 20, 22, 22, 22);
        body->add(bar(total > 0 ? static_cast<float>(std::lround(100.0 * finished / total)) / 100 : 0));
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
        c->add(std::move(top));
        c->add(std::move(body));
        stack->add(std::move(c));
        if (!error.empty()) stack->add(errorCard(error, "setupError", "Retry setup", calling("retrySetup")));
        return entrance(std::move(stack));
    }

    NodePtr signin() const {
        const json& auth = at(state, "auth");
        const std::string status_ = str(auth, "status"), message = str(auth, "message");
        const bool waiting = status_ == "waiting", busy = status_ == "working", configured = flag(auth, "configured");
        NodePtr stack = column("div.auth-stack", 14);
        stack->maxWidth = 420;
        NodePtr c = authCard("section.auth-card");
        NodePtr top = column("header.auth-banner", 12);
        top->background = kCrimson;
        top->align = Align::Center;
        pad(*top, 26, 24, 22, 24);
        top->add(logo("img.auth-logo", 64, 9, 16, rgb(0x1c0a0e), rgba(255, 255, 255, 0.16f)));
        NodePtr title = text("h1", waiting ? "Finish in the Microsoft window" : "Sign in to Falcon", font(22, kWhite, 760, -0.44f), 22 * 1.15f);
        title->textAlign = TextAlign::Center;
        top->add(std::move(title));
        NodePtr body = column("div.auth-body", 12);
        body->align = Align::Center;
        pad(*body, 22, 24, 26, 24);
        const auto centeredText = [](const std::string& cls, const std::string& words, const TextStyle& style, float lineHeight) {
            NodePtr t = text(cls, words, style, lineHeight);
            t->textAlign = TextAlign::Center;
            t->self = Align::Stretch;
            return t;
        };
        if (waiting) {
            body->add(centeredText("p", "Sign in with the account you play Minecraft with. This page continues by itself.", font(13.5f, kText2), 13.5f * 1.55f));
            NodePtr wait = row("div.auth-wait", 10);
            wait->margin[0] = 4;
            wait->add(spinner(18, kText));
            wait->add(text("", "Waiting for Microsoft\xe2\x80\xa6", font(14, kText, 600)));
            body->add(std::move(wait));
            body->add(button("cancelSignIn", {Plain}, nullptr, "Cancel", calling("cancelSignIn")));
        } else {
            body->add(centeredText("p", "Falcon needs a Microsoft account that owns Minecraft: Java Edition. A Microsoft window opens for you to sign in; Falcon never sees your password.", font(13.5f, kText2), 13.5f * 1.55f));
            NodePtr ms = button("signIn", {Microsoft, Normal, busy || !configured}, busy ? kSpinner : kMicrosoftGlyph, busy ? (message.empty() ? "Signing you in\xe2\x80\xa6" : message) : "Sign in with Microsoft", calling("signIn"), busy);
            ms->self = Align::Stretch;
            ms->margin[0] = 4;
            body->add(std::move(ms));
            if (!busy && !message.empty()) body->add(centeredText("div.auth-note", message, font(12.5f, kAmber), 0));
            NodePtr fine = row("div.auth-fine", 6);
            fine->margin[0] = 2;
            fine->add(icon(kLock, 13, kMuted));
            fine->add(text("", "Your sign-in is stored encrypted for your Windows user only.", font(12, kMuted)));
            body->add(std::move(fine));
        }
        c->add(std::move(top));
        c->add(std::move(body));
        stack->add(std::move(c));
        if (const json& error = at(auth, "error"); !error.empty()) stack->add(errorCard(error, "authError", "Try again", configured ? calling("signIn") : std::function<void()>()));
        return entrance(std::move(stack));
    }

    NodePtr boot() const {
        NodePtr n = column("div.boot", 22);
        n->align = Align::Center;
        n->justify = Justify::Center;
        n->height = 656;
        pad(*n, 0, 0, 40, 0);
        n->add(logo("img", 64, 9, 16, rgb(0x1c0a0e), kLine));
        NodePtr track = box("div.boot-bar");
        track->width = 64;
        track->height = 4;
        frame(*track, rgb(0x2a151b), 2);
        const float phase = ui.frozen ? 0.0f : static_cast<float>(std::fmod(ui.now_, 1.1) / 1.1);
        ui.animating_ = !ui.frozen;
        track->draw = [phase](Painter& p, const Box& b) {
            p.save();
            p.clip(b, 2);
            p.rect({b.x + (-0.4f + 1.4f * phase * phase * (3 - 2 * phase)) * b.w, b.y, 0.4f * b.w, b.h}, kBrand);
            p.restore();
        };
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
    app->height = 700;
    app->add(views.titleBar());
    if (phase == "home") {
        NodePtr body = row("div.body", 0, Align::Stretch);
        body->height = 656;
        body->add(views.sidebar());
        NodePtr content = box("div.content");
        content->grow = 1;
        content->basis = 0;
        content->background = kBg;
        content->clipChildren = true;
        // (the scrollbar's 12 pixels are kept free whether or not there is one)
        pad(*content, 0, 12, 0, 0);
        content->add(page_ == "mods" ? views.mods() : page_ == "shaders" ? views.shaders() : page_ == "logs" ? views.logs() : page_ == "settings" ? views.settings() : views.home());
        content->id = "content";
        body->add(std::move(content));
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
    layout.run(*root_, 0, 0, 1100, 700);
    // the page's scroll
    scrollMax_ = 0;
    if (phase == "home") {
        Node& content = *root_->children[1]->children[1];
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
        layout.run(*overlay_, 12, 0, 207);
        shift(*overlay_, 0, 630 - overlay_->box.h);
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
