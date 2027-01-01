// The game inside the app: GameActivity (java/) gives it a surface, its fingers and keys, and runs main() on a thread of its own.

#include "jni_util.hpp"

#include "falcon/platform/android.hpp"

#include <android/log.h>
#include <android/native_window_jni.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

int falconMain(int argc, char** argv);  // src/main.cpp

namespace {

using falcon::jni::fromBytes;

// What the program prints goes to the system's log (adb logcat -s falcon); its own log file is kept as on a desktop.
void forwardOutput() {
    int ends[2];
    if (pipe(ends) != 0) return;
    dup2(ends[1], STDOUT_FILENO);
    dup2(ends[1], STDERR_FILENO);
    close(ends[1]);
    std::thread([reading = ends[0]] {
        FILE* in = fdopen(reading, "r");
        if (in == nullptr) return;
        char line[1024];
        while (std::fgets(line, sizeof line, in) != nullptr) __android_log_write(ANDROID_LOG_INFO, "falcon", line);
    }).detach();
}

}  // namespace

extern "C" {

JNIEXPORT jint JNICALL Java_xyz_literaluu_falcon_GameActivity_nativeRun(JNIEnv* env, jobject activity, jbyteArray home, jbyteArray roots, jbyteArray shared, jobjectArray arguments, jbyteArray token) {
    JavaVM* vm = nullptr;
    env->GetJavaVM(&vm);
    jobject self = env->NewGlobalRef(activity);

    setenv("HOME", fromBytes(env, home).c_str(), 1);
    if (const std::string folder = fromBytes(env, shared); !folder.empty()) setenv("FALCON_SHARED_DIR", folder.c_str(), 1);
    setenv("SSL_CERT_FILE", fromBytes(env, roots).c_str(), 1);
    setenv("FALCON_GLES", "1", 1);
    setenv("FALCON_MC_TOKEN", fromBytes(env, token).c_str(), 1);  // (main() takes it out again)
    forwardOutput();

    falcon::android::Host host;
    host.showKeyboard = [vm, self](bool show) { falcon::jni::call(vm, self, "showKeyboard", show ? "1" : ""); };
    host.openUrl = [vm, self](const std::string& url) { falcon::jni::call(vm, self, "openUrl", url); };
    host.setClipboard = [vm, self](const std::string& text) { falcon::jni::call(vm, self, "setClipboard", text); };
    host.showError = [vm, self](const std::string& message) { falcon::jni::call(vm, self, "showError", message); };
    host.getClipboard = [vm, self]() -> std::string {
        const falcon::jni::Attached java(vm);
        JNIEnv* e = java.env();
        if (e == nullptr) return {};
        jclass type = e->GetObjectClass(self);
        jmethodID method = e->GetMethodID(type, "getClipboard", "()[B");
        return method != nullptr ? fromBytes(e, static_cast<jbyteArray>(e->CallObjectMethod(self, method))) : std::string();
    };
    falcon::android::setHost(std::move(host));

    std::vector<std::string> words = {"Falcon"};
    const jsize count = env->GetArrayLength(arguments);
    for (jsize i = 0; i < count; ++i) {
        auto item = static_cast<jbyteArray>(env->GetObjectArrayElement(arguments, i));
        words.push_back(fromBytes(env, item));
        env->DeleteLocalRef(item);
    }
    std::vector<char*> argv;
    for (std::string& word : words) argv.push_back(word.data());
    argv.push_back(nullptr);
    return falconMain(static_cast<int>(words.size()), argv.data());
}

JNIEXPORT void JNICALL Java_xyz_literaluu_falcon_GameActivity_nativeSurface(JNIEnv* env, jobject, jobject surface) {
    falcon::android::setSurface(surface != nullptr ? ANativeWindow_fromSurface(env, surface) : nullptr);
}

JNIEXPORT void JNICALL Java_xyz_literaluu_falcon_GameActivity_nativeTouch(JNIEnv*, jobject, jint phase, jint finger, jfloat x, jfloat y) {
    falcon::android::pushTouch(static_cast<falcon::android::Touch>(phase), finger, x, y);
}

JNIEXPORT void JNICALL Java_xyz_literaluu_falcon_GameActivity_nativeKey(JNIEnv*, jobject, jint key, jboolean down, jint mods) {
    falcon::android::pushKey(key, down == JNI_TRUE, mods);
}

JNIEXPORT void JNICALL Java_xyz_literaluu_falcon_GameActivity_nativeChar(JNIEnv*, jobject, jint codePoint) {
    falcon::android::pushChar(static_cast<unsigned int>(codePoint));
}

JNIEXPORT void JNICALL Java_xyz_literaluu_falcon_GameActivity_nativeClose(JNIEnv*, jobject) { falcon::android::requestClose(); }

}  // extern "C"
