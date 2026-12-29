#pragma once

// The video export's frames (ours, app/screen_race_export.cpp): PNG pictures written one after
// another, with nothing between them, into segment files of `frames_per_file` each
// (<dir>/frames-000.pngs, frames-001.pngs, ...). ffmpeg reads such a file as it is (its image2pipe
// demuxer with the png codec), and the segments one after another with its concat protocol, so
// a whole export is a handful of files rather than one per frame.
//
// Encoder threads take the frames in order while the caller renders the next ones: each encodes its
// own (as encode_png_rgb), waits until the frame before it is in the file and appends it. There are
// as many as the device allows (encoders_for) and as fit in `max_bytes` with a frame waiting; push()
// waits while the frames waiting leave no room, so memory stays bounded. The threads start with the
// first frame and end with finish(). They run at the usual priority: the file takes the frames in
// turn, so on a busy computer one starved at a low priority would hold up the whole export; half the
// cores are left to the game. A frame that cannot be encoded or written stops the writer (error());
// the frames before it stay.

#include "base/bytes.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct SDL_IOStream;

namespace gt3r {

class PngStreamWriter {
public:
    static constexpr size_t kQueue = 3;      // frames waiting at most
    static constexpr unsigned kEncoders = 4; // encoders at most: 3840 x 2160 with two frames waiting takes kMaxBytes
    static constexpr size_t kMaxBytes = size_t(256) << 20;

    // The encoders for a device: half its cores, kEncoders at most. One with four cores or fewer, or under 6 GiB of
    // memory (`system_mib`: SDL_GetSystemRAM; 0 or less: not known).
    static unsigned encoders_for(unsigned cores, int system_mib);

    // Starts writing into `dir` (created if missing). False (and nothing started) when it cannot.
    // `encoders` 0: this device's.
    bool start(const std::string& dir, u32 frames_per_file = 600, int level = 1, unsigned encoders = 0,
               size_t max_bytes = kMaxBytes);
    // A frame's memory to fill for push(): one already encoded, or empty when there is none.
    std::vector<u32> frame_buffer();
    // Queues one frame (RGBA8, alpha ignored; all of one size); waits while there is no room. False once stopped.
    bool push(u32 width, u32 height, std::vector<u32> rgba);
    // Writes what is queued and stops (also on destruction).
    void finish();
    ~PngStreamWriter() { finish(); }

    u32 frames_written() const;
    u32 files() const; // segment files begun
    bool error() const;
    unsigned encoders() const; // running
    size_t bytes() const;      // memory held: the frames' and, at most, the encoders'
    const std::string& dir() const { return dir_; }
    // The name in dir() of segment file number `index` (from 0).
    static std::string segment_name(u32 index);

private:
    struct Frame {
        u32 w = 0, h = 0;
        std::vector<u32> rgba;
    };
    void start_encoders(u32 width, u32 height);
    void run();
    bool append(ByteSpan png);

    std::string dir_;
    u32 per_file_ = 600;
    int level_ = 1;
    unsigned encoders_wanted_ = 1;
    size_t max_bytes_ = kMaxBytes;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<Frame> queue_;
    std::vector<std::vector<u32>> spare_; // encoded frames' memory, for frame_buffer()
    size_t taking_ = 0;                   // frames out of the queue whose pixels an encoder still reads
    size_t room_ = kQueue;                // frames at most in queue_, taking_ and spare_
    size_t frame_bytes_ = 0, encoder_bytes_ = 0;
    bool stop_ = true, failed_ = false;
    u32 taken_ = 0, written_ = 0, files_ = 0; // (the frame to append next is number written_)
    std::vector<std::thread> threads_;
    // The file: used by the encoder whose turn it is, and by finish() once they have ended.
    SDL_IOStream* file_ = nullptr;
    u32 in_file_ = 0;
};

} // namespace gt3r
