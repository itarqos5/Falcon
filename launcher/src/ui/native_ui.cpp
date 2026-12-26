#include "native_ui.hpp"

#include <algorithm>
#include <cmath>

namespace launcher::ui {

using nlohmann::json;

NativeUi::NativeUi(Platform platform, std::string startPage) : platform_(std::move(platform)), page_(startPage.empty() ? "home" : std::move(startPage)) {}

void NativeUi::start() { call("uiReady", json::object()); }

void NativeUi::call(const std::string& method, json params, std::function<void(bool, const json&)> done) {
    const int id = nextId_++;
    if (done) waiting_[id] = std::move(done);
    const std::string answer = platform_.send(json{{"id", id}, {"method", method}, {"params", std::move(params)}}.dump());
    if (!answer.empty()) receive(answer);
    dirty_ = true;
}

void NativeUi::receive(const std::string& message) {
    const json m = json::parse(message, nullptr, false);
    if (!m.is_object()) return;
    if (m.value("event", "") == "state" && m.contains("state")) {
        const std::string before = state_.is_object() ? state_.value("phase", "") : "";
        state_ = m["state"];
        const std::string phase = state_.value("phase", "");
        // Signing out (or in again) starts from the home page.
        if (phase != before && (phase == "signin" || phase == "setup")) page_ = "home", accountOpen_ = false;
    } else if (m.contains("id") && m["id"].is_number_integer()) {
        const auto found = waiting_.find(m["id"].get<int>());
        if (found == waiting_.end()) return;
        const auto done = std::move(found->second);
        waiting_.erase(found);
        const bool ok = m.value("ok", false);
        const json empty = json::object();
        const auto part = m.find(ok ? "result" : "error");
        done(ok, part != m.end() && part->is_object() ? *part : empty);
    } else {
        return;
    }
    dirty_ = true;
    platform_.redraw();
}

void NativeUi::go(const std::string& page) {
    if (page == page_) return;
    page_ = page;
    scroll_ = 0;
    accountOpen_ = loaderOpen_ = false;
    modsEntered_ = shadersEntered_ = false;
    focused_.clear();
    dirty_ = true;
}

void NativeUi::after(double seconds, std::function<void()> fn) { timers_.push_back({now_ + seconds, std::move(fn)}); }

void NativeUi::copy(const std::string& value, const std::string& button) {
    platform_.setClipboard(value);
    copied_ = button;
    after(1.6, [this, button] {
        if (copied_ == button) copied_.clear();
        dirty_ = true;
    });
    dirty_ = true;
}

void NativeUi::searchMods(int offset) {
    const int mine = ++modSearch_;
    modsLoading_ = true;
    modsError_.clear();
    std::string query = modsField_.text;
    while (!query.empty() && query.back() == ' ') query.pop_back();
    while (!query.empty() && query.front() == ' ') query.erase(query.begin());
    call("searchMods", {{"query", query}, {"loader", loader_}, {"offset", offset}}, [this, mine, offset](bool ok, const json& result) {
        if (mine != modSearch_ || result.value("superseded", false)) return;
        modsLoading_ = false;
        if (!ok) {
            modsError_ = result.value("message", "The launcher could not do that.");
            return;
        }
        if (offset == 0) modHits_ = json::array();
        for (const json& hit : result.value("hits", json::array())) modHits_.push_back(hit);
        modTotal_ = result.value("total", 0);
    });
}

void NativeUi::searchShaders() {
    const int mine = ++shaderSearch_;
    shadersLoading_ = true;
    shadersError_.clear();
    call("searchShaders", {{"query", shaderField_.text}}, [this, mine](bool ok, const json& result) {
        if (mine != shaderSearch_) return;
        shadersLoading_ = false;
        if (!ok) {
            shadersError_ = result.value("message", "The launcher could not do that.");
            return;
        }
        shaderHits_ = result.value("hits", json::array());
        shaderTotal_ = result.value("total", 0);
    });
}

void NativeUi::tick(double now) {
    now_ = now;
    const bool home = state_.is_object() && state_.value("phase", "") == "home";
    if (home && page_ == "mods" && !modsEntered_) {
        modsEntered_ = true;
        modsField_ = {};
        loader_.clear();
        modHits_ = json::array();
        modTotal_ = 0;
        modFailures_.clear();
        searchMods(0);
    }
    if (home && page_ == "shaders" && !shadersEntered_) {
        shadersEntered_ = true;
        shaderField_ = {};
        shaderTab_ = "installed";
        shaderHits_ = json::array();
        shaderTotal_ = 0;
        shaderNotice_.clear();
        searchShaders();
    }
    if (home && page_ == "logs") {
        if (now >= logNext_) {
            logNext_ = now + 4;
            call("getLog", json::object(), [this](bool ok, const json& result) {
                const std::string fresh = ok ? result.value("text", "") : "The log could not be read.";
                if (fresh != log_) logToEnd_ = true;
                log_ = fresh;
                logLoaded_ = true;
            });
        }
    } else {
        logNext_ = 0;
    }
    if (searchAt_ > 0 && now >= searchAt_) {
        searchAt_ = 0;
        if (page_ == "mods") searchMods(0);
        else if (page_ == "shaders") searchShaders();
    }
    for (std::size_t i = 0; i < timers_.size();) {
        if (timers_[i].at > now) {
            ++i;
            continue;
        }
        const auto fn = std::move(timers_[i].fn);
        timers_.erase(timers_.begin() + static_cast<std::ptrdiff_t>(i));
        fn();
    }
}

// The .btn and friends change colour over 0.12 s.
Color NativeUi::fade(const std::string& id, Color target) {
    auto [it, fresh] = fades_.try_emplace(id, Fade{target, target, 0});
    Fade& f = it->second;
    const auto current = [&] {
        const float t = frozen ? 1.0f : static_cast<float>(std::clamp((now_ - f.since) / 0.12, 0.0, 1.0));
        if (t >= 1) return f.to;
        Color out = 0;
        for (int shiftBy = 0; shiftBy < 32; shiftBy += 8) {
            const float a = static_cast<float>((f.from >> shiftBy) & 255), b = static_cast<float>((f.to >> shiftBy) & 255);
            out |= static_cast<Color>(a + (b - a) * t + 0.5f) << shiftBy;
        }
        return out;
    };
    if (!fresh && f.to != target) f = {current(), target, now_};
    const Color now = current();
    if (now != f.to) animating_ = true;
    return now;
}

void NativeUi::paint(void* pixels, int width, int height, float scale) {
    rebuild();
    dirty_ = false;
    const sk::ImageInfo info{nullptr, width, height, 6 /* BGRA */, 1 /* opaque */};
    sk::SurfaceProps* props = textProps();
    sk::Surface* surface = sk::sk_surface_new_raster_direct(&info, pixels, static_cast<std::size_t>(width) * 4, nullptr, nullptr, props);
    sk::sk_surfaceprops_delete(props);
    if (surface == nullptr) return;
    sk::Canvas* canvas = sk::sk_surface_get_canvas(surface);
    {
        Painter painter(canvas, fonts_);
        if (scale == 1.0f) painter.target(pixels, width, height);
        sk::sk_canvas_clear(canvas, 0xff0c0708);
        sk::sk_canvas_save(canvas);
        sk::sk_canvas_scale(canvas, scale, scale);
        paintTree(painter, *root_);
        // The page's scrollbar: 12 wide, its thumb inset by 3.
        thumb_ = {};
        if (scrollMax_ > 0) {
            const float view = 656, length = std::max(30.0f, std::round(view * view / contentHeight_));
            thumb_ = {1088, 44 + std::round((view - length) * scroll_ / scrollMax_), 12, length};
            const bool hot = draggingThumb_ || thumb_.contains(mouseX_, mouseY_);
            painter.rect({thumb_.x + 3, thumb_.y + 3, 6, thumb_.h - 6}, hot ? rgb(0x552a33) : rgb(0x3a1d24), 3);
        }
        if (overlay_) paintTree(painter, *overlay_);
        if (focusVisible_ && !focused_.empty()) {
            const std::function<const Node*(const Node&)> find = [&](const Node& n) -> const Node* {
                if (n.id == focused_) return &n;
                for (const auto& c : n.children) {
                    if (const Node* found = find(*c)) return found;
                }
                return nullptr;
            };
            const Node* node = overlay_ ? find(*overlay_) : nullptr;
            if (node == nullptr) node = find(*root_);
            if (node != nullptr) painter.outline({node->box.x - 4, node->box.y - 4, node->box.w + 8, node->box.h + 8}, rgb(0xff8d97), 2, node->radius + 4);
        }
        // (the page's inset hairline round the window, on the pages with no panels of their own)
        if (state_.is_object() && state_.value("phase", "") != "home") {
            const Color hair = rgba(255, 255, 255, 0.06f);  // (the top of it is under the title bar)
            painter.rect({0, 44, 1, 655}, hair);
            painter.rect({1099, 44, 1, 655}, hair);
            painter.rect({0, 699, 1100, 1}, hair);
        }
        sk::sk_canvas_restore(canvas);
    }
    sk::sk_surface_unref(surface);
}

const sk::Image* NativeUi::picture(const std::string& dataUri) {
    const auto found = images_.find(dataUri);
    if (found != images_.end()) return found->second;
    if (images_.size() > 400) {
        for (auto& [uri, image] : images_) {
            if (image != nullptr) sk::sk_image_unref(image);
        }
        images_.clear();
    }
    return images_.emplace(dataUri, decodeImage(dataUriBytes(dataUri))).first->second;
}

std::string NativeUi::tooltip() const {
    const std::function<const Node*(const Node&)> find = [&](const Node& n) -> const Node* {
        if (n.id == hovered_) return &n;
        for (const auto& c : n.children) {
            if (const Node* found = find(*c)) return found;
        }
        return nullptr;
    };
    if (hovered_.empty() || !root_) return "";
    const Node* node = overlay_ ? find(*overlay_) : nullptr;
    if (node == nullptr) node = find(*root_);
    return node != nullptr ? node->title : "";
}

void NativeUi::mouseMove(float x, float y) {
    mouseX_ = x, mouseY_ = y;
    if (draggingThumb_ && thumb_.h > 0) {
        scroll_ = std::clamp((y - thumbGrab_ - 44) / (656 - thumb_.h) * scrollMax_, 0.0f, scrollMax_);
        dirty_ = true;
        platform_.redraw();
        return;
    }
    if (!root_) return;
    Node* hit = overlay_ ? hitTest(*overlay_, x, y) : nullptr;
    if (hit == nullptr) hit = hitTest(*root_, x, y);
    const std::string id = hit != nullptr ? hit->id : "";
    cursor_ = hit != nullptr && hit->click ? Cursor::Hand : hit != nullptr && hit->focusable ? Cursor::Text : Cursor::Arrow;
    if (id != hovered_) {
        hovered_ = id;
        dirty_ = true;
    }
    platform_.redraw();
}

void NativeUi::mouseLeave() {
    mouseX_ = mouseY_ = -1;
    hovered_.clear();
    platform_.redraw();
}

bool NativeUi::dragAt(float x, float y) const { return y < 44 && x < 1008 && x >= 0 && y >= 0; }

void NativeUi::mouseDown(float x, float y) {
    mouseMove(x, y);
    focusVisible_ = false;
    if (thumb_.h > 0 && x >= 1088 && y >= 44) {
        if (!thumb_.contains(x, y)) scroll_ = std::clamp(scroll_ + (y < thumb_.y ? -590.0f : 590.0f), 0.0f, scrollMax_);
        else draggingThumb_ = true, thumbGrab_ = y - thumb_.y;
        platform_.redraw();
        return;
    }
    Node* hit = overlay_ ? hitTest(*overlay_, x, y) : nullptr;
    if (hit == nullptr && overlay_) {  // a press outside an open menu closes it (and still does what it does)
        const bool onOpener = hovered_ == "account" || hovered_ == "loader";
        if (!onOpener) accountOpen_ = loaderOpen_ = false;
    }
    if (hit == nullptr && root_) hit = hitTest(*root_, x, y);
    pressed_ = hit != nullptr ? hit->id : "";
    focused_ = hit != nullptr && hit->focusable ? hit->id : "";
    if (focused_ == "modSearch" || focused_ == "shaderSearch") {
        SearchField& field = focused_ == "modSearch" ? modsField_ : shaderField_;
        const Node& input = *hit->children[1];
        TextStyle style;
        style.size = 13.5f;
        std::size_t best = 0;
        float distance = 1e9f;
        for (std::size_t i = 0; i <= field.text.size(); ++i) {
            if (i < field.text.size() && (static_cast<unsigned char>(field.text[i]) & 0xc0) == 0x80) continue;
            const float d = std::abs(input.box.x + fonts_.shape(style, std::string_view(field.text).substr(0, i)).width - x);
            if (d < distance) distance = d, best = i;
        }
        field.caret = field.anchor = best;
    }
    dirty_ = true;
    platform_.redraw();
}

void NativeUi::mouseUp(float x, float y) {
    if (draggingThumb_) {
        draggingThumb_ = false;
        platform_.redraw();
        return;
    }
    Node* hit = overlay_ ? hitTest(*overlay_, x, y) : nullptr;
    if (hit == nullptr && root_) hit = hitTest(*root_, x, y);
    const std::string pressed = std::exchange(pressed_, "");
    if (hit != nullptr && hit->id == pressed && hit->click) {
        const auto fn = hit->click;  // (the node is replaced by the next drawing)
        fn();
        dirty_ = true;
    }
    platform_.redraw();
}

void NativeUi::wheel(float notches) {
    Node* hit = root_ ? hitTest(*root_, mouseX_, mouseY_) : nullptr;
    if (hit != nullptr && hit->id == "log") logScroll_ -= notches * 100;
    else scroll_ = std::clamp(scroll_ - notches * 100, 0.0f, scrollMax_);
    loaderOpen_ = false;
    dirty_ = true;
    platform_.redraw();
    mouseMove(mouseX_, mouseY_);
}

void NativeUi::character(const std::string& utf8) {
    if (focused_ != "modSearch" && focused_ != "shaderSearch") return;
    SearchField& field = focused_ == "modSearch" ? modsField_ : shaderField_;
    const std::size_t from = std::min(field.caret, field.anchor), to = std::max(field.caret, field.anchor);
    if (field.text.size() - (to - from) + utf8.size() > 200) return;
    field.text.replace(from, to - from, utf8);
    field.caret = field.anchor = from + utf8.size();
    searchAt_ = now_ + 0.35;
    dirty_ = true;
    platform_.redraw();
}

void NativeUi::key(Key key, bool shiftHeld, bool control) {
    const bool typing = focused_ == "modSearch" || focused_ == "shaderSearch";
    if (key == Key::Escape) accountOpen_ = loaderOpen_ = false;
    if (key == Key::Tab && root_) {
        std::vector<std::string> order;
        const std::function<void(const Node&)> collect = [&](const Node& n) {
            if (n.focusable) order.push_back(n.id);
            for (const auto& c : n.children) collect(*c);
        };
        collect(*root_);
        if (overlay_) collect(*overlay_);
        if (!order.empty()) {
            const auto at = std::find(order.begin(), order.end(), focused_);
            std::size_t i = at == order.end() ? (shiftHeld ? order.size() - 1 : 0) : static_cast<std::size_t>(at - order.begin());
            if (at != order.end()) i = (i + order.size() + (shiftHeld ? -1 : 1)) % order.size();
            focused_ = order[i];
            focusVisible_ = true;
        }
    } else if (typing) {
        SearchField& field = focused_ == "modSearch" ? modsField_ : shaderField_;
        std::string& t = field.text;
        const auto step = [&](std::size_t i, int by) {
            do {
                if ((by < 0 && i == 0) || (by > 0 && i >= t.size())) return i;
                i = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(i) + by);
            } while (i < t.size() && (static_cast<unsigned char>(t[i]) & 0xc0) == 0x80);
            return i;
        };
        const std::size_t from = std::min(field.caret, field.anchor), to = std::max(field.caret, field.anchor);
        const auto erase = [&](std::size_t a, std::size_t b) {
            if (a == b) return;
            t.erase(a, b - a);
            field.caret = field.anchor = a;
            searchAt_ = now_ + 0.35;
        };
        const auto move = [&](std::size_t to_) {
            field.caret = to_;
            if (!shiftHeld) field.anchor = to_;
        };
        if (key == Key::Left) move(step(field.caret, -1));
        else if (key == Key::Right) move(step(field.caret, 1));
        else if (key == Key::Home) move(0);
        else if (key == Key::End) move(t.size());
        else if (key == Key::Backspace) erase(from != to ? from : step(from, -1), to);
        else if (key == Key::Delete) erase(from, from != to ? to : step(to, 1));
        else if (control && key == Key::A) field.anchor = 0, field.caret = t.size();
        else if (control && (key == Key::C || key == Key::X) && from != to) {
            platform_.setClipboard(t.substr(from, to - from));
            if (key == Key::X) erase(from, to);
        } else if (control && key == Key::V) {
            std::string pasted = platform_.clipboard();
            std::erase_if(pasted, [](char c) { return c == '\r' || c == '\n' || c == '\t'; });
            character(pasted);
        }
    } else if ((key == Key::Enter || key == Key::Space) && !focused_.empty() && root_) {
        const std::function<Node*(Node&)> find = [&](Node& n) -> Node* {
            if (n.id == focused_) return &n;
            for (auto& c : n.children) {
                if (Node* found = find(*c)) return found;
            }
            return nullptr;
        };
        Node* node = overlay_ ? find(*overlay_) : nullptr;
        if (node == nullptr) node = find(*root_);
        if (node != nullptr && node->click) {
            const auto fn = node->click;
            fn();
        }
    }
    dirty_ = true;
    platform_.redraw();
}

