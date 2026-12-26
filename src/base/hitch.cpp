#include "base/hitch.h"

#include <cstdio>

namespace gt3r::hitch {

std::string Phases::warning(u64 frame, const Work& t) const {
    if (!slow()) return {};
    const auto ms = [](u64 ns) { return double(ns) / 1e6; };
    char race[192] = {};
    if (t.steps_ms || t.feedback_ms || t.sound_ms || t.setup_ms || t.draw_ms)
        std::snprintf(race, sizeof race, " (race steps %.1f, feedback %.1f, sound %.1f, scene setup %.1f, draw %.1f ms)",
                      t.steps_ms, t.feedback_ms, t.sound_ms, t.setup_ms, t.draw_ms);
    char line[640];
    std::snprintf(line, sizeof line,
                  "Frame %llu: its work took %.0f ms (before input %.1f, input %.1f, update %.1f, "
                  "screen changes and layout %.1f, render %.1f ms)%s (main-thread disc reads %llu in %.1f ms)",
                  static_cast<unsigned long long>(frame), ms(present - start), ms(input - start), ms(update - input),
                  ms(layout - update), ms(render - layout), ms(present - render), race,
                  static_cast<unsigned long long>(t.disc_reads), ms(t.disc_ns));
    return line;
}

} // namespace gt3r::hitch
