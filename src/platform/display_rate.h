#pragma once

namespace gt3r::platform {

// Android: asks the system for the display's 60 Hz mode (`limit_60`) or its fastest one, at the size it has now
// (GT3Activity.preferRefreshRate). The system decides, and switches in its own time: SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED
// tells. Nothing elsewhere, nor in the headset build, whose refresh rate is OpenXR's (xr::Session).
void prefer_refresh_rate(bool limit_60);

} // namespace gt3r::platform
