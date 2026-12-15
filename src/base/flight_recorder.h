#pragma once

// Crash flight recorder: a fixed-size ring buffer of the last kCapacity high-level events
// (screen changes, by the screens' class names: base/screen_stack.h; disc open and close; a
// race's load with its kind, course and car, its start and end; replay starts; the 3D view's
// render scale, MSAA, the audio output; a lost GPU; the app going to the background and coming
// back; the game menus' pages), which a crash handler writes to the log as "Recent events:".
// Nothing is recorded per frame. Every event is kept, repeats included. Before the list the dump
// writes the 3D view's render scale at that moment ("Render scale: 85% (dynamic, up to 100%)").
//
// Writers take a small atomic spin lock and allocate nothing. The crash dump takes no lock,
// allocates nothing, uses no stdio and keeps its working memory out of the stack (a stack
// overflow can leave only a few KB of stack for the handler); it skips any slot that was part
// way through a write, so it is safe in a POSIX signal handler and a Windows exception filter.
//
// Never record a host file path here: players share their logs publicly (base/log_file.h).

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

    // Async-signal-safe dump of every complete entry, oldest first: a "Recent events:" line, then
    // one line per entry, each passed to `emit` without a trailing '\n'. Its working memory is
    // static and shared by all recorders, so while one dump runs (another thread's crash) a
    // second one emits nothing and returns 0. Returns the number of entries emitted.
    size_t dump_crash(void (*emit)(const char* line, void* ctx), void* ctx = nullptr) const noexcept;

    // The same lines, each ending in '\n', for code outside a crash handler; it never collides
    // with dump_crash.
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

    static constexpr size_t kLineSize = 192;

    u64 elapsed_ms() const noexcept;
    size_t snapshot_sorted(Entry* out) const noexcept;
    static void format_entry(const Entry& e, char* buf) noexcept;
    static size_t emit_entries(const Entry* entries, size_t n, char* line, void (*emit)(const char* line, void* ctx),
                               void* ctx) noexcept;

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

// The 3D view's render scale now and, with dynamic resolution, the most it goes up to (0: a
// fixed scale), in percent, for the dump's "Render scale:" line (render::GpuContext sets them).
// Plain atomic values: no allocation, no lock.
void set_render_scale(int percent) noexcept;
void set_render_ceiling(int percent) noexcept;

// The "Render scale:" line into `out` (cap bytes); false (and nothing written) before any scale
// was set. Async-signal-safe.
bool render_scale_line(char* out, size_t cap) noexcept;

// Async-signal-safe dump of global() through a plain function pointer (log_file::crash_append):
// the "Render scale:" line, then the recent events.
size_t dump_crash(void (*emit)(const char* line)) noexcept;

std::string format_all();

} // namespace flight_recorder

} // namespace gt3r
