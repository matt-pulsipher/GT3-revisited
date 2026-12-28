#pragma once

// The video export's frames (ours, app/screen_race_export.cpp): PNG pictures written one after
// another, with nothing between them, into segment files of `frames_per_file` each
// (<dir>/frames-000.pngs, frames-001.pngs, ...). ffmpeg reads such a file as it is (its image2pipe
// demuxer with the png codec), and the segments one after another with its concat protocol, so
// a whole export is a handful of files rather than one per frame.
//
// A writer thread encodes (encode_png_rgb) and appends while the caller renders the next frame;
// push() waits only when kQueue frames are already waiting, so memory stays bounded. A write
// that fails stops the writer (error()); the frames before it stay.

#include "base/bytes.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gt3r {

class PngStreamWriter {
public:
    static constexpr size_t kQueue = 3; // frames waiting at most

    // Starts writing into `dir` (created if missing). False (and nothing started) when it cannot.
    bool start(const std::string& dir, u32 frames_per_file = 600, int level = 1);
    // Queues one frame (RGBA8, alpha ignored); waits while the queue is full. False once stopped.
    bool push(u32 width, u32 height, std::vector<u32> rgba);
    // Writes what is queued and stops (also on destruction).
    void finish();
    ~PngStreamWriter() { finish(); }

    u32 frames_written() const;
    u32 files() const; // segment files begun
    bool error() const;
    const std::string& dir() const { return dir_; }
    // The name in dir() of segment file number `index` (from 0).
    static std::string segment_name(u32 index);

private:
    struct Frame {
        u32 w = 0, h = 0;
        std::vector<u32> rgba;
    };
    void run();

    std::string dir_;
    u32 per_file_ = 600;
    int level_ = 1;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<Frame> queue_;
    bool stop_ = false, failed_ = false;
    u32 written_ = 0, files_ = 0;
    std::thread thread_;
};

} // namespace gt3r
