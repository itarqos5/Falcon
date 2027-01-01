#include "window.hpp"
#include "../dpi.hpp"
#include "xp.hpp"

#include "../util.hpp"
#include "native_ui.hpp"
#include "falcon/assets/zip_archive.hpp"

#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <stb_image_write.h>

#include <algorithm>
#include <cwchar>
#include <vector>

namespace launcher::ui {

namespace {

constexpr UINT_PTR kFrameTimer = 0x7fff0001, kTipTimer = 0x7fff0002;
constexpr UINT kPickMods = WM_APP + 60;  // (posted: the dialog runs its own message loop, so not from inside a click)

// Unpacks the one file of a zip carried in the exe to <bin>/<stem>-<size>.dll (once: a new version of the library has another size).
std::filesystem::path unpack(Blob zip, const std::filesystem::path& bin, const std::string& stem) {
    auto archive = falcon::ZipArchive::fromBytes(std::vector<unsigned char>(zip.data, zip.data + zip.size));
    if (!archive || archive->entryCount() != 1) return {};
    const std::filesystem::path file = bin / (stem + "-" + std::to_string(zip.size) + ".dll");
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) return file;
    const auto bytes = archive->read(archive->names().front());
    if (!bytes) return {};
    std::filesystem::create_directories(bin, ec);
    if (!writeFileAtomic(file, std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()))) return {};
    return file;
}

// A file carried in the exe.
Blob carried(const wchar_t* name) {
    const HRSRC found = FindResourceW(nullptr, name, MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    const HGLOBAL loaded = found != nullptr ? LoadResource(nullptr, found) : nullptr;
    if (loaded == nullptr) return {};
    return Blob{static_cast<const unsigned char*>(LockResource(loaded)), SizeofResource(nullptr, found)};
}

double seconds() {
    static LARGE_INTEGER frequency{};
    if (frequency.QuadPart == 0) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart);
}

}  // namespace

struct Window::Impl {
    HWND hwnd = nullptr;
    HWND tip = nullptr;
    std::unique_ptr<NativeUi> ui;
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    void* pixels = nullptr;
    int width = 0, height = 0;
    bool tracking = false;
    bool frozen = false;
    std::string tipText;  // what the tooltip says, or is about to
    std::wstring tipWide;

    void hideTip() {
        KillTimer(hwnd, kTipTimer);
        if (tip != nullptr) SendMessageW(tip, TTM_TRACKACTIVATE, FALSE, 0);
    }
    TOOLINFOW tool() {
        TOOLINFOW info{};
        info.cbSize = TTTOOLINFOW_V2_SIZE;
        info.uFlags = TTF_TRACK | TTF_ABSOLUTE | TTF_TRANSPARENT;
        info.hwnd = hwnd;
        info.lpszText = tipWide.data();
        return info;
    }
    void showTip() {
        KillTimer(hwnd, kTipTimer);
        if (tipText.empty() || frozen) return;
        tipWide = widen(tipText);
        TOOLINFOW info = tool();
        if (tip == nullptr) {
            tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, 0, 0, 0, 0, hwnd, nullptr, nullptr, nullptr);
            SendMessageW(tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
            SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, 420);
        }
        SendMessageW(tip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&info));
        POINT at{};
        GetCursorPos(&at);
        SendMessageW(tip, TTM_TRACKPOSITION, 0, MAKELPARAM(at.x, at.y + 22));
        SendMessageW(tip, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&info));
    }

    float scale() const { return static_cast<float>(dpiOfWindow(hwnd)) / 96.0f; }

    bool surface() {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (rc.right <= 0 || rc.bottom <= 0) return false;
        if (rc.right == width && rc.bottom == height) return true;
        if (bitmap != nullptr) DeleteObject(bitmap);
        if (memory == nullptr) memory = CreateCompatibleDC(nullptr);
        width = rc.right, height = rc.bottom;
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        SelectObject(memory, bitmap);
        return bitmap != nullptr;
    }

    void schedule() {
        // A frame at a time while something moves (30 a second: every frame is drawn by the processor, and the game may be running beside
        // it); otherwise often enough for the log and the timers.
        SetTimer(hwnd, kFrameTimer, ui->animating() ? 33 : 200, nullptr);
    }
};

