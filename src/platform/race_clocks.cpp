#include "platform/race_clocks.h"

#if defined(__ANDROID__)
#include <chrono>
#include <cstdio>
#include <dirent.h>
#include <sched.h>
#include <string_view>
#include <system_error>
#endif

namespace gt3r::platform {

#if defined(__ANDROID__)
namespace {

// Only standard cpufreq (kHz) and devfreq (Hz) values. Many phones deny
// these reads. Don't mistake a memory bus or a GPU's maximum for its clock.
int read_mhz(const std::string& path, unsigned divisor) {
    FILE* file = std::fopen(path.c_str(), "r");
    if (!file) return 0;
    unsigned long long hz = 0;
    const bool ok = std::fscanf(file, "%llu", &hz) == 1;
    std::fclose(file);
    return ok && hz / divisor <= 10000 ? int(hz / divisor) : 0;
}

std::string gpu_clock_path() {
    DIR* dir = opendir("/sys/class/devfreq");
    if (!dir) return {};
    std::string path;
    while (const auto* ent = readdir(dir)) {
        const std::string_view name(ent->d_name);
        if (name == "kgsl-3d0" || name == "gpu" || name == "mali" || name.ends_with(".gpu") || name.ends_with(".mali")) {
            path = std::string("/sys/class/devfreq/") + ent->d_name + "/cur_freq";
            break;
        }
    }
    closedir(dir);
    return path;
}

std::string clocks(int cpu) {
    static const std::string gpu_path = gpu_clock_path();
    const int cpu_mhz = cpu < 0 ? 0 : read_mhz("/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                                               "/cpufreq/scaling_cur_freq", 1000);
    const int gpu_mhz = gpu_path.empty() ? 0 : read_mhz(gpu_path, 1000000);
    std::string out;
    if (cpu_mhz) out += ", CPU" + std::to_string(cpu) + " " + std::to_string(cpu_mhz) + " MHz";
    if (gpu_mhz) out += ", GPU " + std::to_string(gpu_mhz) + " MHz";
    return out;
}

} // namespace

void RaceClocks::sample() {
    if (!available_ || reading_.valid()) return;
    try {
        reading_ = std::async(std::launch::async, clocks, sched_getcpu());
    } catch (const std::system_error&) {
        available_ = false;
    }
}

std::string RaceClocks::take() {
    if (!reading_.valid() || reading_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
    std::string out = reading_.get();
    if (out.empty()) available_ = false;
    return out;
}
#else
void RaceClocks::sample() {}
std::string RaceClocks::take() { return {}; }
#endif

} // namespace gt3r::platform
