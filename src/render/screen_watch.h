#pragma once

// Tells the log when the game draws frames but the player sees none of them: a frozen picture over a running game, which
// the frame times do not show. Fed with the window's frame counts after each frame. On Android with Vulkan our SDL keeps
// them (android/sdl-frame-counts.patch); elsewhere there are none and nothing is watched.

#include "base/bytes.h"
#include "base/log.h"

#include <optional>
#include <string>
#include <vector>

struct SDL_Window;

namespace gt3r::render {

// The window's frames since it was made.
struct ScreenFrames {
    s64 presented = 0;  // the system took the frame
    s64 skipped = 0;    // SDL had no image of the screen's to draw into
    s64 refused = 0;    // the system did not take the frame
    s64 displayed = -1; // the system says it was on the screen, a few frames late; -1: the system does not tell
    s64 swapchains = 0; // times the screen's images were made
    int fault = 0;      // the last VkResult that kept a frame from the screen
};

// None where SDL does not count them.
std::optional<ScreenFrames> screen_frames(SDL_Window* window);

// "VK_ERROR_SURFACE_LOST_KHR", or the number of a result with no name here.
std::string vk_result_name(int result);

class ScreenWatch {
public:
    static constexpr u64 kStoppedNs = 1'000'000'000;  // no new picture for this long: stopped
    static constexpr u64 kAwayNs = 500'000'000;       // no frame from the game for this long: it was away or loading
    static constexpr u64 kSpanNs = 10'000'000'000;    // pictures that do not all arrive are counted over this
    static constexpr u64 kRepeatNs = 60'000'000'000;  // and told at most this often

    struct Line {
        LogLevel level;
        std::string text;
    };
    // After each frame; the lines to log, mostly none.
    std::vector<Line> frame(u64 now_ns, const ScreenFrames& f);
    // The session's counts.
    static std::string totals(const ScreenFrames& f);

private:
    static std::string since(const ScreenFrames& from, const ScreenFrames& to);

    bool started_ = false, stopped_ = false, first_told_ = false;
    u64 last_ns_ = 0;               // the last frame
    u64 seen_ns_ = 0;               // the last new picture
    ScreenFrames seen_;             // the counts then
    u64 span_ns_ = 0, told_ns_ = 0; // the span's start; the last time a span was told (0: never)
    ScreenFrames span_;
};

} // namespace gt3r::render
