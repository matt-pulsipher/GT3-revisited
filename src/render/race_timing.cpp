#include "render/race_timing.h"

#include "base/log.h"
#include "platform/thermal.h"
#include "render/gpu_context.h"
#include "render/thermal_governor.h"

#include <algorithm>
#include <cmath>

namespace gt3r::render {

void RaceDiagnostics::present(GpuContext* gpu, double ms) {
    if (!timing_.frames) {
        clocks_.sample();
        if (gpu && !gpu->timing_frames()) gpu->time_frames(true);
    }
    timing_.present(ms);
}

std::string RaceDiagnostics::finish(GpuContext* gpu, const platform::ThermalMonitor& monitor, const ThermalGovernor* governor) {
    if (gpu && gpu->timing_frames())
        for (const auto& t : gpu->gpu_frame_times()) timing_.fence(t.serial, t.ms);
    std::string out = timing_.summary();
    timing_.reset(gpu ? gpu->frame_serial() : 0);
    const std::string clocks = clocks_.take();
    if (out.empty()) return {};
    const int status = governor ? governor->status() : monitor.status();
    out += ", thermal ";
    out += platform::thermal_status_word(status);
    if (governor && std::isfinite(governor->headroom())) {
        char buf[32];
        std::snprintf(buf, sizeof buf, " headroom %.2f", double(governor->headroom()));
        out += buf;
    }
    return out + clocks;
}

void RaceDiagnostics::frame(GpuContext* gpu, double wall_ms, double work_ms, double present_ms,
                            const platform::ThermalMonitor& monitor, const ThermalGovernor* governor) {
    present(gpu, present_ms);
    elapsed_ += wall_ms;
    work_ += work_ms;
    peak_ = std::max(peak_, wall_ms);
    if (elapsed_ < 3000) return;
    const int frames = timing_.frames;
    const std::string details = finish(gpu, monitor, governor);
    LOG_INFO("Race perf: frame %.2f ms avg (%.0f fps), worst %.2f ms; CPU before present %.2f ms%s",
             elapsed_ / frames, 1000.0 * frames / elapsed_, peak_, work_ / frames, details.c_str());
    elapsed_ = work_ = peak_ = 0;
}

} // namespace gt3r::render
