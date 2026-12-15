#include "app/replay_scrubber.h"

#include <algorithm>
#include <cstdlib>

namespace gt3r {

namespace {
using race::ReplayTransport;

// "-10 s", "+5 s": a jump of `ticks` frames at 60 Hz.
std::string jump_label(char sign, u32 ticks) { return std::string(1, sign) + std::to_string(ticks / 60) + " s"; }
} // namespace

void ReplayScrubber::reset() {
    transport_.reset();
    controls_.reset();
    seek_.cancel();
    preset_frames_ = 0;
    frozen_ = false;
}

void ReplayScrubber::request(u32 target, u32 total) { seek_.request(std::min(target, total)); }

bool ReplayScrubber::update(const race::ReplayScrubPad& pad, std::span<const PointerInput::Action> pointer, u32 shown, u32 total,
                            double dt) {
    bool toggle = false;
    const race::ReplayScrubAction a = controls_.update(pad, transport_.paused(), dt);
    const u32 from = base(shown);
    if (a.toggle_pause) toggle = true;
    if (a.cycle_speed) transport_.cycle_speed(), timeline_.poke();
    if (a.seek != 0) {
        timeline_.poke();
        transport_.reveal();
        request(ReplayTransport::relative_target(from, a.seek, total), total);
    }
    if (!timeline_.shown()) return toggle;
    using K = PointerInput::Action::Kind;
    using H = ReplayTimeline::Hit;
    for (const PointerInput::Action& pa : pointer) {
        float frac = 0;
        const u32 at = base(shown);
        if (pa.kind == K::Click) {
            switch (timeline_.tap(pa.x, pa.y, &frac)) {
            case H::Track: request(ReplayTransport::fraction_to_tick(frac, total), total); break;
            case H::Play: toggle = !toggle; break;
            case H::Speed: transport_.cycle_speed(); break;
            case H::BackJump: request(ReplayTransport::relative_target(at, -s64(ReplayTransport::kBackJumpTicks), total), total); break;
            case H::FwdJump: request(ReplayTransport::relative_target(at, ReplayTransport::kFwdJumpTicks, total), total); break;
            case H::BackFrame: transport_.set_paused(true), request(ReplayTransport::relative_target(at, -1, total), total); break;
            case H::FwdFrame: transport_.set_paused(true), request(ReplayTransport::relative_target(at, 1, total), total); break;
            default: break;
            }
        } else if (pa.kind == K::Drag && (transport_.dragging() || timeline_.hit(pa.sx, pa.sy) == H::Track)) {
            transport_.begin_drag();
            timeline_.poke();
            request(ReplayTransport::fraction_to_tick(timeline_.fraction_at(pa.x), total), total);
        } else if (pa.kind == K::DragEnd && transport_.dragging()) {
            transport_.end_drag();
        } else if (pa.kind == K::Wheel && timeline_.hit(pa.x, pa.y) != H::None) {
            const s64 step = transport_.paused() ? 1 : 60;
            timeline_.poke();
            request(ReplayTransport::relative_target(at, pa.wheel > 0 ? step : -step, total), total);
        }
    }
    return toggle;
}

std::optional<bool> ReplayScrubber::preset(const std::string& spec, u32 total) {
    if (spec.empty()) return std::nullopt;
    ++preset_frames_;
    std::optional<bool> paused;
    size_t i = 0;
    while (i < spec.size()) {
        const size_t j = std::min(spec.find('/', i), spec.size());
        const std::string item = spec.substr(i, j - i);
        i = j + 1;
        const size_t c = item.find(':');
        if (c == std::string::npos || std::atoi(item.c_str()) != preset_frames_) continue;
        const std::string act = item.substr(c + 1);
        if (act == "pause") paused = true;
        else if (act == "play") paused = false;
        else if (act == "speed") transport_.cycle_speed();
        else if (act == "touch") preset_touch_ = true;
        else if (act == "open") timeline_.open_buttons();
        else if (act.rfind("seek", 0) == 0) request(u32(std::max(0, std::atoi(act.c_str() + 4))), total), timeline_.poke();
    }
    return paused;
}

bool ReplayScrubber::take_freeze() {
    if (!picture_held()) {
        frozen_ = false;
        return false;
    }
    if (frozen_) return false;
    frozen_ = true;
    return true;
}

std::string ReplayScrubber::hint(const ReplayScrubPrompts& p) const {
    std::string s;
    auto add = [&](const std::string& part) {
        if (!s.empty()) s += "   ";
        s += part;
    };
    const std::string back = jump_label('-', ReplayTransport::kBackJumpTicks), fwd = jump_label('+', ReplayTransport::kFwdJumpTicks);
    if (transport_.paused()) {
        add(p.back + p.fwd + " Step a frame");
        add(p.jump_back + " " + back + "  " + p.jump_fwd + " " + fwd);
        if (!p.play.empty()) add(p.play + " Play");
    } else {
        add(p.back + " " + back + "  " + p.fwd + " " + fwd);
        if (!p.play.empty()) add(p.play + " Pause");
    }
    if (!p.speed.empty()) add(p.speed + " Speed");
    if (transport_.paused() && !p.photo.empty()) add(p.photo + " Photo");
    return s;
}

ReplayTimelineView ReplayScrubber::view(u32 shown, u32 total, double hz, const ReplayScrubPrompts& prompts) const {
    ReplayTimelineView v;
    v.frames = total;
    v.frame = std::min(shown, total);
    v.hz = hz;
    v.paused = transport_.paused();
    if (!transport_.normal_speed()) v.speed = transport_.speed_label();
    v.seek_target = seek_.target();
    if (seek_.active() && options_.quiet_seeks && !seek_.show_progress()) v.frame = std::min(seek_.target(), total); // (where it lands)
    else {
        v.seeking = seek_.active();
        v.seek_progress = seek_.progress(v.frame);
    }
    v.hint = hint(prompts);
    v.short_labels = options_.short_labels;
    v.back_jump = jump_label('-', ReplayTransport::kBackJumpTicks), v.fwd_jump = jump_label('+', ReplayTransport::kFwdJumpTicks);
    return v;
}

} // namespace gt3r
