#include "app/replay_timeline.h"

#include "race/replay_scrub.h"

#include <algorithm>
#include <cmath>

namespace gt3r {

namespace {
constexpr Color kPanelBg{12, 14, 20, 200};
constexpr Color kEdge{255, 255, 255, 36};
constexpr Color kTrack{255, 255, 255, 46};
constexpr Color kPlayhead{245, 248, 255, 240};
} // namespace

void ReplayTimeline::draw(Ui& ui, const ReplayTimelineView& v) {
    shown_ = true;
    touch_ = ui.touch();
    const UiRect& safe = ui.safe();
    const float pad = 10.0f;
    const float pw = std::floor(std::min(safe.w - 16.0f, touch_ ? 520.0f : 380.0f));
    const float track_row = touch_ ? 32.0f : 14.0f; // (a finger's room on a touch screen: about 6 mm on a phone)
    const float bottom_row = touch_ ? 40.0f : 12.0f; // (buttons about 7.5 mm tall on a phone)
    const float ph = 6.0f + Ui::kChar + 4.0f + track_row + 4.0f + bottom_row + 6.0f;
    const float px = std::floor(safe.x + (safe.w - pw) / 2.0f);
    const float py = std::floor(safe.bottom() - ph - 8.0f);
    panel_ = {px, py, pw, ph};
    ui.fill_round(px, py, pw, ph, 6, kPanelBg);
    ui.frame_round(px, py, pw, ph, 6, 1, kEdge);

    // Top row: the state and speed, the time.
    const float ty = py + 6.0f;
    std::string state = v.seeking ? "Seeking" : v.paused ? "Paused" : "Playing";
    if (v.seeking) state += " " + std::to_string(int(std::lround(v.seek_progress * 100.0f))) + "%";
    ui.text(px + pad, ty, state, v.paused || v.seeking ? colors::kAccent : colors::kText);
    float sx = px + pad + std::ceil(Ui::text_width(state)) + 10.0f;
    if (!v.speed.empty()) {
        const std::string sp = "Speed " + v.speed;
        ui.text(sx, ty, sp, colors::kAccent);
        sx += std::ceil(Ui::text_width(sp)) + 10.0f;
    }
    const u32 shown = v.seeking ? v.seek_target : v.frame;
    const std::string time = race::ReplayTransport::format_time(std::min(shown, v.frames), v.hz) + " / " +
                             race::ReplayTransport::format_time(v.frames, v.hz);
    ui.text_right(px + pw - pad, ty, time, colors::kText);

    // The track: played part, playhead; a seek's target and how far it has come.
    const float tx = px + pad, tw = pw - 2 * pad;
    const float row_y = ty + Ui::kChar + 4.0f;
    const float th = touch_ ? 6.0f : 4.0f;
    const float tyy = std::floor(row_y + (track_row - th) / 2.0f);
    track_ = {tx, row_y, tw, track_row};
    ui.fill_round(tx, tyy, tw, th, th / 2, kTrack);
    const float total = float(std::max<u32>(1, v.frames));
    const float frac = std::clamp(float(v.frame) / total, 0.0f, 1.0f);
    ui.fill_round(tx, tyy, std::max(th, tw * frac), th, th / 2, colors::kAccent);
    if (v.seeking) {
        const float gx = std::floor(tx + tw * std::clamp(float(v.seek_target) / total, 0.0f, 1.0f));
        ui.fill(gx - 1.0f, tyy - 3.0f, 2.0f, th + 6.0f, colors::kAccent);
    }
    const float knob = touch_ ? 7.0f : 4.0f;
    ui.fill_circle(std::floor(tx + tw * frac), tyy + th / 2, knob, kPlayhead);

    // Bottom row: the pad's prompts, or a touch screen's buttons.
    const float by = row_y + track_row + 4.0f;
    play_ = speed_ = back_jump_ = back_frame_ = fwd_frame_ = fwd_jump_ = {};
    if (!touch_) {
        if (!v.hint.empty())
            ui.text_center_in(px + pad, pw - 2 * pad, by + 2.0f, Ui::elide(Ui::expand_prompts(v.hint), pw - 2 * pad),
                              colors::kDim);
        return;
    }
    const float gap = 6.0f;
    const float bw = std::floor((pw - 2 * pad - 5 * gap) / 6.0f);
    float bx = px + pad;
    auto put = [&](UiRect& r, std::string_view label, bool primary) {
        r = {bx, by, bw, bottom_row};
        ui.button(r, label, false, false, primary);
        bx += bw + gap;
    };
    put(back_jump_, "-5 s", false);
    put(back_frame_, "-1 frame", false);
    put(play_, v.paused ? "Play" : "Pause", true);
    put(fwd_frame_, "+1 frame", false);
    put(fwd_jump_, "+5 s", false);
    put(speed_, v.speed.empty() ? "Speed 1x" : "Speed " + v.speed, false);
}

void ReplayTimeline::draw_speed(Ui& ui, std::string_view speed) {
    shown_ = false;
    const UiRect& safe = ui.safe();
    const std::string label = "Speed " + std::string(speed);
    const float w = std::ceil(Ui::text_width(label)) + 16.0f, h = Ui::kChar + 10.0f;
    const float x = std::floor(safe.x + (safe.w - w) / 2.0f), y = std::floor(safe.bottom() - h - 8.0f);
    ui.fill_round(x, y, w, h, 5, kPanelBg);
    ui.text(x + 8.0f, y + 5.0f, label, colors::kAccent);
}

ReplayTimeline::Hit ReplayTimeline::hit(float x, float y, float* fraction) const {
    if (!shown_) return Hit::None;
    auto in = [&](const UiRect& r, float slop) {
        return r.w > 0 && x >= r.x - slop && x < r.right() + slop && y >= r.y - slop && y < r.bottom() + slop;
    };
    if (in(track_, touch_ ? 4.0f : 6.0f)) {
        if (fraction) *fraction = fraction_at(x);
        return Hit::Track;
    }
    if (in(play_, 0)) return Hit::Play;
    if (in(speed_, 0)) return Hit::Speed;
    if (in(back_jump_, 0)) return Hit::BackJump;
    if (in(back_frame_, 0)) return Hit::BackFrame;
    if (in(fwd_frame_, 0)) return Hit::FwdFrame;
    if (in(fwd_jump_, 0)) return Hit::FwdJump;
    if (in(panel_, 0)) return Hit::Panel;
    return Hit::None;
}

float ReplayTimeline::fraction_at(float x) const {
    return track_.w > 0 ? std::clamp((x - track_.x) / track_.w, 0.0f, 1.0f) : 0.0f;
}

} // namespace gt3r
