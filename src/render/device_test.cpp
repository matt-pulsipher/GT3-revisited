#include "render/device_test.h"

#include "base/config.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <tuple>

namespace gt3r::render::device_test {

namespace {

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    const size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(mid), v.end());
    double m = v[mid];
    if (v.size() % 2 == 0) m = (m + *std::max_element(v.begin(), v.begin() + std::ptrdiff_t(mid))) / 2;
    return m;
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
    case FileState::Status::None: break;
    }
    return "none";
}

int percent(float s) { return int(std::lround(double(s) * 100)); }

// Dynamic resolution's steps (render/dynamic_scale.h): a scale rounded down to one, at least `floor`.
float dynamic_step(double s, float floor) {
    constexpr double k = 0.05;
    return std::max(floor, float(std::floor(s / k + 1e-6) * k));
}

} // namespace

Search::Search(Plan plan, Values unsafe_values) : plan_(std::move(plan)), unsafe_(std::move(unsafe_values)) {
    plan_.top_scale = std::max(plan_.top_scale, 0.05f);
    plan_.floor_scale = std::clamp(plan_.floor_scale, 0.05f, plan_.top_scale);
    plan_.preferred_scale = std::clamp(plan_.preferred_scale, plan_.floor_scale, plan_.top_scale);
    plan_.auto_scale = std::clamp(plan_.auto_scale, plan_.floor_scale, plan_.top_scale);
    low_scale_ = std::max(plan_.floor_scale, plan_.top_scale * 0.7f); // about half the pixels
    target_ = plan_.target_ms;
    applied_.assign(plan_.levers.size(), false);
    skipped_.assign(plan_.levers.size(), false);
    for (size_t i = 0; i < plan_.levers.size(); ++i)
        if (is_unsafe(plan_.levers[i].key, plan_.levers[i].value)) skipped_[i] = true;
    // A best value that failed: the setting starts at its first safe lever (the ones before it are passed over).
    for (const auto& [key, value] : plan_.best) {
        if (!is_unsafe(key, value)) continue;
        for (size_t i = 0; i < plan_.levers.size(); ++i) {
            if (plan_.levers[i].key != key) continue;
            if (skipped_[i]) continue;
            applied_[i] = true;
            break;
        }
    }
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

double Search::predict_scale(const Measured& m, double target, bool gpu_only) const {
    const double room = target - plan_.allowance_ms;
    if (!gpu_only && m.low.cpu_ms > room) return -1; // the CPU alone misses it: no scale helps
    const double low2 = double(low_scale_) * low_scale_;
    double s2;
    if (per_pixel_ <= 1e-9) {
        if (m.low.gpu_ms > room) return -1;
        s2 = double(plan_.top_scale) * plan_.top_scale;
    } else {
        // This mix's GPU time at scale s, from its time at the low scale and the best mix's split into fixed and
        // per-pixel parts: gpu(s) = gpu_low (fixed + pp s^2) / (fixed + pp low^2).
        const double base = fixed_ + per_pixel_ * low2;
        const double ratio = m.low.gpu_ms > 1e-9 ? room / m.low.gpu_ms * base : 1e18;
        s2 = (ratio - fixed_) / per_pixel_;
    }
    if (s2 <= 0) return -1;
    const double s = std::min(std::sqrt(s2), double(plan_.top_scale));
    return s >= plan_.floor_scale - 1e-6 ? s : -1;
}

int Search::next_lever(const Measured& m) const {
    // While the CPU misses the target, the levers that save CPU time come first; after them the others (each measured,
    // and kept where it saves time).
    const bool cpu_limited = m.low.cpu_ms + plan_.allowance_ms > target_;
    for (int pass = cpu_limited ? 0 : 1; pass < 2; ++pass)
        for (size_t i = 0; i < plan_.levers.size(); ++i) {
            if (applied_[i] || skipped_[i]) continue;
            if (pass == 0 && !plan_.levers[i].cpu) continue;
            // A later lever of a key already pulled further is not a step down any more.
            bool superseded = false;
            for (size_t j = i + 1; j < plan_.levers.size(); ++j)
                if (applied_[j] && plan_.levers[j].key == plan_.levers[i].key) superseded = true;
            if (!superseded) return int(i);
        }
    return -1;
}

bool Search::enough(const Measured& m) const { return predict_scale(m, target_) >= plan_.preferred_scale - 1e-6; }

bool Search::helped(size_t k) const {
    if (k == 0 || k >= measured_.size() || measured_[k].lever < 0) return false;
    const Sample &a = measured_[k - 1].low, &b = measured_[k].low;
    const double keep = 1 - plan_.saving;
    const bool gpu = b.gpu_ms < a.gpu_ms * keep;
    const bool cpu = plan_.levers[size_t(measured_[k].lever)].cpu && b.cpu_ms < a.cpu_ms * keep;
    return gpu || cpu;
}

void Search::settle_below_60() {
    misses_60_ = true;
    // The levers that measured a saving (and those a failed best value needed, in effect from the start).
    std::vector<bool> keep = measured_.empty() ? applied_ : measured_.front().applied;
    for (size_t k = 1; k < measured_.size(); ++k)
        if (helped(k)) keep[size_t(measured_[k].lever)] = true;
    // A key pulled further by a lever that helped: the earlier one of the same key is part of it.
    chosen_ = keep;
    // Where dynamic resolution settles: the GPU's time within the target, from the sample of the mix kept (else the
    // last one that saved time, whose mix differs only by levers that did not), else the lowest scale.
    land_points_.clear();
    const Measured* from = nullptr;
    for (size_t k = measured_.size(); k-- > 0 && !from;)
        if (measured_[k].applied == chosen_) from = &measured_[k];
    for (size_t k = measured_.size(); k-- > 1 && !from;)
        if (helped(k)) from = &measured_[k];
    if (!from && !measured_.empty()) from = &measured_.front();
    if (from) land_points_.emplace_back(low_scale_, from->low.gpu_ms);
    const double s = from ? predict_scale(*from, target_, true) : -1;
    chosen_scale_ = s < 0 ? plan_.floor_scale : dynamic_step(s, plan_.floor_scale);
    // (at the lowest scale there is nothing to check: the final run measures it)
    phase_ = chosen_scale_ > plan_.floor_scale + 1e-6 ? Phase::Land : Phase::Done;
}

void Search::next_land() {
    constexpr float step = 0.05f, eps = 1e-4f;
    const double room = target_ - plan_.allowance_ms;
    const float top = dynamic_step(plan_.top_scale + eps, plan_.floor_scale);
    // The bracket: the largest scale that fits (lo) and the smallest that misses (hi).
    float lo = -1, hi = -1;
    for (const auto& [sc, g] : land_points_) {
        if (g <= room * 1.02) lo = std::max(lo, sc);
        else hi = hi < 0 ? sc : std::min(hi, sc);
    }
    const auto settle = [&](float s) { chosen_scale_ = s, phase_ = Phase::Done; };
    const float found = lo >= 0 && (hi < 0 || lo < hi) ? lo : plan_.floor_scale;
    if (hi >= 0 && hi <= plan_.floor_scale + eps) return settle(plan_.floor_scale); // the lowest misses too
    if (lo >= top - eps) return settle(top);                                          // the top fits
    const float lower = lo >= 0 ? lo + step : plan_.floor_scale, upper = hi >= 0 ? hi - step : top;
    if (lower > upper + eps || lands_ >= kMaxLands) return settle(found); // one step wide, or out of samples
    // The guess: the GPU's time as a + b s^2 through the samples on either side (else the two nearest the target's time).
    std::vector<std::pair<float, double>> p = land_points_;
    std::sort(p.begin(), p.end(), [&](const auto& x, const auto& y) { return std::fabs(x.second - room) < std::fabs(y.second - room); });
    double guess = -1;
    for (size_t i = 0; i < p.size() && guess < 0; ++i)
        for (size_t j = i + 1; j < p.size() && guess < 0; ++j) {
            const double s1 = p[i].first, s2 = p[j].first;
            if (std::fabs(s1 - s2) < eps) continue;
            const double b = (p[j].second - p[i].second) / (s2 * s2 - s1 * s1);
            if (b <= 1e-9) continue;
            const double a = p[i].second - b * s1 * s1;
            guess = room > a ? std::sqrt((room - a) / b) : 0.0;
        }
    // Two scales or more and the GPU's time no lower at the smaller: the picture's size is not what costs, and dynamic
    // resolution goes on down while frames miss.
    if (guess < 0 && p.size() >= 2) return settle(found);
    if (guess < 0) { // one sample: the best mix's split into fixed and per-pixel time, scaled to it
        const double s1 = p.front().first, g1 = p.front().second;
        const double base = fixed_ + per_pixel_ * s1 * s1;
        guess = per_pixel_ > 1e-9 && g1 > 1e-9 ? std::sqrt(std::max(0.0, (room / g1 * base - fixed_) / per_pixel_)) : s1;
    }
    chosen_scale_ = std::clamp(dynamic_step(guess, plan_.floor_scale), lower, upper);
}

std::optional<Step> Search::next() const {
    Step st;
    switch (phase_) {
    case Phase::Top:
        st.values = values_for(applied_);
        st.scale = plan_.top_scale;
        st.what = "best at " + std::to_string(percent(st.scale)) + "%";
        return st;
    case Phase::Trial: {
        const Trial& t = plan_.trials[trial_];
        st.values = with_values(values_for(applied_), t.values);
        st.scale = plan_.top_scale;
        st.what = t.what;
        st.trial = true;
        return st;
    }
    case Phase::Low:
        st.values = values_for(applied_);
        st.scale = low_scale_;
        st.what = "best at " + std::to_string(percent(st.scale)) + "%";
        return st;
    case Phase::Levers: {
        const int i = next_lever(measured_.back());
        if (i < 0) return std::nullopt; // (measured() chooses before this can happen)
        std::vector<bool> a = applied_;
        a[size_t(i)] = true;
        st.values = values_for(a);
        st.scale = low_scale_;
        st.what = plan_.levers[size_t(i)].key + " " + plan_.levers[size_t(i)].value;
        return st;
    }
    case Phase::Verify:
    case Phase::Land:
        st.values = values_for(chosen_);
        st.scale = chosen_scale_;
        st.what = std::string(phase_ == Phase::Land ? "settle at " : "check at ") + std::to_string(percent(st.scale)) + "%";
        return st;
    case Phase::Done: break;
    }
    return std::nullopt;
}

void Search::choose() {
    const double s = predict_scale(measured_.back(), target_);
    if (s < 0) return settle_below_60(); // 60 frames a second is out of reach
    chosen_ = measured_.back().applied;
    chosen_scale_ = float(s);
    phase_ = Phase::Verify;
}

void Search::measured(const Sample& smp) {
    ++samples_;
    switch (phase_) {
    case Phase::Top:
        top_ = smp;
        if (cost(smp) <= target_) { // full quality holds the target
            result_.values = values_for(applied_);
            result_.scale = plan_.top_scale;
            result_.gpu_bound = smp.gpu_ms >= smp.cpu_ms;
            result_.frame_ms = cost(smp);
            phase_ = Phase::Done;
            next_trial();
            break;
        }
        phase_ = Phase::Low;
        break;
    case Phase::Trial: {
        const Trial& t = plan_.trials[trial_];
        TrialResult tr{t.what, smp, cost(smp) <= target_};
        trials_.push_back(tr);
        if (tr.held) { // the most demanding that holds: kept
            result_.values = with_values(result_.values, t.values);
            result_.trial = int(trials_.size()) - 1;
            result_.gpu_bound = smp.gpu_ms >= smp.cpu_ms;
            result_.frame_ms = cost(smp);
            phase_ = Phase::Done;
            break;
        }
        ++trial_;
        next_trial();
        break;
    }
    case Phase::Low: {
        const double top2 = double(plan_.top_scale) * plan_.top_scale, low2 = double(low_scale_) * low_scale_;
        per_pixel_ = top2 - low2 > 1e-9 ? std::max(0.0, (top_.gpu_ms - smp.gpu_ms) / (top2 - low2)) : 0.0;
        fixed_ = smp.gpu_ms - per_pixel_ * low2;
        if (fixed_ < 0) fixed_ = 0, per_pixel_ = low2 > 1e-9 ? smp.gpu_ms / low2 : 0.0;
        measured_.push_back({applied_, smp, -1});
        if (enough(measured_.back()) || next_lever(measured_.back()) < 0) choose();
        else phase_ = Phase::Levers;
        break;
    }
    case Phase::Levers: {
        const int i = next_lever(measured_.back());
        if (i >= 0) applied_[size_t(i)] = true;
        measured_.push_back({applied_, smp, i});
        if (enough(measured_.back()) || next_lever(measured_.back()) < 0) choose();
        break;
    }
    case Phase::Verify: {
        ++verifies_;
        const double c = cost(smp);
        result_.values = values_for(chosen_);
        result_.scale = chosen_scale_;
        result_.gpu_bound = smp.gpu_ms >= smp.cpu_ms;
        result_.frame_ms = c;
        const double room = target_ - plan_.allowance_ms;
        const bool cpu_limited = smp.cpu_ms > room;
        if (c <= target_ * 1.05 || verifies_ >= 3 || cpu_limited || chosen_scale_ <= plan_.floor_scale + 1e-6) {
            phase_ = Phase::Done;
            // Still over at the lowest scale, or the CPU over: 60 frames a second is out of reach after all (the scale
            // checked last is where dynamic resolution settles).
            if (c > target_ * 1.1) misses_60_ = true;
            break;
        }
        // Missed: down by the share of the GPU's time that is over, a little more.
        const double k = std::sqrt(std::max(0.1, room / std::max(smp.gpu_ms, 1e-6))) * 0.97;
        chosen_scale_ = std::max(plan_.floor_scale, float(chosen_scale_ * k));
        break;
    }
    case Phase::Land:
        // Dynamic resolution's view: the GPU's time against the target (a smaller picture does not help the CPU).
        ++lands_;
        land_points_.emplace_back(chosen_scale_, smp.gpu_ms);
        next_land();
        break;
    case Phase::Done: break;
    }
}

Result Search::result() const {
    Result r = result_;
    if (misses_60_) {
        // The 3D scale is Automatic's, dynamic resolution free to go down to the lowest; it settles where checked.
        r.values = values_for(chosen_);
        r.misses_60 = true;
        r.lands = chosen_scale_;
        r.scale = plan_.auto_scale;
        r.floor = plan_.floor_scale;
    } else {
        if (r.values.empty()) r.values = values_for(applied_);
        r.lands = r.scale;
        // Dynamic resolution's floor: well under the start, never above 50% nor under the plan's floor.
        r.floor = std::clamp(r.scale * 0.6f, plan_.floor_scale, std::min(0.5f, r.scale));
    }
    r.samples = samples_;
    r.top = top_, r.top_scale = plan_.top_scale;
    r.trials = trials_;
    return r;
}

void Sampler::begin(int discard, int frames, int min_frames, double max_ms) {
    discard_ = discard, frames_ = frames, min_frames_ = std::min(min_frames, frames), max_ms_ = max_ms, elapsed_ = 0;
    cpu_.clear(), gpu_.clear();
}

bool Sampler::frame(double cpu_ms, double gpu_ms) {
    if (discard_ > 0) {
        --discard_;
        return false;
    }
    cpu_.push_back(cpu_ms), gpu_.push_back(gpu_ms);
    elapsed_ += std::max(cpu_ms, gpu_ms); // (the CPU and the GPU overlap)
    const int n = int(cpu_.size());
    return n >= frames_ || (n >= min_frames_ && elapsed_ >= max_ms_);
}

Sample Sampler::sample() const { return {median(cpu_), median(gpu_)}; }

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

FrameStats Sampler::stats(double allowance_ms) const {
    FrameStats s;
    s.frames = int(cpu_.size());
    std::vector<double> frame(cpu_.size());
    for (size_t i = 0; i < cpu_.size(); ++i) frame[i] = std::max(cpu_[i], gpu_[i]) + allowance_ms;
    std::tie(s.frame_avg, s.frame_p99) = avg_p99(frame);
    std::tie(s.cpu_avg, s.cpu_p99) = avg_p99(cpu_);
    std::tie(s.gpu_avg, s.gpu_p99) = avg_p99(gpu_);
    return s;
}

FileState read_file(const IniDocument& doc) {
    FileState s;
    const std::string st = to_lower(doc.get("device_test", "status").value_or(""));
    if (st == "running") s.status = FileState::Status::Running;
    else if (st == "done") s.status = FileState::Status::Done;
    else if (st == "failed") s.status = FileState::Status::Failed;
    s.device = doc.get("device_test", "device").value_or("");
    s.version = doc.get("device_test", "version").value_or("");
    s.step = int(to_number(doc.get("device_test", "step"), 0));
    s.step_what = doc.get("device_test", "step_what").value_or("");
    s.step_values = split_values(doc.get("device_test", "step_values").value_or(""));
    s.seconds = to_number(doc.get("device_test", "seconds"), 0);
    s.area_lines = int(to_number(doc.get("device_test", "area_lines"), 0));
    if (const IniDocument::Section* u = doc.find("unsafe"))
        for (const auto& [k, v] : u->entries) s.unsafe.emplace_back(k, v);
    if (s.status == FileState::Status::Done) {
        Result r;
        if (const IniDocument::Section* v = doc.find("values"))
            for (const auto& [k, val] : v->entries) r.values.emplace_back(k, val);
        r.scale = float(to_number(doc.get("device_test", "scale"), 1));
        r.floor = float(to_number(doc.get("device_test", "floor"), 0.5));
        // (older files: below_60, their 30 frames a second target)
        r.misses_60 = doc.get("device_test", "misses_60").value_or(doc.get("device_test", "below_60").value_or("0")) == "1";
        r.lands = float(to_number(doc.get("device_test", "lands"), r.scale));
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
    if (s.area_lines > 0) doc.set("device_test", "area_lines", std::to_string(s.area_lines));
    if (s.result) {
        const Result& r = *s.result;
        doc.set("device_test", "scale", number(r.scale));
        doc.set("device_test", "floor", number(r.floor));
        doc.set("device_test", "misses_60", r.misses_60 ? "1" : "0");
        doc.set("device_test", "lands", number(r.lands));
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
    if (s.status != FileState::Status::Done || !s.result || s.device != device) return std::nullopt;
    for (const auto& [k, v] : s.result->values)
        if (k == key) return v;
    return std::nullopt;
}

std::optional<std::pair<float, float>> result_scales(const FileState& s, const std::string& device, int pw, int ph) {
    if (s.status != FileState::Status::Done || !s.result || s.device != device || s.area_lines <= 0) return std::nullopt;
    const auto at = [&](float scale) { return lines_to_scale(int(std::lround(scale * s.area_lines)), pw, ph); };
    return std::pair{at(s.result->scale), at(s.result->floor)};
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

std::vector<ResultRow> measured_rows(const FileState& s, const std::string& trials_heading) {
    std::vector<ResultRow> rows;
    if (!s.result) return rows;
    const Result& r = *s.result;
    const FrameStats& f = r.stats;
    char b[64];
    // The target, and the frame rate the final run had at the 3D resolution it was taken at (where dynamic resolution
    // settles when 60 frames a second is out of reach).
    rows.push_back({"Target", "60 fps"});
    if (f.frames > 0)
        rows.push_back({"Tested", std::to_string(int(std::lround(1000.0 / std::max(f.frame_avg, 1e-3)))) + " fps at " +
                                      std::to_string(percent(r.lands)) + "% 3D resolution"});
    std::snprintf(b, sizeof b, "%.1f s, %d samples", s.seconds, r.samples);
    rows.push_back({"Benchmark time", b});
    if (f.frames > 0) {
        std::snprintf(b, sizeof b, "Chosen settings (%d frames)", f.frames);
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

namespace {
// The 16:9 game area's height in a window.
double area_lines(int pixel_w, int pixel_h) {
    if (pixel_w <= 0 || pixel_h <= 0) return 0;
    return std::min(double(pixel_h), double(pixel_w) * 9.0 / 16.0);
}
} // namespace

int scale_to_lines(float scale, int pixel_w, int pixel_h) { return int(std::lround(scale * area_lines(pixel_w, pixel_h))); }

float lines_to_scale(int lines, int pixel_w, int pixel_h) {
    const double a = area_lines(pixel_w, pixel_h);
    return a > 0 ? float(lines / a) : 1.0f;
}

} // namespace gt3r::render::device_test
