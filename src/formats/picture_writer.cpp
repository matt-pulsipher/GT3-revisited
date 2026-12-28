#include "formats/picture_writer.h"

#include "base/file.h"
#include "base/log.h"
#include "formats/png_writer.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_iostream.h>

#include <algorithm>
#include <exception>

namespace gt3r {

namespace {

// The whole file or none: a full disk may show only as the file is closed.
bool write_whole(const std::string& path, const Bytes& data) {
    const std::string tmp = path + ".tmp";
    SDL_IOStream* f = host_open_write(tmp);
    if (!f) return false;
    const bool written = SDL_WriteIO(f, data.data(), data.size()) == data.size();
    const bool closed = SDL_CloseIO(f);
    if (written && closed && host_rename(tmp, path)) return true;
    const std::string why = SDL_GetError();
    host_remove(tmp);
    SDL_SetError("%s", why.c_str());
    return false;
}

} // namespace

PictureWriter::Ticket PictureWriter::push(std::string what, std::string path, u32 width, u32 height, std::vector<u32> rgba) {
    Picture p{std::move(what), std::move(path), width, height, std::move(rgba), std::make_shared<std::atomic<State>>(State::Writing)};
    Ticket ticket = p.state;
    std::unique_lock lock(m_);
    cv_.wait(lock, [&] { return queue_.empty() || bytes_ + p.bytes() <= max_bytes_; });
    bytes_ += p.bytes();
    queue_.push_back(std::move(p));
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    cv_.notify_all();
    return ticket;
}

bool PictureWriter::taken(const std::string& path) const {
    {
        std::lock_guard lock(m_);
        if (std::any_of(queue_.begin(), queue_.end(), [&](const Picture& p) { return p.path == path; })) return true;
    }
    return host_path_exists(path); // (after the queue: a picture leaves it once its file is there)
}

std::string PictureWriter::free_path(const std::string& stem) const {
    std::string path = stem + ".png";
    for (int n = 2; taken(path); ++n) path = stem + " (" + std::to_string(n) + ").png";
    return path;
}

bool PictureWriter::wait(std::chrono::milliseconds limit) {
    std::unique_lock lock(m_);
    return cv_.wait_for(lock, limit, [&] { return queue_.empty(); });
}

void PictureWriter::finish() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    stop_ = false;
}

size_t PictureWriter::bytes() const {
    std::lock_guard lock(m_);
    return bytes_;
}

void PictureWriter::run() {
    std::unique_lock lock(m_);
    for (;;) {
        cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
        if (queue_.empty()) return; // (stopping, and nothing left)
        const Picture& p = queue_.front(); // (a push behind it leaves it where it is)
        lock.unlock();
        bool ok = false;
        try {
            ok = write_whole(p.path, encode_png(p.w, p.h, p.rgba));
            if (!ok) LOG_WARN("%s not saved: %s: %s", p.what.c_str(), p.path.c_str(), SDL_GetError());
        } catch (const std::exception& e) { // (no memory for it)
            LOG_WARN("%s not saved: %s: %s", p.what.c_str(), p.path.c_str(), e.what());
        }
        if (ok) LOG_INFO("%s saved: %s (%ux%u)", p.what.c_str(), p.path.c_str(), p.w, p.h);
        lock.lock();
        p.state->store(ok ? State::Saved : State::Failed);
        bytes_ -= p.bytes();
        queue_.pop_front();
        cv_.notify_all();
    }
}

} // namespace gt3r
