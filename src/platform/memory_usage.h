#pragma once

#include <cstdint>
#include <string>

namespace gt3r::memory {

// Process working set in bytes, or zero if the OS does not expose it.
std::uint64_t resident_bytes();

// A snapshot for the game log. GPU allocations can share physical memory with the process, so never add the two.
std::string usage();

// Called on the main thread. The first frame after entering a course includes the render targets and uploads.
class Log {
public:
    void startup(std::uint64_t now_ns);
    void entering(const std::string& course);
    // True on the first frame after entering a course: its race is loaded.
    bool frame(std::uint64_t now_ns);
    void device_lost() const;

private:
    std::uint64_t last_ns_ = 0;
    bool loading_ = false;
};

} // namespace gt3r::memory
