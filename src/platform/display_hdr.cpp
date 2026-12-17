#include "platform/display_hdr.h"

#include "base/log.h"
#include "platform/android_activity.h"

namespace gt3r::platform {

DisplayHdr query_display_hdr() {
    DisplayHdr out;
#if defined(SDL_PLATFORM_ANDROID)
    // The activity's displayHdr(): float[3] {is HDR (1 or 0), desired peak in nits, HDR / SDR ratio}, or null.
    with_activity_method("displayHdr", "()[F", [&](JNIEnv* env, jobject activity, jmethodID m) {
        auto arr = static_cast<jfloatArray>(env->CallObjectMethod(activity, m));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        } else if (arr && env->GetArrayLength(arr) >= 3) {
            jfloat v[3];
            env->GetFloatArrayRegion(arr, 0, 3, v);
            out.known = true, out.hdr = v[0] > 0.5f, out.peak_nits = v[1], out.headroom = v[2];
        }
        if (arr) env->DeleteLocalRef(arr);
        return 0;
    });
    LOG_INFO("Display HDR (the activity's report): %s, HDR %s, peak %.0f nits, HDR/SDR ratio %.2f", out.known ? "known" : "unknown",
             out.hdr ? "on" : "off", double(out.peak_nits), double(out.headroom));
#endif
    return out;
}

void request_hdr_window(bool on) {
#if defined(SDL_PLATFORM_ANDROID)
    with_activity_method("requestHdrColorMode", "(Z)V", [&](JNIEnv* env, jobject activity, jmethodID m) {
        env->CallVoidMethod(activity, m, jboolean(on));
        return 0;
    });
#else
    (void)on;
#endif
}

} // namespace gt3r::platform
