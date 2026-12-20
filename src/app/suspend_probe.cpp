// What the Home screen and its page say of a suspended race (suspend_ux.h). Independent of App, so it is unit-tested.

#include "app/suspend_ux.h"

#include <cstdio>
#include <ctime>

namespace gt3r::suspend_ux {

std::string elapsed_text(u64 ms) {
    char b[48];
    const unsigned long long s = ms / 1000;
    if (s >= 3600) std::snprintf(b, sizeof b, "%llu:%02llu:%02llu", s / 3600, s / 60 % 60, s % 60);
    else std::snprintf(b, sizeof b, "%llu:%02llu", s / 60, s % 60);
    return b;
}

std::string clock_text_u64(u64 unix_seconds) {
    std::time_t t = std::time_t(unix_seconds);
    std::tm tm{};
#ifdef SDL_PLATFORM_WINDOWS
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char b[40];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                  tm.tm_min);
    return b;
}

RunText run_text(const race::suspend::SuspendedRun& run) {
    const race::suspend::CheckpointProbe& p = run.probe;
    RunText out;
    const std::string kind = p.launch->phase == 1
                                 ? "Free practice"
                                 : race::suspend::ui_kind_name(race::suspend::ui_kind_for_launch_mode(p.launch->mode));
    out.title = kind + ": " + (p.resume->course_display_label.empty() ? p.context->course_label : p.resume->course_display_label);
    out.car = p.resume->player_car_display_label.empty() ? p.context->player_car_label : p.resume->player_car_display_label;
    out.detail = elapsed_text(p.resume->race_elapsed_ms) + " in. ";
    out.detail += run.kind == race::suspend::SaveKind::Manual ? "Suspended " : "Saved when the game went to the background, ";
    out.detail += clock_text_u64(p.identity->created_unix_seconds) + ".";
    return out;
}

} // namespace gt3r::suspend_ux
