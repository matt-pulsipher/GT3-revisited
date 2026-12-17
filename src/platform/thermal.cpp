#include "platform/thermal.h"

#include "base/log.h"

#include <cstdio>
#include <string>

#if defined(__ANDROID__)
#include "platform/android_activity.h"

#include <dlfcn.h>

#include <cstdint>
#include <utility>
#endif

namespace gt3r::platform {

const char* thermal_status_word(int status) {
    static const char* const kWords[] = {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
    return status >= 0 && status < 7 ? kWords[status] : "unknown";
}

#if defined(__ANDROID__)

namespace {

// libandroid's thermal calls (android/thermal.h): API 30, the headroom API 31, its thresholds API 35.
struct ThermalCalls {
    void* (*acquire)() = nullptr;
    void (*release)(void*) = nullptr;
    int (*status)(void*) = nullptr;
    int (*listen)(void*, void (*)(void*, int), void*) = nullptr;
    int (*unlisten)(void*, void (*)(void*, int), void*) = nullptr;
    float (*headroom)(void*, int) = nullptr;
    struct Threshold {
        float headroom;
        int status;
    };
    int (*thresholds)(void*, const Threshold**, size_t*) = nullptr;
};

const ThermalCalls& thermal_calls() {
    static const ThermalCalls calls = [] {
        ThermalCalls c;
        void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return c;
        c.acquire = reinterpret_cast<decltype(c.acquire)>(dlsym(lib, "AThermal_acquireManager"));
        c.release = reinterpret_cast<decltype(c.release)>(dlsym(lib, "AThermal_releaseManager"));
        c.status = reinterpret_cast<decltype(c.status)>(dlsym(lib, "AThermal_getCurrentThermalStatus"));
        c.listen = reinterpret_cast<decltype(c.listen)>(dlsym(lib, "AThermal_registerThermalStatusListener"));
        c.unlisten = reinterpret_cast<decltype(c.unlisten)>(dlsym(lib, "AThermal_unregisterThermalStatusListener"));
        c.headroom = reinterpret_cast<decltype(c.headroom)>(dlsym(lib, "AThermal_getThermalHeadroom"));
        c.thresholds = reinterpret_cast<decltype(c.thresholds)>(dlsym(lib, "AThermal_getThermalHeadroomThresholds"));
        return c;
    }();
    return calls;
}

} // namespace

ThermalMonitor::~ThermalMonitor() {
    if (!manager_) return;
    if (unregister_) unregister_(manager_, &ThermalMonitor::on_status, this);
    if (release_) release_(manager_);
}

void ThermalMonitor::on_status(void* self, int status) { // (on a binder thread)
    auto* m = static_cast<ThermalMonitor*>(self);
    if (m->status_.exchange(status) != status) LOG_INFO("Thermal: the system's status is now %d (%s)", status, thermal_status_word(status));
}

bool ThermalMonitor::open() {
    if (manager_) return true;
    const ThermalCalls& c = thermal_calls();
    if (!c.acquire || !c.release || !c.status) {
        LOG_INFO("Thermal: no thermal service on this system (Android 11 and later)");
        return false;
    }
    manager_ = c.acquire();
    if (!manager_) {
        LOG_INFO("Thermal: the thermal service could not be opened");
        return false;
    }
    release_ = c.release;
    status_ = c.status(manager_);
    if (c.listen && c.unlisten && c.listen(manager_, &ThermalMonitor::on_status, this) == 0) unregister_ = c.unlisten;
    headroom_call_ = c.headroom;
    std::string thresholds;
    if (c.thresholds) {
        const ThermalCalls::Threshold* t = nullptr;
        size_t n = 0;
        // (The array is the caller's to free with delete[] by the header's word; a few bytes once, it is left.)
        if (c.thresholds(manager_, &t, &n) == 0 && t)
            for (size_t i = 0; i < n; ++i)
                if (t[i].status >= 0 && t[i].status < 7) {
                    thresholds_[t[i].status] = t[i].headroom;
                    char b[48];
                    std::snprintf(b, sizeof b, "%s%s %.2f", thresholds.empty() ? "" : ", ", thermal_status_word(t[i].status), double(t[i].headroom));
                    thresholds += b;
                }
    }
    LOG_INFO("Thermal: status %d (%s)%s, forecast headroom %s, headroom of each status: %s", status_.load(), thermal_status_word(status_.load()),
             unregister_ ? " (listened to)" : "", headroom_call_ ? "offered" : "not offered (Android 12 and later)",
             thresholds.empty() ? "not given (Android 15 and later)" : thresholds.c_str());
    return true;
}

float ThermalMonitor::headroom(int forecast_s) {
    if (!manager_ || !headroom_call_) return std::nanf("");
    const float h = headroom_call_(manager_, forecast_s < 0 ? 0 : forecast_s > 60 ? 60 : forecast_s);
    return h >= 0 ? h : std::nanf("");
}

std::vector<float> display_refresh_rates() {
    std::vector<float> out;
    with_activity_method("refreshRates", "()[F", [&](JNIEnv* env, jobject activity, jmethodID m) {
        auto arr = static_cast<jfloatArray>(env->CallObjectMethod(activity, m));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        } else if (arr) {
            const jsize n = env->GetArrayLength(arr);
            out.resize(size_t(n));
            if (n > 0) env->GetFloatArrayRegion(arr, 0, n, out.data());
        }
        if (arr) env->DeleteLocalRef(arr);
        return 0;
    });
    return out;
}

float display_refresh_now() {
    return with_activity_method("currentRefreshRate", "()F", [&](JNIEnv* env, jobject activity, jmethodID m) {
        const jfloat v = env->CallFloatMethod(activity, m);
        return env->ExceptionCheck() ? 0.0f : float(v);
    });
}

void prefer_display_refresh(float hz) {
    with_activity_method("preferRefreshRate", "(F)V", [&](JNIEnv* env, jobject activity, jmethodID m) {
        env->CallVoidMethod(activity, m, jfloat(hz));
        return 0;
    });
}

bool vote_surface_frame_rate(void* native_window, float hz) {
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
    if (!native_window) return false;
    // (compatibility: fixed source, a game's frames at a steady rate; strategy: always, even when the switch is not seamless)
    constexpr int8_t kFixedSource = 1, kAlways = 1;
    const float rate = hz > 0 ? hz : 0;
    int32_t r = -1;
    if (calls.second) r = calls.second(native_window, rate, kFixedSource, kAlways);
    else if (calls.first) r = calls.first(native_window, rate, kFixedSource);
    else return false;
    return r == 0;
}

int game_mode() {
    return with_activity_method("gameMode", "()I", [&](JNIEnv* env, jobject activity, jmethodID m) {
        const jint v = env->CallIntMethod(activity, m);
        return env->ExceptionCheck() ? -1 : int(v);
    });
}

#else

ThermalMonitor::~ThermalMonitor() = default;
void ThermalMonitor::on_status(void*, int) {}
bool ThermalMonitor::open() { return false; }
float ThermalMonitor::headroom(int) { return std::nanf(""); }
std::vector<float> display_refresh_rates() { return {}; }
float display_refresh_now() { return 0; }
void prefer_display_refresh(float) {}
bool vote_surface_frame_rate(void*, float) { return false; }
int game_mode() { return -1; }

#endif

} // namespace gt3r::platform
