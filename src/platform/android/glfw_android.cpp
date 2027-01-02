// The GLFW calls the game makes, on Android: one window that is the app's surface, an OpenGL ES 3.2 context from EGL, and input that the app queues from
// its own thread. A window made without a context (GLFW_NO_API) is for Vulkan, which makes its surface on the same ANativeWindow. Only what Falcon calls is here; the declarations are GLFW's own header, so the rest of the program is the same as on a desktop.

#include "falcon/platform/android.hpp"

#define GLFW_INCLUDE_NONE
#ifdef FALCON_HAS_VULKAN
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>  // (before GLFW's header, which then declares its Vulkan calls)
#include <vulkan/vulkan_android.h>
#endif
#include <GLFW/glfw3.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/log.h>
#include <android/native_window.h>
#include <dlfcn.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>

struct GLFWmonitor {
    int unused = 0;
};
struct GLFWcursor {
    int unused = 0;
};
struct GLFWwindow {
    void* user = nullptr;
    bool close = false;
    bool es = false;
    bool vulkan = false;  // no context: the Vulkan renderer draws on the ANativeWindow itself
    GLFWmousebuttonfun mouseButton = nullptr;
    GLFWkeyfun key = nullptr;
    GLFWcharfun character = nullptr;
    GLFWscrollfun scroll = nullptr;
    GLFWdropfun drop = nullptr;
    GLFWwindowclosefun closeRequest = nullptr;
};

namespace falcon::android {
namespace {

struct Event {
    enum class Kind { Touch, Key, Char } kind;
    int a = 0;  // touch phase; key; code point
    int b = 0;  // finger; action
    int mods = 0;
    double x = 0.0, y = 0.0;
};

struct State {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Event> events;
    ANativeWindow* pending = nullptr;  // the surface the app has now
    ANativeWindow* current = nullptr;  // the surface EGL draws on (game thread)
    bool surfaceChanged = false;
    std::atomic<unsigned> generation{0};  // of `current`
    bool closeAsked = false;

