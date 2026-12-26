#pragma once

// The native UI in the launcher's window: Windows messages in, pixels out. WebHost owns the window (and the sign-in window, which is
// Microsoft's web page and stays a web view); this draws what is in it.

#include "../setup.hpp"

#include <windows.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace launcher::ui {

class Window {
public:
    // `skia` and `harfbuzz` are the zipped libraries carried in the exe; they are unpacked under `bin` once. Null when they cannot be.
    static std::unique_ptr<Window> create(HWND hwnd, Blob skia, Blob harfbuzz, const std::filesystem::path& bin, const std::string& startPage,
                                          std::function<std::string(const std::string&)> send, bool frozen);
    ~Window();

    // The answer for a window message this handles, or nothing.
    std::optional<LRESULT> handle(UINT message, WPARAM wParam, LPARAM lParam);
    void receive(const std::string& message);

    void script(const std::string& action);  // one step of a screenshot run (JSON)
    // The window's contents as a PNG, and the layout beside it as <name>.json.
    bool capture(const std::filesystem::path& file);

private:
    struct Impl;
    explicit Window(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace launcher::ui
