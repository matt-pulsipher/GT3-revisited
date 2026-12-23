#include "platform/display_rate.h"

#include "platform/android_activity.h"

#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
#include <android/native_window.h>
#include <dlfcn.h>

#include <cstdint>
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
    if (!native_window) return;
    // Android 11's call permits only seamless switches. A game can adapt if the requested mode is unavailable.
    using SetRate = int32_t (*)(ANativeWindow*, float, int8_t);
    static const auto set_rate = []() -> SetRate {
        void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        return lib ? reinterpret_cast<SetRate>(dlsym(lib, "ANativeWindow_setFrameRate")) : nullptr;
    }();
    if (set_rate) set_rate(static_cast<ANativeWindow*>(native_window), hz > 0 ? hz : 0, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
#endif
}

} // namespace gt3r::platform
