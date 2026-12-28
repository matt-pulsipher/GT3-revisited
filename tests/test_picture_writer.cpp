// The thread that writes screenshots and photos (formats/picture_writer.h): the files are
// encode_png's, whole or not there; none is lost, whatever waits; a failure is told.

#include "test_framework.h"

#include "base/file.h"
#include "formats/picture_writer.h"
#include "formats/png_writer.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <thread>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

using namespace gt3r;
using namespace std::chrono_literals;
using State = PictureWriter::State;

namespace {

constexpr u32 kW = 64, kH = 48;
constexpr size_t kPicture = size_t(kW) * kH * 4;

std::vector<u32> picture(u32 seed) {
    std::vector<u32> px(size_t(kW) * kH);
    for (size_t i = 0; i < px.size(); ++i) px[i] = u32(i * 2654435761u) ^ seed;
    return px;
}

// An empty folder for one test.
std::string folder(const char* name) {
    const std::filesystem::path d = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(d);
    std::filesystem::create_directories(d);
    return d.generic_string();
}

} // namespace

TEST(picture_writer_writes_every_picture_before_finish_returns) {
    const std::string dir = folder("gt3r_picture_writer");
    PictureWriter w(3 * kPicture);
    std::vector<std::string> paths;
    std::vector<PictureWriter::Ticket> tickets;
    for (u32 i = 0; i < 20; ++i) { // one name for all: each gets its own
        paths.push_back(w.free_path(dir + "/shot"));
        tickets.push_back(w.push("Screenshot", paths.back(), kW, kH, picture(i)));
        CHECK(w.bytes() <= 3 * kPicture);
    }
    w.finish();
    CHECK(w.bytes() == 0);
    CHECK(paths[0] == dir + "/shot.png");
    CHECK(paths[19] == dir + "/shot (20).png");
    for (u32 i = 0; i < 20; ++i) {
        CHECK(*tickets[i] == State::Saved);
        const std::optional<Bytes> b = read_host_file(paths[i]);
        CHECK(b && *b == encode_png(kW, kH, picture(i)));
    }
    CHECK(host_dir_entries(dir).size() == 20); // (no ".tmp" left)
    // It starts again, and takes a picture larger than its limit.
    PictureWriter small(1);
    const PictureWriter::Ticket t = small.push("Photo", dir + "/large.png", kW, kH, picture(1));
    CHECK(small.wait(60s));
    CHECK(*t == State::Saved);
    small.finish();
    const PictureWriter::Ticket again = small.push("Photo", dir + "/again.png", kW, kH, picture(2));
    small.finish();
    CHECK(*again == State::Saved);
    std::filesystem::remove_all(dir);
}

TEST(picture_writer_tells_a_failure_and_goes_on) {
    const std::string dir = folder("gt3r_picture_writer_fail");
    PictureWriter w;
    const PictureWriter::Ticket gone = w.push("Photo", dir + "/missing/a.png", kW, kH, picture(1));
    std::filesystem::create_directories(dir + "/b.png/in the way"); // (a folder has the name: the last step fails)
    const PictureWriter::Ticket blocked = w.push("Photo", dir + "/b.png", kW, kH, picture(2));
    const PictureWriter::Ticket fine = w.push("Photo", dir + "/c.png", kW, kH, picture(3));
    w.finish();
    CHECK(*gone == State::Failed);
    CHECK(*blocked == State::Failed);
    CHECK(*fine == State::Saved);
    CHECK(!host_path_exists(dir + "/b.png.tmp"));
    std::filesystem::remove_all(dir);
}

#if !defined(_WIN32)
// The first file is a pipe nobody reads yet, so the writer stands still: a push returns all the same,
// names on their way are taken, and only a push with no room waits.
TEST(picture_writer_leaves_the_caller_free) {
    const std::string dir = folder("gt3r_picture_writer_slow");
    const std::string pipe = dir + "/a.png.tmp";
    CHECK(mkfifo(pipe.c_str(), 0600) == 0);
    PictureWriter w(2 * kPicture);
    const PictureWriter::Ticket a = w.push("Photo", dir + "/a.png", kW, kH, picture(1));
    const PictureWriter::Ticket b = w.push("Photo", dir + "/b.png", kW, kH, picture(2));
    CHECK(*a == State::Writing && *b == State::Writing);
    CHECK(w.free_path(dir + "/b") == dir + "/b (2).png");
    CHECK(!w.wait(1ms));
    std::future<PictureWriter::Ticket> c =
        std::async(std::launch::async, [&] { return w.push("Photo", dir + "/c.png", kW, kH, picture(3)); });
    CHECK(c.wait_for(50ms) == std::future_status::timeout);
    CHECK(w.bytes() == 2 * kPicture);
    const std::optional<Bytes> got = read_host_file(pipe); // (the writer goes on)
    CHECK(got && *got == encode_png(kW, kH, picture(1)));
    const PictureWriter::Ticket last = c.get();
    w.finish();
    CHECK(*a == State::Saved && *b == State::Saved && *last == State::Saved);
    std::filesystem::remove_all(dir);
}
#endif
