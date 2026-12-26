#include "race/suspend_store.h"

#include "base/file.h"
#include "race/suspend_paint.h"
#include "sim/exact/suspend_container.h"

#include <SDL3/SDL_iostream.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#include <limits>

namespace gt3r::race::suspend {
namespace {

void fail(std::string* error, const std::string& message) {
    if (error) *error = message;
}

std::string join_path(const std::string& dir, const std::string& name) {
    if (dir.empty()) return name;
    if (dir.back() == '/' || dir.back() == '\\') return dir + name;
    return dir + "/" + name;
}

std::string file_name(const std::string& path) {
    const size_t at = path.find_last_of("/\\");
    return at == std::string::npos ? path : path.substr(at + 1);
}

bool same_bytes(ByteSpan a, ByteSpan b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
}

bool write_closed(const std::string& path, ByteSpan data) {
    SDL_IOStream* io = host_open_write(path);
    if (!io) return false;
    size_t done = 0;
    bool ok = true;
    while (done < data.size()) {
        const size_t n = SDL_WriteIO(io, data.data() + done, data.size() - done);
        if (n == 0) {
            ok = false;
            break;
        }
        done += n;
    }
    if (!SDL_CloseIO(io)) ok = false;
    return ok;
}

void need(bool ok, const char* message) {
    if (!ok) throw FormatError(message);
}

const xs::DirectoryEntry& one_directory_entry(const std::vector<xs::DirectoryEntry>& entries, xs::ChunkTag tag) {
    const xs::DirectoryEntry* out = nullptr;
    unsigned count = 0;
    for (const xs::DirectoryEntry& x : entries)
        if (x.type == tag) ++count, out = &x;
    need(count == 1, "checkpoint chunk must appear exactly once");
    return *out;
}

xs::Context context_of(ByteSpan bytes) {
    const std::vector<xs::DirectoryEntry> entries = xs::parse_container_directory(bytes);
    const xs::DirectoryEntry& gctx = one_directory_entry(entries, xs::tag("GCTX"));
    need(gctx.version == 1, "unsupported checkpoint context schema");
    xs::Context out = xs::parse_context(xs::decode_container_chunk(bytes, gctx));
    need(out.checkpoint_tick == out.input_prefix_frame_count && out.checkpoint_tick == out.snapshot_tick,
         "checkpoint tick facts disagree");
    return out;
}

void validate_checkpoint_envelope(const xs::Container& box) {
    static constexpr std::array required = {xs::tag("GTID"), xs::tag("GCTX"), xs::tag("GRCP"), xs::tag("GSNP"),
                                            xs::tag("GRTX")};
    for (const xs::ReadChunk& chunk : box.chunks) {
        const bool known = chunk.type == xs::tag("GTID") || chunk.type == xs::tag("GCTX") || chunk.type == xs::tag("GRCP") ||
                           chunk.type == xs::tag("GSNP") || chunk.type == xs::tag("GRTX") || chunk.type == xs::tag("GLCH") ||
                           chunk.type == xs::tag("GPNT") || chunk.type == xs::tag("GBRN") || chunk.type == xs::tag("GGHO");
        need(!chunk.mandatory || known, "unknown mandatory checkpoint chunk");
        if (known) need(chunk.version == 1 || (chunk.type == xs::tag("GLCH") && chunk.version == 2), "unsupported checkpoint chunk schema");
    }
    for (xs::ChunkTag tag : required) {
        unsigned count = 0;
        for (const xs::ReadChunk& chunk : box.chunks) count += chunk.type == tag;
        need(count == 1, "checkpoint required chunk missing or duplicated");
    }
}

struct ProbedFile {
    CheckpointProbe probe;
    Bytes bytes;
};

ProbedFile probe_file(const FileOps& ops, const Probe& probe, const std::string& path) {
    ProbedFile out;
    if (!ops.path_exists(path)) return out;
    std::optional<Bytes> bytes = ops.read_file(path);
    if (!bytes) {
        out.probe.state = CheckpointFileState::Invalid;
        out.probe.error = "cannot read checkpoint file";
        return out;
    }
    out.bytes = std::move(*bytes);
    out.probe = probe(out.bytes);
    return out;
}

struct ScannedFiles {
    SlotScan scan;
    ProbedFile main_file;
    ProbedFile backup_file;
};

ScannedFiles scan_files(const FileOps& ops, const Probe& probe, const SlotPaths& paths) {
    ScannedFiles out;
    out.main_file = probe_file(ops, probe, paths.main);
    out.backup_file = probe_file(ops, probe, paths.backup);
    out.scan.main = out.main_file.probe;
    out.scan.backup = out.backup_file.probe;
    return out;
}

// The GT Mode save discipline's unreadable-file pattern: timestamped name, rename preferred, copy fallback. A successful
// copy fallback intentionally leaves the original in place; its bytes are nevertheless preserved before replacement.
std::string set_aside_file(const FileOps& ops, const std::string& path, std::string* error) {
    const std::time_t now = std::time(nullptr);
    char stamp[32] = "";
    if (const std::tm* tm = std::localtime(&now)) std::strftime(stamp, sizeof stamp, "-%Y%m%d-%H%M%S", tm);
    const std::string base = path + ".unreadable" + stamp;
    for (int i = 1; i < 1000; ++i) {
        const std::string to = i == 1 ? base : base + "-" + std::to_string(i);
        if (ops.path_exists(to)) continue;
        if (ops.rename_file(path, to)) return to;
        if (ops.copy_file(path, to)) return to;
        ops.remove_file(to); // a partial copy: the original is still the complete evidence
        fail(error, "cannot move or copy " + file_name(path) + " aside as " + file_name(to));
        return {};
    }
    fail(error, "no free unreadable-file name for " + file_name(path));
    return {};
}

bool quarantine_invalid(const FileOps& ops, const CheckpointProbe& probe, const std::string& path, std::string* error) {
    if (probe.state != CheckpointFileState::Invalid) return true;
    std::string why;
    const std::string kept = set_aside_file(ops, path, &why);
    if (!kept.empty()) return true;
    fail(error, why);
    return false;
}

void remove_temp(const FileOps& ops, const SlotPaths& paths) { ops.remove_file(paths.temp); }

} // namespace

SlotPaths slot_paths(const std::string& dir, const std::string& name) {
    SlotPaths out;
    if (dir.empty()) return out;
    out.dir = dir;
    out.main = join_path(dir, name);
    out.backup = out.main + ".bak";
    out.temp = out.main + ".tmp";
    return out;
}

FileOps host_file_ops() {
    FileOps out;
    out.make_dir = host_make_dir;
    out.path_exists = host_path_exists;
    out.read_file = read_host_file;
    out.write_file = write_closed;
    out.rename_file = host_rename;
    out.copy_file = host_copy_file;
    out.remove_file = host_remove;
    return out;
}

CheckpointProbe probe_checkpoint_bytes(ByteSpan bytes) {
    CheckpointProbe out;
    out.state = CheckpointFileState::Invalid;
    try {
        out.context = context_of(bytes);
    } catch (const std::exception& e) {
        out.error = e.what();
        out.context.reset();
        return out;
    }
    try {
        const xs::Container box = xs::parse_container(bytes);
        validate_checkpoint_envelope(box);
        if (out.context) (void)parse_paint_chunk(box, out.context->car_count);
        for (const xs::ReadChunk& c : box.chunks) {
            if (c.type == xs::tag("GTID")) out.identity = xs::parse_identity(c.payload);
            if (c.type == xs::tag("GRTX")) out.resume = xs::parse_resume_metadata(c.payload);
            if (c.type == xs::tag("GLCH")) out.launch = xs::parse_launch_metadata(c.payload, c.version);
        }
        out.state = CheckpointFileState::StructurallyValid;
        out.error.clear();
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    return out;
}

std::optional<SlotSource> SlotScan::best() const {
    const bool have_main = main.state == CheckpointFileState::StructurallyValid;
    const bool have_backup = backup.state == CheckpointFileState::StructurallyValid;
    if (!have_main) return have_backup ? std::optional<SlotSource>(SlotSource::Backup) : std::nullopt;
    if (!have_backup) return SlotSource::Main;
    const u64 main_generation = main.context ? main.context->generation : 0;
    const u64 backup_generation = backup.context ? backup.context->generation : 0;
    return backup_generation > main_generation ? SlotSource::Backup : SlotSource::Main;
}

CheckpointStore::CheckpointStore(SlotPaths paths, FileOps ops, Probe probe)
    : paths_(std::move(paths)), ops_(std::move(ops)), probe_(std::move(probe)) {}

SlotScan CheckpointStore::scan() const {
    std::lock_guard lock(mutex_);
    return scan_files(ops_, probe_, paths_).scan;
}

std::optional<u64> CheckpointStore::next_generation() const {
    std::lock_guard lock(mutex_);
    return next_generation(scan_files(ops_, probe_, paths_).scan);
}

std::optional<u64> CheckpointStore::next_generation(const SlotScan& scan) {
    u64 highest = 0;
    bool any = false;
    for (const CheckpointProbe* probe : {&scan.main, &scan.backup})
        if (probe->context) {
            any = true;
            highest = std::max(highest, probe->context->generation);
        }
    if (!any) return 1;
    if (highest == std::numeric_limits<u64>::max()) return std::nullopt;
    return highest + 1;
}

std::optional<RecoveredCheckpoint> CheckpointStore::read(std::string* error) const {
    std::lock_guard lock(mutex_);
    ScannedFiles files = scan_files(ops_, probe_, paths_);
    const std::optional<SlotSource> best = files.scan.best();
    if (!best) {
        fail(error, "no structurally valid suspend checkpoint");
        return std::nullopt;
    }
    ProbedFile& chosen = *best == SlotSource::Main ? files.main_file : files.backup_file;
    RecoveredCheckpoint out;
    out.source = *best;
    out.context = *chosen.probe.context;
    out.bytes = std::move(chosen.bytes);
    return out;
}

bool CheckpointStore::write(ByteSpan checkpoint, std::string* error) const {
    std::lock_guard lock(mutex_);
    const CheckpointProbe candidate = probe_(checkpoint);
    if (candidate.state != CheckpointFileState::StructurallyValid || !candidate.context) {
        fail(error, "candidate is not a structurally valid suspend checkpoint: " + candidate.error);
        return false;
    }

    ScannedFiles before = scan_files(ops_, probe_, paths_);
    const std::optional<u64> generation = next_generation(before.scan);
    if (!generation) {
        fail(error, "suspend checkpoint generation would wrap");
        return false;
    }
    if (candidate.context->generation != *generation) {
        fail(error, "suspend checkpoint generation is not the slot's next generation");
        return false;
    }
    if (!ops_.make_dir(paths_.dir)) {
        fail(error, "cannot create suspend checkpoint directory");
        return false;
    }
    if (!ops_.write_file(paths_.temp, checkpoint)) {
        remove_temp(ops_, paths_);
        fail(error, "cannot write and close temporary suspend checkpoint");
        return false;
    }

    auto abort_before_rename = [&](const std::string& message) {
        remove_temp(ops_, paths_);
        fail(error, message);
        return false;
    };

    if (before.scan.main.state == CheckpointFileState::Invalid &&
        !quarantine_invalid(ops_, before.scan.main, paths_.main, error)) {
        remove_temp(ops_, paths_);
        return false;
    }

    const std::optional<SlotSource> best = before.scan.best();
    if (best == SlotSource::Main) {
        if (before.scan.backup.state == CheckpointFileState::Invalid &&
            !quarantine_invalid(ops_, before.scan.backup, paths_.backup, error)) {
            remove_temp(ops_, paths_);
            return false;
        }
        if (!ops_.copy_file(paths_.main, paths_.backup)) {
            ops_.remove_file(paths_.backup); // a partial copy; main is still the known-good checkpoint
            return abort_before_rename("cannot copy the current suspend checkpoint to its backup (storage may be full)");
        }
    }

    if (!ops_.rename_file(paths_.temp, paths_.main))
        return abort_before_rename("cannot replace the suspend checkpoint");
    const std::optional<Bytes> readback = ops_.read_file(paths_.main);
    if (!readback || !same_bytes(*readback, checkpoint)) {
        fail(error, "the replaced suspend checkpoint could not be read back; any previous backup was preserved");
        return false;
    }
    return true;
}

bool CheckpointStore::remove(std::string* error) const {
    std::lock_guard lock(mutex_);
    bool ok = true;
    for (const std::string* path : {&paths_.temp, &paths_.backup, &paths_.main}) {
        if (path->empty() || !ops_.path_exists(*path)) continue;
        ops_.remove_file(*path);
        if (!ops_.path_exists(*path)) continue;
        ok = false;
        fail(error, "cannot remove " + file_name(*path));
    }
    return ok;
}

} // namespace gt3r::race::suspend