    // game thread only
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    GLFWwindow* window = nullptr;
    int width = 1;
    int height = 1;
    int interval = 1;
    double cursorX = 0.0, cursorY = 0.0;
    std::array<bool, GLFW_KEY_LAST + 1> keys{};
    std::function<void(int, int, double, double)> touch;
    std::string clipboard;
    Host host;
};

State& state() {
    static State s;
    return s;
}

void log(const char* what) { __android_log_print(ANDROID_LOG_ERROR, "falcon", "%s (EGL error 0x%x)", what, static_cast<unsigned>(eglGetError())); }

void readSize() {
    State& s = state();
    if (s.context == EGL_NO_CONTEXT && s.current != nullptr) {
        const int w = ANativeWindow_getWidth(s.current), h = ANativeWindow_getHeight(s.current);
        if (w > 0 && h > 0) {
            s.width = w;
            s.height = h;
        }
        return;
    }
    EGLint w = 0, h = 0;
    if (s.surface != EGL_NO_SURFACE && eglQuerySurface(s.display, s.surface, EGL_WIDTH, &w) && eglQuerySurface(s.display, s.surface, EGL_HEIGHT, &h) && w > 0 && h > 0) {
        s.width = w;
        s.height = h;
    }
}

void dropSurface() {
    State& s = state();
    if (s.surface != EGL_NO_SURFACE) {
        eglMakeCurrent(s.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(s.display, s.surface);
        s.surface = EGL_NO_SURFACE;
    }
    if (s.current != nullptr) {
        ANativeWindow_release(s.current);
        s.current = nullptr;
    }
}

// Takes over the surface the app has now (game thread, the lock held).
void adoptSurface() {
    State& s = state();
    if (!s.surfaceChanged) return;
    s.surfaceChanged = false;
    dropSurface();  // (a Vulkan surface holds its own reference to the window, so letting ours go here is safe for it too)
    s.current = s.pending;
    s.pending = nullptr;
    ++s.generation;
    if (s.current != nullptr && s.context == EGL_NO_CONTEXT) {
        s.width = ANativeWindow_getWidth(s.current);
        s.height = ANativeWindow_getHeight(s.current);
    }
    if (s.current != nullptr && s.context != EGL_NO_CONTEXT) {
        s.surface = eglCreateWindowSurface(s.display, s.config, s.current, nullptr);
        if (s.surface == EGL_NO_SURFACE || !eglMakeCurrent(s.display, s.surface, s.surface, s.context)) log("the screen's surface could not be used");
        eglSwapInterval(s.display, s.interval);
        readSize();
    }
    s.changed.notify_all();
}

}  // namespace

void setSurface(ANativeWindow* window) {
    State& s = state();
    std::unique_lock<std::mutex> lock(s.mutex);
    if (s.pending != nullptr) ANativeWindow_release(s.pending);
    s.pending = window;
    s.surfaceChanged = true;
    s.changed.notify_all();
    // (The system destroys the surface when this returns: give the game thread a moment to stop drawing on it. The reference held on it keeps a late one safe.)
    if (window == nullptr) s.changed.wait_for(lock, std::chrono::milliseconds(1500), [&] { return !s.surfaceChanged; });
}

void pushTouch(Touch phase, int finger, double x, double y) {
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    s.events.push_back({Event::Kind::Touch, static_cast<int>(phase), finger, 0, x, y});
}

void pushKey(int glfwKey, bool down, int glfwMods) {
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    s.events.push_back({Event::Kind::Key, glfwKey, down ? GLFW_PRESS : GLFW_RELEASE, glfwMods});
}

void pushChar(unsigned int codePoint) {
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    s.events.push_back({Event::Kind::Char, static_cast<int>(codePoint)});
}

void requestClose() {
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    s.closeAsked = true;
    s.changed.notify_all();
}

unsigned surfaceGeneration() { return state().generation.load(); }
bool hasSurface() {
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    return !s.surfaceChanged && s.current != nullptr;
}
void setHost(Host host) { state().host = std::move(host); }
void setTouchHandler(std::function<void(int, int, double, double)> handler) { state().touch = std::move(handler); }
void showKeyboard(bool show) {
    if (state().host.showKeyboard) state().host.showKeyboard(show);
}
void openUrl(const std::string& url) {
    if (state().host.openUrl) state().host.openUrl(url);
}
void showError(const std::string& message) {
    __android_log_print(ANDROID_LOG_ERROR, "falcon", "%s", message.c_str());
    if (state().host.showError) state().host.showError(message);
}

}  // namespace falcon::android

using falcon::android::Event;
using falcon::android::state;

namespace {
int g_clientApi = GLFW_OPENGL_API;
GLFWmonitor g_monitor;
GLFWvidmode g_mode{};
}  // namespace

extern "C" {

int glfwInit() { return GLFW_TRUE; }
void glfwTerminate() {}
GLFWerrorfun glfwSetErrorCallback(GLFWerrorfun) { return nullptr; }
void glfwInitHint(int, int) {}
int glfwGetPlatform() { return 0; }
void glfwDefaultWindowHints() { g_clientApi = GLFW_OPENGL_API; }
void glfwWindowHint(int hint, int value) {
    if (hint == GLFW_CLIENT_API) g_clientApi = value;
}
void glfwWindowHintString(int, const char*) {}

GLFWwindow* glfwCreateWindow(int, int, const char*, GLFWmonitor*, GLFWwindow*) {
    auto& s = state();
    const bool noContext = g_clientApi == GLFW_NO_API;
    if (!noContext && g_clientApi != GLFW_OPENGL_ES_API) return nullptr;  // (there is no desktop OpenGL here)
    {   // the app starts the game once it has a surface; one that went away again is waited for
        std::unique_lock<std::mutex> lock(s.mutex);
        s.changed.wait_for(lock, std::chrono::seconds(10), [&] { return (s.surfaceChanged && s.pending != nullptr) || s.current != nullptr; });
    }
    if (noContext) {
        const std::lock_guard<std::mutex> lock(s.mutex);
        falcon::android::adoptSurface();
        if (s.current == nullptr) return nullptr;
        s.window = new GLFWwindow();
        s.window->vulkan = true;
        return s.window;
    }
    s.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (s.display == EGL_NO_DISPLAY || !eglInitialize(s.display, nullptr, nullptr)) {
        falcon::android::log("EGL could not be started");
        return nullptr;
    }
    EGLint count = 0;
    for (const EGLint depth : {24, 16}) {
        const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                 EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, depth, EGL_STENCIL_SIZE, depth == 24 ? 8 : 0, EGL_NONE};
        if (eglChooseConfig(s.display, wanted, &s.config, 1, &count) && count > 0) break;
    }
    if (count == 0) {
        falcon::android::log("no suitable EGL configuration");
        return nullptr;
    }
    const EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2, EGL_NONE};
    s.context = eglCreateContext(s.display, s.config, EGL_NO_CONTEXT, version);
    if (s.context == EGL_NO_CONTEXT) {
        falcon::android::log("this phone has no OpenGL ES 3.2");
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.current != nullptr) {  // (a surface adopted before there was a context)
            s.pending = s.current;
            s.current = nullptr;
            s.surfaceChanged = true;
        }
        falcon::android::adoptSurface();
    }
    if (s.surface == EGL_NO_SURFACE) return nullptr;
    s.window = new GLFWwindow();
    s.window->es = true;
    return s.window;
}

