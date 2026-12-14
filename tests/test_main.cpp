// Test runner. Tests live in test_*.cpp and register with TEST().
// Set GT3R_DISC=/path/to/gt3.iso to also run tests that need game data.
// Every run writes in its own folder (temp_root), so runs can go at once.
//
//   gt3r_tests [-j N|auto] [--shard K/N] [--list] [name...]
//
// A name is a substring of the tests' names: with several, a test runs when its name holds any of them; with none, every
// test runs. -j N runs them in N processes at a time (-j auto: one per processor), each on a batch of the tests, and
// prints each batch's lines as it ends, then the summary of them all. --shard K/N runs only the K-th of N shares of the
// tests (every N-th, from the K-th), to split a run between machines or jobs. --list prints the names that would run.

#include "test_framework.h"

#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

fs::path g_root;
char g_root_text[1024]; // for the crash message (no allocation in a signal handler)

// Into the C runtime's environment (std::getenv) and SDL's copy of it (SDL_getenv).
void put_env(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), name, value.c_str(), true);
}

// The run's folder in the system's temporary folder, a name no other run has; the variables that
// name temporary and user data folders point into it from here on (the code reads them when it
// needs a folder, so this holds for the whole run).
void make_temp_root() {
    if (!g_root.empty()) return;
    std::error_code ec;
    const fs::path base = fs::temp_directory_path(ec);
    if (ec) {
        std::fprintf(stderr, "no temporary folder: %s\n", ec.message().c_str());
        std::exit(2);
    }
#ifdef _WIN32
    const long pid = long(_getpid());
#else
    const long pid = long(getpid());
#endif
    std::random_device rd;
    std::mt19937 mix(rd() ^ unsigned(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (int attempt = 0; attempt < 100 && g_root.empty(); ++attempt) {
        char name[64];
        std::snprintf(name, sizeof name, "gt3r-tests-%ld-%08x", pid, unsigned(mix()));
        if (fs::create_directory(base / name, ec) && !ec) g_root = base / name;
    }
    if (g_root.empty()) {
        std::fprintf(stderr, "cannot make a test folder in %s\n", base.string().c_str());
        std::exit(2);
    }
    std::snprintf(g_root_text, sizeof g_root_text, "%s", g_root.string().c_str());
    const std::string root = g_root.string();
    for (const char* v : {"TMPDIR", "TMP", "TEMP"}) put_env(v, root);
    fs::create_directory(g_root / "user-data", ec);
    put_env("GT3R_DATA_DIR", (g_root / "user-data").string());
}

// Removes the run's folder unless GT3R_KEEP_TEST_TMP is set.
void remove_temp_root() {
    if (g_root.empty()) return;
    if (const char* keep = std::getenv("GT3R_KEEP_TEST_TMP"); keep && *keep && std::strcmp(keep, "0") != 0) {
        std::printf("test files kept in %s\n", g_root_text);
        return;
    }
    std::error_code ec;
    fs::remove_all(g_root, ec);
    if (ec) std::printf("  cannot remove %s: %s\n", g_root_text, ec.message().c_str());
}

} // namespace

namespace gt3r::test {

const fs::path& temp_root() {
    make_temp_root();
    return g_root;
}

fs::path temp_path(const std::string& name) {
    fs::path p = temp_root() / name;
    std::error_code ec;
    fs::remove_all(p, ec);
    return p;
}

fs::path temp_dir(const std::string& name) {
    fs::path p = temp_path(name);
    fs::create_directories(p);
    return p;
}

std::vector<TestCase>& registry() {
    static std::vector<TestCase> r;
    return r;
}

int& failures() {
    static int n = 0;
    return n;
}

Disc* test_disc() {
    Disc* d = any_region_disc();
    if (d && d->info().region != Region::America) {
        static bool told = false;
        if (!told) std::printf("  GT3R_DISC is a %s disc: the NTSC-U disc tests skip\n", region_name(d->info().region));
        told = true;
        return nullptr;
    }
    return d;
}

Disc* any_region_disc() {
    static std::unique_ptr<Disc> disc;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (const char* path = std::getenv("GT3R_DISC")) {
            try {
                disc = Disc::open(path);
            } catch (const std::exception& e) {
                std::printf("  cannot open GT3R_DISC: %s\n", e.what());
            }
        }
    }
    return disc.get();
}

std::string course_dir(Disc* disc) {
    return disc->volume().find("courses/US/trialmt") ? "courses/US/" : "courses/";
}

} // namespace gt3r::test

