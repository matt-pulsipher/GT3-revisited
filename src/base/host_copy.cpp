#include "base/host_copy.h"

#include "base/file.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_platform_defines.h>

#include <algorithm>
#include <atomic>

// Where the copies are flushed here (Windows' own copy goes past the system's cache).
#if defined(SDL_PLATFORM_APPLE) || defined(SDL_PLATFORM_LINUX)
#define GT3R_FLUSHED_COPY 1
#include <cerrno>
#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#else
#define GT3R_FLUSHED_COPY 0
#endif

namespace gt3r {

namespace {

std::atomic<u64> g_drive_flushes{0};

struct CopyEntry {
    size_t copy;      // which HostCopy
    std::string name; // below it, from its "/" on ("": the file or folder itself)
    bool dir;
};

void list_copy(const std::string& from, size_t copy, const std::string& name, int levels, std::vector<CopyEntry>& out) {
    out.push_back({copy, name, true});
    for (const HostDirEntry& e : host_dir_entries(from + name)) {
        if (!e.dir) out.push_back({copy, name + "/" + e.name, false});
        else if (levels > 0) list_copy(from, copy, name + "/" + e.name, levels - 1, out);
    }
}

#if GT3R_FLUSHED_COPY

struct Fd {
    int fd;
    explicit Fd(int f) : fd(f) {}
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};

// Copies a file to a name that is free, with a new file's usual permissions; not flushed yet.
bool copy_unflushed(const std::string& from, const std::string& to, Bytes& buffer) {
    Fd in(::open(from.c_str(), O_RDONLY | O_CLOEXEC));
    if (in.fd < 0) return false;
    Fd out(::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666));
    if (out.fd < 0) return false;
    for (;;) {
        const ssize_t got = ::read(in.fd, buffer.data(), buffer.size());
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return false;
        if (got == 0) break;
        for (ssize_t done = 0; done < got;) {
            const ssize_t n = ::write(out.fd, buffer.data() + done, size_t(got - done));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            done += n;
        }
    }
    const int fd = out.fd;
    out.fd = -1;
    return ::close(fd) == 0; // (a network drive's late errors)
}

// The files and folders `paths` are on the drive when this is true. `folders` are on the same drives.
bool flush_to_drive(const std::vector<std::string>& paths, const std::vector<std::string>& folders) {
    auto each = [&] {
        for (const std::string& p : paths) {
            Fd f(::open(p.c_str(), O_RDONLY | O_CLOEXEC));
            if (f.fd < 0 || ::fsync(f.fd) != 0) return false;
        }
        return true;
    };
    auto drives = [&] {
        std::set<dev_t> done;
        for (const std::string& p : folders) {
            Fd f(::open(p.c_str(), O_RDONLY | O_CLOEXEC));
            struct stat st;
            if (f.fd < 0 || ::fstat(f.fd, &st) != 0) return false;
            if (!done.insert(st.st_dev).second) continue;
            ++g_drive_flushes;
#if defined(SDL_PLATFORM_APPLE)
            if (::fcntl(f.fd, F_FULLFSYNC) != 0) return false;
#else
            if (::syncfs(f.fd) != 0) return false;
#endif
        }
        return true;
    };
#if defined(SDL_PLATFORM_APPLE)
    return each() && drives(); // (fsync hands a file to the drive, F_FULLFSYNC makes the drive write all it was handed)
#else
    return drives() && each(); // (after syncfs an fsync has little left to do; it reports a file's errors, and reaches FUSE's drives)
#endif
}

// The folder a path is in, and those above it as long as they are not there yet.
void list_parents(std::string path, std::vector<std::string>& out) {
    do {
        const size_t at = path.find_last_of('/');
        path = at == std::string::npos ? "." : path.substr(0, std::max<size_t>(at, 1));
        out.push_back(path);
    } while (!host_path_exists(path) && path != "/" && path != ".");
}

#endif

// The copies, written and flushed under another name first, or with host_copy_file straight to their own.
bool make_copies(std::vector<HostCopy>& copies, int levels, bool flushed) {
    std::vector<CopyEntry> entries;
    for (size_t i = 0; i < copies.size(); ++i) {
        if (host_is_directory(copies[i].from)) list_copy(copies[i].from, i, "", levels, entries);
        else entries.push_back({i, "", false});
    }
    std::string other = flushed ? kUnfinishedCopy : ""; // (a name left by a copy that was cut off is not used again, nor removed)
    for (int i = 2; flushed && std::any_of(copies.begin(), copies.end(), [&](const HostCopy& c) { return host_path_exists(c.to + other); }); ++i)
        other = kUnfinishedCopy + ("-" + std::to_string(i));
    size_t made = 0, placed = 0; // entries written, copies that have their own name
    auto path = [&](const CopyEntry& e) { return copies[e.copy].to + (e.copy >= placed ? other : "") + e.name; };
    bool ok = true;
#if GT3R_FLUSHED_COPY
    std::vector<std::string> parents;
    Bytes buffer(flushed ? 256 * 1024 : 0);
    if (flushed)
        for (const HostCopy& c : copies) list_parents(c.to, parents);
#endif
    while (ok && made < entries.size()) {
        const CopyEntry& e = entries[made++];
        const std::string from = copies[e.copy].from + e.name;
        if (e.dir) ok = host_make_dir(path(e));
#if GT3R_FLUSHED_COPY
        else if (flushed) ok = copy_unflushed(from, path(e), buffer);
#endif
        else ok = host_copy_file(from, path(e));
    }
#if GT3R_FLUSHED_COPY
    if (flushed && ok && !copies.empty()) {
        std::vector<std::string> paths;
        for (const CopyEntry& e : entries) paths.push_back(path(e));
        ok = flush_to_drive(paths, parents);
        while (ok && placed < copies.size()) {
            const HostCopy& c = copies[placed];
            if ((ok = host_rename(c.to + other, c.to))) ++placed;
        }
        ok = ok && flush_to_drive(parents, parents); // the new names
    }
#endif
    if (!ok) {
        const std::string why = SDL_GetError();
        while (made > 0) host_remove(path(entries[--made]));
        SDL_SetError("%s", why.c_str());
        return false;
    }
    for (const CopyEntry& e : entries)
        if (!e.dir) copies[e.copy].files.push_back(e.name.substr(e.name.empty() ? 0 : 1));
    return true;
}

} // namespace

bool host_copy_new(std::vector<HostCopy>& copies, int levels) {
    for (HostCopy& c : copies) {
        for (std::string* s : {&c.from, &c.to})
            while (s->size() > 1 && (s->back() == '/' || s->back() == '\\')) s->pop_back();
        if (host_path_exists(c.to)) return SDL_SetError("%s is there already", c.to.c_str());
    }
#if GT3R_FLUSHED_COPY
    if (make_copies(copies, levels, true)) return true;
    // Whatever went wrong (a drive that cannot flush or rename a folder, too): host_copy_file decides, and says why.
#endif
    return make_copies(copies, levels, false);
}

u64 host_drive_flushes() { return g_drive_flushes; }

} // namespace gt3r
