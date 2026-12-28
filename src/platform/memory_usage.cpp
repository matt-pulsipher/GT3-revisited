#include "platform/memory_usage.h"

#include "base/log.h"

#include <cstdio>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <wrl/client.h>
#include <vector>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <unistd.h>
#if !defined(__ANDROID__)
#include "platform/drm_memory.h"
#include <dirent.h>
#endif
#endif

namespace gt3r::memory {
namespace {

std::string mib(std::uint64_t bytes) { return std::to_string(bytes >> 20) + " MiB"; }

#if defined(_WIN32)
using Microsoft::WRL::ComPtr;

PROCESS_MEMORY_COUNTERS_EX process_memory() {
    PROCESS_MEMORY_COUNTERS_EX info{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&info), sizeof(info))) return {};
    return info;
}

struct Adapter {
    ComPtr<IDXGIAdapter3> device;
    DXGI_ADAPTER_DESC1 desc{};
};

// DXGI accounts for the process even when it draws through Vulkan. Keep the interfaces, but read the OS's
// changing budget each time. A laptop's first adapter may be idle while the game draws on the second.
std::vector<Adapter> adapters() {
    std::vector<Adapter> result;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return result;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, adapter.GetAddressOf()))) break;
        Adapter a;
        if (SUCCEEDED(adapter->GetDesc1(&a.desc)) && !(a.desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && SUCCEEDED(adapter.As(&a.device)))
            result.push_back(a);
    }
    return result;
}

std::string gpu_usage() {
    static const auto devices = adapters();
    std::string text;
    for (const auto& a : devices) {
        DXGI_QUERY_VIDEO_MEMORY_INFO local{}, nonlocal{};
        if (FAILED(a.device->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local))) continue;
        const bool shared = SUCCEEDED(a.device->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonlocal));
        if (!local.CurrentUsage && !nonlocal.CurrentUsage) continue;
        char name[512]{};
        WideCharToMultiByte(CP_UTF8, 0, a.desc.Description, -1, name, sizeof(name), nullptr, nullptr);
        if (!text.empty()) text += ", ";
        text += std::string(name) + " local " + mib(local.CurrentUsage) + " (budget " + mib(local.Budget)
              + ", dedicated VRAM " + mib(a.desc.DedicatedVideoMemory) + ")";
        if (shared && (nonlocal.Budget || nonlocal.CurrentUsage)) text += ", non-local " + mib(nonlocal.CurrentUsage);
    }
    return text;
}
#elif defined(__linux__) && !defined(__ANDROID__)
std::string gpu_usage() {
    DIR* dir = opendir("/proc/self/fd");
    if (!dir) return {};
    DrmMemory drm;
    while (const dirent* entry = readdir(dir)) {
        char target[128];
        const auto len = readlinkat(dirfd(dir), entry->d_name, target, sizeof(target));
        if (len < 0 || !std::string_view(target, len).starts_with("/dev/dri/")) continue;
        const std::string path = std::string("/proc/self/fdinfo/") + entry->d_name;
        if (std::FILE* f = std::fopen(path.c_str(), "r")) {
            std::string info;
            char line[256];
            while (std::fgets(line, sizeof(line), f)) info += line;
            std::fclose(f);
            drm.add(info);
        }
    }
    closedir(dir);
    return drm.resident ? "resident VRAM " + mib(*drm.resident) : "";
}
#endif

} // namespace

std::uint64_t resident_bytes() {
#if defined(_WIN32)
    return process_memory().WorkingSetSize;
#elif defined(__APPLE__)
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) return info.resident_size;
#elif defined(__linux__)
    if (std::FILE* f = std::fopen("/proc/self/statm", "r")) {
        unsigned long pages = 0, resident = 0;
        const int n = std::fscanf(f, "%lu %lu", &pages, &resident);
        std::fclose(f);
        const long page_size = sysconf(_SC_PAGESIZE);
        if (n == 2 && page_size > 0) return std::uint64_t(resident) * page_size;
    }
#endif
    return 0;
}

#if defined(__APPLE__)
std::string metal_usage();
#endif

std::string usage() {
#if defined(_WIN32)
    const auto process = process_memory();
    const auto resident = process.WorkingSetSize;
#else
    const auto resident = resident_bytes();
#endif
    std::string text = "game RAM " + (resident ? mib(resident) : "unavailable");
    std::string gpu;
#if defined(_WIN32)
    if (resident) text += " (peak " + mib(process.PeakWorkingSetSize) + ", private commit " + mib(process.PrivateUsage) + ")";
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) {
        text += ", system RAM " + mib(status.ullAvailPhys) + " available of " + mib(status.ullTotalPhys);
        text += ", commit available " + mib(status.ullAvailPageFile);
    }
    gpu = gpu_usage();
#elif defined(__APPLE__)
    std::uint64_t total = 0;
    size_t size = sizeof(total);
    if (sysctlbyname("hw.memsize", &total, &size, nullptr, 0) == 0) text += ", system RAM " + mib(total);
    gpu = metal_usage();
#elif defined(__linux__)
    if (std::FILE* f = std::fopen("/proc/meminfo", "r")) {
        char line[256];
        unsigned long long total = 0, available = 0;
        bool have_available = false;
        while (std::fgets(line, sizeof(line), f)) {
            std::sscanf(line, "MemTotal: %llu kB", &total);
            have_available |= std::sscanf(line, "MemAvailable: %llu kB", &available) == 1;
            if (total && have_available) break;
        }
        std::fclose(f);
        if (total && have_available) text += ", system RAM " + mib(available << 10) + " available of " + mib(total << 10);
    }
#if !defined(__ANDROID__)
    gpu = gpu_usage();
#endif
#endif
    return text + ", GPU " + (gpu.empty() ? "usage unavailable" : gpu);
}

void Log::startup(std::uint64_t now_ns) {
    LOG_INFO("Memory at startup: %s", usage().c_str());
    last_ns_ = now_ns;
}

void Log::entering(const std::string& course) {
    LOG_INFO("Memory entering %s: %s", course.c_str(), usage().c_str());
    loading_ = true;
}

bool Log::frame(std::uint64_t now_ns) {
    if (!loading_ && now_ns - last_ns_ < 15'000'000'000ull) return false;
    LOG_INFO("Memory%s: %s", loading_ ? " after race load" : "", usage().c_str());
    last_ns_ = now_ns;
    return std::exchange(loading_, false);
}

void Log::device_lost() const {
    LOG_ERROR("Memory at device loss: %s", usage().c_str());
}

} // namespace gt3r::memory
