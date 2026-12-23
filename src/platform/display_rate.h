#pragma once

#include <vector>

namespace gt3r::platform {

// Android: asks the system for the display's 60 Hz mode (`limit_60`) or its fastest one, at the size it has now
// (GT3Activity.preferRefreshRate). The system decides, and switches in its own time: SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED
// tells. Nothing elsewhere, nor in the headset build, whose refresh rate is OpenXR's (xr::Session).
void prefer_refresh_rate(bool limit_60);

// The thermal governor's (render/thermal_governor.h), Android only, nothing in the headset build:
// The display's refresh rates at the size it has now (Hz, the fastest first; GT3Activity.refreshRates). Elsewhere none.
std::vector<float> display_refresh_rates();
// Asks for the display mode at `hz` at its size (0: the system's choice again; GT3Activity.preferRefreshRateHz), and votes
// for frames at `hz` on the window's surface (`native_window`: SDL's ANativeWindow, may be null; ANativeWindow_setFrameRate,
// Android 11+), which SurfaceFlinger weighs where a vendor's policy overrides the window's preferred mode. SDL is told of
// the switch as for prefer_refresh_rate.
void prefer_refresh_hz(float hz, void* native_window);

} // namespace gt3r::platform
