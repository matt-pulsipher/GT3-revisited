#include "platform/device_test_process.h"

#include "base/log.h"

#include <SDL3/SDL.h>

#include <cstring>

#if defined(SDL_PLATFORM_WINDOWS)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(SDL_PLATFORM_MACOS)
#include <mach-o/dyld.h>
#elif defined(SDL_PLATFORM_LINUX)
#include <unistd.h>
#elif defined(SDL_PLATFORM_ANDROID)
#include "platform/android_activity.h"
#endif

namespace gt3r::platform {

std::string own_executable_path() {
#if defined(SDL_PLATFORM_WINDOWS)
    std::wstring w(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, w.data(), DWORD(w.size()));
        if (n == 0) return {};
        if (n < w.size()) {
            w.resize(n);
            break;
        }
        w.resize(w.size() * 2);
    }
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string s(size_t(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), len, nullptr, nullptr);
    return s;
#elif defined(SDL_PLATFORM_MACOS)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string s(size, '\0');
    if (_NSGetExecutablePath(s.data(), &size) != 0) return {};
    s.resize(std::strlen(s.c_str()));
    return s;
#elif defined(SDL_PLATFORM_LINUX)
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf);
    return n > 0 && size_t(n) < sizeof buf ? std::string(buf, size_t(n)) : std::string();
#else
    return {};
#endif
}

bool device_test_available() {
#if defined(SDL_PLATFORM_IOS)
    return false;
#else
    return true;
#endif
}

DeviceTestProcess::~DeviceTestProcess() {
    if (started_ && !ended_) kill();
}

bool DeviceTestProcess::start(const std::vector<std::string>& args) {
    if (started_ && !ended_) return false;
    started_ = false, ended_.reset();
#if defined(SDL_PLATFORM_ANDROID)
    const bool ok = with_activity_method("startDeviceTest", "([Ljava/lang/String;)Z", [&](JNIEnv* env, jobject act, jmethodID m) {
        jclass str = env->FindClass("java/lang/String");
        jobjectArray arr = env->NewObjectArray(jsize(args.size()), str, nullptr);
        for (size_t i = 0; i < args.size(); ++i) {
            jstring s = env->NewStringUTF(args[i].c_str());
            env->SetObjectArrayElement(arr, jsize(i), s);
            env->DeleteLocalRef(s);
        }
        const bool r = env->CallBooleanMethod(act, m, arr) == JNI_TRUE;
        env->DeleteLocalRef(arr);
        env->DeleteLocalRef(str);
        return r;
    });
    if (!ok) LOG_WARN("Device test: its activity did not start");
    started_ = ok;
    return ok;
#else
    const std::string exe = own_executable_path();
    if (exe.empty()) return false;
    std::vector<const char*> argv{exe.c_str()};
    for (const std::string& a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv.data());
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
    process_ = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!process_) LOG_WARN("Device test: cannot start a copy of the game (%s)", SDL_GetError());
    started_ = process_ != nullptr;
    return started_;
#endif
}

std::optional<int> DeviceTestProcess::poll() {
    if (!started_ || ended_) return ended_;
#if defined(SDL_PLATFORM_ANDROID)
    const bool running = with_activity_method("deviceTestRunning", "()Z", [](JNIEnv* env, jobject act, jmethodID m) {
        return env->CallBooleanMethod(act, m) == JNI_TRUE;
    });
    if (!running) ended_ = 0;
#else
    int code = -1;
    if (SDL_WaitProcess(process_, false, &code)) {
        ended_ = code;
        SDL_DestroyProcess(process_);
        process_ = nullptr;
    }
#endif
    return ended_;
}

void DeviceTestProcess::kill() {
    if (!started_ || ended_) return;
#if defined(SDL_PLATFORM_ANDROID)
    with_activity_method("stopDeviceTest", "()V", [](JNIEnv* env, jobject act, jmethodID m) {
        env->CallVoidMethod(act, m);
        return 0;
    });
#else
    SDL_KillProcess(process_, true);
    SDL_WaitProcess(process_, true, nullptr);
    SDL_DestroyProcess(process_);
    process_ = nullptr;
#endif
    ended_ = -1;
}

} // namespace gt3r::platform
