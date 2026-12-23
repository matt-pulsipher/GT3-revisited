#include "platform/display_rate.h"

#include "platform/android_activity.h"

#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
#include <dlfcn.h>

#include <cstdint>
#include <utility>
#endif

namespace gt3r::platform {

void prefer_refresh_rate([[maybe_unused]] bool limit_60) {
#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
    with_activity_method("preferRefreshRate", "(Z)Z", [&](JNIEnv* env, jobject act, jmethodID m) {
        return env->CallBooleanMethod(act, m, jboolean(limit_60 ? JNI_TRUE : JNI_FALSE)) == JNI_TRUE;
    });
#endif
}

std::vector<float> display_refresh_rates() {
    std::vector<float> out;
#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
    with_activity_method("refreshRates", "()[F", [&](JNIEnv* env, jobject act, jmethodID m) {
        auto arr = static_cast<jfloatArray>(env->CallObjectMethod(act, m));
        if (env->ExceptionCheck()) env->ExceptionClear();
        else if (arr) {
            out.resize(size_t(env->GetArrayLength(arr)));
            if (!out.empty()) env->GetFloatArrayRegion(arr, 0, jsize(out.size()), out.data());
        }
        if (arr) env->DeleteLocalRef(arr);
        return 0;
    });
#endif
    return out;
}

void prefer_refresh_hz([[maybe_unused]] float hz, [[maybe_unused]] void* native_window) {
#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
    with_activity_method("preferRefreshRateHz", "(F)V", [&](JNIEnv* env, jobject act, jmethodID m) {
        env->CallVoidMethod(act, m, jfloat(hz));
        return 0;
    });
    using SetRate = int32_t (*)(void*, float, int8_t);
    using SetRateStrategy = int32_t (*)(void*, float, int8_t, int8_t);
    static const auto calls = [] {
        std::pair<SetRate, SetRateStrategy> c{nullptr, nullptr};
        if (void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL)) {
            c.first = reinterpret_cast<SetRate>(dlsym(lib, "ANativeWindow_setFrameRate"));
            c.second = reinterpret_cast<SetRateStrategy>(dlsym(lib, "ANativeWindow_setFrameRateWithChangeStrategy"));
        }
        return c;
    }();
    if (!native_window) return;
    // (compatibility: fixed source, a game's frames at a steady rate; strategy: always, even when the switch is not seamless)
    constexpr int8_t kFixedSource = 1, kAlways = 1;
    if (calls.second) calls.second(native_window, hz > 0 ? hz : 0, kFixedSource, kAlways);
    else if (calls.first) calls.first(native_window, hz > 0 ? hz : 0, kFixedSource);
#endif
}

} // namespace gt3r::platform
