#include "race/suspend_saves.h"

#include "base/file.h"

#include <algorithm>
#include <random>

namespace gt3r::race::suspend {
namespace {

u64 run_of(const CheckpointProbe& p) { return p.resume ? p.resume->run_id : 0; }

const CheckpointProbe* best_probe(const SlotScan& scan, SlotSource* source = nullptr) {
    const std::optional<SlotSource> best = scan.best();
    if (!best) return nullptr;
    if (source) *source = *best;
    return *best == SlotSource::Main ? &scan.main : &scan.backup;
}

} // namespace

SlotPaths suspend_slot_paths(const std::string& user_data_dir, const std::string& disc_key, SaveKind kind) {
    if (user_data_dir.empty()) return {};
    const char last = user_data_dir.back();
    std::string dir = user_data_dir + (last == '/' || last == '\\' ? "" : "/") + "suspend";
    if (!disc_key.empty()) dir += "/" + disc_key;
    return slot_paths(dir, kind == SaveKind::Manual ? "race.gt3suspend" : "background.gt3suspend");
}

SuspendSaves::SuspendSaves(const std::string& user_data_dir, const std::string& disc_key, FileOps ops)
    : manual_(suspend_slot_paths(user_data_dir, disc_key, SaveKind::Manual), ops),
      background_(suspend_slot_paths(user_data_dir, disc_key, SaveKind::Background), ops) {}

std::vector<SuspendedRun> SuspendSaves::runs() const {
    std::vector<SuspendedRun> out;
    for (SaveKind kind : {SaveKind::Manual, SaveKind::Background}) {
        SuspendedRun r;
        r.kind = kind;
        const SlotScan scan = store(kind).scan();
        if (const CheckpointProbe* p = best_probe(scan, &r.source); p && p->launch && p->resume && p->identity) {
            r.probe = *p;
            out.push_back(std::move(r));
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const SuspendedRun& a, const SuspendedRun& b) {
        return a.probe.identity->created_unix_seconds > b.probe.identity->created_unix_seconds;
    });
    if (out.size() == 2 && run_of(out[0].probe) && run_of(out[0].probe) == run_of(out[1].probe)) out.pop_back();
    return out;
}

bool SuspendSaves::manual_holds_other(u64 run_id) const {
    const SlotScan scan = manual_.scan();
    const CheckpointProbe* p = best_probe(scan);
    return p && (run_id == 0 || run_of(*p) != run_id);
}

bool SuspendSaves::remove_run(u64 run_id) const {
    bool ok = true;
    for (SaveKind kind : {SaveKind::Manual, SaveKind::Background}) {
        const SlotScan scan = store(kind).scan();
        // (The backup goes with it: the same run a little earlier, or a race the player chose to replace.)
        if (const CheckpointProbe* p = best_probe(scan); p && run_of(*p) == run_id) ok = store(kind).remove() && ok;
    }
    return ok;
}

void SuspendSaves::remove_background_of(u64 run_id) const {
    const SlotScan scan = background_.scan();
    if (const CheckpointProbe* p = best_probe(scan); p && run_of(*p) == run_id) background_.remove();
}

std::string SuspendSaves::stamp() const {
    std::string out;
    for (const SlotPaths* p : {&manual_.paths(), &background_.paths()})
        for (const std::string& f : {p->main, p->backup})
            out += host_path_exists(f) ? std::to_string(host_file_mtime(f).value_or(0)) + ";" : "-;";
    return out;
}

u64 new_run_id() {
    std::random_device random;
    u64 id = 0;
    while (id == 0) id = u64(random()) << 32 | u64(random());
    return id;
}

} // namespace gt3r::race::suspend
