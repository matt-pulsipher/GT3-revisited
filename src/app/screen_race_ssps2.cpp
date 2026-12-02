// Super Sampled PS2 (ours; "Replay picture: Film 448p / Film 720p" in a replay's Select list): a
// replay played in real time, each frame on screen the mean of several renders as the video export
// builds its frames (screen_race_export.cpp), at the chosen size (448p: GT3's 640 x 448; 720p:
// 960 x 720; both shown 4:3): across a 360 degree shutter (all the time since the last frame
// shown) for motion blur, each nudged by its own fraction of a pixel (anti-aliasing) and through
// its own point of the replay's lens where GT3 draws its depth of field (the post pass's off
// meanwhile), the car's reflection map built every kSsReflectEvery renders. The app's frames are
// held to about 30 a second and each frame's render count is chosen before its first from the
// frames' real times (ss_begin_frame); only the last render shows the mean. The sound and the
// music go on as they are; the game area is 4:3 meanwhile (App::set_aspect_override: the HUD,
// menus and touch controls round the picture). Replays only (after a race, the Replay Theater's;
// never a demonstration, the attract demo, a preview or a live race); kept as [video]
// super_sampled_ps2, off by default.
//
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"

namespace gt3r::race_screen {

// Where the mode draws: a replay where photo mode may open (after a race or the Replay
// Theater's; not a split screen, the Analyzer, the camera editor, the quick menu's backdrop, a
// demonstration, the attract demo or a preview).
bool RaceScreen::ss_place() const {
    if (!ss_offered_ || two_player_ || backdrop_ || editor_ || demo_ || attract_ || race_preview_) return false;
    return replaying_ && photo_allowed();
}

// Drawing now: in its place, not over photo mode or the video export (their own pace).
bool RaceScreen::ss_active() const {
    return ss_ && ss_place() && !photo_ && !export_ && !export_setup_ && view_;
}

// Each update: while the mode draws, the app's frames held to 30, the dynamic resolution held and
// the game area 4:3 (480 x 360 units: the replay's HUD, the menus and the touch controls round
// the picture), whatever the aspect setting, which stays as it is; put back when it stops drawing
// (photo mode, the video export, a screen where it doesn't draw), its picture-sized targets freed.
void RaceScreen::ss_sync(App& app) {
    const bool active = ss_active();
    if (active == ss_drawing_) return;
    ss_drawing_ = active;
    app.hold_render_scale(active);
    app.set_frame_cap(active ? kSsFps : 0);
    app.set_aspect_override(active ? std::optional(platform::Aspect::Classic) : std::nullopt);
    // MSAA off meanwhile (every 3D target: the picture, its mean, the reflection map; the jittered
    // renders are the anti-aliasing), the level put back after. Not saved: the setting stays.
    // (A change waits for the GPU and drops the pipelines: one hitch each way.)
    if (render::GpuContext* gpu = app.gpu()) {
        if (active) ss_msaa_ = gpu->msaa(), gpu->set_msaa(1);
        else if (ss_msaa_ > 1) gpu->set_msaa(ss_msaa_), ss_msaa_ = 0;
    }
    photo_shear_ = {};
    if (!active && view_) view_->release_picture_targets(); // (640 x 448 and its mean: the screen's again)
    if (active && ss_) ss_->have_prev = false, ss_->last_frame_ns = 0, ss_->settle = 2; // (a fresh start: no shutter from before)
}

std::string RaceScreen::ss_item() const {
    return std::string("Replay picture: ") + (ss_ ? (ss_->size == 0 ? "Film 448p" : "Film 720p") : "Standard");
}

// Select's choice (in replays): Standard (off) or a size, kept as [video] super_sampled_ps2 for
// the next replay. Another size: the targets made again at it (the old ones freed).
void RaceScreen::set_super_sampled(App& app, int size) {
    if (size >= kSsSizeCount) size = -1;
    if (size == ss_size()) return;
    app.config().set("video", "super_sampled_ps2", size < 0 ? "off" : kSsSizes[size].name);
    app.save_config();
    if (size < 0) {
        ss_.reset();
    } else {
        if (!ss_) ss_ = std::make_unique<SuperSampled>();
        ss_->size = size;
        ss_->have_prev = false, ss_->last_frame_ns = 0, ss_->settle = 2;
        if (view_) view_->release_picture_targets(); // (the last size's)
    }
    LOG_INFO("Super Sampled PS2: %s", size < 0 ? "off" : kSsSizes[size].name);
    ss_sync(app); // (its holds now, not at the next update)
}

// The frame's renders, chosen before the first from the frames' real times (the GPU's included):
// the last frame's work (App::frame_work_ms: its update, renders, HUD and present, with any wait
// there for the GPU) against 85% of the frame's slot (1 / 30 s, or the refresh fraction
// App::set_frame_cap chose), and how long the frame took to come. A frame that came late (a
// refresh missed, a hitch included) cuts the count at once by how late, at most by half; work
// over the target cuts it by as much; work well under it adds at most a tenth (at least one) a
// frame. Never more than the renders' CPU time allows. Then the shutter: all the time from the
// last frame shown to this one, the renders spread evenly across it in time order.
int RaceScreen::ss_begin_frame(App& app) {
    SuperSampled& s = *ss_;
    const u64 now = SDL_GetTicksNS();
    const double rate = app.frame_rate_cap() > 0 ? app.frame_rate_cap() : kSsFps;
    const double slot = 1000.0 / rate, target = 0.85 * slot;
    if (s.last_frame_ns && s.settle > 0) {
        --s.settle;
    } else if (s.last_frame_ns) {
        const double period = double(now - s.last_frame_ns) / 1e6; // (frame start to frame start)
        const double work = std::max(app.frame_work_ms(), 0.1);
        const double n = s.count;
        double next = n;
        if (period > 1.25 * slot) next = n * std::clamp(target / std::max(period, work), 0.5, 0.85);
        else if (work > target) next = n * std::max(target / work, 0.75);
        else if (work < 0.9 * target) next = std::min(n * target / work, n + std::max(1.0, 0.1 * n));
        s.count = int(next);
    }
    if (s.render_ms > 0) s.count = std::min(s.count, int(target / s.render_ms)); // (CPU-bound)
    s.count = std::clamp(s.count, kSsMinSamples, kSsMaxSamples);
    s.last_frame_ns = now;
    s.index = 0;
    // The time on screen, in ticks: the ticks stepped plus where the frame lies between the last two.
    const double shown = double(photo_ticks_) + double(step_.alpha());
    const CameraRig::Pose pose = camera_.pose();
    s.span = s.have_prev ? float(std::clamp(shown - s.prev_shown, 0.0, 8.0)) : 0.0f;
    s.prev = s.have_prev ? s.last_pose : pose;
    s.pose = pose;
    s.last_pose = pose, s.prev_shown = shown, s.have_prev = true;
    s.end = step_.alpha() - 1.0f; // (photo_car_at's time of the moment shown: 0 the newest tick)
    s.cube_ok = false;
    s.last = false;
    if (view_) view_->reset_accumulation();
    return s.count;
}

bool RaceScreen::ss_more(double render_ms) {
    SuperSampled& s = *ss_;
    s.render_ms = s.render_ms > 0 ? s.render_ms + (render_ms - s.render_ms) * 0.2 : render_ms;
    return !s.last;
}

// The frame's next render: the j-th of its count at the middle of the j-th of as many equal
// stretches of the shutter (in time order: the reflection map's groups share a stretch); its pixel
// and lens points photo_sample's (even however many there are). The count's last shows the mean.
RaceScreen::PhotoRender RaceScreen::ss_render() {
    using A = render::DrawOptions::Accumulate;
    SuperSampled& s = *ss_;
    const int j = s.index++;
    if (j >= s.count) return {A::Show, {}};
    s.last = j + 1 >= s.count;
    const float open = s.end - s.span;
    race::PhotoSample p = race::photo_sample(j, s.count, {open, s.end});
    p.t = open + s.span * (float(j) + 0.5f) / float(s.count);
    return {A::Add, p};
}

void RaceScreen::begin_ss_render(const race::PhotoSample& sample) {
    SuperSampled& s = *ss_;
    const float t = sample.t;
    s.state = render_state_;
    photo_time_ = t;
    alpha_at_ = std::clamp(t + 1.0f, 0.0f, 1.0f);
    render_state_ = photo_car_at(0, t);
    // The camera between the last frame's placement and this one's, unless it cut.
    if (s.span > 0 && !race::photo_camera_cut(s.prev.eye, s.prev.view, s.pose.eye, s.pose.view)) {
        const float f = std::clamp(1.0f + (t - s.end) / s.span, 0.0f, 1.0f);
        const race::PhotoView v = race::photo_view_between(s.prev.eye, s.prev.view, s.pose.eye, s.pose.view, f);
        camera_.set_pose({v.eye, v.view, s.prev.fovy + (s.pose.fovy - s.prev.fovy) * f});
    }
    apply_replay_lens(sample);
}

void RaceScreen::end_ss_render() {
    SuperSampled& s = *ss_;
    camera_.set_pose(s.pose);
    render_state_ = s.state;
    photo_time_.reset(), alpha_at_.reset();
    photo_shear_ = {};
}

bool RaceScreen::ss_env_cube() {
    SuperSampled& s = *ss_;
    const int j = s.index - 1; // (ss_render's)
    if (j % kSsReflectEvery != 0 && s.cube_ok) return true;
    // Every kSsReflectEvery renders: the map with the cars at this render's time (renders
    // further on are not timed yet).
    s.cube_ok = update_env_cube();
    return s.cube_ok;
}

} // namespace gt3r::race_screen
