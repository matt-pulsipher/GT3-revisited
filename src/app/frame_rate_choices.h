#pragma once

#include "platform/display_rate.h"
#include "render/frame_rate.h"

#include <SDL3/SDL_video.h>

#include <string>
#include <vector>

namespace gt3r {

// The menu can skip 90 while offering 120. Its row indices are not the config values.
struct FrameRateChoices {
    using Target = render::FrameRateTarget;
    std::vector<Target> targets;
    std::vector<std::string> labels;
    size_t selected = 0;

    FrameRateChoices(const std::vector<float>& modes, Target current) {
        using enum render::FrameRateTarget;
        for (Target target : {Fps30, Fps60, Fps90, Fps120, Unlimited}) {
            const float hz = render::high_refresh_hz(target);
            const bool supported = !hz || std::any_of(modes.begin(), modes.end(), [hz](float r) { return std::abs(r - hz) < 0.5f; });
            // A saved cap can outlive its monitor. Keep it visible until the player changes it.
            if (!supported && current != target) continue;
            if (current == target) selected = targets.size();
            targets.push_back(target);
            labels.push_back(target == Unlimited ? "Unlimited" : std::string(render::frame_rate_word(target)) + (supported ? " fps" : " fps (saved)"));
        }
    }
};

// Settings rebuilds rows every frame. Only enumerate modes when opening the
// screen or moving it to a different display or resolution.
class FrameRateMenu {
public:
    FrameRateChoices choices(SDL_Window* window, render::FrameRateTarget current) {
        const SDL_DisplayID display = window ? SDL_GetDisplayForWindow(window) : 0;
        const SDL_DisplayMode* mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
        if (mode && (display != display_ || mode->w != w_ || mode->h != h_ || mode->refresh_rate != hz_)) {
            display_ = display;
            w_ = mode->w;
            h_ = mode->h;
            hz_ = mode->refresh_rate;
            modes_ = platform::display_refresh_rates();
            modes_.push_back(hz_);
#if !defined(SDL_PLATFORM_ANDROID)
            int count = 0;
            SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(display, &count);
            for (int i = 0; i < count; ++i)
                if (modes[i]->w == w_ && modes[i]->h == h_) modes_.push_back(modes[i]->refresh_rate);
            SDL_free(modes);
#endif
        }
        return {modes_, current};
    }

private:
    SDL_DisplayID display_ = 0;
    int w_ = 0, h_ = 0;
    float hz_ = 0;
    std::vector<float> modes_;
};

} // namespace gt3r