namespace {

// ".search input", ".btn.play", ".nav-btn": the nodes a selector of scenarios.mjs names, in document order.
bool matches(const Node& node, const std::string& compound) {
    if (compound.empty()) return false;
    if (compound[0] != '.') return node.cls.substr(0, node.cls.find('.')) == compound;
    std::size_t at = 0;
    while (at < compound.size()) {
        const std::size_t next = compound.find('.', at + 1);
        const std::string part = compound.substr(at, next == std::string::npos ? std::string::npos : next - at);
        const std::string classes = node.cls.find('.') == std::string::npos ? "" : node.cls.substr(node.cls.find('.')) + ".";
        if (classes.find(part + ".") == std::string::npos) return false;
        at = next == std::string::npos ? compound.size() : next;
    }
    return true;
}

void find(const Node& node, const std::vector<std::string>& selector, std::size_t depth, std::vector<const Node*>& out) {
    const bool here = matches(node, selector[std::min(depth, selector.size() - 1)]);
    if (here && depth + 1 >= selector.size()) out.push_back(&node);
    for (const auto& child : node.children) find(*child, selector, here && depth + 1 < selector.size() ? depth + 1 : depth, out);
}

void dumpNode(const Node& node, json& out) {
    const auto round2 = [](float v) { return std::round(v * 100) / 100; };
    const auto rect = [&](float x, float y, float w, float h) { return json::array({round2(x), round2(y), round2(w), round2(h)}); };
    if (!node.cls.empty()) {
        json entry{{"el", node.cls}, {"rect", rect(node.box.x, node.box.y, node.box.w, node.box.h)}};
        if (!node.pieces.empty()) {
            json lines = json::array();
            for (const auto& piece : node.pieces) lines.push_back({{"text", piece.text}, {"rects", json::array({rect(piece.x, piece.top, piece.width, piece.height)})}});
            entry["text"] = lines;
        }
        out.push_back(std::move(entry));
    } else if (!node.pieces.empty() && !out.empty()) {  // a bare run of text belongs to the element round it
        for (const auto& piece : node.pieces) out.back()["text"].push_back({{"text", piece.text}, {"rects", json::array({rect(piece.x, piece.top, piece.width, piece.height)})}});
    }
    for (const auto& child : node.children) dumpNode(*child, out);
}

}  // namespace

