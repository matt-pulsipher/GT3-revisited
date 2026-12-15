#include "base/flight_recorder.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>

namespace gt3r {

namespace {

u64 steady_ms() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

void copy_sanitized(char* dst, size_t cap, const char* src) noexcept {
    if (cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    for (; src[i] && i + 1 < cap; ++i) {
        const char c = src[i];
        dst[i] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    }
    dst[i] = '\0';
}

// Async-signal-safe decimal append helpers (no stdio).
struct LineBuf {
    char* out;
    size_t cap;
    size_t len = 0;

    void ch(char c) noexcept {
        if (len + 1 < cap) out[len++] = c;
        out[len] = '\0';
    }
    void str(const char* s) noexcept {
        if (!s) return;
        while (*s && len + 1 < cap) out[len++] = *s++;
        out[len] = '\0';
    }
    void uint_pad(u64 v, int min_width, char pad) noexcept {
        char tmp[24];
        int n = 0;
        do {
            tmp[n++] = char('0' + (v % 10));
            v /= 10;
        } while (v != 0 && n < 24);
        for (int i = n; i < min_width; ++i) ch(pad);
        while (n > 0) ch(tmp[--n]);
    }
};

} // namespace

FlightRecorder::FlightRecorder(ClockMsFn clock_ms) : clock_ms_(std::move(clock_ms)), start_ms_(clock_ms_ ? clock_ms_() : steady_ms()) {}

u64 FlightRecorder::elapsed_ms() const noexcept {
    const u64 now = clock_ms_ ? clock_ms_() : steady_ms();
    return now >= start_ms_ ? now - start_ms_ : 0;
}

void FlightRecorder::record(const char* tag, const char* fmt, ...) {
    std::va_list args;
    va_start(args, fmt);
    vrecord(tag, fmt, args);
    va_end(args);
}

void FlightRecorder::vrecord(const char* tag, const char* fmt, std::va_list args) {
    char buf[kMaxText];
    if (fmt) std::vsnprintf(buf, sizeof(buf), fmt, args);
    else buf[0] = '\0';
    record_text(tag, buf);
}

void FlightRecorder::record_text(const char* tag, const char* text) {
    const u64 t = elapsed_ms();
    while (write_lock_.test_and_set(std::memory_order_acquire)) {}

    const u64 commit = next_commit_++;
    Slot& s = slots_[(commit - 1) & (kCapacity - 1)];

    // Mark odd (write in progress) with release so any lock-free signal reader skips this slot.
    s.seq.store(commit * 2 - 1, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);

    s.time_ms = t;
    copy_sanitized(s.tag, kMaxTag, tag && *tag ? tag : "app");
    copy_sanitized(s.text, kMaxText, text);

    // Mark even (committed) with release so the slot becomes visible atomically.
    s.seq.store(commit * 2, std::memory_order_release);
    write_lock_.clear(std::memory_order_release);
}

void FlightRecorder::clear() {
    while (write_lock_.test_and_set(std::memory_order_acquire)) {}
    for (Slot& s : slots_) s.seq.store(0, std::memory_order_release);
    next_commit_ = 1;
    write_lock_.clear(std::memory_order_release);
}

size_t FlightRecorder::snapshot_sorted(Entry* out) const noexcept {
    size_t count = 0;
    for (size_t i = 0; i < kCapacity; ++i) {
        const Slot& s = slots_[i];
        const u64 seq1 = s.seq.load(std::memory_order_acquire);
        if (seq1 == 0 || (seq1 & 1u) != 0) continue; // unused or mid-write

        Entry e;
        e.commit_id = seq1 / 2;
        e.time_ms = s.time_ms;
        std::memcpy(e.tag, s.tag, kMaxTag);
        std::memcpy(e.text, s.text, kMaxText);
        e.tag[kMaxTag - 1] = '\0';
        e.text[kMaxText - 1] = '\0';

        std::atomic_thread_fence(std::memory_order_acquire);
        const u64 seq2 = s.seq.load(std::memory_order_acquire);
        if (seq1 != seq2) continue; // overwritten while reading

        // Insertion sort ascending by commit_id (oldest -> newest).
        size_t pos = count;
        while (pos > 0 && out[pos - 1].commit_id > e.commit_id) {
            out[pos] = out[pos - 1];
            --pos;
        }
        out[pos] = e;
        ++count;
    }
    return count;
}

void FlightRecorder::format_entry(const Entry& e, char* buf) noexcept {
    buf[0] = '\0';
    LineBuf lb{buf, kLineSize, 0};
    lb.str("  ");
    lb.uint_pad(e.time_ms / 1000, 6, ' ');
    lb.ch('.');
    lb.uint_pad(e.time_ms % 1000, 3, '0');
    lb.str(" [");
    const size_t tlen = std::strlen(e.tag);
    lb.str(e.tag);
    for (size_t p = tlen; p < 6; ++p) lb.ch(' ');
    lb.str("] ");
    lb.str(e.text);
}

size_t FlightRecorder::emit_entries(const Entry* entries, size_t n, char* line,
                                    void (*emit)(const char* line, void* ctx), void* ctx) noexcept {
    if (n == 0) return 0;
    emit("Recent events:", ctx);
    for (size_t i = 0; i < n; ++i) {
        format_entry(entries[i], line);
        emit(line, ctx);
    }
    return n;
}

size_t FlightRecorder::dump_crash(void (*emit)(const char* line, void* ctx), void* ctx) const noexcept {
    if (!emit) return 0;
    // Static, not on the stack: a Windows exception filter after a stack overflow runs on what is
    // left of the crashed thread's stack. Constant-initialized, so no guarded initialization runs.
    static Entry entries[kCapacity];
    static char line[kLineSize];
    static std::atomic_flag busy = ATOMIC_FLAG_INIT;
    if (busy.test_and_set(std::memory_order_acquire)) return 0;
    const size_t n = emit_entries(entries, snapshot_sorted(entries), line, emit, ctx);
    busy.clear(std::memory_order_release);
    return n;
}

std::string FlightRecorder::format_all() const {
    const std::unique_ptr<Entry[]> entries(new Entry[kCapacity]);
    char line[kLineSize];
    std::string out;
    emit_entries(
        entries.get(), snapshot_sorted(entries.get()), line,
        [](const char* l, void* ctx) {
            auto* s = static_cast<std::string*>(ctx);
            s->append(l);
            s->push_back('\n');
        },
        &out);
    return out;
}

namespace flight_recorder {

namespace {

std::atomic<int> g_render_scale{-1}; // -1: never set
std::atomic<int> g_render_ceiling{0};

} // namespace

void set_render_scale(int percent) noexcept { g_render_scale.store(percent, std::memory_order_relaxed); }
void set_render_ceiling(int percent) noexcept { g_render_ceiling.store(percent, std::memory_order_relaxed); }

bool render_scale_line(char* out, size_t cap) noexcept {
    const int scale = g_render_scale.load(std::memory_order_relaxed), ceiling = g_render_ceiling.load(std::memory_order_relaxed);
    if (scale < 0 || !out || cap == 0) return false;
    out[0] = '\0';
    LineBuf lb{out, cap, 0};
    lb.str("Render scale: ");
    lb.uint_pad(u64(scale), 1, ' ');
    lb.ch('%');
    if (ceiling > 0) {
        lb.str(" (dynamic, up to ");
        lb.uint_pad(u64(ceiling), 1, ' ');
        lb.str("%)");
    }
    return true;
}

FlightRecorder& global() noexcept {
    static FlightRecorder instance;
    return instance;
}

void record(const char* tag, const char* fmt, ...) {
    std::va_list args;
    va_start(args, fmt);
    global().vrecord(tag, fmt, args);
    va_end(args);
}

size_t dump_crash(void (*emit)(const char* line)) noexcept {
    if (!emit) return 0;
    static char scale_line[64]; // (static: see FlightRecorder::dump_crash)
    if (render_scale_line(scale_line, sizeof(scale_line))) emit(scale_line);
    return global().dump_crash(
        [](const char* line, void* ctx) { (*static_cast<void (**)(const char*)>(ctx))(line); }, &emit);
}

std::string format_all() { return global().format_all(); }

} // namespace flight_recorder

} // namespace gt3r
