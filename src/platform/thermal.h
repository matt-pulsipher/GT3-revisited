#pragma once

// The system's thermal state and the display's refresh rates, for the thermal governor (render/thermal_governor.h).
// Android: libandroid's thermal calls (AThermal_*, looked up when the game runs: the app also runs on older systems) and
// GT3Activity (refreshRates, preferRefreshRate, gameMode). Elsewhere nothing is known and nothing is done.

#include <atomic>
#include <cmath>
#include <vector>

namespace gt3r::platform {

class ThermalMonitor {
public:
    ThermalMonitor() = default;
    ThermalMonitor(const ThermalMonitor&) = delete;
    ThermalMonitor& operator=(const ThermalMonitor&) = delete;
    ~ThermalMonitor();

    // Opens the system's thermal service (Android 11+, API 30) and listens to its status; logs what it offers (the forecast
    // headroom from Android 12, the headroom of each status from Android 15). False when there is none.
    bool open();
    bool is_open() const { return manager_ != nullptr; }
    bool has_headroom() const { return headroom_call_ != nullptr; }
    // The forecast headroom `forecast_s` seconds ahead (0..60): 1.0 is where the system throttles hard (severe). NaN when
    // not known: none on this system, or asked again within a second (Android's limit).
    float headroom(int forecast_s);
    // The thermal status now: 0 none, 1 light, 2 moderate, 3 severe, 4 critical, 5 emergency, 6 shutdown; -1 unknown.
    int status() const { return status_.load(); }
    // The headroom at which the system reaches a status (Android 15+; NaN: not known).
    float threshold(int status) const { return status >= 0 && status < 7 ? thresholds_[status] : std::nanf(""); }

private:
    static void on_status(void* self, int status);
    void* manager_ = nullptr;
    float (*headroom_call_)(void*, int) = nullptr;
    int (*unregister_)(void*, void (*)(void*, int), void*) = nullptr;
    void (*release_)(void*) = nullptr;
    std::atomic<int> status_{-1};
    float thresholds_[7] = {std::nanf(""), std::nanf(""), std::nanf(""), std::nanf(""), std::nanf(""), std::nanf(""), std::nanf("")};
};

// The thermal status's word ("none", "light", "moderate", "severe", "critical", "emergency", "shutdown"; "unknown").
const char* thermal_status_word(int status);

// The display's refresh rates at its current size (Hz, the fastest first): Android's display modes; elsewhere none.
std::vector<float> display_refresh_rates();
// The display's refresh rate now (Hz; 0: not known). Android only: SDL learns of a new one only with a new surface.
float display_refresh_now();
// Asks the display for the refresh rate nearest `hz` at its size (the slowest at or above it; 0: the fastest). Android only.
void prefer_display_refresh(float hz);
// Votes for `hz` frames a second on the window's surface (`native_window`: SDL's ANativeWindow; Android 11+,
// ANativeWindow_setFrameRate, the change strategy "always" from Android 12): what SurfaceFlinger weighs to choose the
// display's refresh, where a window's preferred display mode (prefer_display_refresh) may be overridden by the vendor's
// policy. 0: no vote. False when the system has no such call or refused it.
bool vote_surface_frame_rate(void* native_window, float hz);
// Android's game mode for the app (Android 12+): 0 unsupported, 1 standard, 2 performance, 3 battery, 4 custom; -1 unknown.
int game_mode();

} // namespace gt3r::platform
