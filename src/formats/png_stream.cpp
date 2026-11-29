#include "formats/png_stream.h"

#include "base/file.h"
#include "formats/png_writer.h"

#include <SDL3/SDL_iostream.h>

#include <cstdio>

namespace gt3r {

std::string PngStreamWriter::segment_name(u32 index) {
    char b[32];
    std::snprintf(b, sizeof b, "frames-%03u.pngs", index);
    return b;
}

bool PngStreamWriter::start(const std::string& dir, u32 frames_per_file, int level) {
    finish();
    if (!host_make_dir(dir)) return false;
    dir_ = dir, per_file_ = frames_per_file ? frames_per_file : 1, level_ = level;
    queue_.clear();
    stop_ = failed_ = false;
    written_ = files_ = 0;
    thread_ = std::thread([this] { run(); });
    return true;
}

bool PngStreamWriter::push(u32 width, u32 height, std::vector<u32> rgba) {
    std::unique_lock lock(m_);
    if (!thread_.joinable() || failed_ || stop_) return false;
    cv_.wait(lock, [&] { return queue_.size() < kQueue || failed_; });
    if (failed_) return false;
    queue_.push_back({width, height, std::move(rgba)});
    cv_.notify_all();
    return true;
}

void PngStreamWriter::finish() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

u32 PngStreamWriter::frames_written() const {
    std::lock_guard lock(m_);
    return written_;
}

u32 PngStreamWriter::files() const {
    std::lock_guard lock(m_);
    return files_;
}

bool PngStreamWriter::error() const {
    std::lock_guard lock(m_);
    return failed_;
}

void PngStreamWriter::run() {
    SDL_IOStream* f = nullptr;
    u32 in_file = 0, index = 0;
    for (;;) {
        Frame fr;
        {
            std::unique_lock lock(m_);
            cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (queue_.empty()) break; // (stopping, and nothing left)
            fr = std::move(queue_.front());
            queue_.pop_front();
        }
        cv_.notify_all(); // (room in the queue)
        const Bytes png = encode_png_rgb(fr.w, fr.h, fr.rgba, level_);
        if (!f || in_file >= per_file_) {
            if (f) SDL_CloseIO(f);
            f = host_open_write(dir_ + "/" + segment_name(index));
            in_file = 0;
            std::lock_guard lock(m_);
            if (f) ++index, files_ = index;
        }
        const bool ok = f && SDL_WriteIO(f, png.data(), png.size()) == png.size();
        std::lock_guard lock(m_);
        if (!ok) {
            failed_ = true;
            queue_.clear();
            cv_.notify_all();
            break;
        }
        ++in_file, ++written_;
    }
    if (f) SDL_CloseIO(f);
}

} // namespace gt3r
