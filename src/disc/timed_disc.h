#pragma once

#include "base/hitch.h"
#include "base/reader.h"

#include <chrono>
#include <memory>
#include <utility>

namespace gt3r {

// Around the ISO or CHD reader, below the volume's cache and decompression.
// A CHD read includes the wait for its lock and the time to decode its hunks.
class TimedDisc final : public Reader {
public:
    explicit TimedDisc(std::unique_ptr<Reader> disc) : disc_(std::move(disc)) {}

    u64 size() const override { return disc_->size(); }
    const std::string& path() const override { return disc_->path(); }
    using Reader::read_at;
    void read_at(u64 offset, void* out, size_t len) override {
        Timer timer;
        disc_->read_at(offset, out, len);
    }

private:
    struct Timer {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        ~Timer() {
            using namespace std::chrono;
            hitch::work.disc_ns += duration_cast<nanoseconds>(steady_clock::now() - start).count();
            ++hitch::work.disc_reads;
        }
    };
    std::unique_ptr<Reader> disc_;
};

} // namespace gt3r
