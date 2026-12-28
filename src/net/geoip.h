#pragma once

// Players' countries for the relay's log (gt3r-relay --geoip; docs/dev/ONLINE.md "Logs"): a CSV
// of "first IP,last IP,country" ranges, IPv4 and IPv6, as in DB-IP's free "IP to Country Lite"
// (https://db-ip.com, CC BY 4.0; tools/gt3r-relay/update-geoip.sh fetches it monthly).

#include "base/bytes.h"
#include "net/socket.h"

#include <array>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r::net {

class GeoIp {
public:
    // Replaces the table. False (the table unchanged): unreadable, or not one range in it.
    bool load(const std::string& path, std::string* error = nullptr);
    bool parse(std::string_view csv, std::string* error = nullptr);
    // Two capital letters as the list has them ("ZZ": reserved); "" when no range holds `a`.
    std::string country(const Address& a) const;
    size_t ranges() const { return v4_.size() + v6_.size(); }

private:
    struct V4 {
        u32 first, last;
        char cc[2];
    };
    struct V6 { // by /64 (one source, as in the relay's per-IP limits)
        u64 first, last;
        char cc[2];
    };
    static bool add(std::string_view line, std::vector<V4>& v4, std::vector<V6>& v6);
    bool finish(std::vector<V4>& v4, std::vector<V6>& v6, size_t bad, std::string* error);
    std::vector<V4> v4_;
    std::vector<V6> v6_;
};

// A list kept current with its file. The relay forwards every race on one thread and reading a
// list takes a fraction of a second, so reload() reads on a thread of its own and poll() swaps
// the finished list in. Everything here is called from one thread; the log is called on it too.
class GeoIpFile {
public:
    GeoIpFile(std::string path, std::function<void(const std::string&)> log)
        : path_(std::move(path)), log_(std::move(log)) {}
    void load(); // reads the file now, on the calling thread (start-up)
    // Reads the file again if it is not the one loaded. During a read: once more after it, as the
    // file may have been replaced since that read began.
    void reload();
    void poll(); // call it regularly: takes the list reload() has read (a failed read keeps the old one)
    bool loading() const { return reading_.valid(); }
    const GeoIp& list() const { return list_; }

private:
    // Which file: device, inode, size, and the times of its last write and last change. Unlike the
    // write time, the change time cannot be set back, so a copy with an old date still differs.
    using FileId = std::array<s64, 7>;
    struct Read {
        GeoIp list;
        std::optional<FileId> id; // taken before reading: a file replaced meanwhile counts as another
        bool ok = false;
        std::string error;
    };
    static std::optional<FileId> file_id(const std::string& path); // none: no such file, or Windows
    static Read read(const std::string& path);
    void take(Read r);

    std::string path_;
    std::function<void(const std::string&)> log_;
    GeoIp list_;
    std::optional<FileId> id_; // the file list_ is from
    bool again_ = false;       // reload() was called during a read
    std::future<Read> reading_;
};

} // namespace gt3r::net
