#pragma once

// The launcher's window contents drawn natively: the React page (launcher/ui) rebuilt, element by element, on Skia. It talks to the app
// with the same JSON messages the page does (app.hpp), so nothing behind the window knows which of the two is showing.

#include "layout.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <map>

namespace launcher::ui {

enum class Key { Tab, Enter, Space, Escape, Left, Right, Home, End, Backspace, Delete, A, C, V, X };
enum class Cursor { Arrow, Hand, Text };

struct Platform {
    std::function<std::string(const std::string&)> send;  // a message to the app; returns the answer it has at once
    std::function<void(const std::string&)> setClipboard;
    std::function<std::string()> clipboard;
    std::function<void()> redraw;
};

class NativeUi {
public:
    NativeUi(Platform platform, std::string startPage);

    void receive(const std::string& message);  // an event or an answer from the app
    void start();                              // says uiReady

    // The window's contents into BGRA pixels, `scale` device pixels to a CSS pixel. `now` is in seconds; a frozen UI (screenshots) keeps
    // every animation at its start.
    void paint(void* pixels, int width, int height, float scale);
    void tick(double now);
    // Something moves on screen (spinner, pulse, a fading colour): the window should keep drawing.
    [[nodiscard]] bool animating() const { return animating_; }
    [[nodiscard]] bool needsPaint() const { return dirty_ || animating_; }
    [[nodiscard]] std::string tooltip() const;  // of what the pointer rests on; empty for none

    void mouseMove(float x, float y);
    void mouseLeave();
    void mouseDown(float x, float y);
    void mouseUp(float x, float y);
    void wheel(float notches);
    void key(Key key, bool shift, bool control);
    void character(const std::string& utf8);
    [[nodiscard]] Cursor cursor() const { return cursor_; }
    // True where a press should drag the window: the empty title bar.
    [[nodiscard]] bool dragAt(float x, float y) const;

    bool frozen = false;
    // The window's file dialog for mod files (it hands what is chosen to addModFiles), and what to say about the last attempt.
    std::function<void()> pickMods;
    void addModFiles(const std::vector<std::filesystem::path>& files);
    // One scripted step of a screenshot run: {"click"|"hover": selector, "index"}, {"scroll": y}, {"type": text}.
    void script(const nlohmann::json& action);

private:
    friend struct Views;
    void call(const std::string& method, nlohmann::json params, std::function<void(bool, const nlohmann::json&)> done = {});
    void rebuild();
    void searchMods(int offset);
    void searchShaders();
    Color fade(const std::string& id, Color target);
    void go(const std::string& page);
    void after(double seconds, std::function<void()> fn);
    void copy(const std::string& text, const std::string& button);

    Platform platform_;
    Fonts fonts_;
    nlohmann::json state_;
    std::string page_;
    NodePtr root_, overlay_;
    bool dirty_ = true, animating_ = false;
    double now_ = 0;
    float width_ = 1100, height_ = 700;  // the window, in CSS pixels
    float mouseX_ = -1, mouseY_ = -1;
    std::string hovered_, pressed_, focused_;
    bool focusVisible_ = false;
    Cursor cursor_ = Cursor::Arrow;
    int nextId_ = 1;
    std::map<int, std::function<void(bool, const nlohmann::json&)>> waiting_;
    std::string modNotice_;
    bool modNoticeBad_ = false;
    struct Timer {
        double at;
        std::function<void()> fn;
    };
    std::vector<Timer> timers_;
    struct Fade {
        Color from, to;
        double since;
    };
    std::map<std::string, Fade> fades_;

    // scrolling of the page
    float scroll_ = 0, scrollMax_ = 0, contentHeight_ = 0;
    bool draggingThumb_ = false;
    float thumbGrab_ = 0;
    Box thumb_;

    // the pages' own state
    bool accountOpen_ = false, loaderOpen_ = false;
    std::string copied_;
    struct SearchField {
        std::string text;
        std::size_t caret = 0, anchor = 0;
    } modsField_, shaderField_;
    std::string loader_;
    nlohmann::json modHits_ = nlohmann::json::array(), shaderHits_ = nlohmann::json::array();
    int modTotal_ = 0, shaderTotal_ = 0, modSearch_ = 0, shaderSearch_ = 0;
    bool modsLoading_ = false, shadersLoading_ = false, modsEntered_ = false, shadersEntered_ = false;
    std::string modsError_, shadersError_, shaderNotice_, shaderTab_ = "installed";
    std::map<std::string, std::string> modFailures_;
    std::string log_;
    bool logLoaded_ = false, logToEnd_ = false;
    float logScroll_ = 0;
    double logNext_ = 0, searchAt_ = 0;
    std::map<std::string, sk::Image*> images_;
    const sk::Image* picture(const std::string& dataUri);
};

}  // namespace launcher::ui
