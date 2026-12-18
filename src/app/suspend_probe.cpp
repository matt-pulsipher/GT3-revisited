// Metadata-only suspend-slot probe and presentation text shared by the Home hub and the title hint.
// This file deliberately stays independent of App so its policy is unit-testable.

#include "app/suspend_ux.h"

#include <cstdio>
#include <ctime>

namespace gt3r::suspend_ux {

std::string time_text_u64(u64 ms) {
    const u64 minutes = ms / 60000, seconds = (ms / 1000) % 60, milli = ms % 1000;
    char b[48];
    std::snprintf(b, sizeof b, "%llu:%02llu.%03llu", (unsigned long long)minutes, (unsigned long long)seconds,
                  (unsigned long long)milli);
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

std::optional<CheckpointCard> probe_suspend_card(const std::string& user_data_dir) {
    race::suspend::CheckpointStore store(race::suspend::suspend_slot_paths(user_data_dir));
    const race::suspend::SlotScan scan = store.scan();
    const std::optional<race::suspend::SlotSource> best = scan.best();
    if (!best) return std::nullopt;
    const race::suspend::CheckpointProbe& p = *best == race::suspend::SlotSource::Main ? scan.main : scan.backup;
    if (!p.context) return std::nullopt;
    using UiKind = race::suspend::UiKind;
    UiKind kind = race::suspend::ui_kind_for_conductor(sim::exact::Conductor(p.context->conductor));
    // The scan's probe stores the parsed launch shell only in newer checkpoints; when present it is the
    // authoritative shell classification (arcade and career launches can share conductors).
    if (p.launch) kind = race::suspend::ui_kind_for_launch_mode(p.launch->mode);
    if (!race::suspend::supported_ui_kind(kind)) return std::nullopt;
    CheckpointCard out;
    out.context = *p.context;
    if (p.resume) out.resume = *p.resume;
    if (out.resume.race_elapsed_ms == 0) out.resume.race_elapsed_ms = out.context.race_clock / 3;
    out.identity = p.identity;
    out.backup = *best == race::suspend::SlotSource::Backup;
    out.launch_shell = p.launch.has_value();
    out.help = card_help(out.context, out.resume, out.backup);
    if (out.identity && out.identity->created_unix_seconds) out.help += " — " + clock_text_u64(out.identity->created_unix_seconds);
    return out;
}

std::string card_help(const race::suspend::xs::Context& context, const race::suspend::xs::ResumeMetadata& meta,
                      bool backup) {
    const std::string course = !meta.course_display_label.empty() ? meta.course_display_label : context.course_label;
    const std::string car = !meta.player_car_display_label.empty() ? meta.player_car_display_label : context.player_car_label;
    std::string out = course;
    if (!car.empty()) out += " — " + car;
    out += " — " + time_text_u64(meta.race_elapsed_ms) + " (" + std::to_string(context.checkpoint_tick) + " ticks)";
    if (meta.origin == 1) out += " — manual";
    else if (meta.origin == 2) out += " — background";
    if (backup) out += " — backup";
    return out;
}

} // namespace gt3r::suspend_ux