void NativeUi::script(const json& action) {
    if (!root_) return;
    if (action.contains("click") || action.contains("hover")) {
        const bool press = action.contains("click");
        std::string text = action.value(press ? "click" : "hover", "");
        std::vector<std::string> selector;
        for (std::size_t from = 0; from <= text.size();) {
            const std::size_t space = text.find(' ', from);
            selector.push_back(text.substr(from, space == std::string::npos ? std::string::npos : space - from));
            if (space == std::string::npos) break;
            from = space + 1;
        }
        std::vector<const Node*> found;
        if (overlay_) find(*overlay_, selector, 0, found);
        find(*root_, selector, 0, found);
        const std::size_t index = action.value("index", 0);
        if (index >= found.size()) return;
        const Box box = found[index]->box;
        const float x = box.x + box.w / 2, y = box.y + box.h / 2;
        mouseMove(x, y);
        if (press) mouseDown(x, y), mouseUp(x, y);
    } else if (action.contains("scroll")) {
        scroll_ = action.value("scroll", 0.0f);
        dirty_ = true;
    } else if (action.contains("type")) {
        character(action.value("type", ""));
    }
}

std::string NativeUi::dump() const {
    json out = json::array();
    if (root_) dumpNode(*root_, out);
    if (overlay_) dumpNode(*overlay_, out);
    return out.dump(-1, ' ', false, json::error_handler_t::replace);
}

}  // namespace launcher::ui