namespace {

// The test running now, so a crash names it (a crashed process loses its buffered output).
const char* volatile g_current = nullptr;

extern "C" void on_crash(int sig) {
    std::signal(sig, SIG_DFL);
    const char* name = g_current ? g_current : "(between tests)";
    std::fputs("\nCRASH (signal) in test ", stderr);
    std::fputs(name, stderr);
    std::fputs("\n", stderr);
    if (g_root_text[0]) {
        std::fputs("test files kept in ", stderr);
        std::fputs(g_root_text, stderr);
        std::fputs("\n", stderr);
    }
    std::fflush(stderr);
    std::raise(sig);
}

} // namespace

namespace {

struct Options {
    std::vector<std::string> names; // substrings; empty: every test
    std::vector<size_t> picked;     // --tests i,j,...: these tests of the registry (a -j run's worker processes)
    int shard = 1, shards = 1;      // --shard K/N
    int jobs = 1;                   // -j N
    bool list = false;
};

int usage(const char* why) {
    std::fprintf(stderr, "%s\nusage: gt3r_tests [-j N|auto] [--shard K/N] [--list] [name...]\n", why);
    return 2;
}

// The options, or a usage message and false.
bool parse(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "-j" || a == "--jobs") {
            if (++i >= argc) return usage("-j needs a number or auto"), false;
            const std::string v = argv[i];
            o.jobs = v == "auto" ? int(std::thread::hardware_concurrency()) : std::atoi(v.c_str());
            if (o.jobs < 1) {
                if (v != "auto") return usage("-j needs a number from 1 or auto"), false;
                o.jobs = 1;
            }
        } else if (a == "--shard") {
            if (++i >= argc || std::sscanf(argv[i], "%d/%d", &o.shard, &o.shards) != 2 || o.shards < 1 || o.shard < 1 ||
                o.shard > o.shards)
                return usage("--shard needs K/N, 1 <= K <= N"), false;
        } else if (a == "--tests") {
            if (++i >= argc) return usage("--tests needs registry indices"), false;
            for (const char* p = argv[i]; *p;) {
                char* end = nullptr;
                const unsigned long v = std::strtoul(p, &end, 10);
                if (end == p || v >= gt3r::test::registry().size()) return usage("--tests: bad index"), false;
                o.picked.push_back(size_t(v));
                p = *end == ',' ? end + 1 : end;
            }
        } else if (a == "--list") {
            o.list = true;
        } else if (a == "-h" || a == "--help") {
            return usage("Runs the unit tests (GT3R_DISC: also the disc tests)."), false;
        } else if (!a.empty() && a[0] == '-') {
            return usage(("unknown option " + a).c_str()), false;
        } else {
            o.names.push_back(a);
        }
    }
    return true;
}

// The registry indices of the tests these options run, in the registry's order: those whose names match, then this
// shard's share of them.
std::vector<size_t> chosen(const Options& o) {
    if (!o.picked.empty()) return o.picked;
    const std::vector<gt3r::test::TestCase>& reg = gt3r::test::registry();
    std::vector<size_t> all, mine;
    for (size_t i = 0; i < reg.size(); ++i) {
        bool match = o.names.empty();
        for (const std::string& n : o.names) match = match || std::strstr(reg[i].name, n.c_str());
        if (match) all.push_back(i);
    }
    for (size_t i = size_t(o.shard - 1); i < all.size(); i += size_t(o.shards)) mine.push_back(all[i]);
    return mine;
}

std::string in_quotes(const std::string& s) { return "\"" + s + "\""; }

// Runs `cmd` and returns its output (stdout and stderr) and exit status.
std::string run_command(std::string cmd, int& status) {
    cmd += " 2>&1";
#ifdef _WIN32
    cmd = in_quotes(cmd); // (cmd.exe /c takes away the first and last quote)
    FILE* pipe = _popen(cmd.c_str(), "rb");
#else
    FILE* pipe = popen(cmd.c_str(), "r"); // (not system(): macOS runs one system() at a time)
#endif
    std::string text;
    status = -1;
    if (!pipe) return text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, pipe)) > 0;) text.append(buf, n);
#ifdef _WIN32
    status = _pclose(pipe);
#else
    const int st = pclose(pipe);
    status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
#endif
    return text;
}

