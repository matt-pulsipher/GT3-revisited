#include "formats/png_stream.h"

#include "base/file.h"
#include "base/log.h"
#include "formats/png_writer.h"

#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_iostream.h>

#include <algorithm>
#include <cstdio>
#include <exception>

namespace gt3r {

std::string PngStreamWriter::segment_name(u32 index) {
    char b[32];
    std::snprintf(b, sizeof b, "frames-%03u.pngs", index);
    return b;
}

unsigned PngStreamWriter::encoders_for(unsigned cores, int system_mib) {
    if (cores <= 4 || system_mib < 6 * 1024) return 1;
    return std::min(cores / 2, kEncoders);
}

bool PngStreamWriter::start(const std::string& dir, u32 frames_per_file, int level, unsigned encoders, size_t max_bytes) {
    finish();
    if (!host_make_dir(dir)) return false;
    dir_ = dir, per_file_ = frames_per_file ? frames_per_file : 1, level_ = level;
    encoders_wanted_ = encoders ? encoders : encoders_for(std::thread::hardware_concurrency(), SDL_GetSystemRAM());
    max_bytes_ = max_bytes;
    stop_ = failed_ = false;
    taken_ = written_ = files_ = in_file_ = 0;
    return true;
}

// As many as are wanted and fit beside one frame waiting; then the frames that fit beside them. (One alone keeps kQueue.)
void PngStreamWriter::start_encoders(u32 width, u32 height) {
    frame_bytes_ = size_t(width) * height * sizeof(u32);
    encoder_bytes_ = RgbPngEncoder::bytes(width, height);
    const size_t fit = (max_bytes_ - std::min(max_bytes_, frame_bytes_)) / encoder_bytes_;
    const size_t n = std::clamp<size_t>(fit, 1, encoders_wanted_);
    try {
        while (threads_.size() < n) threads_.emplace_back([this] { run(); });
    } catch (const std::exception& e) { // (no more threads: those there do)
        LOG_WARN("PNG frames: %zu of %zu encoders: %s", threads_.size(), n, e.what());
    }
    room_ = kQueue;
    if (threads_.size() > 1)
        room_ = std::clamp<size_t>((max_bytes_ - threads_.size() * encoder_bytes_) / std::max<size_t>(frame_bytes_, 1), 1, kQueue);
}

std::vector<u32> PngStreamWriter::frame_buffer() {
    std::lock_guard lock(m_);
    if (spare_.empty()) return {};
    std::vector<u32> b = std::move(spare_.back());
    spare_.pop_back();
    return b;
}

bool PngStreamWriter::push(u32 width, u32 height, std::vector<u32> rgba) {
    std::unique_lock lock(m_);
    if (failed_ || stop_) return false;
    if (threads_.empty()) {
        start_encoders(width, height);
        failed_ = threads_.empty();
    }
    cv_.wait(lock, [&] { return queue_.size() + taking_ < room_ || failed_; });
    if (failed_) return false;
    queue_.push_back({width, height, std::move(rgba)});
    if (queue_.size() + taking_ + spare_.size() > room_) spare_.pop_back(); // (the caller brought its own)
    cv_.notify_all();
    return true;
}

void PngStreamWriter::finish() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    for (std::thread& t : threads_) t.join();
    std::lock_guard lock(m_);
    threads_.clear();
    spare_.clear();
    if (file_) SDL_CloseIO(file_);
    file_ = nullptr;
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

unsigned PngStreamWriter::encoders() const {
    std::lock_guard lock(m_);
    return unsigned(threads_.size());
}

size_t PngStreamWriter::bytes() const {
    std::lock_guard lock(m_);
    return (queue_.size() + taking_ + spare_.size()) * frame_bytes_ + threads_.size() * encoder_bytes_;
}

// The frame whose turn it is, at the end of its segment file.
bool PngStreamWriter::append(ByteSpan png) {
    if (!file_ || in_file_ >= per_file_) {
        if (file_) SDL_CloseIO(file_);
        file_ = host_open_write(dir_ + "/" + segment_name(files_));
        in_file_ = 0;
        std::lock_guard lock(m_);
        if (file_) ++files_;
    }
    ++in_file_;
    return file_ && SDL_WriteIO(file_, png.data(), png.size()) == png.size();
}

void PngStreamWriter::run() {
    RgbPngEncoder encoder;
    std::unique_lock lock(m_);
    for (;;) {
        cv_.wait(lock, [&] { return stop_ || failed_ || !queue_.empty(); });
        if (queue_.empty()) return; // (stopping or failed, and nothing left)
        Frame fr = std::move(queue_.front());
        queue_.pop_front();
        const u32 number = taken_++;
        ++taking_;
        lock.unlock();
        bool ok = false; // (a frame that fails is told at its turn: those before it are written)
        try {
            encoder.take(fr.w, fr.h, fr.rgba);
            ok = true;
        } catch (const std::exception& e) {
            LOG_WARN("PNG frames: frame %u: %s", number, e.what());
        }
        lock.lock();
        --taking_;
        spare_.push_back(std::move(fr.rgba));
        cv_.notify_all(); // (room for a frame)
        lock.unlock();
        ByteSpan png;
        try {
            if (ok) png = encoder.encode(level_);
        } catch (const std::exception& e) {
            LOG_WARN("PNG frames: frame %u: %s", number, e.what());
        }
        lock.lock();
        cv_.wait(lock, [&] { return failed_ || written_ == number; });
        if (failed_) return;
        lock.unlock();
        ok = !png.empty() && append(png);
        lock.lock();
        if (ok) ++written_;
        else failed_ = true, queue_.clear();
        cv_.notify_all();
    }
}

} // namespace gt3r
