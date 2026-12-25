#include "render/device_test_run.h"

#include "base/config.h"
#include "base/file.h"
#include "base/log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>

namespace gt3r::render::device_test {

namespace {
int percent(double s) { return int(s * 100 + 0.5); }
} // namespace

Runner::Runner(Search search, std::string file, std::string device, std::string version, Values unsafe, Apply apply)
    : search_(std::move(search)), file_(std::move(file)), device_(std::move(device)), version_(std::move(version)),
      unsafe_(std::move(unsafe)), apply_(std::move(apply)), scale_(search_.plan().scale) {
    // Warm the ordinary settings alone and together, then return to the best mix for the clocks. Keep visible
    // last-resort effects in place until we actually need to measure the tradeoff.
    const Plan& p = search_.plan();
    // The search has already replaced any unsafe best values. Warm only the actual starting mix.
    const Values best = search_.result().values;
    Values all = best;
    warm_.push_back(best);
    for (const Lever& l : p.levers) {
        if (p.run.mode == Mode::Current) break;
        if (l.last_resort) continue;
        bool safe = true;
        for (const auto& [k, val] : unsafe_) safe = safe && !(k == l.key && val == l.value);
        if (!safe) continue;
        warm_.push_back(with_values(best, {{l.key, l.value}}));
        all = with_values(all, {{l.key, l.value}});
    }
    if (warm_.size() > 1) warm_.push_back(all), warm_.push_back(best);
    write(FileState::Status::Running);
    apply_(warm_.front(), scale_, false, false);
    warm_left_ = kWarmFrames;
}

double Runner::now_ms() const { return clock_ ? clock_() : double(SDL_GetTicksNS()) / 1e6; }

void Runner::finish() {
    phase_ = Phase::Done;
    const Result& r = result_;
    const FrameStats& f = r.stats;
    if (r.run.mode == Mode::Recommend)
        LOG_INFO("Device test: search %.1f s (%d blocks, %d runs of the section)", search_ms_ / 1000, r.samples, search_passes_);
    LOG_INFO("Device test: done in %.1f s, %d final passes%s; 3D at %d%%, %s-bound%s",
             double(SDL_GetTicks()) / 1000.0, r.passes, r.varied ? ", still varying" : "", percent(r.ran_scale), r.gpu_bound ? "GPU" : "CPU",
             r.misses_60 ? ", 60 fps not reached" : "");
    LOG_INFO("Device test: %d frames: frame %.1f ms average, %.1f ms 99th percentile; CPU %.1f / %.1f ms, GPU %.1f / %.1f ms",
             f.frames, f.frame_avg, f.frame_p99, f.cpu_avg, f.cpu_p99, f.gpu_avg, f.gpu_p99);
    for (const auto& [k, v] : r.values) LOG_INFO("Device test: %s = %s", k.c_str(), v.c_str());
    write(FileState::Status::Done);
}

void Runner::stop() {
    if (phase_ == Phase::Done) return;
    LOG_INFO("Device test: stopped at step %d", step_no_);
    phase_ = Phase::Done;
    write(FileState::Status::Stopped);
}

void Runner::write(FileState::Status status) {
    FileState s;
    s.status = status;
    s.device = device_;
    s.version = version_;
    s.step = step_no_;
    if (status == FileState::Status::Running) {
        s.step_what = step_no_ == 0 ? "building variants, " + std::to_string(warm_.size()) + " left" : step_.what;
        // A block that dies names what it changed; while the variants are built, whatever is being built.
        s.step_values = step_no_ == 0 ? (warm_.empty() ? Values{} : changed_values(search_.plan().best, warm_.front()))
                                      : changed_values(done_values_, step_.values);
        if (step_no_ == 0 && !warm_.empty() && s.step_values.empty()) s.step_values = warm_.front();
    }
    s.unsafe = unsafe_;
    if (status == FileState::Status::Done) {
        s.result = result_;
        s.seconds = double(SDL_GetTicks()) / 1000.0;
    }
    IniDocument doc;
    write_file(doc, s);
    if (!doc.save(file_)) LOG_WARN("Device test: cannot write %s", file_.c_str());
}

// The frames from the next on are the block's (a trial's from the first that draws it).
void Runner::start_block() {
    first_ = waiting_ ? UINT64_MAX : serial_ + 1;
    step_start_ = now_ms();
    traced_ = frames_ = 0;
    sent_ = 0, sent_ms_ = 0, ahead_.reset();
    pending_.clear();
}

// Enough frames of a lever's block sent: the block that follows unless this one settles the lever starts with the next.
void Runner::switch_ahead() {
    if (ahead_ || !sampler_.enough(sent_ - sampler_.discards(), sent_ms_)) return;
    ahead_ = search_.ahead();
    if (!ahead_) return;
    ahead_first_ = serial_ + 1;
    sent_ = 0, sent_ms_ = 0;
    apply_(ahead_->values, scale_, false, false);
}

void Runner::start_step() {
    std::optional<Step> st = search_.next();
    if (!st) return start_final();
    const bool same = step_no_ > 0 && st->values == step_.values && phase_ == Phase::Sample;
    step_ = *st;
    ++step_no_;
    if (!same) write(FileState::Status::Running); // (a change could be the one that fails)
    // (already on its way: switch_ahead)
    const bool going = ahead_ && !step_.absolute && ahead_->values == step_.values;
    if (!going) apply_(step_.values, scale_, false, false);
    if (step_.absolute) sampler_.begin(kLongDiscard, kLongFrames, kLongMinMs, kLongMaxMs);
    else sampler_.begin(kDiscard, kFrames, kMinMs, kMaxMs);
    phase_ = Phase::Sample;
    waiting_ = step_.trial && drawn_;
    if (!going) return start_block();
    first_ = ahead_first_, step_start_ = now_ms();
    ahead_.reset();
}

void Runner::back_to_start() {
    if (rewind_) rewind_();
}

// The search is over: the section as the game runs it at the choice, once the dynamic scale has settled.
void Runner::start_final() {
    const double now = now_ms();
    search_ms_ += now - search_start_;
    Result next = search_.result();
    if (result_.low_floor && result_.stats.frames > 0) {
        // We already ran the full section at this floor. A rejected last-resort lever needs no repeat passes.
        result_.samples = next.samples;
        if (result_.values == next.values) return finish();
        before_last_resort_ = std::move(result_);
    }
    result_ = std::move(next);
    passes_ = {};
    step_ = {result_.values, "the chosen settings"};
    ++step_no_;
    write(FileState::Status::Running);
    apply_(step_.values, scale_, true, result_.low_floor);
    phase_ = Phase::Settle;
    first_ = UINT64_MAX, waiting_ = false, pending_.clear();
    settle_scale_ = dynamic_ ? dynamic_() : 0;
    settle_start_ = settled_since_ = now;
    if (!dynamic_) start_pass();
}

void Runner::start_pass() {
    back_to_start();
    step_.what = "final pass " + std::to_string(passes_.count() + 1);
    ++step_no_;
    done_values_ = step_.values;
    write(FileState::Status::Running);
    // (as many frames as the section gives: it ends the pass)
    sampler_.begin(kLongDiscard, INT32_MAX, 0, 1e12);
    scale_sum_ = 0, scale_frames_ = 0;
    halves_.assign(size_t(kSectionSteps / 30), {0, 0});
    phase_ = Phase::Pass;
    start_block();
}

void Runner::end_pass() {
    const Plan& plan = search_.plan();
    const FrameStats s = sampler_.stats(plan.allowance_ms, plan.frame_ms());
    const float scale = scale_frames_ ? float(scale_sum_ / scale_frames_) : plan.scale;
    // (how even the section's load is: each half second's average frame)
    std::string halves;
    for (const auto& [ms, n] : halves_) {
        char b[16];
        std::snprintf(b, sizeof b, " %.1f", n ? ms / n : 0.0);
        halves += b;
    }
    LOG_INFO("Device test: final pass %d at %d%%: frame %.2f ms average, %.2f ms 99th percentile; CPU %.2f ms, GPU %.2f ms; "
             "by half seconds%s",
             passes_.count() + 1, percent(scale), s.frame_avg, s.frame_p99, s.cpu_avg, s.gpu_avg, halves.c_str());
    if (result_.trial >= 0 && drawn_) LOG_INFO("Device test: %s drawn in %d of %d frames", result_.trials[size_t(result_.trial)].what.c_str(), traced_, frames_);
    const Passes::State state = passes_.add(s, scale);
    if (state == Passes::State::More) return start_pass();
    const auto [stats, ran] = passes_.result();
    result_.stats = stats, result_.ran_scale = ran;
    result_.passes = passes_.count(), result_.varied = state == Passes::State::Varied;
    result_.misses_60 = !Passes::holds(stats, plan.frame_ms());
    result_.frame_ms = stats.frame_avg;
    result_.gpu_bound = stats.gpu_avg >= stats.cpu_avg;
    if (before_last_resort_ && result_.misses_60 && stats.frame_avg > before_last_resort_->frame_ms * (1 - plan.saving)) {
        LOG_INFO("Device test: full passes %.2f vs %.2f ms, keeping the previous settings", stats.frame_avg,
                 before_last_resort_->frame_ms);
        result_ = std::move(*before_last_resort_);
        return finish();
    }
    if (result_.misses_60 && search_.final_missed()) {
        // Only after the lowest permitted resolution has had a chance. Compare the next setting at that same size.
        if (result_.low_floor && dynamic_) scale_ = dynamic_();
        LOG_INFO("Device test: 60 fps not held: %s at %d%%", search_.next() ? "testing another setting" : "allowing a lower resolution",
                 percent(scale_));
        search_start_ = now_ms();
        back_to_start();
        search_.interrupted();
        return start_step();
    }
    finish();
}

void Runner::frame_done(const Frame& f, double gpu_ms) {
    if (phase_ == Phase::Pass) {
        if (f.place > kLeadSteps + kSectionSteps) return end_pass();
        sampler_.frame(f.pass_cpu_ms, gpu_ms, f.elapsed_ms);
        scale_sum_ += f.scale, ++scale_frames_;
        auto& [ms, n] = halves_[size_t(std::clamp((f.place - kLeadSteps - 1) / 30, 0, int(halves_.size()) - 1))];
        ms += std::max(f.pass_cpu_ms, gpu_ms) + search_.plan().allowance_ms, ++n;
        return;
    }
    if (phase_ != Phase::Sample || !sampler_.frame(f.cpu_ms, gpu_ms, f.elapsed_ms)) return;
    const Sample s = sampler_.sample();
    if (step_.trial && drawn_)
        LOG_INFO("Device test: %s: CPU %.2f ms, GPU %.2f ms (drawn in %d of %d frames)", step_.what.c_str(), s.cpu_ms, s.gpu_ms,
                 traced_, frames_);
    else LOG_INFO("Device test: %s: CPU %.2f ms, GPU %.2f ms", step_.what.c_str(), s.cpu_ms, s.gpu_ms);
    search_.measured(s);
    done_values_ = step_.values;
    start_step();
}

bool Runner::frame(uint64_t serial, double cpu_ms, const RaceTime& race) {
    serial_ = serial;
    const double now = now_ms();
    const double elapsed = last_frame_ >= 0 ? now - last_frame_ : 0;
    last_frame_ = now;
    race_ms_ += race.ms, race_steps_ += race.steps;
    const double step_ms = race_steps_ ? race_ms_ / double(race_steps_) : 0;
    const bool over = race.place > kLeadSteps + kSectionSteps; // (the section is behind)
    switch (phase_) {
    case Phase::Warm:
        if (--warm_left_ > 0) break;
        warm_.erase(warm_.begin());
        if (warm_.empty()) {
            phase_ = Phase::Clock;
            clock_start_ = now;
            break;
        }
        write(FileState::Status::Running);
        apply_(warm_.front(), scale_, false, false);
        warm_left_ = kWarmFrames;
        break;
    case Phase::Clock:
        // (the section starts where it starts: a fast device waits for the race to get there)
        if (now - clock_start_ < kClockMs || race.place < kLeadSteps) break;
        if (search_.plan().run.mode == Mode::Current && drawn_ && !drawn_()) {
            if (now - clock_start_ >= kTrialWaitMs) {
                LOG_WARN("Device test: current settings not ready in time, no measurement");
                phase_ = Phase::Done;
                write(FileState::Status::Failed);
            } else if (over) back_to_start();
            break;
        }
        search_start_ = now;
        start_step();
        break;
    case Phase::Sample: {
        if (over) { // the section again, the search where it was; a block cut short is taken again
            ++search_passes_;
            back_to_start();
            search_.interrupted();
            ahead_.reset();
            if (waiting_) break;
            start_step();
            break;
        }
        const bool drew = step_.trial && drawn_ && drawn_();
        if (waiting_) {
            if (drew) {
                waiting_ = false, first_ = serial + 1; // (the block's dropped frames from the next on)
                LOG_INFO("Device test: %s drawn after %.0f ms", step_.what.c_str(), now - step_start_);
            } else if (now - step_start_ > kTrialWaitMs) {
                LOG_WARN("Device test: %s not drawn after %.0f s: not measured", step_.what.c_str(), kTrialWaitMs / 1000);
                waiting_ = false;
                search_.not_drawn();
                done_values_ = step_.values;
                start_step();
            }
            break;
        }
        if (serial < first_) break;
        if (step_.trial && drawn_) traced_ += drew ? 1 : 0, ++frames_;
        pending_.push_back({serial, cpu_ms - race.ms + step_ms, 0, elapsed, 0, race.place});
        if (++sent_ > sampler_.discards()) sent_ms_ += elapsed;
        switch_ahead();
        break;
    }
    case Phase::Settle: {
        const float s = dynamic_();
        if (s != settle_scale_) settle_scale_ = s, settled_since_ = now;
        // Even the floor can be a one-second probe. Give the controller time to reject it on a CPU-bound device.
        if (now - settled_since_ >= kSettledMs || now - settle_start_ >= kSettleMostMs) {
            LOG_INFO("Device test: dynamic resolution at %d%% after %.1f s", percent(s), (now - settle_start_) / 1000);
            start_pass();
        } else if (over) back_to_start();
        break;
    }
    case Phase::Pass: {
        if (serial < first_) break;
        if (result_.trial >= 0 && drawn_) traced_ += drawn_() ? 1 : 0, ++frames_;
        pending_.push_back({serial, 0, cpu_ms + (race.steps ? 0 : step_ms), elapsed, dynamic_ ? dynamic_() : search_.plan().scale, race.place});
        break;
    }
    case Phase::Done: break;
    }
    return phase_ == Phase::Done;
}

void Runner::gpu_time(uint64_t serial, double gpu_ms) {
    if (phase_ != Phase::Sample && phase_ != Phase::Pass) return;
    // (frames of an earlier block, still in flight when it ended, are dropped with their CPU times)
    while (!pending_.empty() && pending_.front().serial < serial) pending_.pop_front();
    if (pending_.empty() || pending_.front().serial != serial) return;
    const Frame f = pending_.front();
    pending_.pop_front();
    if (f.serial >= first_) frame_done(f, gpu_ms);
}

void Launcher::start(std::vector<std::string> args, std::string file, Mode mode) {
    stop();
    args_ = std::move(args);
    mode_ = mode;
    if (mode_ == Mode::Current) args_.push_back("--device-test-current");
    result_path_ = std::move(file);
    path_ = result_path_ + ".pending";
    restarts_ = 0;
    // Keep the last complete result on cancel, a lost GPU or a failed launch. Carry forward failed values, including
    // any recorded by an unfinished attempt.
    FileState seed;
    if (mode == Mode::Recommend) {
        for (const std::string* source : {&result_path_, &path_}) {
            if (const auto doc = IniDocument::load(*source)) {
                const FileState old = read_file(*doc);
                if (old.unsafe.empty()) continue;
                seed.device = old.device;
                seed.unsafe = old.unsafe;
            }
        }
    }
    IniDocument out;
    write_file(out, seed);
    if (!out.save(path_)) {
        state_ = State::Failed;
        return;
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
    // The player stopped it: no value is to blame, and it does not start again.
    if (file_.status == FileState::Status::Stopped && (ended || now - changed_ms_ > kStallMs)) {
        if (!ended) process_.kill();
        LOG_INFO("Device test: stopped by the player");
        return state_ = State::Stopped;
    }
    bool failed = false;
    if (!ended && now - changed_ms_ > kStallMs) {
        LOG_WARN("Device test: no answer for %u s at step %d (%s); ended", kStallMs / 1000, file_.step, file_.step_what.c_str());
        process_.kill();
        failed = true;
    } else if (ended) {
        if (file_.status == FileState::Status::Done && file_.result && file_.result->run.mode == mode_) {
            if (!host_rename(path_, result_path_)) {
                LOG_WARN("Device test: cannot save %s", result_path_.c_str());
                return state_ = State::Failed;
            }
            state_ = State::Done;
            LOG_INFO("Device test: finished in %.1f s", file_.seconds);
            return state_;
        }
        LOG_WARN("Device test: ended (code %d) at step %d (%s)", *ended, file_.step, file_.step_what.c_str());
        failed = true;
    }
    if (!failed) return state_;
    // A measurement never changes settings to recover from a failure.
    if (mode_ == Mode::Current) return state_ = State::Failed;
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
