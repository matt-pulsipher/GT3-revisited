#pragma once

#include <string>
#if defined(__ANDROID__)
#include <future>
#endif

namespace gt3r::platform {

// One best-effort clock snapshot per race log interval. Keep vendor driver
// reads off the game thread. Don't queue more work if the last read is slow.
class RaceClocks {
public:
    void sample();
    std::string take();

private:
#if defined(__ANDROID__)
    std::future<std::string> reading_;
    bool available_ = true;
#endif
};

} // namespace gt3r::platform