// -j: the tests run in `jobs` processes at a time, each a run of this program on a batch of them (--tests). Each worker
// takes the next batch as its process ends, the batches shrinking toward the end (a share of what is left), so a long test
// holds up only its own worker. The batches are of a shuffled order (always the same one), so the output is not in the
// registry's order. A batch's lines are printed as its process ends, then the summary of them all.
int run_parallel(const char* self, std::vector<size_t> tests, int jobs, bool& crashed) {
    // In a fixed shuffled order: a file's tests are neighbors in the registry, and its slow ones (the network's
    // real-time tests, the program comparisons) would share a batch.
    std::shuffle(tests.begin(), tests.end(), std::mt19937(12345));
    std::error_code ec;
    std::string program = self;
    if (program.find_first_of("/\\") != std::string::npos) program = fs::absolute(program, ec).string();
    std::mutex mu; // the queue, the totals and stdout
    size_t next = 0;
    int failed = 0, skipped = 0;
    std::vector<std::thread> workers;
    for (int w = 0; w < jobs; ++w) {
        workers.emplace_back([&] {
            for (;;) {
                std::string list;
                size_t first = 0, count = 0;
                {
                    std::lock_guard<std::mutex> lock(mu);
                    if (next >= tests.size()) return;
                    count = std::clamp<size_t>((tests.size() - next) / (size_t(jobs) * 4), 1, 16);
                    first = next;
                    next += count;
                }
                for (size_t i = first; i < first + count; ++i) list += (list.empty() ? "" : ",") + std::to_string(tests[i]);
                int status = 0;
                const std::string text = run_command(in_quotes(program) + " --tests " + list, status);
                // The batch's summary: its last summary line (lines printed as the process exits may follow it).
                int f = 0, s = 0;
                bool summary = false;
                size_t at = 0, len = 0;
                for (size_t end = text.size(); end > 0 && !summary;) {
                    const size_t nl = text.rfind('\n', end - 1);
                    const size_t start = nl == std::string::npos ? 0 : nl + 1;
                    const std::string line = text.substr(start, end - start);
                    summary = std::sscanf(line.c_str(), "%d failure(s), %d skipped", &f, &s) == 2;
                    if (summary) at = start, len = end - start;
                    end = nl == std::string::npos ? 0 : nl;
                }
                std::lock_guard<std::mutex> lock(mu);
                // (each batch's own summary line left out: the last line is the whole run's)
                const std::string shown = summary ? text.substr(0, at) + text.substr(std::min(text.size(), at + len + 1)) : text;
                std::fwrite(shown.data(), 1, shown.size(), stdout);
                if (!summary) {
                    std::printf("FAIL a batch of %zu tests (from %s) ended without its summary (exit status %d)\n", count,
                                gt3r::test::registry()[tests[first]].name, status);
                    f = 1;
                    crashed = true;
                } else if (status != 0 && f == 0) {
                    std::printf("FAIL a batch of %zu tests (from %s): exit status %d\n", count,
                                gt3r::test::registry()[tests[first]].name, status);
                    f = 1;
                }
                failed += f;
                skipped += s;
                std::fflush(stdout);
            }
        });
    }
    for (std::thread& t : workers) t.join();
    if (crashed) std::printf("test files kept in %s\n", g_root_text); // (the crashed batch's are in it)
    std::printf("%d failure(s), %d skipped\n", failed, skipped);
    return failed ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
    using namespace gt3r::test;
    Options opt;
    if (!parse(argc, argv, opt)) return 2;
    // A line per test even into a pipe (CI). MSVC has no line buffering (_IOLBF means full
    // buffering there, and a size of 0 aborts), so Windows writes unbuffered.
#ifdef _WIN32
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);
#endif
    const std::vector<size_t> tests = chosen(opt);
    if (opt.list) {
        for (size_t i : tests) std::printf("%s\n", registry()[i].name);
        return 0;
    }
    for (int sig : {SIGSEGV, SIGABRT, SIGFPE, SIGILL}) std::signal(sig, on_crash);
    make_temp_root();
    if (const int jobs = std::min(opt.jobs, int(tests.size())); jobs > 1) {
        bool crashed = false;
        const int rc = run_parallel(argv[0], tests, jobs, crashed);
        if (!crashed) remove_temp_root();
        return rc;
    }
    int skipped = 0;
    for (size_t i : tests) {
        const TestCase& t = registry()[i];
        g_current = t.name;
        int before = failures();
        try {
            t.fn();
        } catch (const Skip& s) {
            std::printf("skip %s (%s)\n", t.name, s.reason);
            ++skipped;
            continue;
        } catch (const std::exception& e) {
            std::printf("  FAIL %s: exception: %s\n", t.name, e.what());
            ++failures();
        }
        std::printf("%s %s\n", failures() == before ? "ok  " : "FAIL", t.name);
    }
    std::printf("%d failure(s), %d skipped\n", failures(), skipped);
    remove_temp_root();
    return failures() ? 1 : 0;
}
