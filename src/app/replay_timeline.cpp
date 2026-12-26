#include "app/replay_timeline.h"
#include "app/landscape.h"

#include "race/replay_scrub.h"

#include <algorithm>
#include <cmath>

namespace gt3r {

namespace {
constexpr Color kBehindText{0, 0, 0, 110}; // (faint, for the text's sake)
constexpr Color kTagBg{12, 14, 20, 200};
constexpr Color kTrack{255, 255, 255, 70};
constexpr Color kPlayhead{245, 248, 255, 240};

Color faded(Color c, float a) { return {c.r, c.g, c.b, u8(std::lround(float(c.a) * std::clamp(a, 0.0f, 1.0f)))}; }

// Text with a faint backing of its own; returns its width.
float backed_text(Ui& ui, float x, float y, std::string_view s, Color c, float alpha = 1.0f) {
    const float w = std::ceil(Ui::text_width(s));
    ui.fill_round(x - 4.0f, y - 2.0f, w + 8.0f, Ui::kChar + 4.0f, 3, faded(kBehindText, alpha));
    ui.text(x, y, s, faded(c, alpha));
    return w;
}
} // namespace

void ReplayTimeline::tick(float dt) {
    hint_t_ = std::max(0.0f, hint_t_ - dt);
    buttons_t_ = std::max(0.0f, buttons_t_ - dt);
}

void ReplayTimeline::poke() {
    hint_t_ = kHintSeconds;
    if (buttons_t_ > 0) buttons_t_ = kButtonSeconds;
}

void ReplayTimeline::draw(Ui& ui, const ReplayTimelineView& v) {
    shown_ = true;
    touch_ = ui.touch();
    const UiRect& safe = ui.safe();
    // Keep the bar compact until the first tap. Six independent touch
    // buttons need 44 units each, including when a title requests a short bar.
    const float pw = std::floor(std::min(safe.w - 32.0f, touch_ ? std::max(342.0f, v.width) : v.width));
    const float px = std::floor(safe.x + (safe.w - pw) / 2.0f);
    const float th = 2.0f;                               // the line
    const float slop = touch_ ? 21.0f : 5.0f;            // a pointer's room above and below it
    const float ly = std::floor(safe.bottom() - 10.0f);  // the line's top
    track_ = {px, touch_ ? safe.bottom() - th - 2 * slop : ly - slop, pw, th + 2 * slop};
    const Color accent = ui.palette().edge;

    // The line: played part, playhead; a seek's target.
    ui.fill(px, ly, pw, th, kTrack);
    const float total = float(std::max<u32>(1, v.frames));
    const float frac = std::clamp(float(v.frame) / total, 0.0f, 1.0f);
    ui.fill(px, ly, std::floor(pw * frac), th, accent);
    if (v.seeking) {
        const float gx = std::floor(px + pw * std::clamp(float(v.seek_target) / total, 0.0f, 1.0f));
        ui.fill(gx - 1.0f, ly - 3.0f, 2.0f, th + 6.0f, accent);
    }
    ui.fill_circle(std::floor(px + pw * frac), ly + th / 2, touch_ ? 5.0f : 3.0f, kPlayhead);

    // Above it: the state and speed, the time.
    const float ty = ly - 6.0f - Ui::kChar;
    std::string state = v.seeking ? "Seeking " + std::to_string(int(std::lround(v.seek_progress * 100.0f))) + "%"
                        : v.paused ? "Paused"
                                   : "";
    float sx = px + 4.0f;
    if (!state.empty()) sx += backed_text(ui, sx, ty, state, colors::kAccent) + 12.0f;
    if (!v.speed.empty()) backed_text(ui, sx, ty, "Speed " + v.speed, colors::kAccent);
    const u32 shown = v.seeking ? v.seek_target : v.frame;
    const std::string time = race::ReplayTransport::format_time(std::min(shown, v.frames), v.hz) + " / " +
                             race::ReplayTransport::format_time(v.frames, v.hz);
    const float tw = std::ceil(Ui::text_width(time));
    backed_text(ui, px + pw - 4.0f - tw, ty, time, colors::kText);
    float top = touch_ ? track_.y : ty - 2.0f;

    // Above that, for a while: the pad's prompts, or a touch screen's buttons.
    play_ = speed_ = back_jump_ = back_frame_ = fwd_frame_ = fwd_jump_ = {};
    if (!touch_) {
        const float a = std::min(1.0f, hint_t_ / kFadeSeconds);
        if (a > 0 && !v.hint.empty()) {
            const std::string hint = Ui::elide(Ui::expand_prompts(v.hint), pw - 8.0f);
            const float hw = std::ceil(Ui::text_width(hint));
            const float hy = top - 6.0f - Ui::kChar;
            backed_text(ui, std::floor(px + (pw - hw) / 2.0f), hy, hint, colors::kText, a);
            top = hy - 2.0f;
        }
    } else if (buttons_t_ > 0) {
        const float bh = 44.0f;
        const float gap = 6.0f;
        const float bw = std::floor((pw - 5 * gap) / 6.0f);
        const float by = top - 6.0f - bh;
        float bx = px;
        auto put = [&](UiRect& r, std::string_view label, bool primary) {
            r = {bx, by, bw, bh};
            menu_button(ui, r, label, false, primary);
            bx += bw + gap;
        };
        put(back_jump_, v.back_jump, false);
        put(back_frame_, v.short_labels || bw < 72 ? "-1 f" : "-1 frame", false);
        put(play_, v.paused ? "Play" : "Pause", true);
        put(fwd_frame_, v.short_labels || bw < 72 ? "+1 f" : "+1 frame", false);
        put(fwd_jump_, v.fwd_jump, false);
        const std::string speed = v.speed.empty() ? "1x" : v.speed;
        put(speed_, v.short_labels || bw < 84 ? speed : "Speed " + speed, false);
        top = by;
    }
    panel_ = {px, top, pw, track_.bottom() - top};
    if (touch_) ui.touch_first(panel_);
}

void ReplayTimeline::draw_speed(Ui& ui, std::string_view speed) {
    shown_ = false;
    const UiRect& safe = ui.safe();
    const std::string label = "Speed " + std::string(speed);
    const float w = std::ceil(Ui::text_width(label)) + 16.0f, h = Ui::kChar + 10.0f;
    const float x = std::floor(safe.x + (safe.w - w) / 2.0f), y = std::floor(safe.bottom() - h - 8.0f);
    ui.fill_round(x, y, w, h, 5, kTagBg);
    ui.text(x + 8.0f, y + 5.0f, label, colors::kAccent);
}

ReplayTimeline::Hit ReplayTimeline::hit(float x, float y, float* fraction) const {
    if (!shown_) return Hit::None;
    auto in = [&](const UiRect& r) { return r.w > 0 && r.contains(x, y); };
    if (in(play_)) return Hit::Play;
    if (in(speed_)) return Hit::Speed;
    if (in(back_jump_)) return Hit::BackJump;
    if (in(back_frame_)) return Hit::BackFrame;
    if (in(fwd_frame_)) return Hit::FwdFrame;
    if (in(fwd_jump_)) return Hit::FwdJump;
    if (in(track_)) {
        if (fraction) *fraction = fraction_at(x);
        return Hit::Track;
    }
    if (in(panel_)) return Hit::Panel;
    return Hit::None;
}

ReplayTimeline::Hit ReplayTimeline::tap(float x, float y, float* fraction) {
    const Hit h = hit(x, y, fraction);
    if (h == Hit::Track && touch_ && !buttons_open()) {
        open_buttons();
        return Hit::Open;
    }
    if (h != Hit::None && h != Hit::Panel) poke();
    return h;
}

float ReplayTimeline::fraction_at(float x) const {
    return track_.w > 0 ? std::clamp((x - track_.x) / track_.w, 0.0f, 1.0f) : 0.0f;
}

} // namespace gt3r
