#include "platform/display_insets.h"

#include "platform/android_activity.h"

namespace gt3r::platform {

std::optional<DisplayInsets> query_display_insets() {
#if defined(SDL_PLATFORM_ANDROID)
    // GT3Activity.displayInsets(): int[5] {left, top, right, bottom, corner radius} or null.
    return with_activity_method("displayInsets", "()[I", [](JNIEnv* env, jobject activity, jmethodID m) {
        std::optional<DisplayInsets> out;
        auto arr = static_cast<jintArray>(env->CallObjectMethod(activity, m));
        if (env->ExceptionCheck()) env->ExceptionClear();
        else if (arr && env->GetArrayLength(arr) >= 5) {
            jint v[5];
            env->GetIntArrayRegion(arr, 0, 5, v);
            out = DisplayInsets{v[0], v[1], v[2], v[3], v[4]};
        }
        if (arr) env->DeleteLocalRef(arr);
        return out;
    });
#else
    return std::nullopt;
#endif
}

} // namespace gt3r::platform
