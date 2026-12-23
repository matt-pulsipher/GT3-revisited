#pragma once

// The system's thermal state, for the thermal governor (render/thermal_governor.h). Android: libandroid's thermal calls
// (android/thermal.h, AThermal_*: the standard NDK API, no temperatures read), looked up when the game runs, as the app also
// runs on systems older than they are. Elsewhere nothing is known.

#include <cmath>

#if defined(__ANDROID__)
#include <android/thermal.h>
#include <atomic>
#endif

namespace gt3r::platform {

class ThermalMonitor {
public:
    ThermalMonitor() = default;
    ThermalMonitor(const ThermalMonitor&) = delete;
    ThermalMonitor& operator=(const ThermalMonitor&) = delete;
    ~ThermalMonitor();

    // Opens the system's thermal service (Android 11+, API 30) and listens to its status; logs what it offers (the forecast
    // headroom from Android 12). False when there is none.
    bool open();
    void close();
    // The forecast headroom `forecast_s` seconds ahead (0..60): 1.0 is where the system throttles hard (severe). NaN when not
    // known: none on this system, or asked again within a second (Android's limit).
    float headroom(int forecast_s);
    // The thermal status now: 0 none, 1 light, 2 moderate, 3 severe, 4 critical, 5 emergency, 6 shutdown; -1 unknown.
    int status() const;

private:
#if defined(__ANDROID__)
    static void on_status(void* self, AThermalStatus status);
    AThermalManager* manager_ = nullptr;
    bool listening_ = false;
    std::atomic<int> status_{-1};
#endif
};

// The thermal status's word ("none", "light", "moderate", "severe", "critical", "emergency", "shutdown"; "unknown").
const char* thermal_status_word(int status);

} // namespace gt3r::platform
