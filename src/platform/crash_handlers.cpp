#include "platform/crash_handlers.h"

#include "base/flight_recorder.h"
#include "base/log.h"
#include "base/log_file.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_platform.h>

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>

#ifdef SDL_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#if defined(SDL_PLATFORM_ANDROID)
#include <ucontext.h>
#endif
#if defined(SDL_PLATFORM_APPLE) || (defined(SDL_PLATFORM_LINUX) && !defined(SDL_PLATFORM_ANDROID))
#include <execinfo.h>
#define GT3R_HAS_BACKTRACE 1
#endif
#endif

namespace gt3r::platform {

namespace {

// --- uncaught C++ errors -------------------------------------------------------

std::terminate_handler g_old_terminate = nullptr;
// The recent events go into the log once: from the first crash handler, or from
// log_recent_events before it.
std::atomic<bool> g_dumped_flight{false};

void dump_flight_once() noexcept {
    if (g_dumped_flight.exchange(true, std::memory_order_acq_rel)) return;
    flight_recorder::dump_crash(log_file::crash_append);
}

[[noreturn]] void on_terminate() {
    std::string what = "Closed by an uncaught error";
    if (std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& ex) {
            what += ": ";
            what += ex.what();
        } catch (...) {
            what += " (not a std::exception)";
        }
    } else {
        what += " (std::terminate with no error)";
    }
    log_file::crash_note(log_file::redact(what).c_str());
    dump_flight_once();
    if (g_old_terminate) g_old_terminate();
    std::abort();
}

#ifdef SDL_PLATFORM_WINDOWS

// --- Windows -----------------------------------------------------------------------

LPTOP_LEVEL_EXCEPTION_FILTER g_old_filter = nullptr;

const char* exception_name(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error (the file or drive went away)";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    default: return "exception";
    }
}

// "gt3r.exe+<offset>": the module's file name only (its folder could name the player).
void describe_address(const void* addr, char* out, size_t size) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(addr), &mod) ||
        !mod) {
        std::snprintf(out, size, "%p", addr);
        return;
    }
    static wchar_t wpath[MAX_PATH]; // static: little stack is left after a stack overflow
    wpath[0] = 0;
    GetModuleFileNameW(mod, wpath, MAX_PATH);
    const wchar_t* base = wpath;
    for (const wchar_t* p = wpath; *p; ++p)
        if (*p == L'\\' || *p == L'/') base = p + 1;
    static char name[MAX_PATH * 3];
    name[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, base, -1, name, int(sizeof(name)), nullptr, nullptr);
    std::snprintf(out, size, "%s+0x%llx", name,
                  (unsigned long long)(reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod)));
}

std::atomic<bool> g_exception_noted{false};

LONG WINAPI on_exception(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info ? info->ExceptionRecord : nullptr;
    // An uncaught C++ error: the C runtime's filter (next) calls std::terminate, whose handler
    // notes it with its message. Only the first crash is noted (log_file::crash_note writes no
    // second one), which lets the text buffers be static: after a stack overflow this filter runs
    // on what is left of the crashed thread's stack.
    if (r && r->ExceptionCode != 0xE06D7363 && !g_exception_noted.exchange(true)) {
        static char where[MAX_PATH * 3 + 32];
        describe_address(r->ExceptionAddress, where, sizeof(where));
        static char line[MAX_PATH * 3 + 160];
        if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
            std::snprintf(line, sizeof(line), "Crashed: 0x%08lX %s (%s 0x%llx) at %s", r->ExceptionCode,
                          exception_name(r->ExceptionCode), r->ExceptionInformation[0] == 1 ? "writing" : "reading",
                          (unsigned long long)r->ExceptionInformation[1], where);
        else
            std::snprintf(line, sizeof(line), "Crashed: 0x%08lX %s at %s", r->ExceptionCode,
                          exception_name(r->ExceptionCode), where);
        log_file::crash_note(line);
        dump_flight_once();
    }
    return g_old_filter ? g_old_filter(info) : EXCEPTION_CONTINUE_SEARCH; // Windows Error Reporting next
}

void on_abort(int) {
    log_file::crash_note("Closed by abort()");
    dump_flight_once();
}

#else

// --- POSIX signals -------------------------------------------------------------------
// Only async-signal-safe work: fixed buffers, no allocation, no stdio (dladdr and
// backtrace are not on the list but are what every crash reporter uses).

constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
struct sigaction g_old[sizeof(kSignals) / sizeof(kSignals[0])];
char g_alt_stack[64 * 1024]; // a stack overflow still has room to write the note

const char* signal_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV (invalid memory access)";
    case SIGBUS: return "SIGBUS (bad memory access)";
    case SIGILL: return "SIGILL (illegal instruction)";
    case SIGFPE: return "SIGFPE (arithmetic error)";
    case SIGABRT: return "SIGABRT (abort)";
    default: return "signal";
    }
}

// Appends to a fixed buffer without stdio.
struct Text {
    char buf[512];
    size_t len = 0;
    Text& add(const char* s) {
        while (*s && len + 1 < sizeof(buf)) buf[len++] = *s++;
        buf[len] = 0;
        return *this;
    }
    Text& hex(uintptr_t v) {
        char tmp[2 + 2 * sizeof(v) + 1];
        int n = 0;
        do {
            tmp[n++] = "0123456789abcdef"[v & 15];
            v >>= 4;
        } while (v);
        add("0x");
        while (n) {
            const char c[2] = {tmp[--n], 0};
            add(c);
        }
        return *this;
    }
};

