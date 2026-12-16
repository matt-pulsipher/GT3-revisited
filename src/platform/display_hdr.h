#pragma once

// Android: what the display reports of its HDR, and asking the window for HDR. SDL 3.4.22 reports a display's HDR (the
// window's SDL_PROP_WINDOW_HDR_* properties) on Windows and macOS but not on Android, so the game's activity
// (GT3Activity / GT4Activity.displayHdr, requestHdrColorMode) is asked there. Elsewhere: nothing known, nothing done.

namespace gt3r::platform {

struct DisplayHdr {
    bool known = false;    // the activity answered
    bool hdr = false;      // the display shows HDR (Display.isHdr)
    float peak_nits = 0;   // its desired peak (HdrCapabilities.getDesiredMaxLuminance), 0: not reported
    float headroom = 0;    // its HDR over SDR ratio now (Display.getHdrSdrRatio, Android 14), 0: not reported
};
DisplayHdr query_display_hdr();

// Android: the window's colour mode to HDR (ActivityInfo.COLOR_MODE_HDR), so the display shows the swapchain's
// highlights; back to the default when `on` is false. Elsewhere nothing.
void request_hdr_window(bool on);

} // namespace gt3r::platform
