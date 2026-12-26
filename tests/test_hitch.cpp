#include "test_framework.h"

#include "base/hitch.h"
#include "disc/timed_disc.h"

#include <thread>

using namespace gt3r;

TEST(slow_frame_warning) {
    constexpr u64 ms = 1'000'000;
    hitch::Phases p{10 * ms, 11 * ms, 13 * ms, 16 * ms, 20 * ms, 260 * ms};
    CHECK(p.warning(1, {}).empty());
    p.present += ms;
    hitch::Work work;
    work.steps_ms = 2;
    work.sound_ms = 1;
    work.disc_reads = 3;
    work.disc_ns = 101 * ms;
    const std::string line = p.warning(42, work);
    CHECK(line.find("Frame 42: its work took 251 ms") != std::string::npos);
    CHECK(line.find("before input 1.0, input 2.0, update 3.0, screen changes and layout 4.0, render 241.0") != std::string::npos);
    CHECK(line.find("race steps 2.0, feedback 0.0, sound 1.0") != std::string::npos);
    CHECK(line.find("main-thread disc reads 3 in 101.0 ms") != std::string::npos);
    CHECK(p.warning(43, {}).find("race steps") == std::string::npos);
}

TEST(slow_frame_disc_reads_stay_on_their_thread) {
    struct Source : Reader {
        u64 size() const override { return 1; }
        const std::string& path() const override { return name; }
        void read_at(u64, void* out, size_t) override { *static_cast<u8*>(out) = 42; }
        std::string name = "test";
    };
    TimedDisc disc(std::make_unique<Source>());
    CHECK(disc.path() == "test" && disc.size() == 1);
    hitch::work = {};
    CHECK(disc.read_at(0, 1) == Bytes{42});
    const auto main = hitch::work;
    CHECK(main.disc_reads == 1);
    u64 worker_reads = 0;
    std::thread stream([&] {
        disc.read_at(0, 1);
        disc.read_at(0, 1);
        worker_reads = hitch::work.disc_reads;
    });
    stream.join();
    CHECK(worker_reads == 2);
    CHECK(hitch::work.disc_reads == 1 && hitch::work.disc_ns == main.disc_ns);
    hitch::work = {};
}
