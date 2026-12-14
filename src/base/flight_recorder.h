#pragma once

// Crash flight recorder: fixed-size, allocation-free ring buffer of the last kCapacity
// high-level engine events (screen changes, disc open/close, race starts, GPU scale/MSAA
// changes, audio output switches, Android background/foreground).
//
// Writers serialize against each other with a tiny atomic spin lock (~50 ns, zero heap
// allocation); the crash-handler reader is completely lock-free, wait-free, allocation-free
// and stdio-free (reads per-slot sequence counters and skips any single slot that was mid-write
// when a signal hit), so it is safe inside POSIX signal handlers and Windows SEH.
//
// Never record raw host file paths here: logs are meant to be shared publicly (base/log_file.h).

#include "base/bytes.h"

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <functional>
#include <string>

namespace gt3r {

class FlightRecorder {
public:
    static constexpr size_t kCapacity = 32;
    static constexpr size_t kMaxTag = 12;
    static constexpr size_t kMaxText = 112;

    using ClockMsFn = std::function<u64()>;

    explicit FlightRecorder(ClockMsFn clock_ms = {});

    void record(const char* tag, const char* fmt, ...)
#if defined(__MINGW32__)
        __attribute__((format(gnu_printf, 3, 4)))
#elif defined(__GNUC__) || defined(__clang__)
        __attribute__((format(printf, 3, 4)))
#endif
        ;

    void vrecord(const char* tag, const char* fmt, std::va_list args);
    void record_text(const char* tag, const char* text);

    // Async-signal-safe dump of all consistent entries in chronological order (oldest -> newest).
    // No locks, no heap allocation, no stdio. Calls `emit` once per formatted line (no trailing '\n').
    // Returns the number of entries emitted.
    size_t dump_crash(void (*emit)(const char* line, void* ctx), void* ctx = nullptr) const noexcept;

    // Convenience formatter for non-signal paths (e.g. VK_ERROR_DEVICE_LOST, unit tests).
    std::string format_all() const;

    void clear();

private:
    struct Slot {
        // 0 = unused; odd = write in progress; even (>0) = committed (commit_id = seq / 2).
        std::atomic<u64> seq{0};
        u64 time_ms = 0;
        char tag[kMaxTag]{};
        char text[kMaxText]{};
    };

    struct Entry {
        u64 commit_id = 0;
        u64 time_ms = 0;
        char tag[kMaxTag]{};
        char text[kMaxText]{};
    };

    u64 elapsed_ms() const noexcept;
    size_t snapshot_sorted(Entry (&out)[kCapacity]) const noexcept;
    static void format_entry(const Entry& e, char (&buf)[192]) noexcept;

    ClockMsFn clock_ms_;
    u64 start_ms_ = 0;
    mutable std::atomic_flag write_lock_ = ATOMIC_FLAG_INIT;
    u64 next_commit_ = 1;
    std::array<Slot, kCapacity> slots_{};
};

namespace flight_recorder {

FlightRecorder& global() noexcept;

void record(const char* tag, const char* fmt, ...)
#if defined(__MINGW32__)
    __attribute__((format(gnu_printf, 2, 3)))
#elif defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

// Async-signal-safe dump via a plain function pointer (e.g. log_file::crash_append).
size_t dump_crash(void (*emit)(const char* line)) noexcept;

std::string format_all();

} // namespace flight_recorder

} // namespace gt3r
