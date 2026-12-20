#include "render/screen_watch.h"
#include "test_framework.h"

using gt3r::LogLevel;
using gt3r::s64;
using gt3r::u64;
using gt3r::render::ScreenFrames;
using gt3r::render::ScreenWatch;

namespace {
constexpr u64 kFrame = 16'666'667;
bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

// `n` frames of the game, each counted by `count`; the lines they gave.
template <class F> std::vector<ScreenWatch::Line> run(ScreenWatch& w, u64& now, ScreenFrames& f, int n, F count) {
    std::vector<ScreenWatch::Line> all;
    for (int i = 0; i < n; ++i) {
        now += kFrame;
        count(f, i);
        for (auto& l : w.frame(now, f)) all.push_back(l);
    }
    return all;
}
void shown(ScreenFrames& f, int) { ++f.presented, ++f.displayed; }
void taken(ScreenFrames& f, int) { ++f.presented; }
void skipped(ScreenFrames& f, int) { ++f.skipped, f.fault = -1000000000; }
} // namespace

TEST(screen_watch_quiet_while_pictures_arrive) {
    ScreenWatch w;
    ScreenFrames f{.displayed = 0};
    u64 now = 1;
    const auto lines = run(w, now, f, 4000, shown);
    CHECK(lines.size() == 1); // (the first span's counts)
    if (!lines.empty()) CHECK(lines[0].level == LogLevel::Info && has(lines[0].text, "the first 10.0 s 600 frames"));
}

TEST(screen_watch_frames_taken_but_not_displayed) {
    ScreenWatch w;
    ScreenFrames f{.displayed = 0};
    u64 now = 1;
    run(w, now, f, 100, shown);
    auto lines = run(w, now, f, 300, taken);
    CHECK(lines.size() == 1); // (told once)
    if (lines.size() == 1) CHECK(lines[0].level == LogLevel::Warn && has(lines[0].text, ", 0 displayed, 0 with no image"));
    lines = run(w, now, f, 1, shown);
    CHECK(lines.size() == 1);
    if (lines.size() == 1) CHECK(has(lines[0].text, "again after 5.0 s: 301 frames"));
}

TEST(screen_watch_frames_skipped_with_no_display_times) {
    ScreenWatch w;
    ScreenFrames f;
    u64 now = 1;
    CHECK(run(w, now, f, 100, taken).empty());
    const auto lines = run(w, now, f, 70, skipped);
    CHECK(lines.size() == 1);
    if (lines.size() == 1) CHECK(has(lines[0].text, "does not tell") && has(lines[0].text, "VK_ERROR_SURFACE_LOST_KHR"));
}

// A system that has the display times but has never given one is not taken for a stopped picture.
TEST(screen_watch_display_times_never_given) {
    ScreenWatch w;
    ScreenFrames f{.displayed = 0};
    u64 now = 1;
    const auto lines = run(w, now, f, 700, taken);
    CHECK(lines.size() == 1);
    if (!lines.empty()) CHECK(lines[0].level == LogLevel::Info && has(lines[0].text, "told of none displayed"));
}

TEST(screen_watch_away_is_not_stopped) {
    ScreenWatch w;
    ScreenFrames f{.displayed = 0};
    u64 now = 1;
    run(w, now, f, 100, shown);
    now += 20'000'000'000;
    CHECK(run(w, now, f, 30, taken).empty());
    run(w, now, f, 100, shown);
    CHECK(run(w, now, f, 120, taken).size() == 1);
    now += 5'000'000'000; // (left while stopped, as a player does to get the picture back)
    const auto lines = run(w, now, f, 1, shown);
    CHECK(lines.size() == 1);
    if (lines.size() == 1) CHECK(has(lines[0].text, "until the game was left"));
}

TEST(screen_watch_some_frames_missing) {
    ScreenWatch w;
    ScreenFrames f{.displayed = 0};
    u64 now = 1;
    const auto lines = run(w, now, f, 1900, [](ScreenFrames& c, int i) { ++c.presented, c.displayed += i & 1; });
    CHECK(lines.size() == 2); // (31 s: the first span's, then once a minute at most)
    if (lines.size() == 2) CHECK(lines[1].level == LogLevel::Info && has(lines[1].text, "not every frame arrives"));
}
