#include "render/device_test.h"

#include "base/config.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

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

} // namespace

Search::Search(Plan plan, Values unsafe_values) : plan_(std::move(plan)), unsafe_(std::move(unsafe_values)) {
    plan_.top_scale = std::max(plan_.top_scale, 0.05f);
    plan_.floor_scale = std::clamp(plan_.floor_scale, 0.05f, plan_.top_scale);
    plan_.preferred_scale = std::clamp(plan_.preferred_scale, plan_.floor_scale, plan_.top_scale);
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

double Search::predict_scale(const Measured& m, double target) const {
    const double room = target - plan_.allowance_ms;
    if (m.low.cpu_ms > room) return -1; // the CPU alone misses it: no scale helps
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
    const bool cpu_limited = m.low.cpu_ms + plan_.allowance_ms > target_;
    for (size_t i = 0; i < plan_.levers.size(); ++i) {
        if (applied_[i] || skipped_[i]) continue;
        if (cpu_limited && !plan_.levers[i].cpu) continue;
        // A later lever of a key already pulled further is not a step down any more.
        bool superseded = false;
        for (size_t j = i + 1; j < plan_.levers.size(); ++j)
            if (applied_[j] && plan_.levers[j].key == plan_.levers[i].key) superseded = true;
        if (!superseded) return int(i);
    }
    return -1;
}

std::optional<Step> Search::next() const {
    Step st;
    switch (phase_) {
    case Phase::Top:
        st.values = values_for(applied_);
        st.scale = plan_.top_scale;
        st.what = "best at " + std::to_string(percent(st.scale)) + "%";
        return st;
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
        st.values = values_for(chosen_);
        st.scale = chosen_scale_;
        st.what = "check at " + std::to_string(percent(st.scale)) + "%";
        return st;
    case Phase::Done: break;
    }
    return std::nullopt;
}

void Search::choose() {
    double s = predict_scale(measured_.back(), target_);
    size_t pick = measured_.size() - 1;
    if (s < 0) { // 60 frames a second is out of reach: the best mix for 30
        target_ = plan_.slow_target_ms;
        pick = measured_.size() - 1;
        s = -1;
        for (size_t i = 0; i < measured_.size(); ++i)
            if (const double p = predict_scale(measured_[i], target_); p >= plan_.preferred_scale - 1e-6) {
                pick = i, s = p;
                break;
            }
        if (s < 0) s = predict_scale(measured_[pick], target_);
        if (s < 0) s = plan_.floor_scale;
    }
    chosen_ = measured_[pick].applied;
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
            break;
        }
        phase_ = Phase::Low;
        break;
    case Phase::Low: {
        const double top2 = double(plan_.top_scale) * plan_.top_scale, low2 = double(low_scale_) * low_scale_;
        per_pixel_ = top2 - low2 > 1e-9 ? std::max(0.0, (top_.gpu_ms - smp.gpu_ms) / (top2 - low2)) : 0.0;
        fixed_ = smp.gpu_ms - per_pixel_ * low2;
        if (fixed_ < 0) fixed_ = 0, per_pixel_ = low2 > 1e-9 ? smp.gpu_ms / low2 : 0.0;
        measured_.push_back({applied_, smp});
        const double s = predict_scale(measured_.back(), target_);
        if (s >= plan_.preferred_scale - 1e-6 || next_lever(measured_.back()) < 0) choose();
        else phase_ = Phase::Levers;
        break;
    }
    case Phase::Levers: {
        const int i = next_lever(measured_.back());
        if (i >= 0) applied_[size_t(i)] = true;
        measured_.push_back({applied_, smp});
        const double s = predict_scale(measured_.back(), target_);
        if (s >= plan_.preferred_scale - 1e-6 || next_lever(measured_.back()) < 0) choose();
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
            break;
        }
        // Missed: down by the share of the GPU's time that is over, a little more.
        const double k = std::sqrt(std::max(0.1, room / std::max(smp.gpu_ms, 1e-6))) * 0.97;
        chosen_scale_ = std::max(plan_.floor_scale, float(chosen_scale_ * k));
        break;
    }
    case Phase::Done: break;
    }
}

Result Search::result() const {
    Result r = result_;
    if (r.values.empty()) r.values = values_for(applied_);
    // Dynamic resolution's floor: well under the start, never above 50% nor under the plan's floor.
    r.floor = std::clamp(r.scale * 0.6f, plan_.floor_scale, std::min(0.5f, r.scale));
    r.below_60 = target_ > plan_.target_ms || r.frame_ms > plan_.target_ms * 1.1;
    r.samples = samples_;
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
    elapsed_ += cpu_ms + gpu_ms;
    const int n = int(cpu_.size());
    return n >= frames_ || (n >= min_frames_ && elapsed_ >= max_ms_);
}

Sample Sampler::sample() const { return {median(cpu_), median(gpu_)}; }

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
        r.below_60 = doc.get("device_test", "below_60").value_or("0") == "1";
        r.gpu_bound = doc.get("device_test", "gpu_bound").value_or("1") == "1";
        r.frame_ms = to_number(doc.get("device_test", "frame_ms"), 0);
        r.samples = int(to_number(doc.get("device_test", "samples"), 0));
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
        doc.set("device_test", "below_60", r.below_60 ? "1" : "0");
        doc.set("device_test", "gpu_bound", r.gpu_bound ? "1" : "0");
        doc.set("device_test", "frame_ms", number(r.frame_ms));
        doc.set("device_test", "samples", std::to_string(r.samples));
        IniDocument::Section& v = doc.get_or_add("values");
        for (const auto& [k, val] : r.values) v.entries.emplace_back(k, val);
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