Window::Window(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Window::~Window() {
    if (impl_->bitmap != nullptr) DeleteObject(impl_->bitmap);
    if (impl_->memory != nullptr) DeleteDC(impl_->memory);
}

std::unique_ptr<Window> Window::create(HWND hwnd, Blob skia, Blob harfbuzz, const std::filesystem::path& bin, const std::string& startPage,
                                       std::function<std::string(const std::string&)> send, bool frozen) {
    sk::legacy = sizeof(void*) == 4 || xp::wanted();  // (32-bit carries only the old library)
    std::filesystem::path skiaDll = unpack(sk::legacy ? carried(L"FALCON_SKIA_XP") : skia, bin, sk::legacy ? "libSkiaSharp-old" : "libSkiaSharp");
    std::filesystem::path harfbuzzDll = unpack(harfbuzz, bin, "libHarfBuzzSharp");
    if (skiaDll.empty() || harfbuzzDll.empty()) return nullptr;
    if (sk::legacy) {
        const Blob standIn = carried(L"FALCON_XPSHIM");
        if (standIn.empty() || !xp::loadStandIn(standIn.data, standIn.size, bin)) return nullptr;
        skiaDll = xp::redirected(skiaDll);
        harfbuzzDll = xp::redirected(harfbuzzDll);
        if (skiaDll.empty() || harfbuzzDll.empty()) return nullptr;
    }
    if (!sk::load(skiaDll, harfbuzzDll)) return nullptr;
    auto impl = std::make_unique<Impl>();
    impl->hwnd = hwnd;
    impl->frozen = frozen;
    Platform platform;
    platform.send = std::move(send);
    platform.redraw = [hwnd] { InvalidateRect(hwnd, nullptr, FALSE); };
    platform.setClipboard = [hwnd](const std::string& value) {
        const std::wstring wide = widen(value);
        if (!OpenClipboard(hwnd)) return;
        EmptyClipboard();
        if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t))) {
            std::wmemcpy(static_cast<wchar_t*>(GlobalLock(memory)), wide.c_str(), wide.size() + 1);
            GlobalUnlock(memory);
            if (SetClipboardData(CF_UNICODETEXT, memory) == nullptr) GlobalFree(memory);
        }
        CloseClipboard();
    };
    platform.clipboard = [hwnd] {
        std::string out;
        if (!OpenClipboard(hwnd)) return out;
        if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
            if (const auto* wide = static_cast<const wchar_t*>(GlobalLock(data))) out = narrow(wide);
            GlobalUnlock(data);
        }
        CloseClipboard();
        return out;
    };
    impl->ui = std::make_unique<NativeUi>(std::move(platform), startPage);
    impl->ui->frozen = frozen;
    impl->ui->pickMods = [hwnd] { PostMessageW(hwnd, kPickMods, 0, 0); };
    DragAcceptFiles(hwnd, TRUE);
    impl->ui->tick(seconds());
    impl->ui->start();
    impl->schedule();
    InvalidateRect(hwnd, nullptr, FALSE);
    return std::unique_ptr<Window>(new Window(std::move(impl)));
}

void Window::receive(const std::string& message) { impl_->ui->receive(message); }

