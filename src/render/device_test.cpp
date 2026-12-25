#include "render/device_test.h"

#include "base/config.h"
#include "platform/render_scale.h"
#include "render/dynamic_scale.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <tuple>

namespace gt3r::render::device_test {

namespace {

// The mean without the fastest and the slowest fifth.
double middle_mean(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    const size_t cut = v.size() / 5;
    double sum = 0;
    for (size_t i = cut; i < v.size() - cut; ++i) sum += v[i];
    return sum / double(v.size() - 2 * cut);
}

std::string join(const Values& v) {
    std::string s;
    for (const auto& [k, val] : v) {
        if (!s.empty()) s += ';';
        s += k + '=' + val;
    }
    return s;
}

Values split_values(const std::string& s) {
    Values out;
    for (std::string_view part : split(s, ';')) {
        part = trim(part);
        const size_t eq = part.find('=');
        if (eq == std::string_view::npos || eq == 0) continue;
        out.emplace_back(std::string(trim(part.substr(0, eq))), std::string(trim(part.substr(eq + 1))));
    }
    return out;
}

std::string number(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    return b;
}

double to_number(const std::optional<std::string>& s, double fallback) {
    if (!s || s->empty()) return fallback;
    char* end = nullptr;
    const double v = std::strtod(s->c_str(), &end);
    return end != s->c_str() && std::isfinite(v) ? v : fallback;
}

const char* status_word(FileState::Status s) {
    switch (s) {
    case FileState::Status::Running: return "running";
    case FileState::Status::Done: return "done";
    case FileState::Status::Failed: return "failed";
    case FileState::Status::Stopped: return "stopped";
    case FileState::Status::None: break;
    }
    return "none";
}

int percent(float s) { return int(std::lround(double(s) * 100)); }

} // namespace

Verdict judge(const std::vector<Sample>& savings, bool cpu, double cutoff) {
    if (savings.empty()) return Verdict::Close;
    const auto middle = [&](double Sample::*part) {
        std::vector<double> v;
        for (const Sample& s : savings) v.push_back(s.*part);
        return middle_mean(std::move(v));
    };
    const double best = cpu ? std::max(middle(&Sample::gpu_ms), middle(&Sample::cpu_ms)) : middle(&Sample::gpu_ms);
    const double margin = int(savings.size()) >= kMaxPairs ? 0 : 0.06 / std::sqrt(double(savings.size()));
    if (best >= cutoff + margin) return Verdict::Helps;
    if (best < cutoff - margin || int(savings.size()) >= kMaxPairs) return Verdict::Not;
    return Verdict::Close;
}

Search::Search(Plan plan, Values unsafe_values) : plan_(std::move(plan)), unsafe_(std::move(unsafe_values)) {
    applied_.assign(plan_.levers.size(), false);
    tried_.assign(plan_.levers.size(), false);
    if (plan_.run.mode == Mode::Current) {
        phase_ = Phase::Done;
        return;
    }
    for (size_t i = 0; i < plan_.levers.size(); ++i)
        if (is_unsafe(plan_.levers[i].key, plan_.levers[i].value)) tried_[i] = true;
    // A best value that failed: the setting starts at its first safe lever.
    for (const auto& [key, value] : plan_.best) {
        if (!is_unsafe(key, value)) continue;
        for (size_t i = 0; i < plan_.levers.size(); ++i) {
            if (plan_.levers[i].key != key || tried_[i]) continue;
            applied_[i] = tried_[i] = true;
            break;
        }
    }
}

bool Search::is_unsafe(const std::string& key, const std::string& value) const {
    for (const auto& [k, v] : unsafe_)
        if (k == key && v == value) return true;
    return false;
}

Values Search::values_for(const std::vector<bool>& applied) const {
    Values v = plan_.best;
    for (size_t i = 0; i < plan_.levers.size(); ++i) {
        if (!applied[i]) continue;
        for (auto& [k, val] : v)
            if (k == plan_.levers[i].key) val = plan_.levers[i].value;
    }
    return v;
}

double Search::cost(const Sample& s) const { return std::max(s.cpu_ms, s.gpu_ms) + plan_.allowance_ms; }

void Search::next_trial() {
    // (a trial with a value that failed on this device is passed over)
    for (; trial_ < plan_.trials.size(); ++trial_) {
        bool safe = true;
        for (const auto& [k, v] : plan_.trials[trial_].values) safe = safe && !is_unsafe(k, v);
        if (safe) {
            phase_ = Phase::Trial;
            return;
        }
    }
    phase_ = Phase::Done;
}

void Search::not_drawn() {
    if (phase_ != Phase::Trial) return;
    ++samples_;
    TrialResult tr{plan_.trials[trial_].what, {}, false};
    tr.drawn = false;
    trials_.push_back(tr);
    ++trial_;
    next_trial();
}

bool Search::next_lever() {
    // While the CPU misses the target, the levers that save CPU time come first.
    const bool cpu_limited = mix_.cpu_ms + plan_.allowance_ms > plan_.target_ms;
    for (int pass = cpu_limited ? 0 : 1; pass < 2; ++pass)
        for (size_t i = 0; i < plan_.levers.size(); ++i) {
            const Lever& l = plan_.levers[i];
            if (tried_[i] || (pass == 0 && !l.cpu) || (l.last_resort && !low_floor_)) continue;
            // (a setting already lowered further: no step down any more)
            bool superseded = false;
            for (size_t j = i + 1; j < plan_.levers.size(); ++j)
                superseded = superseded || (applied_[j] && plan_.levers[j].key == plan_.levers[i].key);
            if (superseded) {
                tried_[i] = true;
                continue;
            }
            lever_ = i;
            return true;
        }
    return false;
}

void Search::levers() {
    savings_.clear(), with_.reset();
    if (next_lever()) phase_ = Phase::Levers;
    else low_floor_ = true, phase_ = Phase::Done; // allow the lower floor before any last-resort comparisons
}

Step Search::lever_step(bool with) const {
    Step st;
    std::vector<bool> a = applied_;
    a[lever_] = with;
    st.values = values_for(a);
    st.what = (with ? "" : "without ") + plan_.levers[lever_].key + " " + plan_.levers[lever_].value;
    return st;
}

std::optional<Step> Search::ahead() const {
    if (phase_ != Phase::Levers) return std::nullopt;
    return lever_step(!(before_ && !with_));
}

std::optional<Step> Search::next() const {
    Step st;
    switch (phase_) {
    case Phase::Top:
        st.values = values_for(applied_);
        st.what = "best";
        st.absolute = true;
        return st;
    case Phase::Trial:
        st.values = with_values(values_for(applied_), plan_.trials[trial_].values);
        st.what = plan_.trials[trial_].what;
        st.trial = st.absolute = true;
        return st;
    case Phase::Levers: {
        // (the mix first, then in turns: with the lever, without it, ...)
        return lever_step(before_ && !with_);
    }
    case Phase::Done: break;
    }
    return std::nullopt;
}

void Search::interrupted() { before_.reset(), with_.reset(); }

void Search::measured(const Sample& smp) {
    ++samples_;
    switch (phase_) {
    case Phase::Top:
        top_ = mix_ = smp;
        if (cost(smp) <= plan_.target_ms) { // full quality holds the target
            next_trial();
            break;
        }
        before_ = smp;
        levers();
        break;
    case Phase::Trial: {
        const Trial& t = plan_.trials[trial_];
        trials_.push_back({t.what, smp, cost(smp) <= plan_.target_ms});
        if (trials_.back().held) { // the most demanding that holds: kept
            kept_ = int(trials_.size()) - 1;
            trial_values_ = t.values;
            phase_ = Phase::Done;
            break;
        }
        ++trial_;
        next_trial();
        break;
    }
    case Phase::Levers: {
        if (before_ && !with_) {
            with_ = smp;
            break;
        }
        mix_ = smp;
        if (with_) { // a block with the lever between two without it
            const auto saved = [](double a, double b, double with) { return a + b > 1e-9 ? 1 - 2 * with / (a + b) : 0.0; };
            // A visible compromise must improve the frame. Less CPU work alone can leave a GPU-bound frame unchanged.
            if (plan_.levers[lever_].last_resort)
                savings_.push_back({0, saved(cost(*before_), cost(smp), cost(*with_))});
            else
                savings_.push_back({saved(before_->cpu_ms, smp.cpu_ms, with_->cpu_ms), saved(before_->gpu_ms, smp.gpu_ms, with_->gpu_ms)});
        }
        before_ = smp;
        const std::optional<Sample> with = std::exchange(with_, std::nullopt);
        const Lever& lever = plan_.levers[lever_];
        // Five comparisons let middle_mean discard a single anomalously fast or slow block.
        if (lever.last_resort && savings_.size() < 5) break;
        const Verdict v = judge(savings_, lever.cpu && !lever.last_resort, plan_.saving);
        if (v == Verdict::Close) break;
        tried_[lever_] = true;
        if (v == Verdict::Helps) {
            applied_[lever_] = true;
            before_.reset(); // (the blocks to come are compared with the new mix)
            if (with) mix_ = *with;
            if (cost(mix_) <= plan_.target_ms) {
                savings_.clear();
                phase_ = Phase::Done;
                break;
            }
        }
        levers();
        break;
    }
    case Phase::Done: break;
    }
}

bool Search::final_missed() {
    if (plan_.run.mode == Mode::Current) return false;
    if (phase_ != Phase::Done) return true;
    if (kept_ >= 0) {
        trials_[size_t(kept_)].held = false;
        kept_ = -1, trial_values_.clear();
        ++trial_;
        next_trial();
        return true;
    }
    const bool at_floor = low_floor_;
    interrupted();
    levers();
    return !at_floor || phase_ == Phase::Levers;
}

Result Search::result() const {
    Result r;
    r.run = plan_.run;
    r.values = with_values(values_for(applied_), trial_values_);
    r.low_floor = low_floor_;
    r.ran_scale = r.top_scale = plan_.scale;
    r.samples = samples_;
    r.top = top_;
    r.trials = trials_, r.trial = kept_;
    return r;
}

void Sampler::begin(int discard, int frames, double min_ms, double max_ms) {
    discard_ = discards_ = discard, frames_ = frames, min_ms_ = min_ms, max_ms_ = max_ms, elapsed_ = 0;
    cpu_.clear(), gpu_.clear();
}

bool Sampler::frame(double cpu_ms, double gpu_ms, double elapsed_ms) {
    if (discard_ > 0) {
        --discard_;
        return false;
    }
    cpu_.push_back(cpu_ms), gpu_.push_back(gpu_ms);
    elapsed_ += elapsed_ms;
    return enough(int(cpu_.size()), elapsed_);
}

Sample Sampler::sample() const { return {middle_mean(cpu_), middle_mean(gpu_)}; }

namespace {
// The average and the 99th percentile (nearest rank) of `v`.
std::pair<double, double> avg_p99(std::vector<double> v) {
    if (v.empty()) return {0, 0};
    double sum = 0;
    for (double x : v) sum += x;
    std::sort(v.begin(), v.end());
    const size_t rank = size_t(std::ceil(0.99 * double(v.size())));
    return {sum / double(v.size()), v[std::min(v.size(), std::max<size_t>(rank, 1)) - 1]};
}
} // namespace

FrameStats Sampler::stats(double allowance_ms, double frame_ms) const {
    FrameStats s;
    s.frames = int(cpu_.size());
    std::vector<double> frame(cpu_.size());
    int late = 0;
    for (size_t i = 0; i < cpu_.size(); ++i) {
        frame[i] = std::max(cpu_[i], gpu_[i]) + allowance_ms;
        late += frame[i] > frame_ms * 1.1;
    }
    s.late = s.frames ? double(late) / s.frames : 0;
    std::tie(s.frame_avg, s.frame_p99) = avg_p99(frame);
    std::tie(s.cpu_avg, s.cpu_p99) = avg_p99(cpu_);
    std::tie(s.gpu_avg, s.gpu_p99) = avg_p99(gpu_);
    return s;
}

Passes::State Passes::add(const FrameStats& s, float scale) {
    passes_.emplace_back(s, scale);
    if (passes_.size() >= 2) {
        const FrameStats& was = passes_[passes_.size() - 2].first;
        const auto near = [](double a, double b, double share, double ms) { return std::fabs(a - b) <= std::max(ms, share * std::max(a, b)); };
        if (near(was.frame_avg, s.frame_avg, kAvgShare, kAvgMs) && near(was.frame_p99, s.frame_p99, kP99Share, kP99Ms)) return State::Stable;
    }
    return count() >= kMost ? State::Varied : State::More;
}

std::pair<FrameStats, float> Passes::result() const {
    if (passes_.empty()) return {};
    const auto& [b, b_scale] = passes_.back();
    if (passes_.size() < 2) return {b, b_scale};
    const auto& [a, a_scale] = passes_[passes_.size() - 2];
    if (b.frame_avg > a.frame_avg * 1.01 || a.frames + b.frames == 0) return {b, b_scale};
    const double w = double(a.frames) / double(a.frames + b.frames);
    const auto avg = [w](double x, double y) { return x * w + y * (1 - w); };
    FrameStats s;
    s.frames = a.frames + b.frames;
    s.frame_avg = avg(a.frame_avg, b.frame_avg), s.frame_p99 = std::max(a.frame_p99, b.frame_p99);
    s.cpu_avg = avg(a.cpu_avg, b.cpu_avg), s.cpu_p99 = std::max(a.cpu_p99, b.cpu_p99);
    s.gpu_avg = avg(a.gpu_avg, b.gpu_avg), s.gpu_p99 = std::max(a.gpu_p99, b.gpu_p99);
    s.late = avg(a.late, b.late);
    return {s, float(avg(a_scale, b_scale))};
}

bool Passes::holds(const FrameStats& s, double frame_ms) { return s.frame_avg <= frame_ms && s.late <= 0.1; }

FileState read_file(const IniDocument& doc) {
    FileState s;
    const std::string st = to_lower(doc.get("device_test", "status").value_or(""));
    if (st == "running") s.status = FileState::Status::Running;
    else if (st == "done") s.status = FileState::Status::Done;
    else if (st == "failed") s.status = FileState::Status::Failed;
    else if (st == "stopped") s.status = FileState::Status::Stopped;
    s.device = doc.get("device_test", "device").value_or("");
    s.version = doc.get("device_test", "version").value_or("");
    s.step = int(to_number(doc.get("device_test", "step"), 0));
    s.step_what = doc.get("device_test", "step_what").value_or("");
    s.step_values = split_values(doc.get("device_test", "step_values").value_or(""));
    s.seconds = to_number(doc.get("device_test", "seconds"), 0);
    if (const IniDocument::Section* u = doc.find("unsafe"))
        for (const auto& [k, v] : u->entries) s.unsafe.emplace_back(k, v);
    if (s.status == FileState::Status::Done) {
        Result r;
        if (doc.get("device_test", "mode") == "current") r.run.mode = Mode::Current;
        r.run.width = int(to_number(doc.get("device_test", "width"), 0));
        r.run.height = int(to_number(doc.get("device_test", "height"), 0));
        r.run.dynamic = doc.get("device_test", "dynamic_resolution") == "on";
        if (const IniDocument::Section* v = doc.find("values"))
            for (const auto& [k, val] : v->entries) r.values.emplace_back(k, val);
        // (older files: below_60, their 30 frames a second target; lands, the 3D scale of their last run; no low_floor,
        // which a miss stood for. Their own start and lowest scales are not used.)
        r.misses_60 = doc.get("device_test", "misses_60").value_or(doc.get("device_test", "below_60").value_or("0")) == "1";
        r.low_floor = doc.get("device_test", "low_floor").value_or(r.misses_60 ? "1" : "0") == "1";
        r.ran_scale = float(to_number(doc.get("device_test", "ran_scale"), to_number(doc.get("device_test", "lands"), 1)));
        r.passes = int(to_number(doc.get("device_test", "passes"), 0));
        r.varied = doc.get("device_test", "varied").value_or("0") == "1";
        r.gpu_bound = doc.get("device_test", "gpu_bound").value_or("1") == "1";
        r.frame_ms = to_number(doc.get("device_test", "frame_ms"), 0);
        r.samples = int(to_number(doc.get("device_test", "samples"), 0));
        const auto num = [&](const char* key) { return to_number(doc.get("result", key), 0); };
        r.stats.frames = int(num("frames"));
        r.stats.frame_avg = num("frame_avg_ms"), r.stats.frame_p99 = num("frame_p99_ms");
        r.stats.cpu_avg = num("cpu_avg_ms"), r.stats.cpu_p99 = num("cpu_p99_ms");
        r.stats.gpu_avg = num("gpu_avg_ms"), r.stats.gpu_p99 = num("gpu_p99_ms");
        r.top = {num("top_cpu_ms"), num("top_gpu_ms")};
        r.top_scale = float(to_number(doc.get("result", "top_scale"), 1));
        const int trials = int(to_number(doc.get("result", "trials"), 0));
        for (int i = 0; i < trials && i < 16; ++i) {
            const std::string k = "trial" + std::to_string(i) + "_";
            TrialResult t;
            t.what = doc.get("result", k + "what").value_or("");
            t.sample = {num((k + "cpu_ms").c_str()), num((k + "gpu_ms").c_str())};
            t.held = doc.get("result", k + "held").value_or("0") == "1";
            t.drawn = doc.get("result", k + "drawn").value_or("1") == "1";
            r.trials.push_back(t);
        }
        r.trial = int(to_number(doc.get("result", "trial"), -1));
        if (r.trial >= int(r.trials.size())) r.trial = -1;
        s.result = r;
    }
    return s;
}

void write_file(IniDocument& doc, const FileState& s) {
    doc = IniDocument{};
    doc.set("device_test", "status", status_word(s.status));
    doc.set("device_test", "device", s.device);
    doc.set("device_test", "version", s.version);
    doc.set("device_test", "step", std::to_string(s.step));
    if (!s.step_what.empty()) doc.set("device_test", "step_what", s.step_what);
    if (!s.step_values.empty()) doc.set("device_test", "step_values", join(s.step_values));
    if (s.seconds > 0) doc.set("device_test", "seconds", number(s.seconds));
    if (s.result) {
        const Result& r = *s.result;
        doc.set("device_test", "mode", r.run.mode == Mode::Current ? "current" : "recommend");
        doc.set("device_test", "width", std::to_string(r.run.width));
        doc.set("device_test", "height", std::to_string(r.run.height));
        doc.set("device_test", "dynamic_resolution", r.run.dynamic ? "on" : "off");
        doc.set("device_test", "misses_60", r.misses_60 ? "1" : "0");
        doc.set("device_test", "low_floor", r.low_floor ? "1" : "0");
        doc.set("device_test", "ran_scale", number(r.ran_scale));
        doc.set("device_test", "passes", std::to_string(r.passes));
        if (r.varied) doc.set("device_test", "varied", "1");
        doc.set("device_test", "gpu_bound", r.gpu_bound ? "1" : "0");
        doc.set("device_test", "frame_ms", number(r.frame_ms));
        doc.set("device_test", "samples", std::to_string(r.samples));
        IniDocument::Section& v = doc.get_or_add("values");
        for (const auto& [k, val] : r.values) v.entries.emplace_back(k, val);
        // The frames at the chosen settings, and every setting at its best at the top scale.
        if (r.stats.frames > 0) {
            doc.set("result", "frames", std::to_string(r.stats.frames));
            doc.set("result", "frame_avg_ms", number(r.stats.frame_avg));
            doc.set("result", "frame_p99_ms", number(r.stats.frame_p99));
            doc.set("result", "cpu_avg_ms", number(r.stats.cpu_avg));
            doc.set("result", "cpu_p99_ms", number(r.stats.cpu_p99));
            doc.set("result", "gpu_avg_ms", number(r.stats.gpu_avg));
            doc.set("result", "gpu_p99_ms", number(r.stats.gpu_p99));
        }
        if (r.top.cpu_ms > 0 || r.top.gpu_ms > 0) {
            doc.set("result", "top_cpu_ms", number(r.top.cpu_ms));
            doc.set("result", "top_gpu_ms", number(r.top.gpu_ms));
            doc.set("result", "top_scale", number(r.top_scale));
        }
        if (!r.trials.empty()) {
            doc.set("result", "trials", std::to_string(r.trials.size()));
            doc.set("result", "trial", std::to_string(r.trial));
            for (size_t i = 0; i < r.trials.size(); ++i) {
                const std::string k = "trial" + std::to_string(i) + "_";
                doc.set("result", k + "what", r.trials[i].what);
                doc.set("result", k + "cpu_ms", number(r.trials[i].sample.cpu_ms));
                doc.set("result", k + "gpu_ms", number(r.trials[i].sample.gpu_ms));
                doc.set("result", k + "held", r.trials[i].held ? "1" : "0");
                if (!r.trials[i].drawn) doc.set("result", k + "drawn", "0");
            }
        }
    }
    if (!s.unsafe.empty()) {
        IniDocument::Section& u = doc.get_or_add("unsafe");
        for (const auto& [k, val] : s.unsafe) u.entries.emplace_back(k, val);
    }
}

Values changed_values(const Values& from, const Values& to) {
    Values out;
    for (const auto& [k, v] : to) {
        bool same = false;
        for (const auto& [fk, fv] : from)
            if (fk == k) same = fv == v;
        if (!same) out.emplace_back(k, v);
    }
    return out;
}

Values with_values(Values base, const Values& over) {
    for (const auto& [k, v] : over) {
        bool found = false;
        for (auto& [bk, bv] : base)
            if (bk == k) bv = v, found = true;
        if (!found) base.emplace_back(k, v);
    }
    return base;
}

void keep_offered(Plan& plan, const std::string& key, const std::vector<std::string>& offered) {
    std::erase_if(plan.levers, [&](const Lever& l) {
        return l.key == key && std::find(offered.begin(), offered.end(), l.value) == offered.end();
    });
}

std::optional<std::string> result_value(const FileState& s, const std::string& device, const std::string& key) {
    if (s.status != FileState::Status::Done || !s.result || s.device != device || s.result->run.mode != Mode::Recommend)
        return std::nullopt;
    for (const auto& [k, v] : s.result->values)
        if (k == key) return v;
    return std::nullopt;
}

bool set_by_hand(const IniDocument& config, const std::string& key) {
    const std::optional<std::string> v = config.get("video", key);
    return v && to_lower(trim(*v)) != "auto";
}

int hand_set_count(const IniDocument& config, const Result& r) {
    if (r.run.mode != Mode::Recommend) return 0;
    return int(std::count_if(r.values.begin(), r.values.end(), [&](const auto& kv) { return set_by_hand(config, kv.first); }));
}

void clear_hand_set(IniDocument& config, const Result& r) {
    if (r.run.mode != Mode::Recommend) return;
    for (const auto& [k, v] : r.values) config.remove("video", k);
}

bool result_low_floor(const FileState& s, const std::string& device) {
    return s.status == FileState::Status::Done && s.result && s.device == device && s.result->run.mode == Mode::Recommend &&
           s.result->low_floor;
}

float automatic_scale(const Result* r, int width, int height, bool mobile) {
    const float start = platform::auto_render_scale(width, height, mobile);
    if (!r || !r->calibrated() || width <= 0 || height <= 0) return start;
    const float floor = r->low_floor ? platform::kMinRenderScale : DynamicScale::kMin;
    const float ratio = float(std::sqrt(double(r->run.width) * r->run.height / (double(width) * height)));
    return std::clamp(r->ran_scale * ratio, floor, std::max(start, platform::dynamic_ceiling(width, height)));
}

namespace {
std::string ms_fps(double ms) {
    char b[48];
    std::snprintf(b, sizeof b, "%.1f ms (%d fps)", ms, ms > 0 ? int(std::lround(1000.0 / ms)) : 0);
    return b;
}
std::string avg_p99(double avg, double p99) {
    char b[64];
    std::snprintf(b, sizeof b, "%.1f ms, 99th %.1f ms", avg, p99);
    return b;
}
} // namespace

std::string tested_rate(const Result& r) {
    return std::to_string(int(std::lround(1000.0 / std::max(r.stats.frame_avg, 1e-3)))) + " fps at " +
           std::to_string(percent(r.ran_scale)) + "% 3D resolution";
}

std::vector<ResultRow> measured_rows(const FileState& s, const std::string& trials_heading) {
    std::vector<ResultRow> rows;
    if (!s.result) return rows;
    const Result& r = *s.result;
    const FrameStats& f = r.stats;
    char b[64];
    rows.push_back({"Target", "60 fps"});
    if (f.frames > 0)
        rows.push_back({"Tested", tested_rate(r)});
    if (r.misses_60) rows.push_back({"60 fps", r.run.mode == Mode::Current ? "not reached with these settings"
                                                                         : "not reached with every setting lowered that helps"});
    if (r.varied) rows.push_back({"Stability", "the frame rate kept varying"});
    if (r.passes > 0) std::snprintf(b, sizeof b, "%.1f s, %d final passes", s.seconds, r.passes);
    else std::snprintf(b, sizeof b, "%.1f s, %d samples", s.seconds, r.samples);
    rows.push_back({"Benchmark time", b});
    if (f.frames > 0) {
        std::snprintf(b, sizeof b, "%s settings (%d frames)", r.run.mode == Mode::Current ? "Tested" : "Chosen", f.frames);
        rows.push_back({b, "", true});
        rows.push_back({"Average frame time", ms_fps(f.frame_avg)});
        rows.push_back({"99th percentile", ms_fps(f.frame_p99)});
        rows.push_back({"CPU", avg_p99(f.cpu_avg, f.cpu_p99)});
        rows.push_back({"GPU", avg_p99(f.gpu_avg, f.gpu_p99)});
        rows.push_back({"Limited by", f.gpu_avg >= f.cpu_avg ? "GPU" : "CPU"});
    }
    if (r.top.cpu_ms > 0 || r.top.gpu_ms > 0) {
        std::snprintf(b, sizeof b, "Highest settings at %d%%", int(std::lround(r.top_scale * 100)));
        rows.push_back({b, "", true});
        rows.push_back({"Frame time", ms_fps(std::max(r.top.cpu_ms, r.top.gpu_ms))});
        std::snprintf(b, sizeof b, "CPU %.1f ms, GPU %.1f ms", r.top.cpu_ms, r.top.gpu_ms);
        rows.push_back({"CPU and GPU", b});
    }
    if (!r.trials.empty()) {
        std::snprintf(b, sizeof b, "%s at %d%%", trials_heading.c_str(), int(std::lround(r.top_scale * 100)));
        rows.push_back({b, "", true});
        for (size_t i = 0; i < r.trials.size(); ++i) {
            const TrialResult& t = r.trials[i];
            std::string label = t.what;
            if (!label.empty()) label[0] = char(std::toupper(static_cast<unsigned char>(label[0])));
            if (!t.drawn) rows.push_back({label, "not drawn (not ready in time)"});
            else
                rows.push_back({label, ms_fps(std::max(t.sample.cpu_ms, t.sample.gpu_ms)) +
                                           (int(i) == r.trial ? ", kept" : t.held ? "" : ", misses 60 fps")});
        }
    }
    return rows;
}

} // namespace gt3r::render::device_test
