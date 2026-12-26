#pragma once

#include "base/bytes.h"
#include "platform/race_clocks.h"

#include <cstdio>
#include <string>

namespace gt3r::platform {
class ThermalMonitor;
}

namespace gt3r::render {

class GpuContext;
class ThermalGovernor;

// Android's extra fields on the existing three-second Race perf line. Sample four
// consecutive fences per second. The first drains any earlier work and is not a
// measurement. Fences include presentation delays, so show the CPU's present
// time alongside them. No GPU wait on the render thread.
struct RaceTiming {
    u64 next_ns = 0, previous = 0, last_window = 0;
    int bursts = 0, remaining = 0, frames = 0, samples = 0;
    double present_ms = 0, fence_ms = 0;

    bool sample(u64 now_ns) {
        if (now_ns >= next_ns) {
            if (bursts == 3) return false; // bound pending fences even if the log window stays open
            ++bursts;
            next_ns = now_ns + 1'000'000'000;
            remaining = 4;
        }
        if (!remaining) return false;
        --remaining;
        return true;
    }

    void present(double ms) {
        present_ms += ms;
        ++frames;
    }

    void fence(u64 serial, double ms) {
        if (serial <= last_window) return; // late result from the previous window
        if (previous && previous + 1 == serial) {
            fence_ms += ms;
            ++samples;
        }
        previous = serial;
    }

    void reset(u64 serial) {
        *this = {};
        last_window = serial;
    }

    std::string summary() const {
        if (!frames) return {};
        char buf[80];
        std::snprintf(buf, sizeof buf, "; present %.1f ms", present_ms / frames);
        std::string out = buf;
        if (samples) {
            std::snprintf(buf, sizeof buf, ", GPU fence %.1f ms (%d)", fence_ms / samples, samples);
            out += buf;
        }
        return out;
    }
};

// For interactive Android races only. The device benchmark owns its own fence stream.
class RaceDiagnostics {
public:
    bool sample(u64 now_ns) { return timing_.sample(now_ns); }
    void present(GpuContext* gpu, double ms);
    // A game with an existing perf line appends these fields to it.
    std::string finish(GpuContext* gpu, const platform::ThermalMonitor& monitor, const ThermalGovernor* governor);
    // Otherwise log a complete line every three seconds of play.
    void frame(GpuContext* gpu, double wall_ms, double work_ms, double present_ms,
               const platform::ThermalMonitor& monitor, const ThermalGovernor* governor);

private:
    RaceTiming timing_;
    platform::RaceClocks clocks_;
    double elapsed_ = 0, work_ = 0, peak_ = 0;
};

} // namespace gt3r::render