std::optional<LRESULT> Window::handle(UINT message, WPARAM wParam, LPARAM lParam) {
    Impl& w = *impl_;
    NativeUi& ui = *w.ui;
    const auto x = [&] { return static_cast<float>(GET_X_LPARAM(lParam)) / w.scale(); };
    const auto y = [&] { return static_cast<float>(GET_Y_LPARAM(lParam)) / w.scale(); };
    switch (message) {
        case WM_DROPFILES: {
            const HDROP drop = reinterpret_cast<HDROP>(wParam);
            std::vector<std::filesystem::path> files;
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count && i < 32; ++i) {
                wchar_t name[MAX_PATH]{};
                if (DragQueryFileW(drop, i, name, MAX_PATH) != 0) files.emplace_back(name);
            }
            DragFinish(drop);
            ui.addModFiles(files);
            InvalidateRect(w.hwnd, nullptr, FALSE);
            return 0;
        }
        case kPickMods: {
            wchar_t names[8192]{};
            OPENFILENAMEW dialog{};
            dialog.lStructSize = sizeof(dialog);
            dialog.hwndOwner = w.hwnd;
            dialog.lpstrFilter = L"Mod files (*.wasm, *.jar)\0*.wasm;*.jar\0";
            dialog.lpstrFile = names;
            dialog.nMaxFile = static_cast<DWORD>(std::size(names));
            dialog.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&dialog)) return 0;
            // (one file: its whole path; several: the folder, then each name, each ended with a zero)
            std::vector<std::filesystem::path> files;
            const std::filesystem::path first(names);
            for (const wchar_t* next = names + wcslen(names) + 1; *next != 0; next += wcslen(next) + 1) files.push_back(first / next);
            if (files.empty()) files.push_back(first);
            ui.addModFiles(files);
            InvalidateRect(w.hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w.hwnd, &ps);
            if (w.surface()) {
                GdiFlush();
                ui.tick(seconds());
                ui.paint(w.pixels, w.width, w.height, w.scale());
                BitBlt(dc, 0, 0, w.width, w.height, w.memory, 0, 0, SRCCOPY);
            }
            EndPaint(w.hwnd, &ps);
            w.schedule();
            return 0;
        }
        case WM_TIMER:
            if (wParam == kTipTimer) {
                w.showTip();
                return 0;
            }
            if (wParam != kFrameTimer) return std::nullopt;
            if (!IsIconic(w.hwnd)) {
                ui.tick(seconds());
                if (ui.needsPaint()) InvalidateRect(w.hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEMOVE:
            if (!w.tracking) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, w.hwnd, 0};
                w.tracking = TrackMouseEvent(&track) != FALSE;
            }
            ui.mouseMove(x(), y());
            if (const std::string text = ui.tooltip(); text != w.tipText) {
                w.hideTip();
                w.tipText = text;
                if (!text.empty()) SetTimer(w.hwnd, kTipTimer, 500, nullptr);
            }
            return 0;
        case WM_MOUSELEAVE:
            w.tracking = false;
            w.hideTip();
            w.tipText.clear();
            ui.mouseLeave();
            return 0;
        case WM_LBUTTONDOWN:
            w.hideTip();
            if (ui.dragAt(x(), y())) {
                ReleaseCapture();
                PostMessageW(w.hwnd, WM_SYSCOMMAND, SC_MOVE | 2, 0);
                return 0;
            }
            SetCapture(w.hwnd);
            ui.mouseDown(x(), y());
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            ui.mouseUp(x(), y());
            return 0;
        case WM_MOUSEWHEEL:
            ui.wheel(static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA);
            return 0;
        case WM_SETCURSOR: {
            if (LOWORD(lParam) != HTCLIENT) return std::nullopt;
            const Cursor c = ui.cursor();
            SetCursor(LoadCursorW(nullptr, c == Cursor::Hand ? IDC_HAND : c == Cursor::Text ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        case WM_KEYDOWN: {
            const bool shift = GetKeyState(VK_SHIFT) < 0, control = GetKeyState(VK_CONTROL) < 0;
            std::optional<Key> key;
            switch (wParam) {
                case VK_TAB: key = Key::Tab; break;
                case VK_RETURN: key = Key::Enter; break;
                case VK_SPACE: key = Key::Space; break;
                case VK_ESCAPE: key = Key::Escape; break;
                case VK_LEFT: key = Key::Left; break;
                case VK_RIGHT: key = Key::Right; break;
                case VK_HOME: key = Key::Home; break;
                case VK_END: key = Key::End; break;
                case VK_BACK: key = Key::Backspace; break;
                case VK_DELETE: key = Key::Delete; break;
                case 'A': if (control) key = Key::A; break;
                case 'C': if (control) key = Key::C; break;
                case 'V': if (control) key = Key::V; break;
                case 'X': if (control) key = Key::X; break;
                default: break;
            }
            if (key) ui.key(*key, shift, control);
            return 0;
        }
        case WM_CHAR: {
            static wchar_t high = 0;
            const auto c = static_cast<wchar_t>(wParam);
            if (c < 32 || c == 127) return 0;
            if (IS_HIGH_SURROGATE(c)) {
                high = c;
                return 0;
            }
            std::wstring text;
            if (IS_LOW_SURROGATE(c) && high != 0) text = {high, c};
            else text = {c};
            high = 0;
            ui.character(narrow(text));
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT* r = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(w.hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(w.hwnd, nullptr, FALSE);
            return 0;
        }
        default:
            return std::nullopt;
    }
}

void Window::script(const std::string& action) {
    const auto parsed = nlohmann::json::parse(action, nullptr, false);
    if (parsed.is_object()) impl_->ui->script(parsed);
}

bool Window::capture(const std::filesystem::path& file) {
    Impl& w = *impl_;
    if (!w.surface()) return false;
    w.ui->tick(seconds());
    w.ui->paint(w.pixels, w.width, w.height, w.scale());
    std::vector<unsigned char> rgb(static_cast<std::size_t>(w.width) * static_cast<std::size_t>(w.height) * 3);
    const auto* from = static_cast<const unsigned char*>(w.pixels);
    for (std::size_t i = 0; i < rgb.size() / 3; ++i) {
        rgb[i * 3] = from[i * 4 + 2];
        rgb[i * 3 + 1] = from[i * 4 + 1];
        rgb[i * 3 + 2] = from[i * 4];
    }
    std::string png;
    const auto append = [](void* out, void* data, int size) { static_cast<std::string*>(out)->append(static_cast<const char*>(data), static_cast<std::size_t>(size)); };
    if (stbi_write_png_to_func(append, &png, w.width, w.height, 3, rgb.data(), w.width * 3) == 0) return false;
    return writeFileAtomic(file, png);
}

}  // namespace launcher::ui