const char* base_name(const char* path) {
    const char* b = path;
    for (const char* p = path; *p; ++p)
        if (*p == '/') b = p + 1;
    return b;
}

// One line of a crash's trace: "  <label> module+offset  symbol" (the module's file name only: its folder could name
// the player).
[[maybe_unused]] void append_frame(const char* label, const void* addr) {
    Text f;
    f.add("  ").add(label).add(" ");
    Dl_info dl{};
    if (addr && dladdr(addr, &dl) && dl.dli_fname) {
        f.add(base_name(dl.dli_fname))
            .add("+")
            .hex(reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(dl.dli_fbase));
        if (dl.dli_sname) f.add("  ").add(dl.dli_sname);
    } else {
        f.hex(reinterpret_cast<uintptr_t>(addr));
    }
    log_file::crash_append(f.buf);
}

[[maybe_unused]] const char* frame_label(int i) {
    static char d[8];
    d[0] = '#', d[1] = char('0' + i / 10), d[2] = char('0' + i % 10), d[3] = 0;
    return d;
}

void on_signal(int sig, siginfo_t* info, void* context) {
    Text t;
    t.add("Crashed: ").add(signal_name(sig));
    if (sig != SIGABRT && info) t.add(" at address ").hex(reinterpret_cast<uintptr_t>(info->si_addr));
    log_file::crash_note(sig == SIGABRT ? "Closed by abort()" : t.buf);
#ifdef GT3R_HAS_BACKTRACE
    if (sig != SIGABRT) {
        void* frames[48];
        const int n = backtrace(frames, 48);
        for (int i = 0; i < n; ++i) append_frame(frame_label(i), frames[i]);
    }
#elif defined(SDL_PLATFORM_ANDROID) && defined(__aarch64__)
    // Android arm64 (no backtrace()): where it stopped (pc), what called it (lr: the caller when pc is 0, a call
    // through a null function pointer), then the frame records on the stopped thread's stack (x29 chains them; a
    // library built without them, a driver's, ends the walk early). Only addresses just above the stack pointer are
    // read, so the walk cannot fault itself.
    if (sig != SIGABRT && context) {
        const mcontext_t& m = static_cast<ucontext_t*>(context)->uc_mcontext;
        append_frame("pc", reinterpret_cast<const void*>(m.pc));
        append_frame("lr", reinterpret_cast<const void*>(m.regs[30]));
        const uintptr_t sp = m.sp, top = sp + 1024 * 1024;
        uintptr_t fp = m.regs[29];
        for (int i = 0; i < 32 && fp >= sp && fp + 16 <= top && (fp & 7) == 0; ++i) {
            const uintptr_t* rec = reinterpret_cast<const uintptr_t*>(fp);
            const uintptr_t ret = rec[1];
            if (!ret) break;
            append_frame(frame_label(i), reinterpret_cast<const void*>(ret));
            if (rec[0] <= fp) break;
            fp = rec[0];
        }
    }
#else
    (void)context;
#endif
    dump_flight_once();
    // The handler from before (Android's tombstones) or the default: the process ends as it
    // would have.
    for (size_t i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); ++i)
        if (kSignals[i] == sig) sigaction(sig, &g_old[i], nullptr);
    raise(sig);
}

#endif

} // namespace

void install_crash_handlers() {
    static bool done = false;
    if (done) return;
    done = true;
    (void)flight_recorder::global(); // construct before any signal handler can run
    g_old_terminate = std::set_terminate(on_terminate);
#ifdef SDL_PLATFORM_WINDOWS
    // The main thread keeps 64 KB of stack for the exception filter after a stack overflow, as
    // the alternate signal stack does elsewhere.
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
    g_old_filter = SetUnhandledExceptionFilter(on_exception);
    std::signal(SIGABRT, on_abort);
#else
    stack_t ss{};
    ss.ss_sp = g_alt_stack;
    ss.ss_size = sizeof(g_alt_stack);
    sigaltstack(&ss, nullptr); // this thread's (the main one); other threads use their own stacks
#ifdef GT3R_HAS_BACKTRACE
    void* warm[1];
    backtrace(warm, 1); // its first call loads the unwinder, which a signal handler must not
#endif
    for (size_t i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); ++i) {
        struct sigaction sa{};
        sa.sa_sigaction = on_signal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        sigaction(kSignals[i], &sa, &g_old[i]);
    }
#endif
}

void log_recent_events() {
    if (g_dumped_flight.exchange(true, std::memory_order_acq_rel)) return;
    flight_recorder::dump_crash([](const char* line) { LOG_ERROR("%s", line); });
}

void crash_test(const char* kind) {
    const std::string k = kind ? kind : "";
    if (k == "throw") {
        const char* home = SDL_GetUserFolder(SDL_FOLDER_HOME);
        throw std::runtime_error(std::string("GT3R_CRASH_TEST: could not read ") + (home ? home : "") + "test.bin");
    }
    if (k == "segv") {
        volatile int* p = nullptr;
        *p = 1;
    }
    if (k == "abort") std::abort();
}

} // namespace gt3r::platform
