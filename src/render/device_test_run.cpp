#include "render/device_test_run.h"

#include "base/config.h"
#include "base/log.h"

#include <SDL3/SDL.h>

namespace gt3r::render::device_test {

Runner::Runner(Search search, std::string file, std::string device, std::string version, Values unsafe, int area_lines,
               Apply apply)
    : search_(std::move(search)), file_(std::move(file)), device_(std::move(device)), version_(std::move(version)),
      unsafe_(std::move(unsafe)), area_lines_(area_lines), apply_(std::move(apply)) {
    // Every mix the search can reach: the best, then each lever on top of the ones before it, at the top and the
    // floor scale (new targets' sizes), then the best again for the clocks.
    const Plan& p = search_.plan();
    Values v = p.best;
    warm_.emplace_back(v, p.top_scale);
    for (const Lever& l : p.levers) {
        bool safe = true;
        for (const auto& [k, val] : unsafe_)
            if (k == l.key && val == l.value) safe = false;
        if (!safe) continue;
        for (auto& [k, val] : v)
            if (k == l.key) val = l.value;
        warm_.emplace_back(v, p.floor_scale);
    }
    warm_.emplace_back(p.best, p.top_scale);
    write(FileState::Status::Running);
    apply_(warm_.front().first, warm_.front().second);
    warm_left_ = kWarmFrames;
}

void Runner::finish() {
    phase_ = Phase::Done;
    const Result& r = result_;
    const FrameStats& f = r.stats;
    if (r.misses_60)
        LOG_INFO("Device test: done in %d samples, %.1f s: 60 fps out of reach; 3D Automatic from %d%% (floor %d%%), "
                 "settling at %d%%, %s-bound",
                 r.samples, double(SDL_GetTicks()) / 1000.0, int(r.scale * 100 + 0.5f), int(r.floor * 100 + 0.5f),
                 int(r.lands * 100 + 0.5f), r.gpu_bound ? "GPU" : "CPU");
    else
        LOG_INFO("Device test: done in %d samples, %.1f s: 3D at %d%% (floor %d%%), %s-bound", r.samples,
                 double(SDL_GetTicks()) / 1000.0, int(r.scale * 100 + 0.5f), int(r.floor * 100 + 0.5f),
                 r.gpu_bound ? "GPU" : "CPU");
    LOG_INFO("Device test: %d frames: frame %.1f ms average, %.1f ms 99th percentile; CPU %.1f / %.1f ms, GPU %.1f / %.1f ms",
             f.frames, f.frame_avg, f.frame_p99, f.cpu_avg, f.cpu_p99, f.gpu_avg, f.gpu_p99);
    for (const auto& [k, v] : r.values) LOG_INFO("Device test: %s = %s", k.c_str(), v.c_str());
    write(FileState::Status::Done);
}

void Runner::stop() {
    if (phase_ == Phase::Done) return;
    LOG_INFO("Device test: stopped at step %d", step_no_);
    phase_ = Phase::Done;
    write(FileState::Status::Failed);
}

void Runner::write(FileState::Status status) {
    FileState s;
    s.status = status;
    s.device = device_;
    s.version = version_;
    s.step = step_no_;
    s.step_what = status == FileState::Status::Running ? (step_no_ == 0 ? "building variants, " + std::to_string(warm_.size()) + " left" : step_.what)
                                                       : std::string();
    if (status == FileState::Status::Running) {
        // A sample that dies names what it changed; while the variants are built, whatever is being built.
        s.step_values = step_no_ == 0 ? (warm_.empty() ? Values{} : changed_values(search_.plan().best, warm_.front().first))
                                      : changed_values(done_values_, step_.values);
        if (step_no_ == 0 && !warm_.empty() && s.step_values.empty()) s.step_values = warm_.front().first;
    }
    s.unsafe = unsafe_;
    s.area_lines = area_lines_;
    if (status == FileState::Status::Done) {
        s.result = result_;
        s.seconds = double(SDL_GetTicks()) / 1000.0;
    }
    IniDocument doc;
    write_file(doc, s);
    if (!doc.save(file_)) LOG_WARN("Device test: cannot write %s", file_.c_str());
}

void Runner::start_step() {
    std::optional<Step> st = search_.next();
    if (!st) {
        // The search is over: a longer run at its choice (where dynamic resolution settles), for the result's frame
        // times.
        result_ = search_.result();
        step_ = {result_.values, result_.lands, "final run at " + std::to_string(int(result_.lands * 100 + 0.5f)) + "%"};
        ++step_no_;
        write(FileState::Status::Running);
        apply_(step_.values, step_.scale);
        sampler_.begin(kDiscard, kFinalFrames, kFinalMinFrames, kFinalMs);
        phase_ = Phase::Final;
        return;
    }
    step_ = *st;
    ++step_no_;
    write(FileState::Status::Running);
    apply_(step_.values, step_.scale);
    sampler_.begin(kDiscard, kFrames, kMinFrames, kSampleMs);
    phase_ = Phase::Sample;
}

bool Runner::frame(double cpu_ms, double gpu_ms) {
    switch (phase_) {
    case Phase::Warm:
        if (--warm_left_ > 0) break;
        warm_.erase(warm_.begin());
        if (warm_.empty()) {
            phase_ = Phase::Clock;
            break;
        }
        write(FileState::Status::Running);
        apply_(warm_.front().first, warm_.front().second);
        warm_left_ = kWarmFrames;
        break;
    case Phase::Clock:
        clock_ms_ += cpu_ms + gpu_ms;
        if (clock_ms_ >= kClockMs) start_step();
        break;
    case Phase::Sample:
        if (sampler_.frame(cpu_ms + extra_cpu_ms_, gpu_ms)) {
            const Sample s = sampler_.sample();
            LOG_INFO("Device test: %s: CPU %.2f ms, GPU %.2f ms", step_.what.c_str(), s.cpu_ms, s.gpu_ms);
            search_.measured(s);
            done_values_ = step_.values;
            start_step();
        }
        break;
    case Phase::Final:
        if (sampler_.frame(cpu_ms + extra_cpu_ms_, gpu_ms)) {
            result_.stats = sampler_.stats(search_.plan().allowance_ms);
            // (the result's frame cost and what limits it: the final run's)
            result_.frame_ms = result_.stats.frame_avg;
            result_.gpu_bound = result_.stats.gpu_avg >= result_.stats.cpu_avg;
            finish();
        }
        break;
    case Phase::Done: break;
    }
    return phase_ == Phase::Done;
}

void Launcher::start(std::vector<std::string> args, std::string file) {
    stop();
    args_ = std::move(args);
    path_ = std::move(file);
    restarts_ = 0;
    // A fresh test: the last one's result goes, the values that failed on this device stay (the copy keeps them).
    if (std::optional<IniDocument> doc = IniDocument::load(path_)) {
        FileState old = read_file(*doc);
        old.status = FileState::Status::None, old.result.reset(), old.step = 0, old.step_values.clear();
        IniDocument out;
        write_file(out, old);
        out.save(path_);
    }
    state_ = launch() ? State::Running : State::Failed;
}

bool Launcher::launch() {
    std::vector<std::string> a = args_;
    a.push_back("--device-test");
    a.push_back(path_);
    file_ = {};
    step_ = -1;
    changed_ms_ = read_ms_ = SDL_GetTicks();
    LOG_INFO("Device test: started%s", restarts_ ? " again" : "");
    return process_.start(a);
}

void Launcher::stop() {
    if (state_ == State::Running) process_.kill();
    state_ = State::Idle;
}

Launcher::State Launcher::poll() {
    if (state_ != State::Running) return state_;
    const unsigned long long now = SDL_GetTicks();
    std::optional<int> ended = process_.poll();
    if (now - read_ms_ >= 100 || ended) {
        read_ms_ = now;
        if (std::optional<IniDocument> doc = IniDocument::load(path_)) file_ = read_file(*doc);
        if (file_.step != step_ || file_.step_what != step_what_) step_ = file_.step, step_what_ = file_.step_what, changed_ms_ = now;
    }
    bool failed = false;
    if (!ended && now - changed_ms_ > kStallMs) {
        LOG_WARN("Device test: no answer for %u s at step %d (%s); ended", kStallMs / 1000, file_.step, file_.step_what.c_str());
        process_.kill();
        failed = true;
    } else if (ended) {
        if (file_.status == FileState::Status::Done) {
            state_ = State::Done;
            LOG_INFO("Device test: finished in %.1f s", file_.seconds);
            return state_;
        }
        LOG_WARN("Device test: ended (code %d) at step %d (%s)", *ended, file_.step, file_.step_what.c_str());
        failed = true;
    }
    if (!failed) return state_;
    // The step's values are unsafe on this device: the next try leaves them out.
    for (const auto& kv : file_.step_values) {
        bool have = false;
        for (const auto& u : file_.unsafe) have = have || u == kv;
        if (!have) file_.unsafe.push_back(kv), LOG_WARN("Device test: %s = %s marked unsafe", kv.first.c_str(), kv.second.c_str());
    }
    const bool none = file_.step_values.empty();
    file_.status = FileState::Status::Failed;
    IniDocument out;
    write_file(out, file_);
    out.save(path_);
    if (!none && restarts_ < kMaxRestarts) {
        ++restarts_;
        state_ = launch() ? State::Running : State::Failed;
    } else {
        state_ = State::Failed;
    }
    return state_;
}

} // namespace gt3r::render::device_test
