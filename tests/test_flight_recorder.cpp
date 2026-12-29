// Crash flight recorder (base/flight_recorder.h): ring-buffer ordering, wrap-around,
// sanitization/truncation, clear, and lock-free concurrent reader safety. No game data.

#include "test_framework.h"

#include "base/flight_recorder.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

using namespace gt3r;

TEST(flight_recorder_empty_and_ordering) {
    u64 now_ms = 10'000;
    FlightRecorder fr([&] { return now_ms; });

    CHECK(fr.format_all().empty());
    std::vector<std::string> lines;
    auto collect = [](const char* line, void* ctx) { static_cast<std::vector<std::string>*>(ctx)->emplace_back(line); };
    CHECK(fr.dump_crash(collect, &lines) == 0);
    CHECK(lines.empty());

    now_ms += 42;
    fr.record("app", "init %s", "0.9.6");
    now_ms += 1'208;
    fr.record("disc", "open %s (%s)", "SCUS_971.02", "US");
    now_ms += 11'150;
    fr.record("gpu", "scale %d%%", 85);

    const size_t n = fr.dump_crash(collect, &lines);
    CHECK(n == 3);
    CHECK(lines.size() == 4); // header + 3 entries
    CHECK(lines[0] == "Recent events:");
    CHECK(lines[1] == "       0.042 [app   ] init 0.9.6");
    CHECK(lines[2] == "       1.250 [disc  ] open SCUS_971.02 (US)");
    CHECK(lines[3] == "      12.400 [gpu   ] scale 85%");
}

TEST(flight_recorder_ring_wrap) {
    u64 now_ms = 0;
    FlightRecorder fr([&] { return now_ms; });

    for (int i = 1; i <= 100; ++i) {
        now_ms = u64(i) * 100;
        fr.record("race", "event %d", i);
    }

    std::vector<std::string> lines;
    auto collect = [](const char* line, void* ctx) { static_cast<std::vector<std::string>*>(ctx)->emplace_back(line); };
    const size_t n = fr.dump_crash(collect, &lines);
    CHECK(n == FlightRecorder::kCapacity);
    CHECK(lines.size() == FlightRecorder::kCapacity + 1);
    CHECK(lines[1].find("event 69") != std::string::npos);
    CHECK(lines.back().find("event 100") != std::string::npos);
}

TEST(flight_recorder_truncation_and_sanitize) {
    u64 now_ms = 0;
    FlightRecorder fr([&] { return now_ms; });

    const std::string long_msg(200, 'x');
    fr.record("very_long_category_tag", "line1\nline2\r\t%s", long_msg.c_str());
    fr.record(nullptr, "fallback tag");

    const std::string dump = fr.format_all();
    CHECK(dump.find("line1 line2  xxx") != std::string::npos);
    CHECK(dump.find("[app   ] fallback tag") != std::string::npos);
    // Exactly 3 lines: header + 2 entries (embedded newlines were sanitized).
    size_t newlines = 0;
    for (char c : dump)
        if (c == '\n') ++newlines;
    CHECK(newlines == 3);
}

TEST(flight_recorder_clear_and_reuse) {
    u64 now_ms = 0;
    FlightRecorder fr([&] { return now_ms; });
    fr.record("app", "before");
    fr.clear();
    CHECK(fr.format_all().empty());
    now_ms = 500;
    fr.record("app", "after");
    const std::string out = fr.format_all();
    CHECK(out.find("before") == std::string::npos);
    CHECK(out.find("0.500 [app   ] after") != std::string::npos);
}

TEST(flight_recorder_concurrent_writers_and_lockfree_reader) {
    FlightRecorder fr;
    std::atomic<bool> stop{false}, written{false}, dumped{false};

    // Writer 0 holds after its first entry until the reader has dumped once: at least one dump runs beside the writers
    // with an entry to read.
    std::vector<std::thread> writers;
    for (int w = 0; w < 4; ++w) {
        writers.emplace_back([&, w] {
            for (int i = 0; i < 400; ++i) {
                fr.record("thr", "w%d #%d", w, i);
                if (w == 0 && i == 0) {
                    written.store(true);
                    while (!dumped.load()) std::this_thread::yield();
                }
            }
        });
    }

    size_t read = 0;
    std::thread reader([&] {
        while (!written.load()) std::this_thread::yield();
        do {
            read += fr.dump_crash([](const char* line, void*) { CHECK(line != nullptr && line[0] != '\0'); });
            dumped.store(true);
        } while (!stop.load(std::memory_order_relaxed));
    });

    for (std::thread& t : writers) t.join();
    stop.store(true, std::memory_order_relaxed);
    reader.join();

    CHECK(read > 0);
    std::vector<std::string> final_lines;
    const size_t n = fr.dump_crash(
        [](const char* line, void* ctx) { static_cast<std::vector<std::string>*>(ctx)->emplace_back(line); },
        &final_lines);
    CHECK(n == FlightRecorder::kCapacity);
}

TEST(flight_recorder_dump_while_dumping_emits_nothing) {
    // The crash dump's working memory is shared: a dump that starts while another is running (a
    // second thread's crash) emits nothing. format_all has its own and still works.
    struct Ctx {
        FlightRecorder* fr;
        size_t lines = 0;
        size_t nested = 99;
        std::string formatted;
    };
    FlightRecorder fr;
    fr.record("app", "one");
    fr.record("app", "two");
    Ctx ctx{&fr};
    const size_t n = fr.dump_crash(
        [](const char*, void* p) {
            auto* c = static_cast<Ctx*>(p);
            if (c->lines++ == 0) {
                c->nested = c->fr->dump_crash([](const char*, void*) {});
                c->formatted = c->fr->format_all();
            }
        },
        &ctx);
    CHECK(n == 2);
    CHECK(ctx.lines == 3);
    CHECK(ctx.nested == 0);
    CHECK(ctx.formatted.find("] two") != std::string::npos);
    CHECK(fr.dump_crash([](const char*, void*) {}) == 2); // free again afterwards
}

TEST(flight_recorder_render_scale_line) {
    char line[64];
    flight_recorder::set_render_scale(85);
    flight_recorder::set_render_ceiling(100);
    CHECK(flight_recorder::render_scale_line(line, sizeof(line)));
    CHECK(std::string(line) == "Render scale: 85% (dynamic, up to 100%)");
    flight_recorder::set_render_scale(100);
    flight_recorder::set_render_ceiling(0);
    CHECK(flight_recorder::render_scale_line(line, sizeof(line)));
    CHECK(std::string(line) == "Render scale: 100%");
    char small[16];
    CHECK(flight_recorder::render_scale_line(small, sizeof(small)));
    CHECK(std::string(small) == "Render scale: 1"); // cut to the buffer, still ended
}
