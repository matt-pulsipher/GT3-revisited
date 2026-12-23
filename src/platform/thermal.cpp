#include "platform/thermal.h"

#include "base/log.h"

#if defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace gt3r::platform {

const char* thermal_status_word(int status) {
    static const char* const kWords[] = {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
    return status >= 0 && status < 7 ? kWords[status] : "unknown";
}

#if defined(__ANDROID__)

namespace {

// libandroid's thermal calls (android/thermal.h): API 30, the headroom API 31.
struct ThermalCalls {
    void* (*acquire)() = nullptr;
    void (*release)(void*) = nullptr;
    int (*status)(void*) = nullptr;
    int (*listen)(void*, void (*)(void*, int), void*) = nullptr;
    int (*unlisten)(void*, void (*)(void*, int), void*) = nullptr;
    float (*headroom)(void*, int) = nullptr;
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
    LOG_INFO("Thermal: status %d (%s)%s, forecast headroom %s", status_.load(), thermal_status_word(status_.load()), unregister_ ? " (listened to)" : "",
             headroom_call_ ? "offered" : "not offered (Android 12 and later)");
    return true;
}

float ThermalMonitor::headroom(int forecast_s) {
    if (!manager_ || !headroom_call_) return std::nanf("");
    const float h = headroom_call_(manager_, forecast_s < 0 ? 0 : forecast_s > 60 ? 60 : forecast_s);
    return h >= 0 ? h : std::nanf("");
}

#else

ThermalMonitor::~ThermalMonitor() = default;
void ThermalMonitor::on_status(void*, int) {}
bool ThermalMonitor::open() { return false; }
float ThermalMonitor::headroom(int) { return std::nanf(""); }

#endif

} // namespace gt3r::platform
