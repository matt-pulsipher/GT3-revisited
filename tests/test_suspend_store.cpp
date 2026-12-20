// Suspend file lifecycle tests: replacement, backup recovery, quarantine, generation handling and injected failures.
// These use synthetic checkpoint envelopes only; exact-state validation remains covered by the disc-backed suspend tests.

#include "test_framework.h"

#include "base/file.h"
#include "race/suspend_store.h"
#include "sim/exact/suspend_container.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <memory>

using namespace gt3r;
namespace fs = std::filesystem;
namespace xs = sim::exact::suspend;
using race::suspend::CheckpointFileState;
using race::suspend::CheckpointStore;
using race::suspend::FileOps;
using race::suspend::SlotPaths;
using race::suspend::SlotSource;

namespace {

Bytes fixture_checkpoint(u64 generation, u8 flavor = 0) {
    xs::Identity id;
    id.git_dirty = 2;
    id.created_unix_seconds = 1000;
    id.tick_hz = 60;
    id.video_mode = 1;
    xs::Context c;
    c.checkpoint_tick = 1;
    c.race_clock = 60;
    c.steps_per_second = 60;
    c.conductor = 0;
    c.course_label = "course";
    c.player_car_label = "car";
    c.car_count = 1;
    c.laps = -1;
    c.checkpoint_hash = 0x1000 + generation * 17 + flavor;
    c.input_prefix_frame_count = 1;
    c.snapshot_tick = 1;
    c.creation_reason = 3;
    c.generation = generation;
    xs::ResumeMetadata rt;
    rt.origin = 3;
    Bytes grcp(256), gsnp(384);
    for (size_t i = 0; i < grcp.size(); ++i) grcp[i] = u8(i * 31 + generation + flavor);
    for (size_t i = 0; i < gsnp.size(); ++i) gsnp[i] = u8(i * 17 + generation * 3 + flavor);
    const std::array chunks = {
        xs::WriteChunk{xs::tag("GTID"), 1, true, false, xs::encode_identity(id)},
        xs::WriteChunk{xs::tag("GCTX"), 1, true, false, xs::encode_context(c)},
        xs::WriteChunk{xs::tag("GRCP"), 1, true, true, grcp},
        xs::WriteChunk{xs::tag("GSNP"), 1, true, true, gsnp},
        xs::WriteChunk{xs::tag("GRTX"), 1, true, false, xs::encode_resume_metadata(rt)},
    };
    return xs::write_container(chunks);
}

Bytes read_bytes(const std::string& path) {
    std::optional<Bytes> out = read_host_file(path);
    CHECK(out.has_value());
    return out.value_or(Bytes{});
}

void put_bytes(const std::string& path, ByteSpan bytes) { CHECK(write_host_file(path, bytes)); }

size_t grcp_offset(ByteSpan file) {
    return size_t(xs::parse_container(file).require(xs::tag("GRCP")).payload_offset);
}

Bytes corrupt_grcp(ByteSpan file) {
    Bytes out(file.begin(), file.end());
    out[grcp_offset(file) + 1] ^= 0x40;
    return out;
}

std::vector<std::string> names_in(const std::string& dir, const std::string& prefix = {}) {
    std::vector<std::string> out;
    if (!host_is_directory(dir)) return out;
    for (const fs::directory_entry& e : fs::directory_iterator(dir))
        if (prefix.empty() || e.path().filename().string().rfind(prefix, 0) == 0) out.push_back(e.path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

SlotPaths test_paths(const char* name) {
    return race::suspend::slot_paths((test::temp_dir(name) / "suspend").string(), "race.gt3suspend");
}

void put_pair(const SlotPaths& paths, const Bytes& main, const Bytes& backup) {
    CHECK(host_make_dir(paths.dir));
    put_bytes(paths.main, main);
    put_bytes(paths.backup, backup);
}

FileOps ops_with_copy_failure(const std::string& backup, bool partial) {
    FileOps ops = race::suspend::host_file_ops();
    auto real_copy = ops.copy_file;
    auto real_write = ops.write_file;
    ops.copy_file = [=](const std::string& from, const std::string& to) {
        if (to == backup) {
            if (partial) {
                std::optional<Bytes> in = read_host_file(from);
                if (in && !in->empty()) real_write(to, ByteSpan(in->data(), in->size() / 2));
            }
            return false;
        }
        return real_copy(from, to);
    };
    return ops;
}

} // namespace

TEST(suspend_store_remove_empties_the_slot) {
    const SlotPaths paths = test_paths("suspend_store_remove");
    CheckpointStore store(paths);
    CHECK(store.remove()); // nothing there: nothing to do
    put_pair(paths, fixture_checkpoint(2), fixture_checkpoint(1));
    put_bytes(paths.temp, fixture_checkpoint(3));
    CHECK(store.remove());
    CHECK(names_in(paths.dir).empty() && !store.read() && store.next_generation() == 1u);

    // A file that cannot be removed is reported, and the older checkpoint is never the one left behind.
    put_pair(paths, fixture_checkpoint(2), fixture_checkpoint(1));
    FileOps ops = race::suspend::host_file_ops();
    auto real_remove = ops.remove_file;
    ops.remove_file = [&](const std::string& p) { return p != paths.main && real_remove(p); };
    std::string error;
    CHECK(!CheckpointStore(paths, ops).remove(&error) && !error.empty());
    CHECK(!host_path_exists(paths.backup) && store.scan().main.context->generation == 2);
}

TEST(suspend_store_layout_success_generations_and_rotation) {
    const SlotPaths paths = test_paths("suspend_store_success");
    CHECK(paths.dir.size() >= 7 && paths.dir.compare(paths.dir.size() - 7, 7, "suspend") == 0);
    CHECK(paths.main == paths.dir + "/race.gt3suspend");
    CHECK(paths.backup == paths.main + ".bak" && paths.temp == paths.main + ".tmp");

    std::vector<std::string> events;
    FileOps ops = race::suspend::host_file_ops();
    auto real_write = ops.write_file;
    auto real_copy = ops.copy_file;
    auto real_rename = ops.rename_file;
    ops.write_file = [&](const std::string& path, ByteSpan bytes) {
        if (path == paths.temp) events.push_back("write");
        return real_write(path, bytes);
    };
    ops.copy_file = [&](const std::string& from, const std::string& to) {
        events.push_back("copy");
        return real_copy(from, to);
    };
    ops.rename_file = [&](const std::string& from, const std::string& to) {
        events.push_back("rename");
        return real_rename(from, to);
    };
    CheckpointStore store(paths, ops);
    const Bytes one = fixture_checkpoint(1), two = fixture_checkpoint(2), three = fixture_checkpoint(3);
    std::string err;
    CHECK(store.write(one, &err));
    CHECK(err.empty() && read_bytes(paths.main) == one && !host_path_exists(paths.backup) && !host_path_exists(paths.temp));
    events.clear();
    CHECK(store.write(two, &err));
    CHECK((events == std::vector<std::string>{"write", "copy", "rename"}));
    CHECK(read_bytes(paths.main) == two && read_bytes(paths.backup) == one);

    race::suspend::SlotScan scan = store.scan();
    CHECK(scan.best() == SlotSource::Main && scan.main.context && scan.main.context->generation == 2);
    std::optional<race::suspend::RecoveredCheckpoint> got = store.read();
    CHECK(got && got->source == SlotSource::Main && got->bytes == two && got->context.generation == 2);
    CHECK(store.next_generation() == std::optional<u64>(3));
    CHECK(!store.write(one, &err)); // generation 1 again: nothing changes
    CHECK(read_bytes(paths.main) == two && read_bytes(paths.backup) == one);
    CHECK(store.write(three, &err));
    CHECK(read_bytes(paths.main) == three && read_bytes(paths.backup) == two);
    CHECK((names_in(paths.dir) == std::vector<std::string>{"race.gt3suspend", "race.gt3suspend.bak"}));
}

TEST(suspend_store_recovery_generation_and_invalid_candidates) {
    const SlotPaths paths = test_paths("suspend_store_recovery");
    const Bytes one = fixture_checkpoint(1), five = fixture_checkpoint(5), seven = fixture_checkpoint(7);
    put_pair(paths, one, five);
    CheckpointStore store(paths);
    std::optional<race::suspend::RecoveredCheckpoint> got = store.read();
    CHECK(got && got->source == SlotSource::Backup && got->context.generation == 5);
    put_pair(paths, seven, fixture_checkpoint(7, 1));
    got = store.read();
    CHECK(got && got->source == SlotSource::Main); // a generation tie is main's successful replacement path

    // A payload-corrupt generation-9 main contributes generation monotonicity only: recovery still uses valid backup 7.
    put_bytes(paths.main, corrupt_grcp(fixture_checkpoint(9)));
    put_bytes(paths.backup, seven);
    race::suspend::SlotScan scan = store.scan();
    CHECK(scan.main.state == CheckpointFileState::Invalid && scan.main.context && scan.main.context->generation == 9);
    CHECK(scan.best() == SlotSource::Backup);
    got = store.read();
    CHECK(got && got->source == SlotSource::Backup && got->context.generation == 7);
    CHECK(store.next_generation() == std::optional<u64>(10));
}

TEST(suspend_store_generation_rollover_rejected) {
    const SlotPaths paths = test_paths("suspend_store_rollover");
    CHECK(host_make_dir(paths.dir));
    put_bytes(paths.main, fixture_checkpoint(std::numeric_limits<u64>::max()));
    CheckpointStore store(paths);
    std::string err;
    CHECK(!store.next_generation().has_value());
    CHECK(!store.write(fixture_checkpoint(1), &err));
    CHECK(err.find("wrap") != std::string::npos);
    CHECK(read_bytes(paths.main) == fixture_checkpoint(std::numeric_limits<u64>::max()));
}

TEST(suspend_store_write_failure_before_rename_preserves_old_files) {
    const SlotPaths paths = test_paths("suspend_store_write_failure");
    CheckpointStore prepare(paths);
    const Bytes one = fixture_checkpoint(1), two = fixture_checkpoint(2);
    CHECK(prepare.write(one) && prepare.write(two));

    FileOps ops = race::suspend::host_file_ops();
    auto real_write = ops.write_file;
    ops.write_file = [&](const std::string& path, ByteSpan bytes) {
        if (path == paths.temp) {
            const bool written = real_write(path, bytes); // a close/flush failure after the complete write
            (void)written;
            return false;
        }
        return real_write(path, bytes);
    };
    CheckpointStore store(paths, ops);
    std::string err;
    CHECK(!store.write(fixture_checkpoint(3), &err));
    CHECK(read_bytes(paths.main) == two && read_bytes(paths.backup) == one);
    CHECK(!host_path_exists(paths.temp));
}

TEST(suspend_store_backup_copy_enospc_cleans_partial_and_preserves_main) {
    const SlotPaths paths = test_paths("suspend_store_backup_enospc");
    const Bytes one = fixture_checkpoint(1);
    CheckpointStore prepare(paths);
    CHECK(prepare.write(one));
    CheckpointStore store(paths, ops_with_copy_failure(paths.backup, true));
    std::string err;
    CHECK(!store.write(fixture_checkpoint(2), &err));
    CHECK(err.find("backup") != std::string::npos);
    CHECK(read_bytes(paths.main) == one);
    CHECK(!host_path_exists(paths.backup)); // no partial .bak, whatever happened to any older backup
    CHECK(!host_path_exists(paths.temp));
}

TEST(suspend_store_rename_failure_after_backup_keeps_old_checkpoint_recoverable) {
    const SlotPaths paths = test_paths("suspend_store_rename_failure");
    const Bytes one = fixture_checkpoint(1);
    CheckpointStore prepare(paths);
    CHECK(prepare.write(one));
    FileOps ops = race::suspend::host_file_ops();
    ops.rename_file = [](const std::string&, const std::string&) { return false; };
    CheckpointStore store(paths, ops);
    std::string err;
    CHECK(!store.write(fixture_checkpoint(2), &err));
    CHECK(read_bytes(paths.main) == one && read_bytes(paths.backup) == one);
    CHECK(!host_path_exists(paths.temp));
    std::optional<race::suspend::RecoveredCheckpoint> got = store.read();
    CHECK(got && got->source == SlotSource::Main && got->bytes == one);
}

TEST(suspend_store_post_rename_corruption_recovers_backup_then_quarantines) {
    const SlotPaths paths = test_paths("suspend_store_post_rename");
    const Bytes one = fixture_checkpoint(1), two = fixture_checkpoint(2), three = fixture_checkpoint(3);
    CheckpointStore prepare(paths);
    CHECK(prepare.write(one));
    const size_t corrupt_at = grcp_offset(two) + 1;

    FileOps ops = race::suspend::host_file_ops();
    auto real_rename = ops.rename_file;
    ops.rename_file = [&](const std::string& from, const std::string& to) {
        const bool ok = real_rename(from, to);
        if (ok && from == paths.temp) {
            Bytes bytes = read_bytes(to);
            bytes[corrupt_at] ^= 0x40;
            put_bytes(to, bytes);
        }
        return ok;
    };
    {
        CheckpointStore store(paths, ops);
        std::string err;
        CHECK(!store.write(two, &err));
        CHECK(err.find("read back") != std::string::npos);
    }
    CHECK(read_bytes(paths.backup) == one);

    CheckpointStore normal(paths);
    std::optional<race::suspend::RecoveredCheckpoint> got = normal.read();
    CHECK(got && got->source == SlotSource::Backup && got->bytes == one && got->context.generation == 1);
    CHECK(normal.next_generation() == std::optional<u64>(3)); // generation 2 metadata survives the payload corruption
    const Bytes corrupted_main = read_bytes(paths.main);
    std::string err;
    CHECK(normal.write(three, &err));
    CHECK(read_bytes(paths.main) == three && read_bytes(paths.backup) == one); // backup is not overwritten by corrupt main
    const std::vector<std::string> kept = names_in(paths.dir, "race.gt3suspend.unreadable");
    CHECK(kept.size() == 1);
    if (!kept.empty()) CHECK(read_bytes(paths.dir + "/" + kept[0]) == corrupted_main);
}


TEST(suspend_store_probe_keeps_identity_and_resume_metadata) {
    const Bytes one = fixture_checkpoint(7, 3);
    const race::suspend::CheckpointProbe probe = race::suspend::probe_checkpoint_bytes(one);
    CHECK(probe.state == CheckpointFileState::StructurallyValid);
    CHECK(probe.context.has_value() && probe.context->generation == 7);
    CHECK(probe.identity.has_value());
    CHECK(probe.resume.has_value());
    if (probe.identity) {
        CHECK(probe.identity->created_unix_seconds == 1000);
        CHECK(probe.identity->tick_hz == 60);
        CHECK(probe.identity->video_mode == 1);
    }
    if (probe.resume) CHECK(probe.resume->origin == 3);
}

TEST(suspend_store_stale_tmp_and_corrupt_slot_failures) {
    const SlotPaths paths = test_paths("suspend_store_stale_tmp");
    CHECK(host_make_dir(paths.dir));
    put_bytes(paths.temp, Bytes{'x'});
    CheckpointStore store(paths);
    CHECK(!store.scan().best().has_value());
    std::string err;
    CHECK(!store.read(&err).has_value());
    const Bytes one = fixture_checkpoint(1);
    CHECK(store.write(one, &err));
    CHECK(read_bytes(paths.main) == one && !host_path_exists(paths.temp));

    const SlotPaths both = test_paths("suspend_store_both_corrupt");
    CHECK(host_make_dir(both.dir));
    const Bytes bad_main{'m', 'a', 'i', 'n'}, bad_backup{'b', 'a', 'k'};
    put_bytes(both.main, bad_main);
    put_bytes(both.backup, bad_backup);
    CheckpointStore broken(both);
    CHECK(!broken.scan().best().has_value());
    CHECK(!broken.read(&err).has_value());
    CHECK(read_bytes(both.main) == bad_main && read_bytes(both.backup) == bad_backup); // reads never destroy evidence
}

TEST(suspend_store_quarantine_copy_fallback_and_failure) {
    auto make_state = [](const char* name, SlotPaths& paths, Bytes& corrupted) {
        paths = test_paths(name);
        CheckpointStore prepare(paths);
        CHECK(prepare.write(fixture_checkpoint(1)));
        CHECK(prepare.write(fixture_checkpoint(2)));
        corrupted = corrupt_grcp(fixture_checkpoint(2));
        put_bytes(paths.main, corrupted);
    };

    // Rename refused, copy fallback succeeds: bytes are preserved, then replacement may overwrite the original path.
    SlotPaths paths;
    Bytes corrupted;
    make_state("suspend_store_quarantine_copy", paths, corrupted);
    FileOps copy_ops = race::suspend::host_file_ops();
    auto real_rename = copy_ops.rename_file;
    copy_ops.rename_file = [=](const std::string& from, const std::string& to) {
        if (to.find(".unreadable") != std::string::npos) return false;
        return real_rename(from, to);
    };
    {
        CheckpointStore store(paths, copy_ops);
        std::string err;
        CHECK(store.write(fixture_checkpoint(3), &err));
    }
    std::vector<std::string> kept = names_in(paths.dir, "race.gt3suspend.unreadable");
    CHECK(kept.size() == 1);
    if (!kept.empty()) CHECK(read_bytes(paths.dir + "/" + kept[0]) == corrupted);
    CHECK(read_bytes(paths.main) == fixture_checkpoint(3));
    CHECK(read_bytes(paths.backup) == fixture_checkpoint(1));

    // Rename refused and copy fallback fails: replacement aborts before main is touched and partial evidence copy goes.
    make_state("suspend_store_quarantine_copy_fail", paths, corrupted);
    FileOps fail_ops = race::suspend::host_file_ops();
    auto real_rename2 = fail_ops.rename_file;
    auto real_copy = fail_ops.copy_file;
    auto real_write = fail_ops.write_file;
    fail_ops.rename_file = [=](const std::string& from, const std::string& to) {
        if (to.find(".unreadable") != std::string::npos) return false;
        return real_rename2(from, to);
    };
    fail_ops.copy_file = [=](const std::string& from, const std::string& to) {
        if (to.find(".unreadable") != std::string::npos) {
            real_write(to, ByteSpan(corrupted.data(), corrupted.size() / 2));
            return false;
        }
        return real_copy(from, to);
    };
    {
        CheckpointStore store(paths, fail_ops);
        std::string err;
        CHECK(!store.write(fixture_checkpoint(3), &err));
    }
    CHECK(read_bytes(paths.main) == corrupted);
    CHECK(read_bytes(paths.backup) == fixture_checkpoint(1));
    CHECK(!host_path_exists(paths.temp));
    CHECK(names_in(paths.dir, "race.gt3suspend.unreadable").empty());
}

TEST(suspend_store_corrupt_backup_quarantined_before_backup_reuse) {
    const SlotPaths paths = test_paths("suspend_store_bad_backup");
    const Bytes one = fixture_checkpoint(1), two = fixture_checkpoint(2);
    CheckpointStore prepare(paths);
    CHECK(prepare.write(one));
    const Bytes bad{'b', 'a', 'd'};
    put_bytes(paths.backup, bad);
    CheckpointStore store(paths);
    std::string err;
    CHECK(store.write(two, &err));
    CHECK(read_bytes(paths.main) == two && read_bytes(paths.backup) == one);
    const std::vector<std::string> kept = names_in(paths.dir, "race.gt3suspend.bak.unreadable");
    CHECK(kept.size() == 1);
    if (!kept.empty()) CHECK(read_bytes(paths.dir + "/" + kept[0]) == bad);
}
