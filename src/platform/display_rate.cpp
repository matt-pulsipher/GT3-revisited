#include "platform/display_rate.h"

#include "platform/android_activity.h"

namespace gt3r::platform {

void prefer_refresh_rate([[maybe_unused]] bool limit_60) {
#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
    with_activity_method("preferRefreshRate", "(Z)Z", [&](JNIEnv* env, jobject act, jmethodID m) {
        return env->CallBooleanMethod(act, m, jboolean(limit_60 ? JNI_TRUE : JNI_FALSE)) == JNI_TRUE;
    });
#endif
}

} // namespace gt3r::platform
