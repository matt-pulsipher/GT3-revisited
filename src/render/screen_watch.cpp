#include "render/screen_watch.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>

namespace gt3r::render {

namespace {
std::string seconds(u64 ns) {
    char s[32];
    std::snprintf(s, sizeof s, "%.1f s", double(ns) / 1e9);
    return s;
}
} // namespace

std::optional<ScreenFrames> screen_frames(SDL_Window* window) {
    const SDL_PropertiesID p = window ? SDL_GetWindowProperties(window) : 0;
    if (!p || !SDL_HasProperty(p, "SDL.window.gpu.vulkan.frames_presented")) return std::nullopt;
    ScreenFrames f;
    f.presented = SDL_GetNumberProperty(p, "SDL.window.gpu.vulkan.frames_presented", 0);
    f.skipped = SDL_GetNumberProperty(p, "SDL.window.gpu.vulkan.frames_skipped", 0);
    f.refused = SDL_GetNumberProperty(p, "SDL.window.gpu.vulkan.frames_refused", 0);
    f.displayed = SDL_GetNumberProperty(p, "SDL.window.gpu.vulkan.frames_displayed", -1);
    f.swapchains = SDL_GetNumberProperty(p, "SDL.window.gpu.vulkan.swapchains_made", 0);
    f.fault = int(SDL_GetNumberProperty(p, "SDL.window.gpu.vulkan.last_fault", 0));
    return f;
}

std::string vk_result_name(int result) {
    switch (result) {
    case 0: return "none";
    case 1: return "VK_NOT_READY";
    case 2: return "VK_TIMEOUT";
    case -1: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case -2: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case -4: return "VK_ERROR_DEVICE_LOST";
    case -1000000000: return "VK_ERROR_SURFACE_LOST_KHR";
    case -1000001004: return "VK_ERROR_OUT_OF_DATE_KHR";
    default: return "VkResult " + std::to_string(result);
    }
}

std::string ScreenWatch::since(const ScreenFrames& from, const ScreenFrames& to) {
    std::string s = std::to_string(to.presented - from.presented) + " frames handed to the system";
    s += to.displayed < 0 ? " (it does not tell which were displayed)" : to.displayed == 0 ? " (it has told of none displayed, and may not tell)" : ", " + std::to_string(to.displayed - std::max<s64>(from.displayed, 0)) + " displayed";
    s += ", " + std::to_string(to.skipped - from.skipped) + " with no image to draw into, " + std::to_string(to.refused - from.refused) + " refused";
    s += ", screen images made " + std::to_string(to.swapchains - from.swapchains) + " times; last fault " + vk_result_name(to.fault);
    return s;
}

std::string ScreenWatch::totals(const ScreenFrames& f) { return "Screen: in all " + since({.displayed = 0}, f); }

std::vector<ScreenWatch::Line> ScreenWatch::frame(u64 now, const ScreenFrames& f) {
    std::vector<Line> lines;
    const bool away = started_ && now - last_ns_ > kAwayNs;
    if (!started_ || away) {
        if (stopped_) lines.push_back({LogLevel::Info, "Screen: no new picture for " + seconds(last_ns_ - seen_ns_) + " until the game was left or loading"});
        started_ = true, stopped_ = false;
        last_ns_ = seen_ns_ = span_ns_ = now;
        seen_ = span_ = f;
        return lines;
    }
    // A new picture: one displayed, where the system has told of any; else one it took.
    const bool told = f.displayed > 0;
    if (told ? f.displayed > seen_.displayed : f.presented > seen_.presented) {
        if (stopped_) lines.push_back({LogLevel::Info, "Screen: new pictures again after " + seconds(now - seen_ns_) + ": " + since(seen_, f)});
        stopped_ = false;
        seen_ns_ = now, seen_ = f;
    } else if (!stopped_ && now - seen_ns_ >= kStoppedNs) {
        stopped_ = true;
        lines.push_back({LogLevel::Warn, "Screen: no new picture for " + seconds(now - seen_ns_) + " while the game runs: " + since(seen_, f)});
    }
    if (now - span_ns_ >= kSpanNs) {
        const s64 drawn = (f.presented - span_.presented) + (f.skipped - span_.skipped) + (f.refused - span_.refused);
        const s64 arrived = told ? f.displayed - std::max<s64>(span_.displayed, 0) : f.presented - span_.presented;
        if (!first_told_) { // (once: a log with nothing more from here had its frames counted, and they arrived)
            first_told_ = true;
            lines.push_back({LogLevel::Info, "Screen: the first " + seconds(now - span_ns_) + " " + since(span_, f)});
        } else if (!stopped_ && arrived * 10 < drawn * 9 && (!told_ns_ || now - told_ns_ >= kRepeatNs)) {
            told_ns_ = now;
            lines.push_back({LogLevel::Info, "Screen: not every frame arrives; in " + seconds(now - span_ns_) + " " + since(span_, f)});
        }
        span_ns_ = now, span_ = f;
    }
    last_ns_ = now;
    return lines;
}

} // namespace gt3r::render
