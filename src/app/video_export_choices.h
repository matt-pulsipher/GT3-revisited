#pragma once

// The video export's size and shutter choices (ours, screen_race_export.cpp) and how a saved
// [video_export] value reads when it is not one of them (tests/test_video_export_choices.cpp).

#include <cstdlib>

namespace gt3r::video_export {

inline constexpr int kHeights[] = {480, 720, 1080, 2160};
inline constexpr int kShutterChoices[] = {0, 45, 90, 180, 270, 360}; // degrees

// A saved height: 360p (offered before 480p) reads as 480p, any other not offered as 1080p.
inline int saved_height(int height) {
    if (height == 360) return 480;
    for (int h : kHeights)
        if (h == height) return h;
    return 1080;
}

// A saved angle not offered (135, offered before 270 and 360): the nearest that is, the smaller on a tie.
inline int saved_shutter(int degrees) {
    int best = kShutterChoices[0];
    for (int c : kShutterChoices)
        if (std::abs(c - degrees) < std::abs(best - degrees)) best = c;
    return best;
}

} // namespace gt3r::video_export
