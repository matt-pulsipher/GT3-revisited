#pragma once

// Selected frames of a scripted run. Number pictures by the frame in the script.
#include <charconv>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {

// A strictly increasing list of positive frame numbers. Empty means invalid.
inline std::vector<int> parse_shot_frames(std::string_view text) {
    if (text.empty()) return {};
    std::vector<int> frames;
    const char* start = text.data();
    const char* end = start + text.size();
    for (;;) {
        int frame;
        const auto [next, error] = std::from_chars(start, end, frame);
        if (error != std::errc{} || frame <= 0 || (!frames.empty() && frame <= frames.back())) return {};
        frames.push_back(frame);
        if (next == end) return frames;
        if (*next != ',') return {};
        start = next + 1;
    }
}

inline std::string shot_frame_path(std::string path, int frame) {
    const size_t dot = path.find_last_of("./\\");
    const size_t at = dot != std::string::npos && path[dot] == '.' ? dot : path.size();
    path.insert(at, "-" + std::to_string(frame));
    return path;
}

} // namespace gt3r