void glfwDestroyWindow(GLFWwindow* window) {
    auto& s = state();
    if (window == nullptr || window != s.window) return;
    if (window->vulkan) {  // (the app's surface stays: an OpenGL window may be made on it next)
        s.window = nullptr;
        delete window;
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(s.mutex);
        falcon::android::dropSurface();
    }
    if (s.context != EGL_NO_CONTEXT) eglDestroyContext(s.display, s.context);
    s.context = EGL_NO_CONTEXT;
    eglTerminate(s.display);
    s.window = nullptr;
    delete window;
}

void glfwMakeContextCurrent(GLFWwindow* window) {
    auto& s = state();
    if (window == nullptr) {
        eglMakeCurrent(s.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    } else {
        eglMakeCurrent(s.display, s.surface, s.surface, s.context);
    }
}

GLFWglproc glfwGetProcAddress(const char* name) {
    static void* library = dlopen("libGLESv3.so", RTLD_NOW);
    if (library != nullptr) {
        if (void* core = dlsym(library, name)) return reinterpret_cast<GLFWglproc>(core);
    }
    return reinterpret_cast<GLFWglproc>(eglGetProcAddress(name));
}

void glfwSwapBuffers(GLFWwindow*) {
    auto& s = state();
    if (s.surface != EGL_NO_SURFACE) eglSwapBuffers(s.display, s.surface);
}

void glfwSwapInterval(int interval) {
    auto& s = state();
    s.interval = interval;
    if (s.surface != EGL_NO_SURFACE) eglSwapInterval(s.display, interval);
}

void glfwPollEvents() {
    auto& s = state();
    std::deque<Event> events;
    {
        std::unique_lock<std::mutex> lock(s.mutex);
        falcon::android::adoptSurface();
        // The app is not on the screen: there is nothing to draw on, so the game waits here until it is back.
        const bool vulkan = s.window != nullptr && s.window->vulkan;
        while ((vulkan ? s.current == nullptr : s.surface == EGL_NO_SURFACE && s.context != EGL_NO_CONTEXT) && !s.closeAsked) {
            s.changed.wait(lock, [&] { return s.surfaceChanged || s.closeAsked; });
            falcon::android::adoptSurface();
        }
        if (s.closeAsked && s.window != nullptr && !s.window->close) {
            s.window->close = true;
            if (s.window->closeRequest != nullptr) s.window->closeRequest(s.window);  // (after the flag, as GLFW does: it can take it back)
        }
        events.swap(s.events);
    }
    falcon::android::readSize();
    GLFWwindow* window = s.window;
    if (window == nullptr) return;
    for (const Event& event : events) {
        if (event.kind == Event::Kind::Touch) {
            if (event.b == 0) {
                s.cursorX = event.x;
                s.cursorY = event.y;
            }
            if (s.touch) s.touch(event.a, event.b, event.x, event.y);
        } else if (event.kind == Event::Kind::Key) {
            if (event.a >= 0 && event.a <= GLFW_KEY_LAST) s.keys[static_cast<std::size_t>(event.a)] = event.b == GLFW_PRESS;
            if (window->key != nullptr) window->key(window, event.a, 0, event.b, event.mods);
        } else if (window->character != nullptr) {
            window->character(window, static_cast<unsigned int>(event.a));
        }
    }
}

int glfwWindowShouldClose(GLFWwindow* window) { return window->close ? GLFW_TRUE : GLFW_FALSE; }
void glfwSetWindowShouldClose(GLFWwindow* window, int value) { window->close = value != 0; }
void glfwShowWindow(GLFWwindow*) {}
void glfwFocusWindow(GLFWwindow*) {}
void glfwSetWindowIcon(GLFWwindow*, int, const GLFWimage*) {}
int glfwGetWindowAttrib(GLFWwindow*, int attribute) { return attribute == GLFW_FOCUSED ? GLFW_TRUE : GLFW_FALSE; }
void glfwSetWindowUserPointer(GLFWwindow* window, void* pointer) { window->user = pointer; }
void* glfwGetWindowUserPointer(GLFWwindow* window) { return window->user; }

void glfwGetFramebufferSize(GLFWwindow*, int* width, int* height) {
    if (width != nullptr) *width = state().width;
    if (height != nullptr) *height = state().height;
}
void glfwGetWindowSize(GLFWwindow* window, int* width, int* height) { glfwGetFramebufferSize(window, width, height); }
void glfwGetWindowPos(GLFWwindow*, int* x, int* y) {
    if (x != nullptr) *x = 0;
    if (y != nullptr) *y = 0;
}
void glfwSetWindowMonitor(GLFWwindow*, GLFWmonitor*, int, int, int, int, int) {}
GLFWmonitor* glfwGetPrimaryMonitor() { return &g_monitor; }
const GLFWvidmode* glfwGetVideoMode(GLFWmonitor*) {
    g_mode = {state().width, state().height, 8, 8, 8, 60};
    return &g_mode;
}
const GLFWvidmode* glfwGetVideoModes(GLFWmonitor* monitor, int* count) {
    *count = 1;
    return glfwGetVideoMode(monitor);
}

GLFWmousebuttonfun glfwSetMouseButtonCallback(GLFWwindow* window, GLFWmousebuttonfun callback) {
    window->mouseButton = callback;
    return nullptr;
}
GLFWkeyfun glfwSetKeyCallback(GLFWwindow* window, GLFWkeyfun callback) {
    window->key = callback;
    return nullptr;
}
GLFWcharfun glfwSetCharCallback(GLFWwindow* window, GLFWcharfun callback) {
    window->character = callback;
    return nullptr;
}
GLFWscrollfun glfwSetScrollCallback(GLFWwindow* window, GLFWscrollfun callback) {
    window->scroll = callback;
    return nullptr;
}
GLFWwindowclosefun glfwSetWindowCloseCallback(GLFWwindow* window, GLFWwindowclosefun callback) {
    window->closeRequest = callback;
    return nullptr;
}
GLFWdropfun glfwSetDropCallback(GLFWwindow* window, GLFWdropfun callback) {
    window->drop = callback;
    return nullptr;
}

void glfwGetCursorPos(GLFWwindow*, double* x, double* y) {
    if (x != nullptr) *x = state().cursorX;
    if (y != nullptr) *y = state().cursorY;
}
GLFWcursor* glfwCreateStandardCursor(int) { return nullptr; }
void glfwDestroyCursor(GLFWcursor*) {}
void glfwSetCursor(GLFWwindow*, GLFWcursor*) {}
void glfwSetInputMode(GLFWwindow*, int, int) {}
int glfwRawMouseMotionSupported() { return GLFW_FALSE; }
int glfwGetKey(GLFWwindow*, int key) { return key >= 0 && key <= GLFW_KEY_LAST && state().keys[static_cast<std::size_t>(key)] ? GLFW_PRESS : GLFW_RELEASE; }
int glfwGetMouseButton(GLFWwindow*, int) { return GLFW_RELEASE; }
const char* glfwGetKeyName(int, int) { return nullptr; }

void glfwSetClipboardString(GLFWwindow*, const char* text) {
    if (state().host.setClipboard) state().host.setClipboard(text != nullptr ? text : "");
}
const char* glfwGetClipboardString(GLFWwindow*) {
    auto& s = state();
    s.clipboard = s.host.getClipboard ? s.host.getClipboard() : std::string();
    return s.clipboard.c_str();
}

#ifdef FALCON_HAS_VULKAN
namespace {
PFN_vkGetInstanceProcAddr vulkanLoader() {
    static void* library = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    static const auto get = library != nullptr ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr")) : nullptr;
    return get;
}
}  // namespace

int glfwVulkanSupported() { return vulkanLoader() != nullptr ? GLFW_TRUE : GLFW_FALSE; }

GLFWvkproc glfwGetInstanceProcAddress(VkInstance instance, const char* name) {
    const auto get = vulkanLoader();
    if (get == nullptr) return nullptr;
    if (instance == VK_NULL_HANDLE && std::string_view(name) == "vkGetInstanceProcAddr") return reinterpret_cast<GLFWvkproc>(get);
    return reinterpret_cast<GLFWvkproc>(get(instance, name));
}

const char** glfwGetRequiredInstanceExtensions(uint32_t* count) {
    static const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    *count = 2;
    return extensions;
}

VkResult glfwCreateWindowSurface(VkInstance instance, GLFWwindow*, const VkAllocationCallbacks* allocator, VkSurfaceKHR* surface) {
    auto& s = state();
    const auto get = vulkanLoader();
    const auto create = get != nullptr ? reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(get(instance, "vkCreateAndroidSurfaceKHR")) : nullptr;
    const std::lock_guard<std::mutex> lock(s.mutex);
    if (create == nullptr || s.current == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
    VkAndroidSurfaceCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    info.window = s.current;
    return create(instance, &info, allocator, surface);
}
#endif

}  // extern "C"
