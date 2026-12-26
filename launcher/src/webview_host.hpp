#pragma once

#include "setup.hpp"
#include "ui/window.hpp"

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

namespace launcher {

struct WebHostOptions {
    std::wstring title = L"Falcon Launcher";
    int clientWidth = 1100;   // in 96-dpi pixels: scaled for the monitor
    int clientHeight = 700;
    bool devtools = false;    // F12 / right click -> Inspect
    std::wstring startPage;   // "settings" or "logs": the window opens there (for screenshots)
    bool offscreen = false;   // the window sits outside every screen and never takes focus: for --screenshot, so a test run disturbs nobody
    bool frozen = false;      // animations held at their start (screenshots)
    // The libraries the window draws with, zipped.
    Blob skia, harfbuzz;
};

// The launcher's window, drawn by ui::Window, and the window of Microsoft's sign-in page.
//
// Only the sign-in needs a browser: Microsoft Edge WebView2, the engine Windows already has, loaded through a 190 KB loader DLL carried in
// this exe and started only when somebody signs in.
//
// Everything here runs on the thread that made it, except post(), setGameRunning() and close(), which any thread may call.
class WebHost {
public:
    struct Callbacks {
        std::function<std::string(const std::string&)> onMessage;  // a request of the interface; returns the answer (empty: none)
        std::function<void()> onPageLoaded;
    };

    WebHost(HINSTANCE instance, WebHostOptions options, Callbacks callbacks, Blob loaderDll);
    ~WebHost();
    WebHost(const WebHost&) = delete;
    WebHost& operator=(const WebHost&) = delete;

    // Makes the window and draws it.
    bool create();
    int run();  // the message loop; returns the exit code

    void post(const std::string& message);  // to the interface, any thread
    void setGameRunning(bool running);       // any thread: the window minimises while the game runs, and comes back after
    void close();                            // any thread
    void minimize();                         // any thread
    void startDrag();                        // start window dragging (caption drag)
    // Microsoft's sign-in page in a window of its own (any thread; the answer comes on the window's thread). `done` gets the first address that
    // begins with redirectPrefix and "" (the navigation is cancelled and the window closed), or "" and "cancelled" when the player closes the
    // window, or "" and a reason when it cannot be shown. The window is private browsing: nothing of the sign-in is kept in the launcher's profile.
    using SignInDone = std::function<void(const std::string& redirectedUrl, const std::string& error)>;
    void beginSignIn(const std::string& startUrl, const std::string& redirectPrefix, SignInDone done);
    void cancelSignIn();                     // any thread: closes that window ("cancelled")
    // Runs `fn` on the UI thread after `milliseconds` (UI thread only).
    void after(unsigned milliseconds, std::function<void()> fn);
    // The window as a PNG (UI thread). `done(true)` once written.
    void capture(const std::filesystem::path& file, std::function<void(bool)> done);
    void script(const std::string& action);  // one step of a screenshot run

    [[nodiscard]] bool pageLoaded() const { return loaded_.load(); }
    [[nodiscard]] HWND window() const { return hwnd_; }
    // The processes the web view runs in (for measuring memory): its browser process id, 0 until it exists.
    [[nodiscard]] unsigned long browserProcessId() const { return browserPid_.load(); }

private:
    struct Impl;
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK signInProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    struct SignInRequest;
    void openSignIn(std::unique_ptr<SignInRequest> request);
    bool startWebView(std::function<void()> whenReady);  // the WebView2 environment, made once
    void finishSignIn(const std::string& url, const std::string& error);

    HINSTANCE instance_;
    WebHostOptions options_;
    Callbacks callbacks_;
    Blob loaderDll_;
    HWND hwnd_ = nullptr;
    std::atomic<bool> loaded_{false};
    std::atomic<unsigned long> browserPid_{0};
    std::unique_ptr<Impl> impl_;
    std::unique_ptr<ui::Window> native_;
    std::unordered_map<UINT_PTR, std::function<void()>> timers_;
    UINT_PTR nextTimer_ = 1;
};

}  // namespace launcher
