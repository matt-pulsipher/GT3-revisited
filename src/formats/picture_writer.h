#pragma once

// Screenshots and photos written as PNG files (formats/png_writer.h) by a thread of their own, so
// the game keeps drawing while a picture is compressed (a tenth of a second and more).
//
// Pictures are written one at a time in the order they came. Each goes to "<path>.tmp" and takes
// its name when it is whole. The pictures in memory (waiting, and the one being written) are kept
// to `max_bytes` of pixels: push() waits for room, so many at once slow the game down but none is
// lost. finish() writes what is left.

#include "base/bytes.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gt3r {

class PictureWriter {
public:
    static constexpr size_t kMaxBytes = size_t(128) << 20; // 4 pictures at 3840 x 2160, 16 at 1920 x 1080

    enum class State { Writing, Saved, Failed };
    using Ticket = std::shared_ptr<const std::atomic<State>>; // one picture's state; Saved: the file is there

    explicit PictureWriter(size_t max_bytes = kMaxBytes) : max_bytes_(max_bytes) {}
    ~PictureWriter() { finish(); }

    // Queues a picture (RGBA8) for `path`; its folder must be there. `what` names it in the log
    // ("Screenshot"). Waits while there is no room (one picture larger than the limit goes alone).
    Ticket push(std::string what, std::string path, u32 width, u32 height, std::vector<u32> rgba);
    // "<stem>.png", or "<stem> (2).png" and so on when a file or a picture on its way there has that name.
    std::string free_path(const std::string& stem) const;
    // Waits until every picture is written, at most `limit`; false when some still are not.
    bool wait(std::chrono::milliseconds limit);
    // Writes every picture queued and ends the thread (the next push starts it again).
    void finish();

    size_t bytes() const; // pixels in memory

private:
    struct Picture {
        std::string what, path;
        u32 w = 0, h = 0;
        std::vector<u32> rgba;
        std::shared_ptr<std::atomic<State>> state;
        size_t bytes() const { return rgba.size() * sizeof(u32); }
    };
    void run();
    bool taken(const std::string& path) const;

    const size_t max_bytes_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<Picture> queue_; // the front one is being written
    size_t bytes_ = 0;
    bool stop_ = false;
    std::thread thread_;
};

} // namespace gt3r
