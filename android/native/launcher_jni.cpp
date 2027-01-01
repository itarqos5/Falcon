// The launcher inside the app: LauncherActivity (java/) shows the launcher's page in a web view and passes its messages to the same App the desktop launchers
// run. Signing in is required, and the game starts only for an account that owns Minecraft: Java Edition, as everywhere.

#include "jni_util.hpp"

#include "app.hpp"
#include "http.hpp"
#include "util.hpp"

#include "falcon/platform/android.hpp"
#include "falcon/version.hpp"

#include <cstdlib>
#include <memory>
#include <mutex>

namespace {

using falcon::jni::fromBytes;

JavaVM* g_vm = nullptr;
jobject g_activity = nullptr;
std::unique_ptr<launcher::HttpClient> g_http;
std::unique_ptr<launcher::App> g_app;
std::mutex g_signInMutex;
std::function<void(const std::string&, const std::string&)> g_signInDone;

void toActivity(const char* method, const std::string& text) {
    if (g_activity != nullptr) falcon::jni::call(g_vm, g_activity, method, text);
}

}  // namespace

extern "C" {

// Called each time the activity is made: the App outlives it, only what it talks to changes.
JNIEXPORT void JNICALL Java_xyz_literaluu_falcon_LauncherActivity_nativeStart(JNIEnv* env, jobject activity, jbyteArray home, jbyteArray roots, jbyteArray shared) {
    env->GetJavaVM(&g_vm);
    if (g_activity != nullptr) env->DeleteGlobalRef(g_activity);
    g_activity = env->NewGlobalRef(activity);
    if (g_app != nullptr) return;

    setenv("HOME", fromBytes(env, home).c_str(), 1);
    if (const std::string folder = fromBytes(env, shared); !folder.empty()) setenv("FALCON_SHARED_DIR", folder.c_str(), 1);
    setenv("SSL_CERT_FILE", fromBytes(env, roots).c_str(), 1);
    falcon::android::Host host;
    host.openUrl = [](const std::string& url) { toActivity("openUrl", url); };
    falcon::android::setHost(std::move(host));

    g_http = launcher::makeSystemHttpClient("FalconLauncher/" FALCON_VERSION_STRING " (Android)");
    launcher::AppOptions options;
    options.clientId = launcher::kDefaultMinecraftClientId;
    launcher::AppHooks hooks;
    hooks.emit = [](const std::string& json) { toActivity("emit", json); };
    hooks.quit = [] { toActivity("quit", ""); };
    hooks.beginSignIn = [](const std::string& url, const std::string& prefix, std::function<void(const std::string&, const std::string&)> done) {
        {
            const std::lock_guard<std::mutex> lock(g_signInMutex);
            g_signInDone = std::move(done);
        }
        toActivity("beginSignIn", url + "\n" + prefix);
    };
    hooks.cancelSignIn = [] { toActivity("endSignIn", ""); };
    hooks.startGame = [](const std::vector<std::string>& arguments, const std::string& token) {
        std::string lines = token;
        for (const std::string& argument : arguments) lines += "\n" + argument;  // (no argument holds a line end: paths, a name, an id)
        toActivity("startGame", lines);
    };
    g_app = std::make_unique<launcher::App>(*g_http, std::move(options), std::move(hooks), launcher::Blob{});
}

JNIEXPORT jbyteArray JNICALL Java_xyz_literaluu_falcon_LauncherActivity_nativeMessage(JNIEnv* env, jobject, jbyteArray message) {
    return falcon::jni::toBytes(env, g_app != nullptr ? g_app->handleMessage(fromBytes(env, message)) : std::string());
}

JNIEXPORT void JNICALL Java_xyz_literaluu_falcon_LauncherActivity_nativeSignInDone(JNIEnv* env, jobject, jbyteArray url, jbyteArray error) {
    std::function<void(const std::string&, const std::string&)> done;
    {
        const std::lock_guard<std::mutex> lock(g_signInMutex);
        done.swap(g_signInDone);
    }
    if (done) done(fromBytes(env, url), fromBytes(env, error));
}

}  // extern "C"
